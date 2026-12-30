"""Sector console for a newly created, exclusively opened osram0."""
import hashlib
import mmap
import os
from pathlib import Path
import signal
import stat
import subprocess as sp

DEVICE = '/dev/osram0'
SYS = Path('/sys/block/osram0')
MODULE = Path('/sys/module/osram')
MIB = 1 << 20
HELP = """  load    info    write 扇区 文本    read 扇区
  test    256 MiB 读写校验    unload 卸载    q 退出"""


def check(ok, message):
    if not ok:
        raise RuntimeError(message)


def transfer(fd, buf, offset, write=False):
    n = os.pwrite(fd, buf, offset) if write else os.preadv(fd, [buf], offset)
    check(n == len(buf), '设备读写长度异常')


def verify(fd, touched, capacity):
    check(capacity >= 256*MIB, '容量不足 256 MiB')
    seed = os.urandom(32)
    def pattern(i):
        return hashlib.shake_256(seed+i.to_bytes(4,'little')).digest(MIB)
    source, dest = hashlib.sha256(), hashlib.sha256()
    # Restore the user's sector writes after the bulk check.
    saved = {}
    with mmap.mmap(-1, MIB) as buf, memoryview(buf)[:512] as sector:
        for offset in touched:
            if offset < 256*MIB:
                transfer(fd, sector, offset)
                saved[offset] = bytes(sector)
        try:
            for i in range(256):
                buf[:] = pattern(i)
                transfer(fd, buf, i*MIB, True)
                source.update(buf)
            os.fsync(fd)
            print('  已写入 256 MiB，正在读回校验…',flush=True)
            for i in range(256):
                transfer(fd, buf, i*MIB)
                check(buf[:] == pattern(i), f'第 {i+1} 块数据不一致')
                dest.update(buf)
            print('  写入校验值  '+source.hexdigest())
            print('  读回校验值  '+dest.hexdigest())
            check(source.digest() == dest.digest(), '校验值不一致')
            last = capacity-512
            transfer(fd,sector,last)
            saved[last] = bytes(sector)
            sector[:] = seed*16
            transfer(fd,sector,last,True)
            sector[:] = bytes(512)
            transfer(fd,sector,last)
            check(bytes(sector)==seed*16 and os.preadv(fd,[sector],capacity)==0,'末扇区或容量边界异常')
            print('  读回 256 MiB    256 块逐块一致    末扇区可读写    盘末读取 0 字节')
        finally:
            for offset, data in saved.items():
                sector[:] = data
                transfer(fd,sector,offset,True)


class Disk:
    loaded = False
    fd = None

    def load(self):
        check(not self.loaded and not MODULE.exists() and not SYS.exists()
              and not os.path.lexists(DEVICE), '设备已存在，未接管')
        sp.run(['insmod','./osram.ko'],check=True)
        self.loaded = True
        try:
            sp.run(['udevadm','settle','--timeout=8'],check=True)
            self.fd = os.open(DEVICE,os.O_RDWR|os.O_DIRECT|os.O_EXCL|os.O_NOFOLLOW)
            st = os.fstat(self.fd)
            self.number = f'{os.major(st.st_rdev)}:{os.minor(st.st_rdev)}'
            check(stat.S_ISBLK(st.st_mode) and self.number==(SYS/'dev').read_text().strip()
                  and any(line.split()==[str(os.major(st.st_rdev)), 'osram']
                          for line in Path('/proc/devices').read_text().splitlines()),
                  '设备号不匹配')
            self.sectors = int((SYS/'size').read_text())
            check(int((SYS/'queue/logical_block_size').read_text())==512, '扇区大小异常')
            self.touched = set()
        except BaseException:
            self.unload()
            raise
        self.info()

    def info(self):
        if self.fd is None:
            print('  本次未加载驱动')
            return
        print(f'  {DEVICE}    设备号 {self.number}    容量 {self.sectors*512//MIB} MiB')
        print(f'  每扇区 512 字节    扇区范围 0–{self.sectors-1}')

    def unload(self):
        if self.fd is not None:
            os.close(self.fd)
            self.fd = None
        if self.loaded:
            sp.run(['rmmod','osram'],check=True)
            self.loaded = False
            sp.run(['udevadm','settle','--timeout=8'],check=True)
            check(not MODULE.exists() and not SYS.exists() and not os.path.exists(DEVICE),'设备仍存在')
            print('  驱动已卸载    /dev/osram0 已移除')

    def execute(self, words):
        op = words[0]
        if op in ('load','info','unload','test'):
            check(len(words)==1,'此命令无需参数')
        if op == 'load':
            return self.load()
        if op == 'info':
            return self.info()
        if op == 'unload':
            check(self.loaded, '本次未加载驱动')
            return self.unload()
        if op not in ('test','write','read'):
            print(HELP)
            return
        check(self.fd is not None, '请先输入 load')
        if op == 'test':
            return verify(self.fd,self.touched,self.sectors*512)
        check(len(words)==(3 if op=='write' else 2) and words[1].isdecimal(),
              '用法  write 扇区 文本    read 扇区')
        index = int(words[1])
        check(0<=index<self.sectors,'扇区超出范围')
        offset = index*512
        with mmap.mmap(-1,512) as buf:
            if op == 'write':
                data = words[2].encode()
                check(len(data)<=512 and words[2].isprintable(),'请输入不超过 512 字节的可打印文本')
                buf[:] = data.ljust(512,b'\0')
                transfer(self.fd,buf,offset,True)
                self.touched.add(offset)
                print(f'  扇区 {index}    写入 {len(data)} 字节文本')
            else:
                transfer(self.fd,buf,offset)
                data = buf[:].rstrip(b'\0')
                text = data.decode(errors='replace')
                if not text.isprintable() or '\ufffd' in text:
                    text = data[:16].hex(' ')+' …'
                print(f'  扇区 {index}    {text or "空"}')


def stop(*_):
    raise KeyboardInterrupt


if __name__ == '__main__':
    signal.signal(signal.SIGHUP,stop)
    signal.signal(signal.SIGTERM,stop)
    disk = Disk()
    print('  6  新增Linux驱动程序    卸载或退出后数据清空\n')
    print(HELP)
    try:
        while True:
            words = input('\n  osram > ').split(maxsplit=2)
            if not words:
                continue
            if words[0] in ('quit','exit','q'):
                break
            try:
                disk.execute(words)
            except (OSError,RuntimeError,ValueError,sp.CalledProcessError) as exc:
                print(' ',exc)
    except (KeyboardInterrupt,EOFError):
        print()
    finally:
        disk.unload()
