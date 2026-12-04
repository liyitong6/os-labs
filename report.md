# Lab5 实验报告：用户进程、系统调用与写时复制

| 项目 | 内容 |
|---|---|
| 实验题目 | riscv64-ucore Lab5 用户程序 |
| 实验环境 | WSL Ubuntu，RISC-V 交叉工具链（GCC 15.1.0），QEMU 4.1.1（评分）/ QEMU 7.0.0（双重 GDB） |
| 小组成员与分工 | 洪若曦（2413524）：PCB 初始化、用户程序装载、退出等待、总报告整合<br>李易桐（2412933）：系统调用分发、异常恢复、调度迁移、COW 写缺页、双重 GDB<br>秦紫轩（2413646）：`fork`、地址空间复制、COW 共享映射、内存回收、整组联调评分 |
| 实验结果 | `make grade` 130/130（13 项官方测例全过），另通过 COW 专项测例 `cowtest` |

---

## 1. 实验目标与整体架构

Lab4 结束时，系统已经具备内核线程管理、上下文切换与中断处理能力，但所有执行流仍运行在内核态（S 态）并共享同一套内核页表。Lab5 将系统推进到**用户态（U 态）**，构建起完整的单核用户进程运行框架：

1. **用户态隔离与首次切换**：为每个用户进程建立独立的用户地址空间与用户栈，通过手工构造 `trapframe` 并执行 `sret` 完成 S 态到 U 态的首次切换。
2. **系统调用机制**：基于 `ecall` 异常和约定 ABI 建立用户态到内核态的服务入口，实现 9 个核心系统调用。
3. **进程生命周期闭环**：打通 `fork` / `exec` / `wait` / `exit` 四大原语，覆盖进程派生、程序替换、僵尸回收与孤儿托管。
4. **写时复制（Copy-On-Write, COW）**：在 `fork` 时以只读共享方式延迟物理页复制，在写缺页或内核写回时按引用计数分离或原地恢复，并结合 Dirty COW 原理验证只读权限保护。
5. **装载链路与底层机制追踪**：理清用户程序在“构建嵌入—镜像加载—运行时装载”三阶段的形态差异，并通过双重 GDB 完整追踪一次用户态系统调用在 uCore 与 QEMU/TCG 之间的往返过程。

### 1.1 系统启动与运行的完整调用链

从 OpenSBI 移交控制权到所有用户进程退出并完成内存回收，整条控制流如下：

```text
OpenSBI (-bios default)
  └─ 内核入口 _start (kern/init/entry.S)
       └─ kern_init: DTB 解析 → pmm_init → vmm_init → idt_init → proc_init
            └─ proc_init
                 ├─ 初始化 idleproc (pid=0，复用 bootstack，current=idleproc)
                 └─ kernel_thread(init_main) → do_fork 创建 initproc (pid=1)
                      └─ 首次调度: switch_to → forkret → forkrets → kernel_thread_entry
                           └─ init_main (pid=1)
                                ├─ kernel_thread(user_main) → do_fork 创建子线程 (pid=2)
                                │    └─ user_main → KERNEL_EXECVE(目标用户程序)
                                │         └─ kernel_execve → do_execve → load_icode
                                │              ├─ 校验并解析嵌入内核的 ELF，建立独立 mm 与页表
                                │              ├─ 装载段内容、清零 BSS、映射用户栈、构造 trapframe
                                │              └─ enter_user_frame → forkrets → __trapret → sret (进入 U 态)
                                └─ init_main 循环调用 do_wait(0, NULL) 回收全部后代
                                     └─ 回收完毕后校验空闲页与分配量，打印 "init check memory pass." 后睡眠
```

进入用户态后，用户程序通过 `ecall` 触发 `CAUSE_USER_ECALL`，经 `trap → exception_handler → syscall()` 分发到对应内核处理函数；对 COW 页执行写操作时触发 `CAUSE_STORE_PAGE_FAULT`，经 `cow_resolve_write` 解除共享并重试原存储指令。

### 1.2 进程状态机

内核在 `kern/process/proc.h` 中定义了四种进程状态：

| 状态 | 含义 | 进入时机 |
|---|---|---|
| `PROC_UNINIT` | 未初始化 | `alloc_proc()` 分配 PCB 后的初始状态 |
| `PROC_RUNNABLE` | 就绪 / 运行 | `proc_init()` 初始化或 `wakeup_proc()` 唤醒后 |
| `PROC_SLEEPING` | 可中断睡眠 | `do_wait()` 等待子进程退出等阻塞场景 |
| `PROC_ZOMBIE` | 僵尸态 | `do_exit()` 释放用户地址空间后，等待父进程回收 PCB 与内核栈 |

状态流转遵循标准生命周期：`PROC_UNINIT → PROC_RUNNABLE`（创建并唤醒），`PROC_RUNNABLE ⇄ PROC_SLEEPING`（阻塞等待与事件唤醒），运行态 `→ PROC_ZOMBIE`（`do_exit`），最终由父进程在 `do_wait` 中彻底释放内核栈与 PCB。

---

## 2. 关键数据结构与内存布局

### 2.1 进程控制块 `proc_struct`（`kern/process/proc.h`）

```c
struct proc_struct {
    enum proc_state state;                  // 进程状态
    int pid;                                // 进程号
    int runs;                               // 累计被调度次数
    uintptr_t kstack;                       // 内核栈内核虚拟地址
    volatile bool need_resched;             // 调度请求标志
    struct proc_struct *parent;             // 父进程指针
    struct mm_struct *mm;                   // 用户地址空间管理器（内核线程为 NULL）
    struct context context;                 // 进程切换上下文（switch.S 保存/恢复）
    struct trapframe *tf;                   // 当前中断/异常现场指针
    uintptr_t pgdir;                        // 根页表物理字节地址（写入 satp 时转 PPN）
    uint32_t flags;                         // 状态标志（如 PF_EXITING）
    char name[PROC_NAME_LEN + 1];           // 进程名
    list_entry_t list_link;                 // 全局进程链表节点
    list_entry_t hash_link;                 // PID 哈希表节点
    int exit_code;                          // 进程退出码（Lab5 新增）
    uint32_t wait_state;                    // 等待原因（Lab5 新增，如 WT_CHILD）
    struct proc_struct *cptr, *yptr, *optr; // 亲属指针：最新子进程 / 更年轻兄弟 / 更年长兄弟
};
```

