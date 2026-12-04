# Lab5 三人真实提示词汇总

本文件收齐 A、B、C 三人在 Lab5 中实际使用的提示词，原始文件分别位于 report/materials/A/prompt-A.md、report/materials/B/prompt-B.md、report/2413646/prompt_2413646.md。
---

# 第一部分：A（2413524）用户程序装载与退出等待

# Lab5 A 部分提示词（用户程序装载与退出等待）

本文件按 lab0.5 的四段式框架 `[PROMPT]/[RELY]/[GUARANTEE]/[SPECIFICATION]` 编写。粒度遵循“一个可独立实现、独立验证的完整功能 = 一个提示词”，拆为三个提示词：

1. PCB 初始化与进程子系统迁移（`alloc_proc` / `kernel_thread` / `proc_init`）
2. 第一个用户程序的装载与启动（`init_main` / `user_main` / `kernel_execve` / `do_execve` / `load_icode`）
3. 进程退出与等待回收（`do_exit` / `do_wait`）

所有 `[RELY]` 中的名称、数值均取自本仓库 `lab5` 分支真实代码。跨提示词调用的函数（如 `do_wait`、`do_fork`、`copy_to_user`）在对应模块实现后即存在。

---

# 提示词 1：PCB 初始化与进程子系统迁移

## [PROMPT]

**任务**：修改 `kern/process/proc.c`，实现并迁移进程控制块初始化与进程子系统启动模块，包含 `alloc_proc`、`kernel_thread`、`proc_init` 三个函数。这是 Lab4 代码向 Lab5 的迁移与适配：`alloc_proc` 必须新增 Lab5 退出、等待及亲属关系字段（`exit_code`、`wait_state`、`cptr/yptr/optr`）的初始化；`kernel_thread` 与 `proc_init` 继续与 C 负责的 `do_fork` 进程创建代码对接。

**操作要求**：你必须在项目中修改实际文件，而不是仅展示代码。保留现有代码，在 `//lab5 function2 YOUR CODE update alloc_proc`、`//lab5 function2 YOUR CODE update kernel_thread` 标记处补全；`proc_init` 当前整体缺失，在 `kernel_thread` 附近合适位置新增。不得改动 B 已合入的 `cpu_idle/proc_run/do_yield/do_kill`，也不得改动 C 的 `copy_mm/do_fork` 标记区域。

**输出要求**：直接进行文件操作，使用下面 [RELY]、[GUARANTEE]、[SPECIFICATION] 中的信息，以工程真实代码为准，不要引入无关功能。

## [RELY]

```c
// 进程状态（proc.h）
enum proc_state { PROC_UNINIT = 0, PROC_SLEEPING, PROC_RUNNABLE, PROC_ZOMBIE };

// 进程标记与等待状态（proc.h）
#define PF_EXITING      0x00000001
#define WT_INTERRUPTED  0x80000000
#define WT_CHILD        (0x00000001 | WT_INTERRUPTED)

// 内核线程共享地址空间标记（libs/unistd.h）
#define CLONE_VM        0x00000100

// sstatus 位（libs/riscv.h）
#define SSTATUS_SIE     0x00000002
#define SSTATUS_SPIE    0x00000020
#define SSTATUS_SPP     0x00000100

// 内核栈（memlayout.h）
#define KSTACKPAGE      2
#define KSTACKSIZE      (KSTACKPAGE * PGSIZE)   // PGSIZE = 4096
```

```c
// 关键数据结构（proc.h / trap.h）
struct proc_struct {
    enum proc_state state;
    int pid;
    int runs;
    uintptr_t kstack;
    volatile bool need_resched;
    struct proc_struct *parent;
    struct mm_struct *mm;
    struct context context;
    struct trapframe *tf;
    uintptr_t pgdir;                 // 根页表物理字节地址，satp 用
    uint32_t flags;
    char name[PROC_NAME_LEN + 1];    // PROC_NAME_LEN = 15
    list_entry_t list_link, hash_link;
    int exit_code;                   // Lab5 新增
    uint32_t wait_state;             // Lab5 新增
    struct proc_struct *cptr, *yptr, *optr;  // Lab5 新增亲属关系
};

struct trapframe {
    struct pushregs gpr;
    uintptr_t status, epc, tval, cause;
};
```

可调用的接口：`kmalloc/kfree`、`do_fork`、`kernel_thread_entry`（`kern/process/entry.S`）、`get_pid`、`find_proc`、`set_proc_name`、`list_init`、`local_intr_save/local_intr_restore`、`read_csr/write_csr`；全局量 `proc_list`、`hash_list`、`HASH_LIST_SIZE`、`nr_process`、`idleproc`、`initproc`、`current`，以及外部符号 `boot_pgdir_pa`（pmm.h）、`bootstack`（pmm.h）。

## [GUARANTEE]

必须实现的接口：

```c
static struct proc_struct *alloc_proc(void);
int kernel_thread(int (*fn)(void *), void *arg, uint32_t clone_flags);
void proc_init(void);
```

可按需添加 `static` 辅助函数、模块内部宏与静态变量；不得改变 `proc.h` 中的公开接口。

## [SPECIFICATION]

### alloc_proc

**Pre-Condition**：内核态调用，物理内存分配器已可用。

**Post-Condition**：返回一个每个字段都处于安全已知状态的 PCB；或返回 `NULL`。任何后续代码都不可能观察到未初始化字段。

**Case 1（分配失败）**：`kmalloc` 返回 `NULL` 时直接返回 `NULL`，不产生其他副作用。

**Case 2（成功）**：先整块清零；再置 `state=PROC_UNINIT`、`pid=-1`、`runs=0`、`kstack=0`、`need_resched=false`、`parent=NULL`、`mm=NULL`、`tf=NULL`、`pgdir=boot_pgdir_pa`、`flags=0`，`context` 与 `name` 清零，`list_link/hash_link` 初始化。Lab5 新增字段必须满足：`exit_code=0`、`wait_state=0`、`cptr=yptr=optr=NULL`。

**Requirements**：`pgdir` 保存物理字节地址（satp 期望的是 PPN）；内核线程默认复用 `boot_pgdir_pa`。

### kernel_thread

**Pre-Condition**：`fn` 为合法内核函数，S 态调用。

**Post-Condition**：把 `fn/arg` 包装成一个“看起来在 S 态发生的异常”的 trapframe，交给 `do_fork` 建线程；成功返回子进程 pid（正值），失败返回负错误。

单一执行路径：清零局部 `trapframe`；`gpr.s0=fn`、`gpr.s1=arg`（`kernel_thread_entry` 经 `s0/s1` 调用目标函数）；`status = (read_csr(sstatus) | SSTATUS_SPP | SSTATUS_SPIE) & ~SSTATUS_SIE`；`epc=kernel_thread_entry`；返回 `do_fork(clone_flags | CLONE_VM, 0, &tf)`。

**Requirements**：`SPP=1` 保证 sret 回到 S 态，`SPIE=1` 保证返回后中断开启；`CLONE_VM` 标记内核线程共享地址空间。

### proc_init

**Pre-Condition**：`kern_init` 在 `vmm_init` 之后恰好调用一次。

**Post-Condition**：进程子系统就绪；第 0 个内核线程 `idleproc` 包装当前启动上下文，第 1 个内核线程 `initproc`（执行 `init_main`）已存在且可被查找与调度。

**Case 1（正常）**：初始化 `proc_list` 与全部哈希桶；分配 `idleproc`，失败则 `panic`；置 `idleproc` 的 `pid=0`、`state=PROC_RUNNABLE`、`kstack=bootstack`、`need_resched=1`，命名为 `"idle"`，`nr_process=1`，并令 `current=idleproc`；调用 `kernel_thread(init_main, "Hello world!!", 0)`，pid 非正则 `panic`；`initproc=find_proc(pid)` 并命名为 `"init"`；断言 `idleproc->pid==0`、`initproc->pid==1`、`initproc->parent==idleproc`。

**Requirements**：`idleproc` 不是 fork 出来的，直接复用启动栈与上下文；对 Lab5 的适配仅体现在 `alloc_proc` 已初始化新字段、以及该 init 线程执行的是提示词 2 中重新实现的 `init_main`。

---

# 提示词 2：第一个用户程序的装载与启动

## [PROMPT]

**任务**：修改 `kern/process/proc.c`，实现从“只有内核线程”推进到“第一个用户程序在 U 态执行”的完整启动链，包含 `init_main`、`user_main`、`kernel_execve`、`do_execve`、`load_icode`。

