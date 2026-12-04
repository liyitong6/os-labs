# 双重 GDB 现场记录与 QEMU 7.0.0 源码分析

本文记录一次用户态 `SYS_putc` 系统调用的双重 GDB 完整往返过程，并结合对应版本 QEMU 7.0.0 源码分析 ECALL、SRET 与 TCG 执行流程。原始日志与源码归档保存在 [evidence/raw/lab5_B_debug_records.tar.gz](evidence/raw/lab5_B_debug_records.tar.gz)，截图索引见 [evidence/README.md](evidence/README.md)。

## 环境与验证范围

| 项目 | 实际环境 |
|---|---|
| 系统环境 | WSL Ubuntu-22.04 |
| QEMU | `/opt/qemu/bin/qemu-system-riscv64`（7.0.0，带调试符号） |
| QEMU 源码 | 本地编译对应的 QEMU 7.0.0 源码树 |
| 宿主 GDB | GNU gdb (Ubuntu 12.1)，调试 x86-64 QEMU 进程 |
| 客体 GDB | `riscv64-unknown-elf-gdb` 16.3.90.20250610-git，调试 RISC-V 内核与用户程序 |
| 调试对象 | B 模块独立测试环境（使用真实 B 源码，A/C 服务以简化夹具替代） |
| 运行结果 | `qemu.log` 中 11 个检查点全部 PASS（`B_QEMU_RESULT: PASS`）；双重 GDB 完整观测轮次（QEMU PID 915）正常退出 |

> 说明：`host.log` 前半部分包含一次较早启动的调试会话（PID 873），本文数据均对应随后 PID 915 的完整往返观测。文中指令地址（如 `0x8004b2`）对应本次夹具构建，复现时需以实际反汇编地址为准；完整工程合入后的评分结果见主报告。

## 一次 `SYS_putc` 的完整运行记录

| 阶段 | 实测状态 | 对应截图 |
|---|---|---|
| 用户 ECALL 前 | `pc=0x8004b2`，`sp=0x1001fd0`；`a0=30`，`a1=85`，其余参数槽为 0 | 02 |
| QEMU 异常处理入口 | `exception_index=8`，`priv=0`，`pc=0x8004b2` | 03 |
| QEMU 完成入陷 | `priv=1`，`sepc=0x8004b2`，`scause=8`，`pc=stvec=0x80201f80` | 04 |
| 内核 `syscall` 入口 | `current->tf->gpr.a0=30`，`gpr.a1=85`；`epc=0x8004b6` | 05 |
| 内核 `sret` 前 | `pc=0x8020204e`；`a0=0`，`sp=0x1001fd0`，`sepc=0x8004b6`，`sstatus=0x200040020` | 06 |
| QEMU 执行 `sret` | `priv: 1 → 0`；`mstatus: 0xa000400a0 → 0xa000400a2`；返回值 `8389814`（`0x8004b6`） | 07 |
| 返回用户态 | `pc=0x8004b6`，下一条为 `sext.w a0,a0`；`sp=0x1001fd0`，`a0=0` | 08 |

本实验的系统调用 ABI 约定调用号放在 `a0`、参数放在 `a1..a5`、返回值写回 `a0`（区别于 Linux RISC-V 使用 `a7` 存放调用号的约定）。本次观测中 `a0=30` 对应 `SYS_putc`，`a1=85` 对应字符 `'U'`，返回值 `0` 表示调用成功。

QEMU 在入陷时将触发异常的指令地址写入 `sepc`，因此图 04 中 `sepc` 仍为 `0x8004b2`。内核进入 `kern/trap/trap.c` 的 `CAUSE_USER_ECALL` 分支后，先执行 `tf->epc += 4` 跳过 4 字节的 `ecall` 指令再调用 `syscall()`，因此图 05 的 trapframe 中 `epc` 已更新为 `0x8004b6`。相比之下，COW 写缺页需要重试原存储指令，不能推进 `epc`。

## ECALL：翻译与异常递交

以下源码路径与行号均对应本地 QEMU 7.0.0 源码：

1. `target/riscv/insn_trans/trans_privileged.c.inc:21–26`：`trans_ecall` 在翻译阶段调用 `generate_exception(ctx, RISCV_EXCP_U_ECALL)` 生成异常路径。
2. `target/riscv/translate.c:222–227`：`generate_exception` 生成保存当前来宾 PC 并调用异常 helper 的 TCG 指令，并结束当前翻译块（TB）的顺序执行。实测证实写入 `sepc` 的正是 `ecall` 指令地址 `0x8004b2`。
3. `target/riscv/op_helper.c:27–38`：生成的宿主代码运行时调用 `helper_raise_exception` / `riscv_raise_exception`，设置 `exception_index` 并退出当前 TB 执行。
4. `accel/tcg/cpu-exec.c:644–683`：`cpu_handle_exception` 通过架构注册的 `do_interrupt` 回调递交异常。图 03 与 `host.log` 中的实际调用栈为 `cpu_exec → cpu_handle_exception → riscv_cpu_do_interrupt`。
5. `target/riscv/cpu_helper.c:1327`：`riscv_cpu_do_interrupt` 拆分异步标志与 cause，根据当前特权级修正 ECALL 异常码，并检查异常委托寄存器。进入 S 态处理分支后，将 `SIE` 保存到 `SPIE`、原特权级保存到 `SPP`、清零 `SIE`，更新 `scause`/`sepc`/`stval`，将 PC 跳转至 `stvec` 入口并切换到 S 态。

值得注意的是，`trans_ecall` 在翻译阶段统一填入 `RISCV_EXCP_U_ECALL`，真正按当前特权级区分 U/S/M 态 ECALL 是在运行时 `riscv_cpu_do_interrupt` 中完成的。本次原特权级为 U 态，因此最终 `scause = 8`。