亲属链表以 `parent` 指向上级，父进程用 `cptr` 指向最新创建的子进程，同辈之间通过 `optr`（向更早兄弟）和 `yptr`（向更新兄弟）双向串联，便于 `do_wait` 扫描和 `do_exit` 批量转交孤儿进程。

### 2.2 地址空间、VMA 与三层写权限

- `mm_struct` 管理一个进程的用户地址空间，维护根页表指针 `pgdir`、有序 VMA 链表、引用计数 `mm_count` 与访问锁。
- `vma_struct` 描述一段连续虚拟区间 `[vm_start, vm_end)` 及其逻辑权限 `vm_flags`（`VM_READ` / `VM_WRITE` / `VM_EXEC` / `VM_STACK`）。
- 引入 COW 后，写权限分为三个明确层次：
  - `VM_WRITE`：VMA 层面表示该区间在**逻辑上允许写入**；
  - `PTE_W`：页表项硬件位，决定当前 CPU **能否直接写入**而不触发缺页；
  - `PTE_COW`（`0x100`，复用 Sv39 的 RSW bit 8）：软件标记，表示该映射虽当前只读，但在合法写入前应触发写时复制分离。

三者组合把“共享可写页（`VM_WRITE=1, PTE_W=0, PTE_COW=1`）”与“真正只读页（`VM_WRITE=0, PTE_W=0, PTE_COW=0`）”彻底区分开来。

### 2.3 异常现场 `trapframe`（`kern/trap/trap.h`）

```c
struct trapframe {
    struct pushregs gpr;   // 31 个通用寄存器（含 sp、a0..a5、s0、s1 等）
    uintptr_t status;      // sstatus
    uintptr_t epc;         // sepc，异常返回地址
    uintptr_t tval;        // stval，触发故障的地址或指令值
    uintptr_t cause;       // scause，异常/中断原因码
};
```

### 2.4 核心地址与常量汇总

| 常量 | 数值 | 说明 |
|---|---|---|
| `PGSIZE` / `PGSHIFT` | `4096` / `12` | 页大小与页内偏移位数 |
| `KSTACKPAGE` / `KSTACKSIZE` | `2` / `8192` | 内核栈页数与大小 |
| `USERBASE` | `0x00200000` | 用户地址空间下界 |
| `USERTOP` / `USTACKTOP` | `0x80000000` | 用户地址空间上界与用户栈顶 |
| `USTACKPAGE` / `USTACKSIZE` | `256` / `0x100000` | 用户栈页数与大小（1 MiB） |
| `ELF_MAGIC` | `0x464C457F` | ELF 文件魔数 `\x7fELF` |
| `PTE_V` / `R` / `W` / `X` / `U` | `0x1` / `0x2` / `0x4` / `0x8` / `0x10` | Sv39 硬件页表项权限位 |
| `PTE_COW` | `0x100` | COW 软件标记（RSW bit 8） |
| `SSTATUS_SPP` / `SPIE` / `SIE` / `SUM` | `0x100` / `0x20` / `0x2` / `0x40000` | `sstatus` 特权级、中断与用户访存控制位 |

---

## 3. 核心模块实现

### 3.1 PCB 初始化与进程子系统启动

#### `alloc_proc`（`kern/process/proc.c`）

`alloc_proc` 分配并初始化一个 PCB，确保包括 Lab5 新增字段在内的所有成员均处于确定安全状态：

```c
static struct proc_struct *alloc_proc(void) {
    struct proc_struct *proc = kmalloc(sizeof(struct proc_struct));
    if (proc != NULL) {
        proc->state = PROC_UNINIT;
        proc->pid = -1;
        proc->runs = 0;
        proc->kstack = 0;
        proc->need_resched = 0;
        proc->parent = NULL;
        proc->mm = NULL;
        memset(&proc->context, 0, sizeof(struct context));
        proc->tf = NULL;
        proc->pgdir = boot_pgdir_pa;   // 内核线程默认沿用内核根页表物理地址
        proc->flags = 0;
        list_init(&proc->list_link);
        list_init(&proc->hash_link);
        memset(proc->name, 0, sizeof(proc->name));
        // Lab5 新增字段初始化
        proc->exit_code = 0;
        proc->wait_state = 0;
        proc->cptr = proc->optr = proc->yptr = NULL;
    }
    return proc;
}
```

这里需要注意两点：`proc->pgdir` 保存的是根页表**物理字节地址**（写入 `satp` 时再右移 `RISCV_PGSHIFT` 转换为 PPN）；此外，`exit_code`、`wait_state` 与 `cptr/optr/yptr` 的显式清零是 Lab4 代码迁移至 Lab5 时防止野指针的关键。

#### `kernel_thread` 与 `proc_init`（`kern/process/proc.c`）

`kernel_thread` 构造一份伪装成“在 S 态触发异常”的 `trapframe`，把目标函数指针和参数分别放入 `s0`、`s1`，将 `epc` 指向 `kernel_thread_entry`，并设置 `SPP=1`（返回 S 态）、`SPIE=1`（返回后开启中断）、`SIE=0`，再以 `CLONE_VM` 标志交给 `do_fork` 完成线程创建。

`proc_init` 负责进程子系统冷启动：初始化全局链表 `proc_list` 与哈希桶 `hash_list`；构造 `idleproc`（`pid=0`，直接复用启动栈 `bootstack`，置 `need_resched=1` 并设为 `current`）；再调用 `kernel_thread(init_main, NULL, 0)` 创建 `initproc`（`pid=1`），最后校验 `initproc->pid == 1` 且 `initproc->parent == idleproc`。

### 3.2 进程派生与地址空间复制

#### `do_fork`、`copy_mm` 与 `copy_thread`（`kern/process/proc.c`）

- **`do_fork`**：作为进程创建的总入口，先校验进程数未超过 `MAX_PROCESS`，依次执行 `alloc_proc` → 绑定 `parent` → `setup_kstack` → `copy_mm` → `copy_thread`，随后在关本地中断的临界区内完成 `get_pid`、`hash_proc`、`set_links` 与 `wakeup_proc`。任一步骤失败均按逆序跳转到清理标签释放已获取资源，保证进程表与内存不留残余。
- **`copy_mm`**：分三条路径处理——父进程 `mm == NULL`（内核线程）时直接复用 `boot_pgdir_pa`；带 `CLONE_VM` 时共享父 `mm` 并递增引用计数；普通用户 `fork` 时调用 `mm_create`、`setup_pgdir`（复制内核映射）和 `dup_mmap`，全部成功后再绑定至子进程。
- **`copy_thread`**：将父 `trapframe` 复制到子进程内核栈顶下方，并把子现场的 `a0` 置 0（实现用户态 `fork()` 子进程返回 0、父进程返回子 PID）；同时设置 `context.sp` 指向该 `trapframe` 低地址边界、`context.ra = forkret`，使子进程首次被调度时经 `forkret → forkrets → __trapret` 进入执行。