**操作要求**：你必须在项目中修改实际文件，保留现有代码并在 `//lab5 function2 YOUR CODE` 标记处补全。`KERNEL_EXECVE/KERNEL_EXECVE2` 宏已存在，直接复用；B 的 `trapentry.S` 已提供 `__trapret` 与 `RESTORE_ALL`，不得改动；不得改动 C 的标记区域。

**输出要求**：直接进行文件操作，使用下面提供的信息，不引入无关功能。

## [RELY]

```c
// 用户地址空间布局（memlayout.h）
#define USERBASE        0x00200000
#define UTEXT           0x00800000
#define USERTOP         0x80000000
#define USTACKTOP       USERTOP
#define USTACKPAGE      256
#define USTACKSIZE      (USTACKPAGE * PGSIZE)
#define USER_ACCESS(start, end) \
    (USERBASE <= (start) && (start) < (end) && (end) <= USERTOP)

// 页表权限（mmu.h）
#define PTE_V 0x001; PTE_R 0x002; PTE_W 0x004; PTE_X 0x008
#define PTE_U 0x010; PTE_A 0x040; PTE_D 0x080
#define PTE_USER        (PTE_R | PTE_W | PTE_X | PTE_U | PTE_V)
#define PTE_COW         0x100   // cow.h，Sv39 RSW bit 8

// VMA 标志（vmm.h）
#define VM_READ 0x1; VM_WRITE 0x2; VM_EXEC 0x4; VM_STACK 0x8

// ELF（libs/elf.h）
#define ELF_MAGIC       0x464C457FU
#define ELF_PT_LOAD     1
#define ELF_PF_X 1; ELF_PF_W 2; ELF_PF_R 4

// 错误码（libs/error.h）
#define E_BAD_PROC 2; E_INVAL 3; E_NO_MEM 4; E_FAULT 6; E_INVAL_ELF 8

// sstatus（riscv.h）
#define SSTATUS_SPP 0x100; SSTATUS_SPIE 0x20; SSTATUS_SIE 0x2; SSTATUS_SUM 0x40000
```

```c
struct elfhdr {            // libs/elf.h
    uint32_t e_magic;
    uint8_t  e_elf[12];
    uint16_t e_type, e_machine;
    uint32_t e_version;
    uint64_t e_entry;       // 用户入口
    uint64_t e_phoff;
    /* ... 其余字段 ... */
    uint16_t e_phentsize, e_phnum;
};

struct proghdr {
    uint32_t p_type;
    uint32_t p_flags;
    uint64_t p_offset;      // 段在文件中的偏移
    uint64_t p_va;          // 段虚拟地址
    uint64_t p_pa;
    uint64_t p_filesz;      // 文件大小
    uint64_t p_memsz;       // 内存大小（含 BSS，>= p_filesz）
    uint64_t p_align;
};
```

可调用接口：`mm_create/mm_destroy`、`mm_map`、本文件内的 `setup_pgdir/put_pgdir`、`exit_mmap`、`lock_mm/unlock_mm`、`mm_count_inc/mm_count_dec`、`pgdir_alloc_page`、`find_vma`、`user_mem_check`、`copy_from_user`、`set_proc_name`、`do_wait`、`schedule`、`lsatp`、`flush_tlb`、`read_csr`、`kmalloc/kfree`、`local_intr_save/local_intr_restore`、外部符号 `__trapret`、工具宏 `ROUNDDOWN/ROUNDUP`（defs.h）。

## [GUARANTEE]

必须实现的接口：

```c
static int init_main(void *arg);
static int user_main(void *arg);
static int kernel_execve(const char *name, unsigned char *binary, size_t size);
int do_execve(const char *name, size_t len, unsigned char *binary, size_t size);
static int load_icode(unsigned char *binary, size_t size);
```

可按需添加 `static` 辅助函数与模块内部宏；不得改变公开接口。

## [SPECIFICATION]

### init_main

**Pre-Condition**：以 `initproc`（pid 1）内核线程身份运行。

**Post-Condition**：`user_main` 内核线程已创建；`init_main` 作为启动收束点，回收其全部后代后才结束。

**Case 1（正常）**：调用 `kernel_thread(user_main, NULL, 0)`，失败则 `panic`；随后在 `do_wait(0, NULL)` 返回 0（成功回收一个孩子）时持续循环，并按需 `schedule`；当不存在可等待孩子、`do_wait` 返回负值时，启动链已收束，`init_main` 返回。

**Requirements**：只要仍有后代存在就不得结束；等待语义依赖提示词 3 的 `do_wait`。

### user_main

**Pre-Condition**：内核线程，`current->mm == NULL`。

**Post-Condition（成功）**：当前进程在 U 态执行选中的嵌入式用户程序，本函数体不再继续。

**Case 1（正常）**：通过已有 `KERNEL_EXECVE` 宏选中嵌入镜像中的目标（默认 `exit`；当构建定义了 `TEST/TESTSTART/TESTSIZE` 时使用 `KERNEL_EXECVE2`）；成功则控制流永不返回。

**Case 2（失败）**：execve 返回时 `panic`。

**Requirements**：只负责选择嵌入二进制并触发切换，不含业务逻辑。

### kernel_execve

**Pre-Condition**：由 `KERNEL_EXECVE` 宏在内核上下文调用，此时尚不存在用户 trapframe。

**Post-Condition**：成功时 CPU 经通用异常返回路径进入 U 态用户入口，本函数不返回；失败时返回负错误。

**Case 1（do_execve 失败）**：返回其负错误。

**Case 2（成功）**：`do_execve/load_icode` 已准备好 `current->mm` 与位于内核栈上的 `current->tf`；将内核栈指针设置为 `current->tf`，并以“跳转而非函数调用”的方式进入 `__trapret`，由 B 的 `RESTORE_ALL` 恢复寄存器并执行 sret。

**Requirements**：不能只调用 `do_execve` 后返回（那样仍停留在 S 态）；不得使用 ecall/ebreak；设置 sp 与跳转需用内联汇编完成且不产生额外 C 栈帧；trapframe 的三个关键值（入口、用户栈、`SPP=0/SPIE=1`）由 `load_icode` 产生。

### do_execve

**Pre-Condition**：`current` 合法；`name` 以 NUL 结尾且 `len` 等于其长度；`binary/size` 描述一个 ELF 映像。存在两类调用方：内核首次启动（指向嵌入镜像的内核指针）与 `sys_exec`（用户指针，已由系统调用层做范围校验）。

**Post-Condition**：成功时当前地址空间恰好是新程序，`current->mm` 为新建对象、`current->pgdir` 为新页表物理地址、进程名更新，返回 0；失败时返回负错误，且已获取资源全部释放，旧地址空间（若有）保持可用。

**Case 1（参数非法）**：`len > PROC_NAME_LEN` 或 name/binary 范围不合法，返回 `-E_INVAL`。

**Case 2（用户来源输入）**：在任何拆除之前，趁旧 mm 仍锁定可用，把 name 复制到内核缓冲、把整个 binary 复制到内核缓冲；复制失败返回 `-E_NO_MEM/-E_FAULT`；后续装载全部使用这两份暂存缓冲。

**Case 3（内核首次启动）**：name/binary 为内核地址，直接使用，无需暂存复制。

**Case 4（替换旧 mm）**：旧 mm 计数减一；归零时先切换到 boot 内核页表并刷新 TLB，再执行 `exit_mmap`、`put_pgdir`、`mm_destroy`，并把 `current->mm=NULL`、`current->pgdir=boot_pgdir_pa`。

**Case 5（装载新程序）**：新建 mm、`setup_pgdir`（复制 boot 页表）、挂到 current 并置计数为 1，用暂存的内核缓冲调用 `load_icode`；随后设置进程名、把 `current->pgdir` 置为新页表物理地址、切换 satp 并刷新 TLB、释放暂存缓冲，返回 0。

**Requirements**：在 CPU 仍通过某页表翻译时，绝不能先释放该活动页表（必须先切到有效内核页表）；每条失败路径只清理已获取的资源；非法 ELF 由 `load_icode` 以 `-E_INVAL_ELF` 报告。

### load_icode

**Pre-Condition**：current 已持有新建 mm 与页表（`setup_pgdir` 完成）；`binary` 为内核可访问的 ELF 映像，长度 `size`。

