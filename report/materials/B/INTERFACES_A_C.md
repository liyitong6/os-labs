# A / B / C 模块接口对接约定

## 职责划分

| B 模块 | A / C 模块 |
|---|---|
| `kern/syscall/syscall.c`、`kern/trap/trap.c`、`trapentry.S` | A：装载、退出与等待；C：`fork` 与地址空间复制 |
| `cpu_idle`/`proc_run`/`do_yield`/`do_kill`、`sched.c`、`switch.S` | A：PCB 初始化、`proc_init`/`kernel_thread`；C：`copy_thread` |
| `cow.h`/`cow.c` 写缺页与写前准备 | C：COW 共享映射、引用计数及内存辅助函数 |
| 用户库系统调用封装 | C：物理页分配、页表映射与回收 |

合入 `proc.c` 时按函数级别合并，避免整文件覆盖。

## 固定 ABI 与页表约定

- 用户系统调用号放在 `a0`，参数放在 `a1..a5`，返回值写回 `a0`（本实验自定义 ABI）。
- `ecall` 返回地址推进 4 字节；COW 写缺页不推进 `epc`，必须重试原存储指令。
- `proc->pgdir` 保存根页表的物理字节地址，`mm->pgdir` 为内核可访问的页表虚拟指针；内核线程统一使用内核根页表地址 `boot_pgdir_pa`。
- `sys_fork` 调用 `do_fork(0, current->tf->gpr.sp, current->tf)`；子进程返回 0，父进程返回子 PID。
- `copy_thread` 在用户 `fork` 中保持用户栈指针；创建内核线程时，恢复的 `tf->gpr.sp` 必须指向有效的内核栈顶，不能为 0。
- 共享内核映射需覆盖切换代码、PCB 及全部内核栈。

## 首次进入用户态约定

本工程采用显式恢复路径：`kernel_execve` 完成装载后，通过汇编入口将现场移至规范内核栈顶并进入 `forkrets` / `__trapret`，由 `RESTORE_ALL` 恢复寄存器并执行 `sret`。用户态 trapframe 需满足：

- `epc` 为 ELF 用户入口 `e_entry`，`gpr.sp` 为用户栈顶 `USTACKTOP`。
- `status.SPP = 0`、`status.SPIE = 1`，恢复过程中保持 `SIE = 0`，并保留 `SUM` 等内核访问位。
- trapframe 位于当前线程内核栈顶下方，`RESTORE_ALL` 在返回 U 态时以 `frame + 288` 写入 `sscratch`，作为下次 U→S 入陷的内核栈顶；返回 S 态时清零 `sscratch`。`__lab5_sret` 标签用于调试定位。

本版本不采用 S 态 `ebreak` 复用为 exec 的隐式方案。

对于用户态发起的 `sys_exec`，系统调用层先校验用户 `name` 与 `binary` 范围，`do_execve` 在释放旧 `mm` 前完成必要参数的读取与暂存；内核首次启动直接调用 `do_execve`，不受用户地址区间限制。

## COW 标记与写回接口

```c
#include <cow.h>
/* PTE_COW == 0x100, 复用 Sv39 的 RSW bit 8 */
```

- `fork` 共享路径仅对原本可写或已带 `PTE_COW` 的用户映射清除 `PTE_W` 并置位 `PTE_COW`，同步更新父子页表、物理页引用计数及 TLB；真正只读页保持只读，不置 `PTE_COW`；VMA 中的 `VM_WRITE` 语义保持不变。
- B 模块提供的两个核心接口：

```c
int cow_resolve_write(struct mm_struct *mm, uintptr_t addr);
int cow_prepare_write(struct mm_struct *mm, uintptr_t addr, size_t len);
```

- 返回 `0` 表示成功，负值表示失败。`cow_resolve_write` 仅处理合法、有效、用户可读、带 `PTE_COW` 且不可写的页：引用为 1 时原地恢复 `PTE_W`，否则分配新页复制并经 `page_insert` 替换映射，失败时保持原映射完整。
- `copy_to_user` 在 `memcpy` 前先调用 `cow_prepare_write`，全部准备成功后才执行写入；`do_wait` 回写退出码统一复用 `copy_to_user`。跨页准备若在后续页失败，前页可能已私有化但尚未写入用户数据，调用方必须中止写入并返回错误。
- 当前实验为单 hart 配置，关键页表与引用计数操作通过关闭本地中断保护。

## 生命周期与框架补齐项

- `do_kill` 对有效目标置位 `PF_EXITING` 并唤醒可中断睡眠；非法目标返回 `-E_INVAL`，重复终止返回 `-E_KILLED`；保护 `idle`/`init`。
- `do_yield` 仅置位 `need_resched`，由 `trap()` 在返回用户态边界触发调度。
- 时钟中断设置 `need_resched` 以保证忙循环子进程（如 `spin`）可被抢占，同时保留 `print_ticks` / `DEBUG_GRADE` 钩子。
- `do_exit` 释放用户地址空间前必须先切回有效内核页表并刷新 TLB，再执行 `exit_mmap`/`put_pgdir`/`mm_destroy`，最后切走且永不返回；用户非法访问结束当前进程，内核意外异常触发 `panic`。
- `print_pgdir()` 需在页表模块中补齐定义，以供 `sys_pgdir` 调用并保证完整链接通过。
- 各模块按职责边界分步合入，最终整组验证以合并后的 `make grade` 结果为准。