#### `dup_mmap`（`kern/mm/vmm.c`）与 `copy_range`（`kern/mm/pmm.c`）

为了在 `fork` 建表失败时保持父进程状态完好，`dup_mmap` 采用**先建子、后改父**的两阶段提交策略：

1. 遍历父进程所有 VMA，先在子 `mm` 中登记对应子 VMA（保证若中途失败，`exit_mmap` 能完整撤销已建子映射），再调用 `copy_range(to->pgdir, from->pgdir, start, end, true)` 建立子页表共享映射；
2. 仅当所有子 VMA 映射全部建立成功后，再统一扫描父页表，将原可写项的 `PTE_W` 清除并置位 `PTE_COW`，最后刷新本地 TLB。

`copy_range` 在共享模式（`share = true`）下复用原物理页：对原本可写或已带 `PTE_COW` 的页在子页表中清除 `PTE_W` 并置 `PTE_COW`，真正只读页维持原权限；在非共享模式下则分配新物理页并执行整页拷贝。所有映射插入统一经 `page_insert` 完成，确保物理页引用计数与 TLB 同步一致。

### 3.3 第一个用户程序的装载与启动

#### `init_main` 与 `user_main`（`kern/process/proc.c`）

`init_main` 承担系统级监控与资源回收校验职责：

```c
static int init_main(void *arg) {
    (void)arg;
    kmalloc_trim();
    size_t free_before = nr_free_pages();
    size_t allocated_before = kallocated();
    if (kernel_thread(user_main, NULL, 0) <= 0) {
        panic("cannot create user_main");
    }

    int ret;
    while ((ret = do_wait(0, NULL)) == 0) {
    }
    assert(ret == -E_BAD_PROC);
    cprintf("all user-mode processes have quit.\n");
    assert(initproc->cptr == NULL && nr_process == 2);
    kmalloc_trim();
    assert(nr_free_pages() == free_before && kallocated() == allocated_before);
    cprintf("init check memory pass.\n");

    for (;;) {
        bool intr_flag;
        local_intr_save(intr_flag);
        current->state = PROC_SLEEPING;
        current->wait_state = WT_CHILD;
        schedule();
        local_intr_restore(intr_flag);
    }
}
```

`user_main` 逻辑非常纯粹：若编译时定义了 `TEST` 宏，则调用 `KERNEL_EXECVE2(TEST, TESTSTART, TESTSIZE)` 启动指定测例，否则默认启动 `hello`。

#### `load_icode` 与 `do_execve`（`kern/process/proc.c`）

`load_icode` 完成严格的 ELF64 校验与用户地址空间构建：

1. **ELF 合法性校验**：逐项检查魔数 `ELF_MAGIC`、64 位小端、可执行类型 `ET_EXEC`、RISC-V 架构 `EM_RISCV`、程序头表偏移与边界、入口地址 `e_entry` 位于合法可执行段等，不合法则返回 `-E_INVAL_ELF`。
2. **建立页表与逐段装载**：创建 `mm` 与页表后，遍历每个 `PT_LOAD` 程序头，检查 `p_filesz <= p_memsz`、文件偏移不越界、虚拟地址落在用户空间且各段页不重叠、不侵占用户栈；将 `ELF_PF_R/W/X` 转换为 `VM_*` 并调用 `mm_map`，再逐页 `pgdir_alloc_page`（带 `PTE_U`）并拷贝 `p_filesz` 字节数据。由于分配出的物理页已清零，`[p_va + p_filesz, p_va + p_memsz)` 的 BSS 区域自动初始化为 0。
3. **映射用户栈**：建立 `[USTACKTOP - USTACKSIZE, USTACKTOP)` 的 `VM_READ | VM_WRITE | VM_STACK` 映射并分配可读写用户页，保留栈底保护页。
4. **失败回滚**：任一阶段失败均执行 `exit_mmap`、`put_pgdir`、`mm_destroy`，避免泄漏半成品地址空间。

`do_execve` 负责程序替换的整体编排：先校验参数并在释放旧地址空间之前暂存用户来源的 `name` 与 `binary`（防止释放旧页表后无法读取输入）；调用 `load_icode` 准备完毕后，在关中断临界区内切回内核页表再释放旧 `mm`，接着绑定新 `mm`、更新 `satp` 与进程名并执行 `fence.i`，最后重建用户 `trapframe`（`epc = e_entry`、`gpr.sp = USTACKTOP`、`SPP = 0`、`SPIE = 1`、保留 `SUM`）。

#### `kernel_execve` 与 `enter_user_frame`（`kern/process/proc.c`、`kern/process/entry.S`）

首次启动用户程序时内核线程尚无用户 `trapframe`。`kernel_execve` 在栈上构造临时现场传给 `do_execve`，成功后调用不返回的汇编入口 `enter_user_frame`，将现场逆向拷贝至规范内核栈顶并直接跳转 `forkrets`：

```asm
enter_user_frame:
    // a0 = 目标帧地址，a1 = 暂存帧地址，a2 = 帧大小（字节）
    // 目标地址位于源地址之上，采用逆向拷贝安全处理区间重叠
1:
    addi a2, a2, -REGBYTES
    add t0, a1, a2
    LOAD t1, 0(t0)
    add t0, a0, a2
    STORE t1, 0(t0)
    bnez a2, 1b
    j forkrets
```

使用纯汇编完成最后交接，避免在覆写内核栈顶期间依赖 C 栈帧。

### 3.4 系统调用分发、异常恢复与调度控制

#### `exception_handler`（`kern/trap/trap.c`）