**Post-Condition（成功）**：mm 完整描述用户映像，用户页映射正确且可被 U 态访问，BSS 已清零，用户栈已建立，`current->tf` 已就绪可 sret 到 U 态，返回 0。

**Case 1（非法 ELF）**：`size` 小于 ELF 头、`e_magic != ELF_MAGIC`，或程序头超出文件边界，返回 `-E_INVAL_ELF`，并清理已产生的部分映射。

**Case 2（装载可执行段）**：对每个 `p_type==ELF_PT_LOAD` 的程序头，计算页对齐的 `[p_va, p_va+p_memsz)` 区间（必须满足 `USER_ACCESS`，`p_filesz<=p_memsz`，偏移不越界）；把 `ELF_PF_R/W/X` 翻译为 `VM_READ/WRITE/EXEC` 后 `mm_map`；为区间内每一页分配用户页，页表权限为对应 PTE 权限并加 `PTE_U`；把 `p_filesz` 字节从 binary 复制到段虚拟地址，并显式把 `[p_va+p_filesz, p_va+p_memsz)` 的 BSS 部分清零。

**Case 3（用户栈）**：映射 `[USTACKTOP-USTACKSIZE, USTACKTOP)`，标志 `VM_READ|VM_WRITE|VM_STACK`，并分配权限为 `PTE_R|PTE_W|PTE_U|PTE_V` 的用户页。

**Case 4（构造 trapframe）**：把 `current->tf` 放在内核栈顶（`kstack+KSTACKSIZE` 减去一个帧），清零；置 `gpr.sp=USTACKTOP`、`epc=elfhdr.e_entry`；`status` 满足 `SPP=0`、`SPIE=1`（清 SPP、置 SPIE），并保留 SUM 等内核约定。

**Case 5（分配失败）**：页分配或 `mm_map` 失败时返回 `-E_NO_MEM`，并释放已获取资源。

**Requirements**：每个用户页必须带 `PTE_U` 且权限与其段一致；新建私有页不得带 `PTE_COW`；BSS 清零必须显式可验证；trapframe 三个关键值（入口、`USTACKTOP`、`SPP=0/SPIE=1`）必须正确。

---

# 提示词 3：进程退出与等待回收

## [PROMPT]

**任务**：修改 `kern/process/proc.c`，实现进程生命周期收尾模块 `do_exit` 与 `do_wait`，完成用户地址空间回收、僵尸态、退出码传递、等待唤醒、僵尸回收与子进程转交。

**操作要求**：你必须在项目中修改实际文件，在 `//lab5 function4 YOUR CODE`（`do_exit`）与 `//lab5 function2 YOUR CODE`（`do_wait`）标记处补全。退出码回写必须复用 vmm 的 `copy_to_user` 统一路径（C 会在其中接入 `cow_prepare_write`），不得直接解引用用户指针；不得改动 B/C 区域。

**输出要求**：直接进行文件操作，使用下面信息，不引入无关功能。

## [RELY]

```c
#define PROC_ZOMBIE     3
#define PF_EXITING      0x00000001
#define WT_INTERRUPTED  0x80000000
#define WT_CHILD        (0x00000001 | WT_INTERRUPTED)
#define E_BAD_PROC 2; E_INVAL 3; E_NO_MEM 4; E_KILLED 9
```

可调用接口：`exit_mmap`、本文件内的 `put_pgdir/put_kstack/remove_links`、`mm_destroy`、`lock_mm/unlock_mm`、`mm_count/mm_count_dec`、`lsatp`、`flush_tlb`、`user_mem_check`、`copy_to_user`、`unhash_proc`、`kfree`、`wakeup_proc`、`schedule`、`local_intr_save/local_intr_restore`；全局量 `idleproc`、`initproc`、`current`。

## [GUARANTEE]

必须实现的接口：

```c
int do_exit(int error_code);
int do_wait(int pid, int *code_store);
```

可按需添加 `static` 辅助函数与模块内部宏；不得改变公开接口。

## [SPECIFICATION]

### do_exit

**Pre-Condition**：current 既不是 `idleproc` 也不是 `initproc`（退出它们须 `panic`）；current 可能持有用户 mm，也可能是 `mm==NULL` 的内核线程。

**Post-Condition**：current 为 `PROC_ZOMBIE` 且记录了退出码；用户资源已释放；父进程被通知；若有孩子则已转交给 `initproc`；CPU 已切换到其他进程。本函数不返回。

**Case 1（用户进程）**：锁定 mm，计数减一；归零时先切换到 boot 内核页表并刷新 TLB，再 `exit_mmap`、`put_pgdir`、`mm_destroy`；置 `current->mm=NULL`、`current->pgdir=boot_pgdir_pa`。

**Case 2（内核线程）**：`mm==NULL`，跳过地址空间拆除。

**Case 3（存在孩子）**：把每个孩子转交给 `initproc`，更新 `initproc` 的亲属链接与每个孩子的 `parent`，不留下无人管理的分支。

**Case 4（受保护进程）**：current 为 idle/init 时 `panic`。

之后统一：置 `PF_EXITING`、`state=PROC_ZOMBIE`、`exit_code=error_code`；若父进程正以 `WT_CHILD` 睡眠则 `wakeup_proc`；调用 `schedule()`。

**Requirements**：切换到内核页表之前不得释放活动页表；内核栈与 PCB 不在此处释放（由父进程 `do_wait` 回收）；函数不得返回，调用方依赖这一语义。

### do_wait

**Pre-Condition**：current 合法；`pid==0` 表示等待任意孩子，`pid>0` 表示指定孩子；`code_store` 为 `NULL` 或已由 `sys_wait` 校验的用户指针。

**Post-Condition**：仅当真正回收一个僵尸孩子后返回 0；`code_store` 非空时孩子退出码已通过它写出；不存在匹配孩子或写出失败时返回负错误。

**Case 1（无匹配孩子）**：pid 为负，或不存在该 pid 的孩子（含 `pid=-1`），返回 `-E_BAD_PROC`。

**Case 2（孩子已僵尸）**：`code_store` 非空时通过 `copy_to_user(current->mm, code_store, &code, sizeof(int))` 写出退出码（写出失败则返回负错误且不回收）；随后 `unhash_proc`、`remove_links`、`put_kstack`、`kfree` 其 PCB；返回 0。

**Case 3（孩子仍存活）**：置 current 为 `PROC_SLEEPING`、`wait_state=WT_CHILD`，调用 `schedule`；被唤醒后重新扫描并重复，直到可回收僵尸孩子。

**Requirements**：睡眠必须可中断（`WT_CHILD` 含 `WT_INTERRUPTED`）；退出码必须经 `copy_to_user`（COW 感知）写出，禁止直接存储；先解除亲属/哈希关系，再释放内核栈与 PCB。

---

# 附：会议补充与 Challenge 2 关键事实（非提示词，供报告与答辩使用）

## 1. 用户 ELF 嵌入内核镜像的完整链路

**构建时嵌入（build-time embedding）**

- `user/*.c` 与 `user/libs` 按 `tools/user.ld` 链接成独立 ELF `obj/__user_<name>.out`，链接地址 `0x800020`，入口 `_start`。
- 内核链接规则（`Makefile` 第 172 行）：`ld ... --format=binary $(USER_BINS) --format=default`，把每个用户 ELF 当作原始二进制段嵌入内核 ELF；ld 据此自动生成符号 `_binary_obj___user_<name>_out_start` 与 `_binary_obj___user_<name>_out_size`（路径分隔符转写为下划线），`KERNEL_EXECVE` 宏正是引用这些符号。
- 注意嵌入的是**完整 ELF 文件字节**（含 ELF 头与程序头），不是已展开的内存映像；运行时再由 `load_icode` 解析。

**镜像加载（image load）**

- `objcopy --strip-all -O binary` 把内核 ELF 转为 `ucore.img`；QEMU 通过 `-device loader,file=ucore.img,addr=0x80200000` 一次性把整机镜像装入物理内存（OpenSBI 经 `-bios default` 同时加载）。不存在磁盘块的按需读入。

**运行时装载（runtime load）**

- 调度到 `user_main` 后，`kernel_execve → do_execve → load_icode` 才在已嵌入的 ELF 字节上建立用户地址空间、复制段、建立用户栈与 trapframe。

## 2. Challenge 2：与常用操作系统加载方式的区别与原因

