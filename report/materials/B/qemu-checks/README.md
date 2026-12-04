# B 模块独立 QEMU 验证夹具说明

> 说明：本文件记录 B 模块在合入主工程前进行独立功能验证时使用的测试夹具设计与 11 个运行检查点。实测日志与现场截图归档在 [../evidence/](../evidence/README.md)，双重 GDB 分析见 [../GDB_OBSERVATIONS.md](../GDB_OBSERVATIONS.md)。

## 验证环境与结论

- **运行环境**：WSL Ubuntu-22.04，QEMU 7.0.0，`riscv64-unknown-elf-gdb` 16.3.90.20250610-git。
- **验证结果**：8 个 B 模块翻译单元通过真实 RISC-V 交叉编译；独立 QEMU 夹具的 11 个运行检查点全部 PASS（`B_QEMU_RESULT: PASS`），并在此环境下完成一次 `SYS_putc` 的双重 GDB 往返追踪。

## 11 个运行检查点

| 检查点 | 验证的 B 模块路径 |
|---|---|
| `S_IRQ_STACK` | S 态软件中断、`SAVE_ALL`/`RESTORE_ALL`、`sscratch` 与内核栈恢复 |
| `CONTEXT_SWITCH` | 两个手工 PCB 的 `proc_run`、Sv39 `satp` 切换、`switch_to` 与独立调用栈 |
| `USER_ECALL_ABI` | U 态 `ecall`、用户库系统调用封装、内核分发与寄存器恢复 |
| `COW_SHARED_WRITE` | U 态写入共享只读 COW 页触发硬件写缺页、复制新页并重试，父映射内容不变 |
| `COW_LAST_REFERENCE` | 物理页引用计数为 1 时原地恢复写权限，不执行无用复制 |
| `COW_NESTED_KERNEL_STORE` | 系统调用路径中内核写入用户 COW 页，触发嵌套 S 态写缺页并在恢复后继续执行 |
| `COW_PREPARED_KERNEL_STORE` | 内核先调用 `cow_prepare_write` 预解除 COW 再写入，保证共享方数据隔离 |
| `TIMER_PREEMPT_AND_KILL` | 时钟中断置位重调度、真实上下文切换与 `kill` 唤醒，验证忙循环用户进程可被抢占终止 |
| `READONLY_REJECT` | 真正只读用户页拒绝写入，不误判为 COW |
| `KERNEL_ACCESS_REJECT` | U 态访问仅内核可读写的映射被硬件拒绝 |
| `COW_OOM_PRESERVE` | 共享 COW 页分配失败时安全退出，原映射、页面内容与引用计数保持完整 |

## 夹具覆盖范围

- 夹具直接编译并链接 B 模块真实源码（`trap.c`、`trapentry.S`、内核与用户 `syscall.c`、`sched.c`、`switch.S`、`cow.c` 及 `proc.c` 中的 B 相关函数）。
- PCB 管理、物理页池、页表辅助函数及 `do_fork`/`do_wait`/`do_execve`/`do_exit` 等外部依赖在单模块测试阶段由简化测试后端提供；夹具采用独立的 S 态测试内核与单 hart QEMU virt/OpenSBI 环境，用于提前隔离并验证 B 模块自身逻辑。
- 完整工程合并后的整组验证与 13 项官方评分结果见仓库根目录的 [report.md](../../../../report.md)。

## 平台参考

- [QEMU virt 平台与 OpenSBI 启动](https://www.qemu.org/docs/master/system/riscv/virt.html)
- [RISC-V Supervisor ISA](https://docs.riscv.org/reference/isa/priv/supervisor.html)
- SBI 调用沿用实验框架 `libs/sbi.h` 中的标准接口。
