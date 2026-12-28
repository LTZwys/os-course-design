"""Check a full/quick suite directory without root, including offline copies."""
import csv
import json
import math
import re
import sys
from pathlib import Path


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def verify(root):
    def read(name):
        return (root / name).read_text(encoding="utf-8")

    status = read("status.txt")
    require(status.rstrip().endswith("已完成"), "suite did not finish")
    for n in range(1, 7):
        require(f"第 {n} 题 通过" in status, f"task {n} missing")
    for page in ("index.html", "scheduler/report.html"):
        for target in re.findall(r'href="([^"]+)"', read(page)):
            require((root / page).parent.joinpath(target).is_file(), target)
    memory = list(csv.DictReader(read("memory.csv").splitlines()))
    stages = [r for r in memory if re.match(r"^[0-4]-", r["tag"])]
    require([r["tag"][0] for r in stages] == list("01234"), "memory phases")
    require("PASS Slab" in read("task1.log"), "Slab")
    rss = [int(x) for x in re.findall(r"VmRSS=(\d+) kB", read("task1.log"))]
    require(len(rss) == 5 and rss[2] > rss[1] and rss[4] < rss[2], "RSS trend")
    print("1 PASS RSS KiB", rss)

    rows = list(csv.DictReader(read("scheduler/summary.csv").splitlines()))
    quick = "-quick-" in root.name
    rounds = 1 if quick else 5
    wanted = {(scene, str(i+1), mode) for i in range(rounds)
              for scene in ("cpu","mixed") for mode in ("default","fixed","adaptive")}
    require(len(rows) == len(wanted), "number of scheduler runs")
    checksums = set()
    for row in rows:
        key = (row["scene"], row["round"], row["mode"])
        wanted.remove(key)
        stem = "scheduler/" + "-".join(key)
        data = json.loads(read(stem+".json"))
        workers = data["workers"]
        require(len(workers) == 8 and all(w["policy"] == (0 if key[2]=="default" else 7)
                                        for w in workers), stem)
        if key[0] == "cpu":
            checksums.update(w["checksum"] for w in workers)
        else:
            late = sorted(data["delay_ns"])
            require(len(late) == sum(w["units"] for w in workers if w["kind"]=="periodic"), stem)
            for q in (50,95,99):
                value = round(late[math.ceil(len(late)*q/100)-1]/1e6,4)
                require(value == float(row[f"p{q}_ms"]), stem+" percentile")
        if key[2] != "default":
            log = read(stem+".log")
            require("errors=0" in log and re.search(r"samples=[1-9]",log), stem)
    require(len(checksums)==1 and not wanted, "CPU workload mismatch")
    print("2 PASS",len(rows),"runs,",len(rows)*8,"workers")

    def ipc(text):
        for channel in ("pipe","kpipe"):
            for metric in ("rtt","throughput"):
                matches = [x for x in text.splitlines() if x.startswith(
                    f"RESULT type={metric} transport={channel} ")]
                require(len(matches)==1,channel+" "+metric)
                values = dict(s.split("=") for s in matches[0].split()[1:])
                if metric=="rtt":
                    require(int(values["iters"])==(3000 if quick else 30000)
                            and float(values["rtt_us"])>0, matches[0])
                else:
                    require(int(values["bytes"])==(4194304 if quick else 67108864)
                            and float(values["mbps"])>0, matches[0])
    pipe = read("task3.log")
    ipc(pipe)
    for side in ("reader","writer"):
        require(f"PASS {side} first" in pipe,side)
    print("3 PASS both waits, wraps, RTT and throughput")
    locks = read("task4.log")
    require("mode=1 final=800000 expected=800000" in locks and
            "mode=2 final=4 expected=4" in locks and "mode=0 final=" in locks,"locks")
    print("4 PASS",re.findall(r"final=(\d+)",locks))
    require("通过 31 项, 失败 0 项" in read("task5.log"),"SFS suite")
    print("5 PASS 31 checks")
    ram = read("task6.log")
    hashes = re.findall(r"^(?:source|device) ([0-9a-f]{64})$",ram,re.M)
    require(len(hashes)==2 and hashes[0]==hashes[1] and "PASS 256 MiB" in ram,"RAM disk")
    print("6 PASS SHA-256",hashes[0])
    joint = read("joint.log")
    for pair in ("1+6","5+6","3+4","2+3"):
        require("PASS "+pair in joint,pair)
    parts = joint.split("POLICY ")[1:]
    require([p.splitlines()[0] for p in parts]==["default","fixed","adaptive"],"joint policies")
    for part in parts:
        ipc(part)
    require(joint.count("errors=0")==2,"joint BPF counters")
    print("PASS all four joint experiments")


if __name__ == "__main__":
    verify(Path(sys.argv[1]))