- **Linux 等通用 OS**：程序以文件形式存于磁盘，`execve` 经 VFS/页缓存按需分页装入（demand paging），文件页与匿名页分离，支持动态链接、延迟映射与 COW fork。原因是通用系统程序数量多、体积大，块设备与虚拟内存机制成熟，按需加载可节省内存并支持大于物理内存的程序。
- **ucore**：本实验阶段尚无真实文件系统与块设备层，程序数量少且固定，构建时嵌入最简单、确定、可复现，避免先实现块设备与分页器；代价是镜像体积随程序数量增长、无按需加载、无法运行未编入镜像的程序。

## 3. ebreak 复用方案与本仓库选择

- **ebreak 方案**：在 S 态主动执行 `ebreak` 触发断点异常，在异常处理中把该断点识别为 exec 并借用系统调用返回路径。缺点是需要给异常处理附加特殊语义，把断点复用为进程切换，栈与返回状态约定隐晦。
- **本仓库显式路径**：手工在内核栈构造 trapframe，直接设置 sp 并跳转 `__trapret`，复用 B 的 `RESTORE_ALL + sret`；语义清晰、不污染异常处理，也不依赖“任意 S 态断点即 exec”的隐式 ABI（`trap.c` 中明确声明无此约定）。


---

# 第二部分：B（2412933）系统调用、异常恢复与 COW 写缺页

# Lab5 B 部分：任务分解与提示词设计

## 一、任务范围与开发顺序

B 负责用户态系统调用、异常现场恢复、调度依赖迁移、COW 写缺页，以及双重 GDB 调试。开发按照“确定接口—完成基本调用链—实现 COW—独立验证—记录调试过程—整理交付”推进。

| 阶段 | 任务 | 主要产出 |
|---|---|---|
| 1 | 梳理职责与接口 | B 的修改范围、A/C 对接约定 |
| 2 | 迁移调度与上下文切换 | `cpu_idle()`、`proc_run()`、`schedule()`、`switch_to()` |
| 3 | 修正用户库系统调用 ABI | 用户库封装、参数和返回值约定 |
| 4 | 完成内核系统调用分发 | `syscall()`、九个 `sys_*()` 封装 |
| 5 | 完成异常入口与用户态恢复 | `exception_handler()`、Trap 保存恢复路径 |
| 6 | 完成让出 CPU 与终止进程 | `do_yield()`、`do_kill()`、时钟抢占衔接 |
| 7 | 实现 COW 写缺页 | 写故障处理、解除 COW 接口与失败清理 |
| 8 | 完成主机侧专项验证 | C 逻辑测试、汇编语义检查、安装保护检查 |
| 9 | 完成目标编译与 QEMU 独立验证 | 8 个目标编译单元、11 类运行检查点 |
| 10 | 完成双重 GDB 与 TCG 分析 | 调试步骤、现场截图、原始日志、源码说明 |
| 11 | 核对交付与协作边界 | 技术材料、接口文档、验证范围说明 |

协作边界：A 负责装载、退出等待和整份报告；C 负责进程复制、COW 共享映射、内存依赖及最终合并测试。B 提供自己的实现和验证材料。

## 二、分阶段规格与提示词

### 阶段 1：确定 B 的职责与接口

**任务规格**

- 以 Lab5 框架为基础，按函数迁移上一实验实现，保留新增字段和接口。
- 明确 B 可以修改的函数及其对 A/C 的依赖。
- 在实现 COW 前统一标记、引用计数责任、错误语义和调用边界。

**提示词**

```text
请先分析 Lab5 框架及已有 Lab3/4 实现，制定 B 部分的实现方案。

B 的任务包括：系统调用入口和分发、用户库系统调用封装、用户态与
内核态 Trap 返回、调度切换迁移、do_yield、do_kill、COW 写缺页和
双重 GDB 调试。

请输出：
1. 按函数列出的修改清单，以及每项对应的输入、输出和依赖。
2. A 首次进入用户态时，B 需要与其确认的 trapframe、入口、用户栈
   和状态寄存器约定。
3. COW 与 C 的接口约定：标记含义、原本只读页的区分、引用计数
   责任、写故障处理结果及用户内存写回路径。
4. 一份按依赖排序的实施与验证计划。

```

**验收条件**

修改清单能够逐项对应 B 的分工；A/C 的依赖有明确约定；新增接口的成功、失败和资源所有权语义清楚。

### 阶段 2：迁移调度与上下文切换

**任务规格**

- 迁移 `cpu_idle()`、`proc_run()`、`schedule()`、`switch_to()`。
- 核对 PCB 和上下文布局，正确切换当前进程、页表及内核执行现场。
- 保持调度过程中的中断状态和 `need_resched` 语义一致。

**提示词**

```text
请按 Lab5 当前结构迁移四个调度切换函数：cpu_idle、proc_run、
schedule、switch_to。

先对照 proc_struct、context、页表字段和 switch.S 中的偏移，确认
C 结构与汇编一致，再修改实现。

要求：
1. 正确遍历可运行进程；没有其他候选时按框架约定处理当前进程
   或 idle，不能遗漏链表回绕等边界。
2. 切换当前进程、地址空间和执行现场时，遵守中断保护要求，返回
   后恢复调用者原有的中断状态。
3. 核对 satp 所需的页表地址格式以及必要的 TLB 同步。
4. 保存恢复调用约定要求的上下文寄存器，不能把 context 与完整
   trapframe 混用。

```

**验收条件**

调度选择符合框架规则；进程和页表切换一致；上下文偏移正确；进入与离开调度函数时的中断状态符合约定。

### 阶段 3：修正用户库系统调用 ABI

**任务规格**

- 本实验以 `a0` 传递系统调用号、`a1`～`a5` 传递参数，返回值写回 `a0`。
- 按 RV64 寄存器宽度传递指针和整数，明确 `int` 返回值的转换。
- 排查固定读取不足数量的可变参数、存储宽度与 C 对象大小不匹配等问题。

**提示词**

```text
请检查并修正 user/libs/syscall.c 及相关声明中的系统调用封装。

本实验约定 a0 为调用号，a1～a5 为参数，执行 ecall 后从 a0 取得
返回值。请对照内核头文件核实所有编号和参数位置。

重点检查：
1. 可变参数实现是否会读取调用者没有提供的参数。
2. RV64 下指针与寄存器参数的宽度是否正确。
3. 是否存在用 8 字节 sd 写入 4 字节 int 对象的越界写入。
4. 内联汇编的输入输出约束是否正确描述 a0 的变化，其他寄存器
   以及内存副作用是否被编译器正确理解。

请优先采用参数数量明确、约束清楚的封装方式，补齐未使用参数，
保持对外 sys_* 接口与框架一致。解释修改如何避免未定义行为，
并给出可通过目标反汇编核对的要点。
```

**验收条件**

用户端与内核端约定一致；指针不截断；无越界读取和错误宽度写入；目标汇编中的调用号、参数与返回值处理符合设计。

### 阶段 4：实现内核系统调用分发

**任务规格**

- 实现 `syscall()` 及 `sys_exit()`、`sys_fork()`、`sys_wait()`、`sys_exec()`、`sys_yield()`、`sys_kill()`、`sys_getpid()`、`sys_putc()`、`sys_pgdir()`。
- 检查编号、取出参数、调用对应实现并回写返回值。
- 对需要校验或复制的用户指针，遵守当前工程的用户内存访问约定。

**提示词**

```text
请完成 kern/syscall/syscall.c 的系统调用分发及九个 sys_* 封装。

请先列出“调用号—用户参数—内核目标函数—返回语义”的对应表，
再实现分发表和各封装。

要求：
1. 从 current->tf 中按约定读取调用号和参数，结果写回 a0。
2. 在访问分发表之前检查编号范围，并检查对应表项是否存在。
3. 对非法编号使用框架约定的处理方式，避免数组越界或空指针调用。
4. fork、exec、exit、wait 的主体沿用 A/C 提供的接口，B 完成
   参数转发及属于封装层的检查。
5. 对字符串、缓冲区及输出指针，结合目标函数职责检查地址边界、
   长度溢出、跨页和访问权限，避免重复检查或遗漏。
6. 系统调用的参数截取和返回值扩展必须符合各接口的真实类型。

请将 ecall 返回地址的推进责任留在统一的异常入口，避免分发器
和异常处理器各自增加一次 epc。
```

**验收条件**

九个封装与声明一致；非法编号处理明确；参数和返回值准确；用户指针处理责任清楚；不会重复推进返回地址。

### 阶段 5：完成异常入口与现场恢复

**任务规格**

