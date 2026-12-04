# B 模块实现与验证总结

本文档汇总 B 模块（系统调用、异常恢复、调度迁移、COW 写缺页与双重 GDB 调试）的接口规格、调试修复记录与独立验证结果。完整工程合入后的联调与评分结果见仓库根目录的 [report.md](../../../report.md)。

## 实现与规格

| 接口 | 输入/前提 | 结果与边界 |
|---|---|---|
| `exception_handler` | 当前进程及 Trap frame 有效 | `USER_ECALL` 将 `epc` 推进 4 字节并分发；合法 COW 写缺页处理后重试原写指令；致命用户异常结束当前进程；内核意外异常诊断停机 |
| `syscall` 与九个 `sys_*` | 按 `a0`/`a1..a5` 提供调用号和参数 | 检查分发表边界与空项；非法编号返回 `-E_INVAL`；结果按有符号 `int` 扩展回 `frame.a0`；指针参数先校验合法范围 |
| `RESTORE_ALL` | `sp` 指向布局正确的 288 字节 frame | 按 `SPP` 设置 `sscratch`，恢复 `sstatus`/`sepc` 与整数寄存器，最后恢复 `sp`，由 `sret` 完成特权级及中断使能切换 |
| `schedule` | `proc_list`/`current`/`idleproc` 已初始化 | 环绕遍历寻找 `RUNNABLE` 进程，无其他候选时回退到 `idle`；递增 `runs`；保持调用前中断状态 |
| `proc_run` / `switch_to` | 目标可运行、页表及 `context` 有效 | 更新 `current`，写 Sv39 `satp` 并刷新 TLB，保存/恢复 14 项上下文寄存器；目标相同则不切换 |
| `do_yield` / `do_kill` | 当前 PCB 或目标 PID | `yield` 置位 `need_resched`；`kill` 置位 `PF_EXITING` 并唤醒可中断睡眠；保护 `idle`/`init` |
| `cow_resolve_write` | 合法可写 VMA 中的有效 COW 用户页 | 仅剩最后一个引用时原地恢复写权限；多引用时复制新页并替换映射；拒绝真正只读或非法页；分配失败时清理临时页 |
| `cow_prepare_write` | 用户写入地址区间 | 逐页校验范围并解除 COW；不直接写入用户字节；若跨页中途失败返回错误，由调用方中止写入 |

## 实现与调试中修复的问题

1. **可变参数越界读取**：原用户库 `sys_fork()` 等函数实参少于 5 个，但公共封装仍固定执行五次 `va_arg`，可能读取未传入的参数槽。改为显式定宽的五个参数槽，未使用的参数位补 0。
2. **RV64 返回值存储宽度不匹配**：原内联汇编用 8 字节 `sd` 指令写入 4 字节 `int ret`，存在栈上越界写风险。改为通过 `a0` 寄存器输出并在 C 层做类型转换。
3. **内联汇编寄存器约束完善**：使用显式 `a0..a5` 寄存器变量并声明读写约束与 `memory` clobber，防止编译器在系统调用边界错误重排或优化内存访问。
4. **系统调用分发表声明顺序**：原框架中分发表位于待补全的静态处理函数之前，调整为先定义各 `sys_*` 函数再建立分发表，避免未声明标识符错误。
5. **异常处理函数链接属性**：评分注入代码以 `extern` 方式引用 `exception_handler`，保留其全局符号定义。
6. **时钟中断重调度衔接**：Lab4 时钟处理仅负责计时，而 Lab5 的 `user/spin.c` 存在不主动让出 CPU 的忙循环子进程；因此在时钟中断中置位 `need_resched`，在返回用户态边界触发抢占调度。
7. **GDB 脚本路径引号问题**：在双重 GDB 调试准备中，脚本对 `source` 和 `set logging file` 路径添加了双引号，导致 GDB 解析失败并在 `target remote` 前中止。改用原生无引号路径写法与 `set logging enabled on`，恢复正常连接并完成往返跟踪。
8. **移除 Python helper 依赖**：调试脚本最初尝试通过 `source` 加载 Python 辅助脚本，但被当作普通 GDB 命令解析并报错。随后直接改用原生 GDB 命令序列完成全部断点与寄存器观测，不再依赖 Python 扩展。

## 模块独立验证结果

在合入完整工程前，B 模块通过了主机侧单测与独立 QEMU 运行夹具验证：

- **主机侧逻辑单测**：基于真实 B 模块 C 源码与模拟后端运行 5434 项断言（含 896 种调度组合），并在 AddressSanitizer 与 UndefinedBehaviorSanitizer（关闭 LSan）下全部通过（见 `logs/host_checks.txt`、`logs/sanitizer_checks.txt`）。
- **汇编语义检查**：覆盖 400 种 U/S 态切换、嵌套 Trap 与中断状态组合，以及 100 种 `switch_to` 上下文保存恢复组合。
- **语法与交叉编译检查**：完成 B 涉及的 6 个 C 文件主机语法检查及 WSL Ubuntu-22.04 下 8 个 RISC-V 编译单元的目标编译检查（见 `logs/native_syntax_checks.txt`）。
- **独立 QEMU 夹具运行**：在 WSL Ubuntu-22.04 / QEMU 7.0.0 上运行独立验证夹具，覆盖真实 Trap、CSR、Sv39 页表、U/S 切换与 COW 写缺页的 11 个运行检查点全部 PASS（见 `qemu-checks/README.md` 与 `evidence/raw/qemu.log`）。

> 说明：独立夹具中的 A/C 进程与内存服务采用简化测试替代实现，用于单独验证 B 模块自身机制；完整工程合入后的 `make grade`（130/130）与 `cowtest` 结果见主报告第 11 章。

## 双重 GDB 调试记录

在 WSL Ubuntu-22.04 环境下使用宿主 GDB 与 RISC-V 客体 GDB 跟踪了一次完整的 `SYS_putc` 往返，归档了 8 张现场截图、宿主/客体 GDB 日志和 QEMU 运行日志，并结合本机 QEMU 7.0.0 源码分析了 ECALL/SRET 与 TCG 执行流程。详细记录见 [GDB_OBSERVATIONS.md](GDB_OBSERVATIONS.md) 与 [evidence/README.md](evidence/README.md)。

## 参考资料

- [GCC Extended Asm](https://gcc.gnu.org/onlinedocs/gcc/Extended-Asm.html)：内联汇编输入输出操作数、读写约束与 `memory` clobber。
- [QEMU Translator Internals](https://www.qemu.org/docs/master/devel/tcg.html)：TCG、TB 缓存与翻译/执行阶段划分。
