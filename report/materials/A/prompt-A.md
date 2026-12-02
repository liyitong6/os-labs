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