- **`CAUSE_USER_ECALL`**：将 `tf->epc += 4`（跳过 4 字节 `ecall` 指令）后调用 `syscall()` 分发；
- **`CAUSE_STORE_PAGE_FAULT`**：调用 `cow_resolve_write(current->mm, tf->tval)` 处理写缺页——成功时直接返回且**不推进 `epc`**，让 CPU 重试原存储指令；若返回 `-E_NO_MEM` 或拒绝写入，则终止当前用户进程；
- **其余异常**：用户态致命异常统一调用 `do_exit(-E_KILLED)` 终止进程，不拖垮内核；内核态意外异常则打印现场并 `panic`。

#### `syscall` 与九个 `sys_*`（`kern/syscall/syscall.c`）

按实验自定义 ABI 从 `current->tf` 提取调用号 `a0` 与参数 `a1..a5`，检查分发表边界与非空项后分发至 `sys_exit`、`sys_fork`、`sys_wait`、`sys_exec`、`sys_yield`、`sys_kill`、`sys_getpid`、`sys_putc`、`sys_pgdir`，将返回值按有符号 32 位扩展写回 `a0`；非法调用号返回 `-E_INVAL`。

#### `do_yield`、`do_kill` 与抢占衔接（`kern/process/proc.c`、`kern/trap/trap.c`）

- `do_yield` 仅置位 `current->need_resched = 1`，由 `trap()` 在返回用户态前统一触发 `schedule()`；
- `do_kill` 校验目标 PID（保护 `idleproc` 与 `initproc`），置位 `PF_EXITING` 并在目标处于可中断睡眠时调用 `wakeup_proc`，重复终止返回 `-E_KILLED`；
- 时钟中断同步置位 `need_resched`，确保像 `spin` 这样不主动让出 CPU 的忙循环用户进程能被及时抢占与终止。

### 3.5 进程退出、等待回收与内存整理

#### `do_exit`（`kern/process/proc.c`）

```c
int do_exit(int error_code) {
    if (current == idleproc || current == initproc) {
        panic("idle and init cannot exit");
    }

    intr_disable();
    release_current_mm();              // 先切回 boot_pgdir_pa 并刷新 TLB，再释放用户 mm
    current->exit_code = error_code;
    current->wait_state = 0;
    current->state = PROC_ZOMBIE;

    struct proc_struct *parent = current->parent;
    if (parent != NULL && parent->state == PROC_SLEEPING && parent->wait_state == WT_CHILD) {
        wakeup_proc(parent);
    }

    while (current->cptr != NULL) {    // 将全部子进程过继给 initproc
        struct proc_struct *child = current->cptr;
        current->cptr = child->optr;
        if (current->cptr != NULL) {
            current->cptr->yptr = NULL;
        }
        child->parent = initproc;
        child->yptr = NULL;
        child->optr = initproc->cptr;
        if (child->optr != NULL) {
            child->optr->yptr = child;
        }
        initproc->cptr = child;
        if (child->state == PROC_ZOMBIE && initproc->state == PROC_SLEEPING &&
            initproc->wait_state == WT_CHILD) {
            wakeup_proc(initproc);
        }
    }

    schedule();
    panic("zombie process returned from schedule");
}
```

关键约束在于“页表释放顺序”与“内核栈归属”：释放用户页表前必须先切回 `boot_pgdir_pa` 并刷新 TLB，绝不能在 CPU 仍依赖旧页表翻译时拆除它；自身内核栈和 PCB 则保留至父进程 `do_wait` 阶段再释放，防止正在执行的退出路径破坏当前栈。

#### `do_wait`（`kern/process/proc.c`）

在关中断临界区内扫描子进程链：

- 若找到匹配的僵尸子进程且 `code_store != NULL`，先经 `copy_to_user`（COW 感知路径）写回退出码；若写回失败则返回 `-E_INVAL` 并**保留僵尸**，允许父进程后续使用合法缓冲区重新等待；写回成功后依次执行 `put_kstack`、`remove_links`、`unhash_proc`、`kfree` 彻底回收。
- 若存在匹配子进程但均未退出，则在同一临界区内将自身置为 `PROC_SLEEPING`、`wait_state = WT_CHILD` 后调用 `schedule()`，杜绝“先检查后睡眠”丢失唤醒信号的竞态。
- 若不存在匹配子进程（或 `pid < 0`），返回 `-E_BAD_PROC`。

#### SLOB 空闲整页回收 `kmalloc_trim`（`kern/mm/kmalloc.c`）

批量创建并回收子进程后，SLOB 分配器空闲链表中可能缓存着若干未归还 PMM 的完整物理页。`kmalloc_trim()` 在关本地中断下扫描 SLOB 空闲链表，将块内按页对齐的整页区间摘除并 `free_pages` 归还物理页分配器，同时保留首尾可继续分配的小块片段。`init_main` 在记录基线前和全部子进程退出后各调用一次，使内存泄漏断言准确反映真实泄漏而非缓存抖动。

---

## 4. 练习 Spec 与 Prompt 编写实践

本实验全组的提示词与任务规格汇总于仓库根目录的 [prompt.md](prompt.md)（分模块原始文件分别归档在 `report/materials/A/prompt-A.md`、`report/materials/B/prompt-B.md` 与 `report/2413646/prompt_2413646.md`）。

### 4.1 编写方法论

在编写实现提示词时，我们统一采用基于接口契约的拆分策略，以 `[PROMPT] / [RELY] / [GUARANTEE] / [SPECIFICATION]` 四段式组织任务规格：

1. **前置核对真实代码上下文（`[RELY]`）**：提问前先通读当前 `lab5` 分支的头文件与框架代码，把真实的宏值（如 `USERBASE = 0x00200000`、`PTE_COW = 0x100`）、结构体字段、可用辅助函数以及本实验自定义的系统调用 ABI（`a0` 存调用号而非 Linux 的 `a7`）明确写进依赖段，避免生成代码套用其他版本约定。
2. **按独立可验证的功能切分粒度**：每个提示词只聚焦一个内聚模块，保证生成后能立即编译、单测或用 QEMU 独立验证：
   - 进程启动与生命周期侧按“PCB 初始化与启动 → ELF 装载与首次进入用户态 → 退出与等待回收”三段拆分；
   - 系统调用与异常侧按“接口梳理 → 调度迁移 → 用户库 ABI → 内核分发 → Trap 恢复 → yield/kill → COW 写缺页 → 独立夹具与双重 GDB”顺序递进；
   - 内存与复制侧按“内核线程路径 → 物理页与页表操作 → 退出回收 → ELF 装载与 `fork` 复制 → COW 共享接入与 `kmalloc_trim`”分步推进。