- 在 `exception_handler()` 中识别用户态 ECALL，推进 `epc` 后分发。
- 配套检查 `SAVE_ALL`、`RESTORE_ALL`、`__trapret` 及 `sscratch` 的使用。
- 支持用户态、内核态和嵌套 Trap；返回前衔接退出标志与重新调度。

**提示词**

```text
请完成 trap.c 与 trapentry.S 中属于 B 的异常处理和现场恢复逻辑。

先根据当前 SAVE_ALL 解释用户态与内核态进入 Trap 时的栈变化、
sscratch 含义和 trapframe 布局，再编写匹配的 RESTORE_ALL。

要求：
1. 用户态 ecall 进入系统调用路径，epc 恰好推进 4 字节。
2. 完整恢复通用寄存器、sepc、sstatus 和正确的 sp，并通过 sret
   返回对应特权级。
3. 返回用户态与返回内核态分别维护 sscratch；嵌套 Trap 不能把
   用户栈误当成内核栈，也不能破坏外层现场。
4. 正确保存和恢复 current->tf，使嵌套返回后仍指向外层现场。
5. 用户异常、内核异常、可处理的 COW 写缺页分别走清楚的分支；
   可重试的写缺页保留故障指令地址。
6. 在适当的用户态返回边界检查退出标志和 need_resched，遵守
   框架原有的中断与调度约定。

请用逐步状态表检查：U→S→U、S→S→S，以及内核处理用户请求
期间再次触发 Trap 的路径。
```

**验收条件**

栈和寄存器无丢失；`sscratch` 与返回状态匹配；嵌套现场正确；ECALL 跳过一次，COW 修复后重试原指令。

### 阶段 6：完成 yield、kill 和时钟抢占衔接

**任务规格**

- `do_yield()` 设置重新调度请求，与统一返回路径配合。
- `do_kill()` 按框架规则标记目标进程，并处理可中断等待。
- 时钟中断能够触发调度，使忙循环进程不会阻塞其他进程运行。

**提示词**

```text
请实现 do_yield、do_kill，并检查时钟中断与异常返回的调度衔接。

要求：
1. do_yield 按约定设置当前进程的 need_resched。
2. do_kill 校验 PID 和目标状态，遵守 idle/init 等受保护进程的
   规则，设置退出标志并按约定返回错误码。
3. 对处于可中断等待的目标执行必要唤醒；不能无条件唤醒所有
   睡眠进程，也不能直接释放仍可能执行的进程资源。
4. 重复 kill、目标不存在、目标已经处于退出流程等情况有明确行为。
5. 时钟中断按框架要求更新时间并提出重新调度请求，使用户态
   spin 忙循环后，其他进程仍有机会执行 kill。

请解释“标记目标需要退出—目标获得执行机会—退出清理”的责任
划分；退出清理由 A 的 do_exit 完成。
```

**验收条件**

让出 CPU 与时钟抢占有效；终止标记可被目标观察到；等待唤醒和保护规则正确；资源清理归属明确。

### 阶段 7：实现 COW 写缺页与解除 COW 接口

**任务规格**

- C 负责建立共享映射；B 依据约定处理合法 COW 写故障。
- 真正只读页不能通过 COW 获得写权限。
- 处理引用计数为 1、存在多个引用、内存不足和映射更新失败等分支。
- 用户内存写回和必要的内核访问路径遵守相同的 COW 语义。

**提示词**

```text
请基于与 C 约定的页表标记和引用计数规则，实现 B 的 COW 写缺页
处理与统一解除 COW 接口，并接入异常处理路径。

处理前检查：地址所属 VMA、原有写权限、PTE 是否存在、用户访问
权限以及 COW 标记。真正只读页和非法地址不能获得可写映射。

请分别实现：
1. 页面只有一个有效引用时，在满足框架并发约定的前提下恢复
   写权限、移除 COW 标记，并完成必要的 TLB 同步。
2. 页面仍被共享时，分配新页、复制原页内容，再更新当前地址
   空间的映射、权限和引用计数。
3. 分配或映射失败时释放本次新资源，保持原映射和原数据有效，
   按接口返回失败。

请解释 page_insert/page_remove 等现有辅助函数是否已管理引用
计数，避免重复增减。列明每条失败路径的资源所有权。

解除 COW 的辅助接口应支持 A/C 的用户内存写回路径。对跨页写入，
逐页核对权限和 COW；对内核访问用户页的故障，核对嵌套现场与
访问权限状态，不能把任意内核异常都当作 COW。

最后给出状态转换表：共享只读映射→写故障→独占可写映射，
并说明故障修复后为何应重试原来的 store。
```

**验收条件**

父子写入隔离；真正只读页被拒绝；单引用分支不做无用复制；引用计数无重复更新；失败不破坏原映射；跨页写回及嵌套返回正确。

### 阶段 8：设计主机侧专项验证

**任务规格**

- 独立验证 B 的 C 逻辑，明确使用模拟后端的范围。
- 对汇编检查布局与保存恢复语义，同时说明目标运行验证仍需单独完成。
- 安装脚本按 B 的范围修改，保留 A/C 区域和官方测试。

**提示词**

```text
请为 B 部分设计可独立运行的验证，尽量调用真实 B 源码，通过
模拟平台和内存后端隔离尚未合入的 A/C 实现。

覆盖：
1. 系统调用合法与非法编号、参数转发、返回值和指针边界。
2. 调度候选组合、链表回绕、当前线程、idle 以及中断状态。
3. yield/kill 的标志、保护规则和可中断等待唤醒。
4. COW 共享写、单引用、权限拒绝、跨页写入及分配失败回滚。
5. 用户态与内核态 Trap、嵌套现场、epc 变化和时钟调度。
6. 汇编布局、上下文保存恢复及不同返回状态的语义。

另请检查安装脚本的幂等性、备份完整性、已有改动冲突保护，
确认 A/C 的实现区域和官方评分文件不会被覆盖。

测试输出必须区分主机模拟检查、汇编语义检查和目标执行结果。
只记录实际执行产生的通过项与错误，不预写成功结论。
```

**验收条件**

测试触及真实 B 逻辑，断言验证行为及资源不变量；模拟边界清楚；安装保护有效；失败信息能定位到具体路径。

### 阶段 9：完成目标编译与独立 QEMU 运行

**任务规格**

- 使用真实 Lab5 头文件和 RISC-V 工具链编译 B 的目标单元。
- 用独立夹具提供测试用进程和内存后端，验证真实 B 代码。
- 完整 Lab5 的最终合并与评分仍由 C 负责。

**提示词**

```text
请为 B 部分准备目标编译检查和独立 QEMU 运行夹具。

编译检查覆盖以下 8 个目标单元：
kern/syscall/syscall.c、kern/trap/trap.c、kern/schedule/sched.c、
kern/process/proc.c、kern/mm/cow.c、kern/trap/trapentry.S、
kern/process/switch.S、user/libs/syscall.c。

运行夹具使用真实 B 源码，测试用 PCB、页表和后端放在独立目录，
明确标注其提供的 A/C 替代服务，保留现有 Lab5 工程。

请覆盖 11 类检查点：
1. S 态中断栈恢复；2. 上下文切换；3. 用户 ECALL ABI；
4. 共享页 COW 写；5. 单引用恢复写权限；
6. 内核写用户页时的嵌套 COW 故障；
7. 预先解除 COW 后的内核写入；8. 时钟抢占与 kill；
9. 真正只读页写入拒绝；10. 用户读取内核地址拒绝；
11. 内存不足时保持原映射。

脚本应设置超时、保留原始输出，并检查所有预期检查点及整体
退出状态。测试故意触发的异常需有对应的预期结果说明。
请分别报告编译检查和夹具运行结果，说明它们与完整 make grade
的验证范围有什么区别。
```

**验收条件**

目标单元可用真实工具链检查；夹具运行 B 实际实现；各检查点及失败状态可识别；日志可追溯；验证范围表述准确。

### 阶段 10：双重 GDB 与 QEMU/TCG 分析

**任务规格**

- 客体 GDB 观察用户程序与内核；宿主 GDB 调试 QEMU 自身。
- 跟踪一次 `SYS_putc` 从用户 ECALL、内核分发到 SRET 返回的完整过程。
- 结合实际 QEMU 源码解释指令翻译、异常处理及特权级变化。

**提示词**

