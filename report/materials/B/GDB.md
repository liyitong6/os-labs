# 双重 GDB 调试步骤与复现方法

> 说明：本文整理自 B 模块独立验证阶段的双重 GDB 调试笔记，用于记录一次 `SYS_putc` 系统调用往返的复现流程。实测数据与 QEMU 源码分析见 [GDB_OBSERVATIONS.md](GDB_OBSERVATIONS.md)，8 张现场截图见 [evidence/README.md](evidence/README.md)。

调试流程全部采用原生 GDB 命令（不依赖 Python helper）。在交互提示符下建议逐条执行命令，等待出现新的 `(gdb)` 提示符后再输入下一条，避免空回车重复执行上一条指令。

## 1. 准备可调试环境

1. 确认待调试的 RISC-V 内核与用户程序已带调试符号编译完成（完整工程使用 `make build-hello` 等目标，或使用独立测试夹具构建）。
2. 准备带调试符号的本机 `qemu-system-riscv64` 可执行程序及对应版本的 QEMU 源码。宿主机 `gdb` 用于调试 QEMU 自身，`riscv64-unknown-elf-gdb` 用于调试来宾 uCore 内核与用户程序。
3. 编译调试版 QEMU 时，可根据本地版本 `./configure --help` 核对开启选项（例如 `--target-list=riscv64-softmmu --enable-debug --disable-strip --disable-optimization`）。
4. 使用 `readelf` 确认用户 ELF 的 `.text` 段地址，并在客体 GDB 中通过 `file` 加载内核符号、`add-symbol-file` 加载用户程序符号。

## 2. 第一次观测：ECALL 的执行与异常递交

终端一用宿主机 GDB 启动带调试符号的 QEMU（`-S` 暂停初始 CPU，`-s` 在 1234 端口开启 gdbstub；注意避免与其他占用 1234 端口的调试会话冲突）：

```text
gdb -x host.gdb
```

终端二启动 RISC-V 客体 GDB，连接后在 `sys_putc` 停下，反汇编找到真实的 `ecall` 地址并设置临时硬件断点（示例中的 `0x8004b2` 为本次构建地址，复现时应以实际反汇编结果为准）：

```text
riscv64-unknown-elf-gdb -x guest.gdb
continue
x/12i $pc
thbreak *0x8004b2
continue
x/i $pc
info registers pc sp a0 a1 a2 a3 a4 a5
```

记录 `ecall` 前的调用号（`a0`）、参数（`a1..a5`）、`pc`、`sp` 及相关 CSR。

随后切回宿主机 GDB，按 `Ctrl+C` 暂停 QEMU，在异常入口 `riscv_cpu_do_interrupt`（QEMU 7.0.0 位于 `target/riscv/cpu_helper.c:1327`）设置断点并禁用暂不使用的返回断点，然后 `continue` 恢复宿主。再切回客体 GDB 执行 `si`，宿主即在 `riscv_cpu_do_interrupt` 命中：

- 使用 `bt` 查看异常递交调用栈；
- 执行 `set $rv = &((RISCVCPU *)cs)->env` 保存 CPU 状态指针，对比 `finish` 前后的 `priv`、`sepc`、`scause`、`pc`、`stvec`、`mstatus`。

> 注意双调试器的控制顺序：宿主暂停期间客体请求会阻塞，因此每次在客体执行 `si`/`continue` 前须确保宿主处于运行态；本轮观测完成后禁用无关断点，避免重复中断。

## 3. 第二次观测：SRET 返回用户态

客体进入内核异常处理后，依次在内核 `syscall` 入口与 `__lab5_sret` 标签处下断：

```text
thbreak kern/syscall/syscall.c:syscall
continue
p/d current->tf->gpr.a0
p/d current->tf->gpr.a1
p/x current->tf->epc
thbreak __lab5_sret
continue
x/i $pc
info registers pc sp a0 sepc sstatus
```

先在 `syscall` 处核对保存好的 trapframe（此时 `epc` 已加 4），再在 `__lab5_sret` 处确认寄存器已恢复、`a0` 为系统调用返回值、`sepc` 指向 `ecall` 下一条指令。若需过滤多次返回，可加条件断点 `if $sepc == <目标返回地址>`。

随后在宿主 GDB 按 `Ctrl+C`，禁用异常入口断点，设置 `break helper_sret` 并 `continue`；回到客体执行 `si` 触发 `sret`：

- 宿主命中 `helper_sret` 后执行 `set $ret_env = env`，`finish` 后对比 `$ret_env->priv` 与 `mstatus` 变化，并核对返回值与 `sepc`；
- 恢复宿主继续运行，客体原单步随之完成，在客体 GDB 中检查返回用户态后的 `pc`、`sp`、`a0` 与下一条指令。

## 4. TCG 与源码对照分析

TCG 将来宾 RISC-V 指令翻译为中间操作并编译为宿主 x86-64 代码，以翻译块（TB）形式缓存复用。结合 QEMU 官方 [Translator Internals](https://www.qemu.org/docs/master/devel/tcg.html) 与本机 QEMU 7.0.0 源码，可对照 `trans_ecall`、`trans_sret`、`riscv_cpu_do_interrupt`、`helper_sret` 及 `cpu_exec` 理解翻译与执行两个阶段的分工：

- 翻译阶段（`trans_*`）在 TB 未命中缓存时生成异常触发或 helper 调用逻辑；
- 运行阶段在 `code_gen_buffer` 中执行生成的宿主代码并调用 C helper 完成特权状态变更；
- 若需单独命中翻译函数断点，应在首次翻译前下断或重启 QEMU。

完整源码分析与日志对应关系见 [GDB_OBSERVATIONS.md](GDB_OBSERVATIONS.md)，相关日志（`host.log`、`guest.log`、`qemu.log`）与 8 张现场截图均归档于 [evidence/](evidence/README.md)。
