# B 模块验证现场截图与日志索引

本目录归档了在 WSL Ubuntu-22.04 / QEMU 7.0.0 环境下运行 B 模块独立测试及双重 GDB 往返追踪的 8 张现场截图与原始日志。

| 文件 | 记录内容 | 观察结果 |
|---|---|---|
| [01_B部分独立运行测试通过.png](screenshots/01_B部分独立运行测试通过.png) | B 模块独立夹具运行测试结果（来自 `qemu.log`） | 11 个检查点全部 PASS，最终 `B_QEMU_RESULT: PASS` |
| [02_用户态ECALL执行前.png](screenshots/02_用户态ECALL执行前.png) | 客体 RISC-V GDB 停在用户态 `ecall` 执行前 | `pc=0x8004b2`，`sp=0x1001fd0`；`a0=30`（`SYS_putc`），`a1=85`（字符 `'U'`），`a2` 至 `a5` 为 0 |
| [03_QEMU处理用户态ECALL.png](screenshots/03_QEMU处理用户态ECALL.png) | 宿主 GDB 停在 QEMU 的 `riscv_cpu_do_interrupt` 函数入口 | 调用栈包含异常处理回调；`exception_index=8`，`priv=0`，`pc=0x8004b2`，尚未完成 U→S 切换 |
| [04_QEMU进入S态.png](screenshots/04_QEMU进入S态.png) | 宿主 GDB 执行 `finish`，停在异常处理函数返回后 | `priv=1`，`sepc=0x8004b2`，`scause=0x8`；`pc=stvec=0x80201f80`；`mstatus=0xa000400a0`，已进入 S 态异常入口 |
| [05_内核系统调用分发.png](screenshots/05_内核系统调用分发.png) | 客体 GDB 在 `kern/syscall/syscall.c:86` 的 `syscall()` 入口读取当前 trapframe | `gpr.a0=30`，`gpr.a1=85`，`epc=0x8004b6`，参数已保存至内核 trapframe，返回地址已加 4 |
| [06_系统调用返回与SRET前状态.png](screenshots/06_系统调用返回与SRET前状态.png) | 客体 GDB 在 `__lab5_sret` 标签处查看恢复后的寄存器 | `pc=0x8020204e`，`sp=0x1001fd0`，`a0=0`，`sepc=0x8004b6`，`sstatus=0x200040020`；返回值与用户寄存器已就绪 |
| [07_QEMU执行SRET切回用户态.png](screenshots/07_QEMU执行SRET切回用户态.png) | 宿主 GDB 在 `helper_sret` 执行前后观测同一 CPU 状态 | `priv: 1 -> 0`；`sepc=0x8004b6`；返回值 `8389814`（`0x8004b6`）；`mstatus: 0xa000400a0 -> 0xa000400a2`（`SIE` 0→1）；返回至 `code_gen_buffer` |
| [08_返回用户态.png](screenshots/08_返回用户态.png) | 宿主恢复后，客体 GDB 原单步完成，检查用户指令与寄存器 | `pc=0x8004b6`，下一条指令为 `sext.w a0,a0`；`sp=0x1001fd0`，`a0=0`，确认回到 `ecall` 后一条用户指令 |

## 观测说明

- 调试环境模拟器版本为 QEMU 7.0.0（带调试符号）。
- 本组截图对应 B 模块独立夹具环境（使用真实 B 源码，A/C 服务以简化夹具替代），用于单模块验证异常入口、系统调用 ABI、COW 写缺页与 U/S 切换机制；完整工程合入后的评分结果见主报告第 11 章。
- 本实验的系统调用约定为 `a0` 存放调用号、`a1..a5` 存放参数、返回值写回 `a0`。
- 图 02–05 串联了同一次用户态 `ecall` 从触发、QEMU 入陷切至 S 态（`sepc=0x8004b2`）到内核 `exception_handler` 将 `epc` 推进至 `0x8004b6` 并进入 `syscall()` 的完整前半程；图 06–08 串联了 `sret` 返回用户态的后半程。

## 归档文件清单

- `raw/host.log`：宿主 GDB 日志，记录异常回调、`helper_sret`、`code_gen_buffer` 及 QEMU 进程正常退出。
- `raw/guest.log`：客体 GDB 日志，记录用户 `ecall`、内核 `syscall`、`sret` 前状态与返回用户态现场。
- `raw/qemu.log`：独立测试夹具完整输出，11 个检查点全部 PASS。
- `raw/lab5_B_debug_records.tar.gz`：上述日志与对应 5 个 QEMU 7.0.0 源文件的原始打包归档。
- `validation.json`：原始日志与关键观测值的校验索引（含 SHA-256）。
- `screenshots.json`：8 张现场截图的校验索引（含 SHA-256 与文件大小）。
- [../GDB_OBSERVATIONS.md](../GDB_OBSERVATIONS.md)：QEMU 7.0.0 源码分析、TCG/TB 机制及调试排查记录。