```text
请设计一套可复现的双重 GDB 调试步骤，跟踪一次用户态 SYS_putc。

先检查 QEMU 版本、调试符号、源码路径及两套 GDB 的可用性。
客体 GDB 加载内核和用户程序符号；宿主 GDB 启动并调试 QEMU。
地址和断点以实际反汇编、符号及日志为准。

按以下 8 个节点记录，每个节点提前说明操作哪个窗口、执行什么
命令、何时暂停、截图需要包含哪些内容：
1. B 独立运行检查的整体结果。
2. 用户态 ecall 前的指令、PC、调用号和参数。
3. riscv_cpu_do_interrupt 的调用栈、异常编号和进入前特权级。
4. 异常处理后的特权级、sepc、scause、pc、stvec 和状态寄存器。
5. 内核 syscall 中收到的调用号、参数和推进后的 epc。
6. sret 前的返回值、用户栈、sepc 和 sstatus。
7. helper_sret 执行前后的特权级、状态变化及返回值。
8. 实际返回用户态后的 PC、sp、a0 与下一条指令。

结合实际源码分析 trans_ecall、trans_sret、riscv_cpu_do_interrupt、
helper_sret 及 TCG 执行循环，说明：
- ECALL 如何被翻译为异常触发逻辑，异常如何改变客体执行状态。
- SRET 的检查、状态更新及目标地址如何交回生成代码。
- C helper 与 code_gen_buffer 中的宿主代码是什么关系。
- 与此前地址翻译调试中的 TCG 基本块机制有什么联系。

命令尽量使用原生 GDB 功能，逐条执行；检查脚本路径和引号。
两侧分别保存日志，源码分析与实际版本对应。对无法观察到的
现象明确保留问题，不补写寄存器值或截图结论。
```

**验收条件**

调试节点连贯；两侧 GDB 的观察能相互对应；截图与日志保留关键上下文；QEMU 源码解释对应实际版本；TCG 解释能说明从指令到异常、再到返回执行的过程。

### 阶段 11：整理 B 的交付材料

**任务规格**

- 给 A 提供可用于报告的 B 技术材料，给 C 提供可合并代码和接口约定。
- 区分实现范围、实际验证结果和待合并验证内容。
- 本文承担任务规格与提示词设计说明。

**提示词**

```text
请根据 B 的代码、测试输出和调试材料，整理一份可交给 A/C 的
交付说明，并检查实现、说明、日志和截图是否相互一致。

给 A 的材料包括：
系统调用和异常返回流程、调度迁移说明、COW 写故障状态变化、
双重 GDB 与 TCG 分析、实际遇到的问题及修复、验证范围，
以及按任务整理的规格和提示词设计。

给 C 的材料包括：
按文件和函数列出的修改、COW 标记与接口、引用计数责任、
用户内存写回的接入要求、独立验证方法和合并注意事项。

检查要求：
1. 代码与接口文档中的类型、标记和错误语义一致。
2. 每条“已通过”结论都有对应的实际输出；模拟测试与真实
   目标运行分别说明。
3. 独立夹具的 A/C 替代后端有明确标识。
4. 完整报告由 A 负责，最终合并测试和正式评分由 C 负责。
5. 文档围绕技术任务组织，避免混入操作闲聊和无关信息。

请给出最终交付清单及尚需在合并版本上验证的接口问题。
```

**验收条件**

材料可供 A 写报告、C 合并实现；源码、接口和证据一致；验证边界和剩余协作事项明确。

## 三、提示词设计原则

1. **先确定约定，再修改实现。** 先核对 ABI、现场布局和 COW 资源责任，再分解具体代码任务。
2. **按调用链分步推进。** 从用户封装到内核分发、异常返回，再处理调度与写缺页。
3. **把失败路径写入规格。** 同时考虑非法编号、越界指针、真正只读页、内存不足和嵌套异常。
4. **让验收条件对应实际行为。** 用寄存器、权限、数据隔离和引用计数等结果检查实现。
5. **分层验证。** 主机逻辑、汇编语义、目标编译、QEMU 运行、双重 GDB 各自说明覆盖范围。
6. **保持协作边界明确。** B 完成自己的实现和材料，A/C 按约定对接；最终整组结论以合并版本的实际测试为准。


---

# 第三部分：C（2413646）进程复制与 COW 共享映射

# Lab5 用户进程实现 Prompt

## 一：恢复内核线程创建与首次调度

### [PROMPT]

在 `D:/OS-Lab/osprojects/lab5/code` 的 `kern/process/proc.c` 中恢复创建 `idle` 和 `init` 的内核线程路径。实现 `alloc_proc()`、`kernel_thread()`、`copy_thread()`、`do_fork()` 的内核线程路径和 `proc_init()`，并提供供调试器验证首次切换的 `init_main()` 入口。

先阅读实际源码，再修改文件。保留已有 `lab4`、`lab5` 和功能编号。自己补代码的位置把 `YOUR CODE` 替换为学号 `2413646`，仍留空的位置保留原占位。沿用 B 的进程切换与 Trap 恢复实现及其归属标记。

### [RELY]

- 对照 `../../lab4/code/kern/process/proc.c` 的内核线程启动流程，以 Lab5 的 `proc.h`、`entry.S`、`switch.S`、`trap.h` 和 `trapentry.S` 的接口为准。
- `bootstack` 是启动栈的低地址起点。`setup_kstack()` 和 `put_kstack()` 分配与释放普通线程的内核栈。`proc->pgdir` 保存根页表物理字节地址，内核线程沿用 `boot_pgdir_pa`。
- `set_links()` 将进程加入全局链表和父进程的子进程链，并递增 `nr_process`。`hash_proc()` 单独登记 PID 哈希，`wakeup_proc()` 将已准备好的进程设为 `PROC_RUNNABLE`。
- B 的 `switch_to()` 从 `context` 恢复 `sp` 和 `ra`，首次切换时返回到 `forkret()`。`forkrets()` 将 `sp` 设为传入的 `trapframe` 地址，`__trapret` 恢复寄存器并执行 `sret`。`kernel_thread_entry` 从 `s0` 取目标函数，从 `s1` 取参数。

### [GUARANTEE]

`proc_init()` 返回时，`current == idleproc`，`idleproc->pid == 0`、`idleproc->mm == NULL`、`idleproc->tf == NULL`。`initproc->pid == 1`，父进程为 `idleproc`，状态为 `PROC_RUNNABLE`，已具备独立内核栈和有效的首次运行现场。首次调度切换到 `init` 后，执行路径到达 `init_main()`。

成功创建时，调用者从 `do_fork()` 得到子 PID。失败时返回错误，释放已经取得的资源，进程表中没有失败创建留下的记录。

### [SPECIFICATION]

#### PCB 与启动进程

- `alloc_proc()` 分配并清零 PCB，设置 `PROC_UNINIT`、`pid = -1`、`pgdir = boot_pgdir_pa`，初始化两个链表节点。清零涵盖 Lab5 新增的退出、等待和亲属关系字段。
- `proc_init()` 初始化全局链表及各哈希桶。`idle` 复用 `bootstack`，计入进程数并作为调度器的后备进程。设 `current = idleproc`、`idleproc->need_resched = 1`，再经 `kernel_thread()` 创建 `init`，通过返回的 PID 查得 PCB。传给现有 `set_proc_name()` 的缓冲区须能安全读取 `PROC_NAME_LEN` 字节。

#### 构造两份首次运行现场

- `kernel_thread()` 用局部 `trapframe` 放入 `s0 = fn`、`s1 = arg`、`epc = kernel_thread_entry`，置 `SPP`、`SPIE`，清 `SIE`，再经 `do_fork(clone_flags | CLONE_VM, 0, &tf)` 创建线程。
- `copy_thread()` 把整个 `trapframe` 值复制到子进程内核栈顶以下，预置子现场的 `a0 = 0`。`context.sp` 指向这份现场的低地址边界，`context.ra` 指向 `forkret`。
- `tf->gpr.sp` 是 Trap 返回后生效的 `sp`。`SPP = 1` 时使用子进程自己的内核栈顶，`SPP = 0` 时按约定使用传入的用户栈指针。本次调用范围限于内核线程路径。

#### 创建、登记与失败清理

- `do_fork()` 本步处理 `current->mm == NULL` 且恢复到 S 态的创建请求，其他请求返回 `-E_INVAL`。按顺序准备 PCB、父进程指针、内核栈和运行现场。
- 关本地中断后检查 `MAX_PROCESS`，再分配 PID、登记哈希和进程关系并唤醒。数量达到上限时返回 `-E_NO_FREE_PROC`，分配失败时返回 `-E_NO_MEM`。失败路径按实际取得的资源逆序清理。