## SRET：恢复特权级与返回 PC

在 `target/riscv/insn_trans/trans_privileged.c.inc:74–88` 中，`trans_sret` 检查 S 扩展后生成：

```c
gen_helper_sret(cpu_pc, cpu_env);
tcg_gen_exit_tb(NULL, 0);
ctx->base.is_jmp = DISAS_NORETURN;
```

其中 `cpu_pc` 在 `translate.c:1212` 中定义为映射到 `CPURISCVState.pc` 的 TCG 全局值，接收 helper 的返回地址。

`target/riscv/op_helper.c:119–177` 的 `helper_sret` 完成权限与对齐检查后，读取 `retpc = env->sepc`，根据 `SPP` 确定返回特权级，将 `SPIE` 恢复到 `SIE`、置 `SPIE = 1`、清零 `SPP`，随后调用 `riscv_cpu_set_mode` 切换特权级并返回 `retpc`。

实测中 `mstatus` 由 `0xa000400a0` 变为 `0xa000400a2`，差值 `0x2` 对应 `SIE` 位由 0 恢复为 1；返回前 `SPP = 0`，因此 `priv` 从 1（S 态）切换回 0（U 态）。在宿主 GDB 对 `helper_sret` 执行 `finish` 后，宿主停在 `code_gen_buffer`，函数返回值为 `8389814`（即 `0x8004b6`）——此时宿主 `$pc` 是 x86-64 上 TCG 生成代码的地址，随后在客体 GDB（图 08）中确认来宾 CPU 已回到 `0x8004b6` 继续执行用户指令。

## TCG、TB 缓存与地址翻译调试的联系

TCG 将 RISC-V 来宾指令翻译为中间表示，再编译为宿主 x86-64 机器码并按翻译块（TB）缓存。`accel/tcg/cpu-exec.c:978–987` 先调用 `tb_lookup` 查找缓存，未命中时才进入 `tb_gen_code` 翻译；`cpu_tb_exec`（第 357 行）通过 `tcg_qemu_tb_exec(env, tb_ptr)` 执行已生成的宿主代码。TB 查找不仅依赖 PC，还包含地址空间与 CPU flags 等状态。

因此，`trans_ecall` / `trans_sret` 只在首次翻译该块时调用，后续命中 TB 缓存时直接执行已生成的宿主代码并触发运行时 helper。本次调试在运行时命中了 `riscv_cpu_do_interrupt` 与 `helper_sret` 断点，翻译阶段逻辑则通过对照对应版本 QEMU 源码分析；若需单独命中翻译断点，应在首次翻译前下断或重启 QEMU。

与页表/TLB 相关的双重 GDB 调试相比，两者都需要严格区分“模拟 CPU 架构状态、宿主执行代码与缓存机制”：TB 缓存的是翻译后的宿主代码块，TLB 缓存的是地址映射结果，只有先明确当前处于翻译、执行还是访存阶段，才能准确理解断点的命中时机。

## 调试过程中的问题排查记录

| 现场问题 | 原因分析 | 处理与结果 |
|---|---|---|
| `guest.gdb` 执行 `source` 与日志路径报错，连接未建立 | GDB 对这两个命令中的双引号路径解析异常，脚本在 `target remote` 前中止 | 改为无引号原生路径写法并重新启用日志，成功连接 `localhost:1234` |
| 加载 `gdb_helpers.py` 报 `Undefined command` | GDB 将该文件按普通命令脚本解析，未注册 Python 辅助命令 | 移除 Python 辅助脚本依赖，统一使用 `thbreak`、`x/i`、`info registers` 等原生 GDB 命令完成观测 |
| 一次粘贴多条查询命令出现语法报错 | 多行命令被合并解析，报错信息保存在 `host.log` 中 | 改为逐条输入命令，等待新 `(gdb)` 提示符再执行下一步 |
| 首次停在 `sys_putc` 后直接 `continue` 导致连接断开 | 测试程序已运行至结束并正常退出 | 在宿主 GDB 重启 QEMU 并重新连接，在反汇编确认的 `ecall` 地址下临时硬件断点 |
| 宿主按 `Ctrl+C` 后停在 `ppoll` 且提示缺系统库源码 | 暂停点落在宿主事件循环系统调用中，不影响 QEMU 目标源码调试 | 在 `riscv_cpu_do_interrupt` 下断并恢复宿主，再于客体单步即可稳定命中 |
| `info line trans_sret` 指向 `translate.c:114` | QEMU 编译带 `-g -O2`，首条映射行落在被内联的 `has_ext` 上 | 直接对照 `trans_privileged.c.inc:74` 的源文件定义进行分析 |
| `helper_sret` 执行 `finish` 后停在 `code_gen_buffer` | helper 返回到了 TCG 生成的宿主代码块中 | 结合 `gen_helper_sret(cpu_pc, cpu_env)` 确认返回值，并切换到客体 GDB 核对最终用户态 PC |

## 小结

通过双重 GDB 完整跟踪了一次 `SYS_putc` 调用：用户态将调用号 `30` 和字符参数 `85` 分别放入 `a0`/`a1` 并执行 `ecall`，QEMU 经 `riscv_cpu_do_interrupt` 以 U 态异常切入 S 态并保存 `sepc`；内核保存 trapframe、将 `epc` 加 4、分发系统调用并写回返回值 `0`；返回阶段执行 `sret` 时，QEMU 经 `helper_sret` 按 `SPP`/`SPIE` 恢复特权级和中断使能，最终返回用户态 `0x8004b6` 继续执行。