3. **显式写明异常与回滚契约（`[SPECIFICATION]`）**：除正常路径外，逐条列出边界与失败语义，例如非法 ELF 头返回 `-E_INVAL_ELF`、`fork` 建表失败保持父 PTE 原样、`do_wait` 写回只读缓冲区失败返回 `-E_INVAL` 且保留僵尸、COW 分配失败保留原共享映射等。
4. **明确跨模块边界与验收手段（`[GUARANTEE]`）**：跨模块调用函数（如 `copy_to_user`、`cow_prepare_write`、`do_fork`）直接声明接口签名与责任归属，避免重复实现或语义漂移；每次落地后通过交叉编译、符号/注释核查以及 QEMU/GDB 实测逐项验收。

---

## 5. 首次进入用户态：Trapframe 构造与方案对比

### 5.1 显式构造 Trapframe 并经 `__trapret` 返回 U 态

第一个用户程序启动时尚未经历任何用户态异常，因此内核需在内核栈上“伪造”一份即将返回用户态的 `trapframe`，核心设置包括：

- `epc = elf->e_entry`：使 `sret` 直接跳转到用户程序入口 `_start`；
- `gpr.sp = USTACKTOP`：将用户栈指针置为已映射用户栈的顶端；
- `status`：清除 `SSTATUS_SPP`（指定 `sret` 返回 U 态）、置位 `SSTATUS_SPIE`（返回后开启中断）、清除 `SSTATUS_SIE`，并保留 `SSTATUS_SUM`。

随后 `enter_user_frame` 将该现场拷贝至内核栈顶并跳转到 `forkrets → __trapret`，由 `RESTORE_ALL` 将 `frame + sizeof(struct trapframe)` 写入 `sscratch`（供下次 U→S 入陷切回内核栈），恢复通用寄存器、`sepc` 与 `sstatus`，最后执行 `sret` 切入用户态。

### 5.2 与 `ebreak` 复用方案的对比

另一种常见实现思路是在内核态主动执行 `ebreak` 触发断点异常，在异常处理程序中把特定 `ebreak` 识别为 `exec` 请求，从而借用系统调用返回路径切入用户态。该方案的局限在于：它会给 S 态断点异常附加隐式语义，把通用调试断点复用为进程切换机制，导致栈指针与异常返回约定较为隐晦。

本工程最终采用**显式 `__trapret` 恢复路径**：直接构造用户 `trapframe` 并经汇编入口跳转恢复，语义直观、不污染异常处理分发逻辑（`kern/trap/trap.c` 中亦明确注释不采用隐式 EBREAK-as-exec 约定），便于后续结合 GDB 观测 `sret` 前后的完整现场。

---

## 6. COW 写时复制设计与状态转换

### 6.1 写缺页与内核写前准备

在 `kern/mm/cow.c` 中实现了两条相互配合的路径：

1. **用户态写缺页 `cow_resolve_write(mm, addr)`**：在关中断临界区内校验地址合法性、VMA 的 `VM_WRITE` 权限以及 PTE 状态（必须有效、用户态可读、带 `PTE_COW` 且无 `PTE_W`），然后按物理页引用计数分情况处理：
   - **单引用（`ref == 1`）**：当前进程已独占该物理页，直接在原 PTE 上置 `PTE_W`、清 `PTE_COW` 并刷新 TLB，省去无意义的页分配与拷贝；
   - **多引用（`ref > 1`）**：调用 `alloc_page()` 申请新物理页，整页 `memcpy` 后通过 `page_insert()` 原子替换当前映射，同步递减旧页引用计数、递增新页引用计数并刷新 TLB；
   - **非法或 OOM**：真正只读页（无 `PTE_COW`）或越界地址直接拒绝；物理页不足时返回 `-E_NO_MEM` 并保持原共享映射完好。
2. **内核写前准备 `cow_prepare_write(mm, addr, len)`**：供 `copy_to_user` 在执行 `memcpy` 前调用，逐页检查目标区间并解除其中带 `PTE_COW` 的页。全部页准备成功后内核才执行拷贝；若跨页中途失败，直接返回错误并中止写入，避免破坏用户数据。

### 6.2 COW 页状态转换图

以下状态机以单条用户页表映射为观测对象，`ref` 表示对应物理页的映射引用计数：

```mermaid
stateDiagram-v2
    state "私有可写 (W=1, COW=0)" as Writable
    state "共享 COW (W=0, COW=1, ref>1)" as Shared
    state "单引用 COW (W=0, COW=1, ref=1)" as Single
    state "真正只读 (W=0, COW=0)" as ReadOnly
    state "映射已解除" as Unmapped

    [*] --> Writable: 装载可写段 / 用户栈
    [*] --> ReadOnly: 装载只读段 (.text/.rodata)
    Writable --> Shared: fork 成功，父子共享
    Writable --> Writable: fork 建表失败，回滚子映射
    Shared --> Writable: 合法写入，分配新页并复制
    Shared --> Shared: 合法写入但 OOM，保留原映射
    Shared --> Single: 其他映射退出或分离，ref 降为 1
    Single --> Writable: 合法写入，原地恢复写权限
    Single --> Shared: 再次 fork，重新共享
    ReadOnly --> ReadOnly: fork 保持只读 / 写请求被拒绝
    Writable --> Unmapped: 进程退出或 exec 替换
    Shared --> Unmapped: 解除当前映射 (ref--)
    Single --> Unmapped: 进程退出或 exec 替换
    ReadOnly --> Unmapped: 解除当前映射
```

任一映射解除时递减物理页引用计数，仅当最后一条引用消失（`ref` 归零）时才将物理页归还 PMM。

### 6.3 COW 专项测例 `cowtest`

为端到端验证 COW 机制，我们编写了独立用户测例 `code/user/cowtest.c`，将各个观察变量放置在独立用户页中，覆盖四类核心路径：

| 测试项 | 触发方式 | 预期行为 |
|---|---|---|
| 用户态写隔离 | 父页初值为 7，`fork` 后子进程写入 9 | 子进程读到 9，父进程仍读到 7 |
| 真正只读页拒绝 | `waitpid` 将退出码目标地址指向只读页 `readonly_probe` | 返回 `-E_INVAL`，不写入且不提前回收子进程 |
| 内核写回 COW 页 | 保持另一子进程存活以维持共享，父进程改用合法共享页接收退出码 | `cow_prepare_write` 分离页面，`waitpid` 返回 0 并正确写入 37 |
| 单引用原地恢复 | 回收全部子进程后，父进程写入自身仍带 `PTE_COW` 的页 | 原地恢复写权限，写入成功且不分配新页 |