#### 验证

使用现有 RISC-V 工具链单独编译 `kern/process/proc.c` 并检查改动范围。运行验收以 `tools/test_lab5.c` 的 `Process Create` 检查和 `init_main` 入口断点为准。命中断点时，`current` 应为 `initproc`，`sp` 应位于其内核栈内。分别记录编译和运行结果。

## 二：补齐物理页分配与页表操作

### [PROMPT]

在 Lab5 的 `code/kern/mm/default_pmm.c` 和 `code/kern/mm/pmm.c` 中补齐 `page_init()`、First-Fit 分配与回收、`page_insert()`、`page_remove()` 和 `print_pgdir()`。沿用现有启动流程、B 的 `sys_pgdir()` 及框架自检，保留实验编号并在自己补写的位置标注 `2413646`。

### [RELY]

- 参考 Lab2 `default_pmm.c` 的 First-Fit、Lab4 `pmm.c` 的物理内存初始化和映射操作。以 Lab5 的 `memlayout.h`、`pmm.h`、`mmu.h`、`dtb.h` 和启动页表为准。
- `pmm_init()` 先初始化 `default_pmm_manager`，再通过 `page_init()` 把可用页交给它。`alloc_pages(n)` 返回连续物理页中的第一个 `Page` 描述符。空闲块用块首页的 `property` 记录页数，`nr_free` 记录总空闲页数。Lab5 的 `default_pmm.h` 将 `free_area` 声明为 `extern`，在 `default_pmm.c` 提供对应定义。
- `get_pte()` 可以创建下级页表，`page_ref_inc()` 和 `page_ref_dec()` 维护物理页引用，`tlb_invalidate()` 清理地址转换缓存。`current->pgdir` 保存根页表的物理字节地址。

### [GUARANTEE]

分配器能提供连续物理页，分配后可拆分剩余块，释放后能合并相邻块。建立和移除映射时，PTE 和数据页引用保持一致。`print_pgdir()` 只读当前进程的页表，输出有效映射的虚拟地址范围和权限。

### [SPECIFICATION]

#### 物理页初始化与分配

- `page_init()` 读取设备树的 RAM 起点和大小，校验范围与加法溢出。将物理上限限制在 `KERNTOP - PHYSICAL_MEMORY_OFFSET`，在内核 `end` 后安排并初始化 `Page` 描述符，将描述符之后剩余的完整页登记为空闲。
- First-Fit 按物理地址顺序查找第一个足够大的块。分配时移走块首页并在原位置挂回余块。释放时按地址插回一次，再检查左右邻块是否物理相邻并合并。保持 Lab5 原有 `basic_check()` 和 `default_check()`，将它们通过 `default_pmm_manager` 接入现有自检。

#### 页表修改与打印

- `page_insert()` 建立有效 PTE。已有映射指向同一物理页时只更新权限。替换成其他页时减少旧页引用并增加新页引用。如果 `get_pte()` 在分配第二级所需的页表时失败，撤销本次新建的空表并返回 `-E_NO_MEM`，原先存在的映射和页表保持有效。
- `page_remove()` 通过 `get_pte(..., 0)` 查找并移除映射。单页移除和 `unmap_range()` 共用的 `page_remove_pte()` 先清除 PTE，再同步 TLB，最后在引用归零时返还物理页。
- `print_pgdir()` 从 `current->pgdir` 遍历 Sv39 页表。跳过无效项，下钻到有效的下一级页表，到叶子时打印地址区间与 `U/R/W/X` 权限。支持根表中的 1 GiB 叶子和高半区地址，并用闭区间显示末地址。

#### 验证

用现有 RISC-V 工具链单独编译两个源文件。运行验收用 `check_alloc_page()` 和 `check_pgdir()` 核对空闲块合并、映射替换后的引用计数和回收后的空闲页数，用 `pgdir` 用例核对实际地址范围和权限。

## 三：进程退出、等待与回收

### [PROMPT]

在 `code/kern/process/proc.c` 实现 `do_exit()`、`do_wait()`，在 `code/kern/mm/pmm.c` 修正 `exit_range()` 释放上级页表的判断。沿用 B 的系统调用、调度和 `do_kill()` 接口。自己补写的位置标注 `2413646`。

### [RELY]

- `proc->pgdir` 是根页表的物理地址。`lsatp()` 写入 `satp`，`flush_tlb()` 刷新地址转换缓存。`mm_count` 记录持有同一个 `mm` 的进程数。
- `exit_mmap()` 先按 VMA 清除所有用户映射，再按 VMA 回收空的下级页表。根页表通过 `put_pgdir()` 释放，最后由 `mm_destroy()` 释放 VMA 描述符和 `mm`。
- `waitpid()` 用正 PID 选择直接子进程，`wait()` 调用 `do_wait(0, NULL)` 等待任意直接子进程。`cptr` 指向最新的子进程，`optr` 朝较早的兄弟进程走，`yptr` 指向反方向。
- `wakeup_proc()` 将睡眠进程改回 `PROC_RUNNABLE` 并清零 `wait_state`。`WT_CHILD` 含 `WT_INTERRUPTED`，所以 B 的 `do_kill()` 能唤醒等子进程的目标。

### [GUARANTEE]

普通进程调用 `do_exit()` 后完成用户地址空间的引用交接，记录退出码，成为僵尸并切走。其子进程由 `initproc` 接管。父进程一次成功的等待回收一个符合条件的僵尸进程，可选写回退出码，并返回 `0`。

### [SPECIFICATION]

#### `do_exit()`

- 保护 `idleproc` 和 `initproc`，错误地尝试退出这两个进程时报告内核错误。正常退出关闭本地中断，切回 `boot_pgdir_pa` 并刷新 TLB，再解除当前进程的 `mm` 引用。引用计数归零时依次调用 `exit_mmap()`、`put_pgdir()`、`mm_destroy()`。
- 写入 `exit_code`，设置 `PROC_ZOMBIE`，唤醒因 `WT_CHILD` 睡眠的父进程。在同一临界区把自己的所有子进程接到 `initproc`，维护 `parent`、`cptr`、`optr`、`yptr`，保留这些进程的哈希、全局链表和总数。转交了僵尸子进程且 `initproc` 正在等子进程时，唤醒它。最后调用 `schedule()`，退出路径不得返回。

#### `do_wait()`

- `pid > 0` 时只接受指定 PID 的直接子进程，`pid == 0` 时沿子进程链选择任意僵尸子进程。PID 为负，或找不到符合条件的子进程时返回 `-E_BAD_PROC`。
- 检查和设置 `PROC_SLEEPING`、`WT_CHILD` 在关本地中断的临界区完成。仍有匹配子进程但它们都没退出时，设为睡眠后调用 `schedule()`。被唤醒后重新查找。检查到 `PF_EXITING` 时通过 `do_exit(-E_KILLED)` 退出。
- 给出 `code_store` 时使用 `copy_to_user()` 写回退出码。写回失败返回 `-E_INVAL`，保留僵尸。成功写回或无需写回时，用 `unhash_proc()`、`remove_links()` 摘掉僵尸，再释放子进程的内核栈和 PCB。

#### `exit_range()`

对给定范围所及的空末级页表执行回收。决定是否释放上一级页表前，检查该页表的**全部**子项，只有全都无效才释放。一个范围之外仍有有效子表时保持上级页表，供后续范围继续回收。

#### 验证

单独交叉编译 `proc.c`、`pmm.c`。运行验收用 `exit.c` 检查退出码回写、二次等待失败和空闲页数恢复，用睡眠时被终止的场景检查 `PF_EXITING` 和孤儿接管，用两个落在同一上级页表的不同末级页表范围检查分段回收。

## 四：装载 ELF 并启动第一个用户进程

### [PROMPT]

在 `code/kern/process/proc.c` 中实现 `init_main()`、`user_main()`、`kernel_execve()`、`do_execve()` 和 `load_icode()`。在 `kern/process/entry.S` 补充首次进入用户态所需的现场交接入口。沿用 B 的系统调用入口和 `__trapret`，修改处标注 `2413646`。

### [RELY]

