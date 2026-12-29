# 版本变更

## v3.1.0 · 内存与管道观测扩展

相对 v3.0.0，本版扩展第 1、3 题，保留六题统一入口、四项联调以及单锁和多级锁实验。

- 第 1 题新增进程内存排行、CSV 导出和缺页处理耗时直方图。探针就绪后再启动负载，分位数显示所在时间区间，错误和重试单列。
- 第 3 题支持在线调容与双向唤醒水位。修复短读错误和小消息长期等待，保留旧版统计接口。
- 新增 eBPF 读者追踪，分别报告驱动通知、实际唤醒和调度切入次数。

### 运行与验证

在 Ubuntu 26.04 x86-64 空闲虚拟机中以普通用户运行。先执行 `bash oslab.sh check`，再运行 `bash oslab.sh quick`。第 1、3 题专项测试需单独执行 `bash tests/extensions.sh`。

修复期间六题完整回归通过。最终候选版本完成快速回归、四项联调、专项测试和资源保护检查。测试内核为 `7.0.0-56-generic`。切换内核后需重新构建模块及 BPF 产物。

[运行说明](https://github.com/LTZwys/os-course-design/blob/v3.1.0/README.md) · [验收记录](https://github.com/LTZwys/os-course-design/blob/v3.1.0/六题实现与验收.md) · [与 v3.0.0 的差异](https://github.com/LTZwys/os-course-design/compare/v3.0.0...v3.1.0)