核心断言：

```c
assert(waitpid(writer, (int *)&readonly_probe) == -E_INVAL);
assert(waitpid(writer, &exit_code_page) == 0 && exit_code_page == 37);
assert(cow_value == 7);
```

通过 GDB 观测页表项进一步确认：共享期父子 PTE 指向同一物理页且带 `PTE_COW`；写入后写入方切换至新物理页；只读页始终无 `PTE_W`/`PTE_COW`；单引用写入前后物理地址不变。

### 6.4 Dirty COW（CVE-2016-5195）原理与本实验防护

Dirty COW 漏洞源于早期 Linux 内核 `get_user_pages()` 在 COW 缺页处理与重新查页表之间存在竞态窗口：对私有只读映射发起写请求时，缺页处理完成后旧版内核会清除本次请求的 `FOLL_WRITE` 标志以允许下一次重查获取私有副本；如果此时另一线程（如通过 `madvise(MADV_DONTNEED)`）使刚建立的私有映射失效，下一次重查会重新命中原始只读页，而由于 `FOLL_WRITE` 已被清除，内核误将其放行给后续写操作，导致非法篡改只读文件页。

Linux 的官方修复不再清除 `FOLL_WRITE`，而是引入独立的 `FOLL_COW` 标志记录“本次请求已完成过 COW”，重查时仅当当前 PTE 本身可写、或同时满足 `FOLL_COW` 且当前 PTE 带有脏位（可证明仍指向私有副本）时才允许放行。

在本实验 uCore 中，`copy_to_user` 在写入前始终严格先校验 VMA 的 `VM_WRITE` 再核对当前 PTE 状态：真正只读映射在检查阶段即被拒绝（如 `cowtest` 中 `waitpid` 向 `readonly_probe` 写回直接返回 `-E_INVAL`），带 `PTE_COW` 的合法映射先解除共享并在全部检查通过后才执行 `memcpy`，且关键页表操作位于单核关中断临界区内，从机制上杜绝了对只读页的越权写入。

---

## 7. Challenge 2：用户程序何时被预先加载

从源码编译到指令真正运行，用户程序经历了三个语义截然不同的阶段：

### 7.1 构建时嵌入（Build-Time Embedding）

- `user/*.c` 与 `user/libs` 依据 `tools/user.ld` 链接为独立的用户态 ELF 文件 `obj/__user_<name>.out`（链接基址 `0x800020`，入口 `_start`）。
- 链接内核时，`Makefile` 通过 `ld ... --format=binary $(USER_BINS) --format=default` 将所有用户 ELF 文件作为**原始二进制数据段**直接打包进内核 ELF，链接器自动生成 `_binary_obj___user_<name>_out_start` 与 `_binary_obj___user_<name>_out_size` 符号供 `KERNEL_EXECVE` 宏引用。
- 这一步嵌入的是**未经展开的完整 ELF 字节流**（包含 ELF 头与程序头表），而非已经排布好的进程内存映像。

### 7.2 镜像加载（Image Load）

`objcopy --strip-all -O binary` 将内核 ELF 转换为纯二进制镜像 `bin/ucore.img`。启动时，QEMU 通过 `-device loader,file=bin/ucore.img,addr=0x80200000` 一次性把整个镜像加载到物理内存，OpenSBI 同时由 `-bios default` 载入。此时嵌入其中的用户 ELF 字节虽然已驻留物理内存，但尚未建立任何用户态 VMA 或页表映射。

### 7.3 运行时装载（Runtime Load）

直到系统调度到 `user_main` 并调用 `kernel_execve → do_execve → load_icode`，内核才解析内存中的 ELF 字节，创建独立的 `mm_struct` 与 Sv39 页表，逐段映射权限、复制段数据、清零 BSS、建立用户栈与初始 `trapframe`，最终经 `sret` 跳转用户入口执行。这才是真正意义上的“程序装载”。

### 7.4 与通用操作系统的对比

| 对比维度 | Linux 等通用操作系统 | 本实验 uCore |
|---|---|---|
| 程序存储形态 | 以可执行文件形式存放于磁盘文件系统 | 构建阶段直接嵌入内核二进制镜像 |
| 装载策略 | 经 VFS 与页缓存建立文件映射，运行期按需分页（Demand Paging） | 运行期从内核内存字节流一次性分配并装载全部段与用户栈 |
| 特性支持 | 支持动态链接、延迟加载、运行大于物理内存的程序 | 确定性强、无 I/O 依赖，但无法运行未编入镜像的程序 |
| 实现复杂度 | 依赖块设备驱动、文件系统与复杂分页/换出子系统 | 实现轻量，镜像体积随内置用户程序数量线性增长 |

uCore 采用构建时嵌入的根本原因在于：Lab5 阶段尚未引入磁盘驱动与文件系统，用户测例数量少且固定，直接将 ELF 嵌入内核镜像可以避免提前耦合块设备 I/O 与按需分页，使实验聚焦于进程管理、地址空间隔离与系统调用机制本身。

---

## 8. 双重 GDB 调试与 QEMU/TCG 分析

为了从硬件模拟与内核代码两个层面打通系统调用全链路，我们在 WSL Ubuntu-22.04 + 带调试符号的 QEMU 7.0.0 环境下，基于 B 模块独立验证夹具（使用真实 B 源码）开展了双重 GDB 调试，完整追踪了一次用户态 `SYS_putc`（`a0 = 30`, `a1 = 85` 即字符 `'U'`）的往返过程：

- **客体 GDB（`riscv64-unknown-elf-gdb`）**：加载内核与用户 ELF 符号，观测用户 `ecall` 前寄存器、内核 `syscall()` 入口 `trapframe`、`__lab5_sret` 处恢复后现场以及返回用户态后的第一条指令。
- **宿主 GDB（`gdb`）**：调试 QEMU 7.0.0 进程本身，在 `riscv_cpu_do_interrupt` 与 `helper_sret` 下断，观测模拟 CPU 状态字（`priv`、`sepc`、`scause`、`mstatus`）的精确变更，并结合对应版本 QEMU 源码分析 TCG 翻译与执行机制。

### 8.1 一次 `SYS_putc` 往返的实测节点