- 用户程序按 `tools/user.ld` 链接成独立的 RISC-V ELF，Makefile 将其嵌入内核。`KERNEL_EXECVE()` 用于启动默认程序，`KERNEL_EXECVE2()` 接收构建时指定的 `TEST`、`TESTSTART`、`TESTSIZE`。
- `setup_pgdir()` 保留内核映射。`mm_map()` 登记虚拟区间和权限。`pgdir_alloc_page()` 取得并映射物理页，通过 `page2kva()` 初始化页内容。
- `RESTORE_ALL` 从内核栈上的 `trapframe` 恢复 `epc`、`status` 和通用寄存器。返回 U 态时将 `frame + sizeof(struct trapframe)` 写入 `sscratch`，供下一次用户 Trap 切回内核栈。

### [GUARANTEE]

`init_main()` 能创建并等待运行所选 ELF 的子进程。装载成功后，子进程保持原 PID，从 ELF 指定入口在 U 态开始执行。装载失败时清理新建的地址空间，原有进程映像仍可使用。

### [SPECIFICATION]

#### 构造新地址空间

- 检查 ELF64 小端 RISC-V 可执行文件头、程序头表、装载段文件边界和虚拟地址范围。入口须落在有效可执行段内。拒绝互相覆盖的装载页和占用用户栈的段。
- 按 `PT_LOAD` 的权限建立 VMA 和 PTE。将 `p_filesz` 字节从 `p_offset` 复制到 `p_va`，清零 `p_memsz` 内的其余字节。按现有用户栈布局分配可用栈页，保留最低保护页。
- 用户来源的名称与 ELF 在旧页表仍有效时完成读取。新地址空间完整建立后才解除旧地址空间引用，安装新页表和进程名。失败时回收已经建立的映射、页表和 `mm`。

#### 恢复用户现场

- 用户 `exec` 修改当前 Trap 的现场。内核启动路径则先构造一份临时现场，再由不返回的汇编入口把它移到规范内核栈顶下方，并进入已有的 `forkrets` / `__trapret`。交接过程不能依赖可能被新现场覆盖的 C 栈帧。
- 用户现场设置 `epc = e_entry`、`gpr.sp = USTACKTOP`、`SPP = 0`、`SPIE = 1`、`SIE = 0`，保留框架使用的 `SUM`。`init_main()` 在子进程回收后核对空闲页数和进程表。

#### 验证

构建内核与独立的 `hello`、`testbss` 用户 ELF。在 QEMU 中验证 `hello pass.`，并检查 `testbss` 中未初始化数组的清零和越界访问处理。可在 `__lab5_sret` 观察 `sepc`、`sstatus.SPP` 与 `sp`，确认它们与当前 ELF 入口和用户栈一致。

## 五：复制用户进程

### [PROMPT]

在 `code/kern/process/proc.c`、`code/kern/mm/vmm.c` 和 `code/kern/mm/pmm.c` 中实现 `copy_mm()`、`dup_mmap()`、`copy_range()`，并将地址空间复制接入 `do_fork()`。普通用户 `fork()` 创建独立的用户地址空间。沿用 B 的系统调用入口、调度和 Trap 恢复，补写处标注 `2413646`。

### [RELY]

- `sys_fork()` 把父进程的 `trapframe` 和用户 `sp` 交给 `do_fork()`。调用分发前，`epc` 已前移到 `ecall` 的下一条指令。`copy_thread()` 将子进程的 `a0` 置零，父进程的系统调用分发把子 PID 写回父进程自己的 `a0`。
- `mm_create()` 建立空地址空间，`setup_pgdir()` 保留共享的内核映射。`vma_create()` 和 `insert_vma_struct()` 登记子 VMA，`page_insert()` 建立叶子映射并增加物理页引用。
- `exit_mmap()` 按子 VMA 回收已挂入的用户映射和下级页表，`put_pgdir()` 及 `mm_destroy()` 回收根页表和 VMA 元数据。

### [GUARANTEE]

普通用户 `fork()` 成功时，父进程得到子 PID，子进程从同一条用户指令继续并得到 `0`。两者的用户虚拟范围、权限和初始内容一致，物理页及后续写入相互独立。失败时回收已经取得的子进程资源，父进程地址空间保持可用。

### [SPECIFICATION]

- `copy_mm()` 处理三种情况。父进程没有用户地址空间时沿用内核根页表。设置 `CLONE_VM` 时复用父进程的 `mm` 并增加引用。普通 `fork()` 创建独立的 `mm` 和页表，复制成功后再绑定到子进程。
- `dup_mmap()` 保留各 VMA 的区间和权限。先登记子 VMA，再调用 `copy_range(..., false)`，使回收路径能覆盖部分复制成功的范围。
- `copy_range()` 对有效用户映射分配新物理页，用 `page2kva()` 复制整页内容，再按同一虚拟地址和原权限插入子页表。未映射地址继续保留为空。插入失败时释放刚分配但未登记的物理页，将已建映射交给地址空间清理路径。
- `do_fork()` 依次准备 PCB、内核栈、地址空间和子现场。完成后在关本地中断的临界区登记 PID、全局链表和亲属关系并唤醒。失败时逆序清理子进程现有资源。

#### 内存验收前归还 SLOB 空闲整页

- 在 `kmalloc.c` 实现、在 `kmalloc.h` 声明 `kmalloc_trim()`。关本地中断遍历 SLOB 空闲链表，以页边界取出空闲块内部的完整页。先把对应范围从链表摘除，保留仍能分配的首尾片段，再调用 `free_pages()` 归还完整页。扫描结束后，分配游标须指向链表中仍有效的节点。
- 在 `init_main()` 记录空闲页基线前和检查回收结果前各调用一次 `kmalloc_trim()`，保留现有空闲页数和进程数断言。小对象的常规分配与释放沿用原路径。

#### 验证

用 RISC-V 工具链构建后，在 QEMU 运行 `forktest` 和 `exit`，检查 32 个子进程的创建和回收、退出码回写及空闲页数。`forktest` 同一次运行应输出 `forktest pass.` 和 `init check memory pass.`。对照父子页表中同一用户栈地址的 PTE，确认虚拟地址和权限一致、物理页不同。

## 六：接入用户进程的写时复制

### [PROMPT]

在 `code/kern/mm/pmm.c` 与 `code/kern/mm/vmm.c` 接通 `fork()` 的 COW 映射和内核写前准备。沿用 B 的 `PTE_COW`、`cow_resolve_write()`、`cow_prepare_write()` 与 Trap 完成路径。新增独立用户用例 `cowtest.c`，补写处标注 `2413646`。

### [RELY]

- 普通 `fork()` 为子进程建立独立 `mm` 和页表。现有单 hart 创建路径关本地中断，直到登记并唤醒子进程。`page_insert()` 为新映射增加物理页引用，`exit_mmap()` 撤销注册过的子 VMA 范围内的映射。
- B 使用 Sv39 的 `PTE_COW` 表示原来可写但暂时禁止直接写的映射。`cow_resolve_write()` 在共享时复制物理页，只有一个引用时直接恢复写权限。处理成功后重试原存储指令。
- `do_wait()` 使用 `copy_to_user()` 写回退出码。`cow_prepare_write()` 可以在 `memcpy()` 前准备整个缓冲区，失败时还没有写入目标字节。

### [GUARANTEE]

普通 `fork()` 成功时共享已有物理页。原本可写的映射在父子两边都呈只读 COW，真正只读的页保持原权限。父子后续写入隔离，引用计数与实际映射对应。部分共享映射创建失败时，清理子进程后父进程的页表和权限保持原样。

### [SPECIFICATION]

- `copy_range(..., true)` 将有效用户页映射到子页表，复用原物理页。可写页和已标记 COW 的页在子页表中设置 `PTE_COW` 并清除 `PTE_W`。空洞维持未映射状态，真正只读的页保持只读。`copy_range(..., false)` 仍建立私有页。
- `dup_mmap()` 先登记各子 VMA 并建齐子映射。任一步失败，交由原有新地址空间回收路径清理。成功后再收紧父页表中对应的可写映射，同时保留 `VM_WRITE`，并在离开创建临界区前刷新本地 TLB。
- `copy_to_user()` 对用户地址空间先调用 `cow_prepare_write()`，成功才写入。传入 `mm == NULL` 时沿用内核地址校验语义。

#### 验证

在 QEMU 运行 `cowtest`、`exit` 和 `forktest`。用 GDB 核对共享时的物理页和标记、用户写后的分离、内核回写退出码时的准备路径，以及单引用原地恢复写权限。只读页的防御性回归需确认共享前后均保持只读。记录实际用例和状态转换。