| 阶段 | 观测工具与位置 | 关键寄存器与状态值 | 截图 |
|---|---|---|---|
| 1. 独立夹具自检 | QEMU 运行输出 | 11 个运行检查点全部 PASS（`B_QEMU_RESULT: PASS`） | 图 01 |
| 2. 用户 `ecall` 执行前 | 客体 GDB（用户 `sys_putc`） | `pc=0x8004b2`，`sp=0x1001fd0`，`a0=30`，`a1=85`，`a2..a5=0` | 图 02 |
| 3. QEMU 异常入口 | 宿主 GDB（`riscv_cpu_do_interrupt`） | `exception_index=8`，`priv=0`，`pc=0x8004b2`（尚未切入 S 态） | 图 03 |
| 4. QEMU 完成入陷 | 宿主 GDB（`finish` 后） | `priv=1`，`sepc=0x8004b2`，`scause=8`，`pc=stvec=0x80201f80` | 图 04 |
| 5. 内核系统调用分发 | 客体 GDB（`syscall()` 入口） | `tf->gpr.a0=30`，`a1=85`，`tf->epc=0x8004b6`（已跳过 4 字节） | 图 05 |
| 6. `sret` 前内核现场 | 客体 GDB（`__lab5_sret`） | `pc=0x8020204e`，`a0=0`，`sp=0x1001fd0`，`sepc=0x8004b6`，`sstatus=0x200040020` | 图 06 |
| 7. QEMU 执行 `sret` | 宿主 GDB（`helper_sret`） | `priv: 1 → 0`，`mstatus: 0xa000400a0 → 0xa000400a2`（`SIE` 0→1），返回 `0x8004b6` 至 `code_gen_buffer` | 图 07 |
| 8. 返回用户态继续执行 | 客体 GDB（原单步完成） | `pc=0x8004b6`（下一条 `sext.w a0,a0`），`sp=0x1001fd0`，`a0=0` | 图 08 |

### 8.2 关键现场截图

以下选取往返链路中的关键节点现场（完整 8 张原图与 `host.log`/`guest.log`/`qemu.log` 归档于 [report/materials/B/evidence/](report/materials/B/evidence/README.md)）：

**前半程：用户态 `ecall` → QEMU 入陷切至 S 态 → 内核 `syscall()` 分发**

![用户态 ECALL 执行前](report/materials/B/evidence/screenshots/02_用户态ECALL执行前.png)

![QEMU 进入 S 态](report/materials/B/evidence/screenshots/04_QEMU进入S态.png)

![内核系统调用分发](report/materials/B/evidence/screenshots/05_内核系统调用分发.png)

**后半程：内核 `__lab5_sret` → QEMU `helper_sret` 切回 U 态 → 返回用户指令**

![系统调用返回与 SRET 前状态](report/materials/B/evidence/screenshots/06_系统调用返回与SRET前状态.png)

![QEMU 执行 SRET 切回用户态](report/materials/B/evidence/screenshots/07_QEMU执行SRET切回用户态.png)

![返回用户态](report/materials/B/evidence/screenshots/08_返回用户态.png)

### 8.3 QEMU 7.0.0 源码与 TCG 机制解析

结合本机 QEMU 7.0.0 源码（完整行号分析见 [report/materials/B/GDB_OBSERVATIONS.md](report/materials/B/GDB_OBSERVATIONS.md)）：

- **ECALL 路径**：翻译阶段 `trans_ecall`（`trans_privileged.c.inc:21`）统一生成 `RISCV_EXCP_U_ECALL` 异常触发逻辑并结束当前翻译块（TB）；运行时 `helper_raise_exception` 退出 TB，经 `cpu_exec → cpu_handle_exception → riscv_cpu_do_interrupt` 按实际特权级确定 `scause = 8`，保存 `sepc`/`SPP`/`SPIE` 并跳转至 `stvec`。
- **SRET 路径**：翻译阶段 `trans_sret` 生成 `gen_helper_sret(cpu_pc, cpu_env)` 与 `tcg_gen_exit_tb`；运行时 `helper_sret`（`op_helper.c:119`）读取 `env->sepc`，按 `SPP`/`SPIE` 恢复特权级与 `SIE` 位并返回目标地址 `0x8004b6` 给 TCG 生成的宿主代码（宿主 GDB 执行 `finish` 后即停在 `code_gen_buffer`）。
- **TB 缓存与翻译/执行分离**：`cpu_exec` 优先通过 `tb_lookup` 复用已翻译的宿主代码块，未命中时才调用 `tb_gen_code`。因此 `trans_*` 仅在首次翻译时触发，而运行期的 `riscv_cpu_do_interrupt` 与 `helper_sret` 每次执行异常与返回都会命中。

此外，B 模块独立验证夹具共覆盖 11 个检查点（含 S 态嵌套写缺页、`cow_prepare_write`、时钟抢占与 `kill`、只读页/内核地址拒绝、OOM 映射保持等，详见 [report/materials/B/qemu-checks/README.md](report/materials/B/qemu-checks/README.md)），均全部 PASS。

---

## 9. 调试中遇到的问题与解决过程

### 9.1 默认 QEMU 7.0.0 下完整内核启动无串口输出

- **现象**：使用系统默认 QEMU 7.0.0 运行 `make qemu` 时，OpenSBI 横幅输出后没有任何内核日志，连最早的 `(THU.CST) os is loading` 也未打印。
- **定位**：排查串口日志发现执行卡在 OpenSBI 向内核移交阶段；切换至实验配套的 QEMU 4.1.1 后内核正常启动并跑通 `hello`，确认问题源于新版 QEMU 与当前工程加载/启动约定的版本兼容性。
- **解决**：统一使用 QEMU 4.1.1 执行完整工程运行与评分（`make ... QEMU=/opt/qemu-4.1.1/bin/qemu-system-riscv64`），同时保留带符号的 QEMU 7.0.0 专用于双重 GDB 源码分析。

### 9.2 `divzero` 测例失败：GCC 15 优化消除了除法指令

- **现象**：运行 `make grade` 时其余测例全过，唯独 `divzero` 期望打印 `value is -1.` 而实际输出 `value is 0.`。
- **根因**：RISC-V ISA 规定 `div/divw` 在除数为 0 时硬件返回 `-1`，而 C 语言标准将除以 0 视为未定义行为（UB）。GCC 15 在 `-O1/-O2` 下对 `1 / zero` 做了强度削减，直接编译成 `addiw/sltiu/bnez/li` 分支比较序列，**根本没有生成除法指令**，导致除数为 0 时结果落为 0。
- **解决**：在不修改测试源码 `user/divzero.c` 的前提下，检查发现 `tools/function.mk` 在 `eval` 展开时已将 `$(CFLAGS)` 固化进编译规则，普通的 target-specific 变量无法覆盖。最终在 `code/Makefile` 中将 `user/divzero.c` 从通用规则过滤出来，单独以 `-O0` 编译并接入用户程序打包流程，其余文件维持 `-O2`。反汇编确认成功生成 `divw` 指令，运行输出 `value is -1.`。

### 9.3 批量 `forktest` 后空闲页数比基线少两页

- **现象**：32 个子进程并发创建与回收结束后，`init_main` 校验 `nr_free_pages() == free_before` 失败，空闲页数恰好比启动基线少 2 页。
- **定位**：用 GDB 遍历 SLOB 空闲块链表，发现这 2 张物理页并未真正泄漏，而是处于 SLOB 空闲缓存中尚未归还给 PMM。
- **解决**：实现 `kmalloc_trim()` 主动回收 SLOB 链表中按页对齐的空闲整页，在 `init_main` 建立基线前与全部回收后各调用一次，内存校验断言顺利通过。

### 9.4 接口适配与双重 GDB 调试细节

- **可变参数越界与 `sd` 写宽度错误**：原用户库系统调用封装固定读取 5 个 `va_arg` 且内联汇编用 8 字节 `sd` 写入 4 字节 `int` 返回值；改为显式 5 槽定宽传参并通过寄存器输出在 C 层转换，消除未定义行为与栈越界风险。
- **分发表声明顺序**：将静态 `sys_*` 实现移至系统调用分发表定义之前，消除未声明标识符编译报错。
- **双重 GDB 脚本与优化行号**：早期脚本中 `source` 与日志路径带有双引号导致解析中止，且 Python helper 脚本被按普通 GDB 命令解析报错；统一改用无引号原生 GDB 命令后稳定连接。另外由于 QEMU 带 `-g -O2` 编译，`info line trans_sret` 映射到内联函数 `has_ext`，分析时直接对照 `trans_privileged.c.inc` 原始定义核验。

---

## 10. 操作系统原理联系与局限性分析

### 10.1 实验体现的核心 OS 原理

- **硬件特权级与地址隔离**：通过 U/S 态切换与 `PTE_U` 权限位限制用户程序只能通过 `ecall` 请求内核服务，防止越权访问内核内存。
- **进程抽象与双层现场分离**：`context` 仅保存内核态切换所需的 callee-saved 寄存器，`trapframe` 保存跨特权级完整寄存器现场，职责清晰。
- **写时复制与引用计数管理**：结合硬件只读异常、软件标记位 `PTE_COW` 与物理页引用计数，实现按需延迟拷贝与独占页零拷贝恢复。
- **进程树与孤儿回收**：通过 `PROC_ZOMBIE` 保存退出码供父进程读取，并在父进程先退出时将子进程过继给 `initproc`，避免僵尸累积。
- **TLB 一致性维护**：每次修改页表项或切换 `satp` 后及时执行 `sfence.vma` / `flush_tlb`，保证虚实地址转换视图一致。

### 10.2 与真实操作系统的差异及未实现机制

- **多核并发与同步**：当前运行在单 hart 模式下，临界区依赖开关本地中断实现；真实 SMP 内核需要自旋锁、细粒度锁以及跨核 TLB shootdown。
- **按需分页与外存换出**：本实验在 `load_icode` 阶段一次性分配所有段与用户栈物理页，未实现基于文件页缓存的按需加载和 swap 换入换出。
- **文件系统与动态链接**：用户程序静态链接并嵌入内核镜像，尚未引入块设备、VFS、动态链接器与共享库。
- **进程间通信与扩展现场**：未实现信号（signal）、管道（pipe）、共享内存等 IPC 机制，且 `trapframe` 未保存浮点/向量扩展寄存器状态。

---

## 11. 综合构建与测试结果

### 11.1 构建检查

在 `code/` 目录执行 `make clean && make` 顺利产出 `bin/kernel` 与 `bin/ucore.img`。除框架测例 `user/testbss.c:29` 故意触发越界写产生的 `array-bounds` 编译器警告外，全工程零警告、零错误。

### 11.2 官方评分 `make grade`（130/130）

在 QEMU 4.1.1 环境下执行 `DEFS=-DDEBUG_GRADE make grade`，13 个官方评分测例及全部框架注入自检项（`[Test Process Create] PASS`、`[Test Syscall] PASS`、`[Test Process Control] PASS` 与 PMM/VMM 自检）均一次性通过，总分 **130/130**：

| 测例 | 验证重点 | 结果 |
|---|---|---|
| `badsegment` | 非法段访问由内核安全拦截 | OK |
| `divzero` | RISC-V 除零返回 `-1` | OK |
| `softint` | 软件中断与系统调用异常路径 | OK |
| `faultread` | 用户态非法读故障终止进程而非内核 panic | OK |
| `faultreadkernel` | 用户态读取内核地址空间被拒绝 | OK |
| `hello` | 首个用户程序装载、运行与退出 | OK |
| `testbss` | BSS 段清零与越界访问处理 | OK |
| `pgdir` | Sv39 多级页表遍历与权限打印 | OK |
| `yield` | 用户态主动让出 CPU 与调度切换 | OK |
| `badarg` | 非法系统调用参数校验与 `fork` 健壮性 | OK |
| `exit` | 退出码回写、僵尸等待与二次等待拒绝 | OK |
| `spin` | 时钟抢占与 `kill` 终止忙循环子进程 | OK |
| `forktest` | 32 个子进程批量派生、回收与内存零泄漏 | OK |

此外，工程同时构建了 `waitkill`、`forktree` 等扩展测例，可通过 `make build-<name> && make qemu` 单独运行验证。

![make grade 130/130 评分截图](report/2413646/images/make-grade.png)

### 11.3 COW 专项测例 `cowtest`

执行 `make build-cowtest && make qemu`，顺利输出 `cowtest pass.` 与 `init check memory pass.`，完整通过写隔离、只读目标拒绝、内核写回共享 COW 页与单引用原地恢复四项核心验证：

![cowtest 运行通过截图](report/2413646/images/cow-pass.png)
