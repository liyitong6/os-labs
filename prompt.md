# Lab6 提示词汇总（A / B / C）

本文件整合 `materials/` 下三位成员的提示词，内容保持原文，仅按成员分节。

## 目录

- A 部分（学号 2413524）：Round Robin 时间片轮转调度模块
- B 部分（学号 2412933）：RR 调度与进程管理衔接
- C 部分（学号 2413646）：前序依赖、调度框架、Stride 实现

---

# A 部分（2413524）：Round Robin 时间片轮转调度模块

[PROMPT]
**任务**：修改文件 `kern/schedule/default_sched.c`，实现完整的时间片轮转调度模块，并定义 `default_sched_class` 将该模块接入通用调度框架。该模块负责运行队列初始化、进程入队与出队、选择下一进程、时钟节拍处理五项操作。

**操作要求**：你必须在项目中修改实际文件，而不是仅展示代码片段。保留文件中的现有代码与头文件引用，只在 `//lab6 function2` 标记位置补全实现，不要删除既有逻辑。不得修改 `sched.c`、`sched.h`、`proc.h` 等其他文件，不得改变公开接口。

**输出要求**：直接进行文件操作，使用下面 [RELY]、[GUARANTEE]、[SPECIFICATION] 部分的信息，以工程真实代码为准，不要引入无关功能，不要实现优先级或 Stride 相关逻辑。

[RELY]
// 相关宏（sched.h）
#define MAX_TIME_SLICE 5

// 调度类接口（sched.h）：本模块需要实例化该结构体
struct sched_class {
    const char *name;
    void (*init)(struct run_queue *rq);
    void (*enqueue)(struct run_queue *rq, struct proc_struct *proc);
    void (*dequeue)(struct run_queue *rq, struct proc_struct *proc);
    struct proc_struct *(*pick_next)(struct run_queue *rq);
    void (*proc_tick)(struct run_queue *rq, struct proc_struct *proc);
};

// 运行队列（sched.h）
struct run_queue {
    list_entry_t run_list;      // 组织可运行进程的双向链表头
    unsigned int proc_num;      // 队列中的进程数量
    int max_time_slice;         // 最大时间片
    skew_heap_entry_t *lab6_run_pool; // Stride 使用，RR 不操作
};

// 进程控制块中与本模块相关的字段（proc.h）
// struct proc_struct {
//     enum proc_state state;
//     volatile bool need_resched; // 需要重新调度的标记
//     struct run_queue *rq;       // 所属运行队列，不在任何队列时为 NULL
//     list_entry_t run_link;      // 挂入 run_list 的链表节点
//     int time_slice;             // 剩余时间片
//     ...
// };

// 可用的链表操作（list.h）
list_init(le); list_add_before(head, le); list_del_init(le);
list_next(le); list_empty(le);

// 进程转换宏（proc.h）
le2proc(le, member)

// 其他
assert(expr);  // 断言
// 框架保证：idleproc 不会被 enqueue（sched.c 中 sched_class_enqueue 已排除 idleproc）

[GUARANTEE]
必须实现的接口（均为文件内 static 函数）：
```c
static void RR_init(struct run_queue *rq);
static void RR_enqueue(struct run_queue *rq, struct proc_struct *proc);
static void RR_dequeue(struct run_queue *rq, struct proc_struct *proc);
static struct proc_struct *RR_pick_next(struct run_queue *rq);
static void RR_proc_tick(struct run_queue *rq, struct proc_struct *proc);
```

必须定义的调度类实例：
```c
struct sched_class default_sched_class;
```

你可以根据需要添加 static 辅助函数和模块内部宏，但不得新增对外接口、不得引入锁。

[SPECIFICATION]

## RR_init
**Pre-Condition**：`rq` 是框架提供的有效运行队列，在系统初始化阶段被调用一次。

**Post-Condition**：`run_list` 是一个空链表；`proc_num` 为 0；`max_time_slice` 为正，若调用前其值非正，则设置为 `MAX_TIME_SLICE`。

## RR_enqueue
**Pre-Condition**：`proc` 当前不属于任何运行队列（`rq` 为 NULL、`run_link` 为空节点）；调用在关中断的临界区中进行。

**Post-Condition**：进程通过 `run_link` 挂到 `run_list` 的队尾；`proc->rq` 指向该队列；`proc_num` 增加 1。

**Case 1**：进程剩余时间片为正且不超过 `max_time_slice`，保持原时间片不变并入队。

**Case 2**：进程时间片小于等于 0，或大于 `max_time_slice`，先将其重置为 `max_time_slice` 再入队。

**Requirements**：不得把进程插入到队列其他位置；入队前后 `run_link`、`rq`、`proc_num` 三者状态必须一致。

## RR_dequeue
**Pre-Condition**：`proc` 属于 `rq`，`run_link` 非空，且 `proc_num` 大于 0。

**Post-Condition**：`run_link` 从链表移除并重新初始化为空节点；`proc->rq` 为 NULL；`proc_num` 减少 1。进程的其他字段（含 `time_slice`、`need_resched`）不在本函数中修改。

## RR_pick_next
**Pre-Condition**：`rq` 有效。

**Post-Condition**：不改变队列任何状态。

**Case 1**：队列为空，返回 NULL。

**Case 2**：队列非空，返回队首节点对应的进程（由 `le2proc` 经 `run_link` 转换得到），但不将其出队。

## RR_proc_tick
**Pre-Condition**：`proc` 是当前正在运行的进程；每次时钟中断由框架经 `sched_class_proc_tick` 调用一次。

**Post-Condition**：仅修改 `proc` 的 `time_slice` 与 `need_resched`，不操作运行队列。

**Case 1**：`time_slice` 大于 0，将其减 1；若减后仍大于 0，`need_resched` 保持不变。

**Case 2**：`time_slice` 减到 0（或调用时已为 0），将 `need_resched` 置 1，且时间片不继续变为负数。

**Requirements**：本函数只负责消耗时间片与标记，是否立即重新调度由通用框架在返回路径上决定，函数内不得直接调用 `schedule()`。

## default_sched_class
**Post-Condition**：实例的 `name` 为 `"RR_scheduler"`，五个函数指针分别指向上述五个 RR 接口，使框架在 `sched_init()` 中选中后即可通过统一接口驱动 RR 调度。

**Requirements（整体）**：
- 所有队列操作依赖调用方保证的单 hart 临界区，模块内不新增任何锁。
- 所有进程等权，不读取也不修改 `lab6_priority`、`lab6_stride`、`lab6_run_pool`。
- 空队列、重复入队、时间片无效或耗尽等情况均须有确定行为，可通过断言阻止非法调用。

---

# B 部分（2412933）：RR 调度与进程管理衔接

[PROMPT]

我负责 riscv64-ucore Lab6 的 B 部分，包括 Round Robin（RR）调度、`do_yield()`、`cpu_idle()` 和合并后的整机验收。开发环境为 WSL2 Ubuntu 22.04，使用 RISC-V 交叉编译器和 QEMU。以下文件路径均相对于 `code/`。

请先读取工程中的 `kern/schedule/default_sched.c`、`kern/process/proc.c` 及相关调度接口，再按以下规格检查实现。若有缺失或不符合规格的地方，直接修改工程文件：

- 在 `kern/schedule/default_sched.c` 的 `//lab6 function2` 标记处完成 RR 的五个接口，并注册 `default_sched_class`。
- 在 `kern/process/proc.c` 中检查 `do_yield()` 和 `cpu_idle()`，需要时只修复这两个函数。
- 保留 Lab6 标记、已填写的学号、已有头文件和公开接口。时钟中断、公共调度框架和 Stride 相关代码作为检查上下文。如果发现这些模块的问题，给出文件、位置和判断依据，交给对应负责人。

[RELY]

- `struct run_queue` 中与 RR 有关的字段是 `run_list`、`proc_num` 和 `max_time_slice`。时间片上限以工程中 `rq->max_time_slice` 和 `MAX_TIME_SLICE` 的实际定义为准。
- `struct proc_struct` 中与本任务有关的字段是 `rq`、`run_link`、`time_slice` 和 `need_resched`。
- 使用工程现有的 `list_init`、`list_add_before`、`list_del_init`、`list_next`、`list_empty` 和 `le2proc` 操作链表和取得进程。
- 通用调度框架负责调用调度类接口，并负责实际的进程切换。RR 队列操作依赖调用方提供的临界区。按 `sched.c` 中已有的包装逻辑核对 `idleproc` 的处理。
- 当前合并版默认运行 Stride。`priority` 的批次数用于观察 Stride 的 CPU 份额，RR 则有独立的评分测试。

[GUARANTEE]

在 `default_sched.c` 实现以下接口，签名以工程为准：

```c
static void RR_init(struct run_queue *rq);
static void RR_enqueue(struct run_queue *rq, struct proc_struct *proc);
static void RR_dequeue(struct run_queue *rq, struct proc_struct *proc);
static struct proc_struct *RR_pick_next(struct run_queue *rq);
static void RR_proc_tick(struct run_queue *rq, struct proc_struct *proc);
```

定义 `default_sched_class`，名称为 `"RR_scheduler"`，五个函数指针分别绑定到对应的 RR 接口。RR 按队列顺序调度等权进程，保持 Stride 专用字段原状。

在 `proc.c` 中保持 `do_yield()` 和 `cpu_idle()` 的原有公开接口。完成后给出修改范围、验证命令、实际结果及仍待验证的项目。

[SPECIFICATION]

## RR_init

- 调用时，`rq` 是有效的运行队列。
- 初始化 `run_list` 为空链表、`proc_num` 为 0。保留合法的时间片上限，非正值按工程的 `MAX_TIME_SLICE` 设定。

## RR_enqueue

- 正常调用时，进程尚未挂入运行队列。
- 将 `proc->run_link` 插到队尾，令 `proc->rq` 指向当前队列，并将 `proc_num` 加 1。
- 时间片处于 `1` 到 `max_time_slice` 之间时保留剩余量。时间片耗尽、为负或超过上限时，重置为 `max_time_slice`。
- 对重复入队，沿用工程的断言或防御性检查，确保链表、队列归属和计数一致。

## RR_dequeue

- 正常调用时，进程属于该队列，链表节点已挂入，队列计数大于 0。
- 移除并初始化 `run_link`，将 `proc->rq` 清为 `NULL`，将 `proc_num` 减 1。保留进程的时间片和重新调度标记。
- 对错误队列的出队请求，按工程约定拒绝，并保持队列状态一致。

## RR_pick_next

- 队列为空时返回 `NULL`。
- 队列非空时返回 `run_list` 队首节点对应的进程。选取过程保持队列状态，实际出队由 `RR_dequeue()` 完成。

## RR_proc_tick

- 当前进程剩余时间片大于 0 时减 1。扣减后仍有剩余，保持原来的 `need_resched`。
- 时间片降到 0 或调用时已耗尽时，将 `need_resched` 置 1。时间片为 0 时保持为 0。
- 本函数负责记账和设置标记。通用调度框架根据该标记在合适的时机调用 `schedule()`。

## do_yield 和 cpu_idle

- `do_yield()` 将 `current->need_resched` 置 1，返回 0。主动让出后的切换由公共调度路径完成。
- `cpu_idle()` 保持空闲循环。当 `current->need_resched` 为真时调用 `schedule()`，让就绪进程获得 CPU。

## 验证与交付

1. 核对空队列、队列计数、三个进程按入队顺序轮转、重复入队、错误出队、时间片耗尽和主动让出。每项记录输入、预期行为和观察结果。
2. 在 `code/` 下先对 B 部分进行交叉编译，再对整组合并版评分：

   ```bash
   make obj/kern/schedule/default_sched.o obj/kern/process/proc.o
   make grade QEMU=/opt/qemu/bin/qemu-system-riscv64
   ```

3. 区分评分中的 `RR Scheduler: OK` 与 QEMU 实际启动的调度类。若单独验证 RR 整机轮转，确认启动日志为 `sched class: RR_scheduler`。
4. 遇到故障时记录原始报错、定位依据、修改位置和复测结果。根据实际执行情况写测试结果，待运行的项目标为待验证。

最后用 P1、P2 两个可运行进程说明一次轮转。P1 的时间片耗尽时，解释 `RR_proc_tick()` 如何设置 `need_resched`，仍可运行的 P1 如何回到队尾，以及队首 P2 如何被选中并切换执行。

---

# C 部分（2413646）：前序依赖、调度框架、Stride 实现

## 1．调度主线所需的 Lab 2–5 依赖

### [PROMPT]

在 `lab6/code` 补齐启动、创建并切换到 `init`、加载首个用户程序和处理其 Trap 所依赖的前序实验代码。对照 `lab2/code` 与 `lab5-submit/code` 的实现，以 Lab 6 的头文件、汇编布局和已有调用为准。保留队友代码与归属标记，对本次新增代码保留实验编号并标注 `2413646`。

### [RELY]

- `kern_init()` 先初始化物理内存和虚拟内存，再调用 `sched_init()`、`proc_init()`，最后开启定时器并进入 `cpu_idle()`。
- `kernel_thread()` 通过 `do_fork()` 创建内核线程。已有 `setup_kstack()`、`setup_pgdir()`、`set_links()`、`hash_proc()` 和 `wakeup_proc()` 可复用。
- `switch_to()` 和 `trapentry.S` 分别遵循 `struct context` 和 `struct trapframe` 的布局。`proc->pgdir` 保存物理字节地址。当前用户 ELF 装载器会直接分配和映射页面。
- Lab 6 的系统调用表包含 `SYS_gettime` 和 `SYS_lab6_set_priority`。用户程序通过 `a0` 传调用号、通过 `a1` 至 `a5` 传参数。

### [GUARANTEE]

物理页分配和页表自检通过，`proc_init()` 能将已准备好首次运行现场的 `init` 交给调度器。创建失败能够回收此前申请的资源。用户程序的普通系统调用可返回，非法用户异常可收尾，内核异常可诊断。

### [SPECIFICATION]

- 在 `default_pmm.c` 恢复 Lab 2 First-Fit 和 `default_pmm_manager`，保留框架自检。在 `pmm.c` 恢复 `page_init()`、`page_remove()`、`page_insert()` 和页表打印，使用 DTB 提供的内存范围并保留页引用计数与 TLB 更新。
- 恢复 `proc_run()`、`switch_to()`、`copy_thread()` 和 `do_fork()`。子进程在内核栈、地址空间和首次运行现场全部就绪后登记并唤醒。`CLONE_VM` 共用地址空间，普通用户态 fork 由 `copy_mm()`、`dup_mmap()`、`copy_range()` 逐页复制用户映射，并回收失败时已创建的映射。沿用 Lab 6 的 SLOB 分配器和现有 ELF 装载流程。
- 补回 Trap 汇编入口、寄存器恢复和 S/U 两种返回路径。恢复 `exception_handler()` 和 syscall 分发，以及用户 syscall 所需的 `do_kill()`。用户 ECALL 将返回 PC 前移 4 字节，非法用户异常结束当前进程，非法内核异常打印现场并报错。
- 根据首次编译结果，`default_pmm.c` 中的 `free_area` 定义采用 `default_pmm.h` 声明的外部链接。清理恢复后的 syscall 表缩进，重跑内核构建。
- 构建用户程序时缺少 `ulib.h`。从 `lab5-submit/code/user/libs` 恢复 `ulib.c`、`ulib.h`、`syscall.c`、`syscall.h` 和 `umain.c`，沿用现有的启动汇编、输出库和用户程序。验证这些文件可按当前系统调用 ABI 编译、链接，并能让用户 `main()` 返回到 `exit()`。

## 2．调度框架补全与 RR 接入

### [PROMPT]

在 `kern/process/proc.c`、`kern/trap/trap.c` 和 `kern/schedule/sched.c` 补齐 Lab 6 调度框架，使启动、进程唤醒和定时器节拍能驱动已有 RR 调度类。

### [RELY]

- `sched_init()` 已选择 `default_sched_class`。队友的 RR 实现已提供 `RR_init()`、`RR_enqueue()`、`RR_dequeue()`、`RR_pick_next()` 和 `RR_proc_tick()`。
- `wakeup_proc()` 负责唤醒并入队，框架的入队和节拍包装函数已处理 `idleproc`。返回用户态前，`trap()` 根据 `need_resched` 决定是否调用 `schedule()`。

### [GUARANTEE]

新 PCB 的调度状态确定且尚未入队。启动时 `idle` 能选中 `init`。等待运行的进程由 RR 队列管理，正在运行的进程已经出队。时间片耗尽后可由既有 Trap 返回路径重新调度。

### [SPECIFICATION]

- `alloc_proc()` 恢复前序字段初始化，并将 `rq` 置空，初始化 `run_link` 和 `lab6_run_pool`，设置 `time_slice = 0`、`lab6_stride = 0`、`lab6_priority = 1`。
- `interrupt_handler()` 保留前序实验的软中断和未识别中断处理。定时器分支重新安排下一次时钟事件并递增 `ticks`，`current` 有效时调用 `sched_class_proc_tick(current)`，保留周期性时钟打印。
- `schedule()` 保存本地中断状态并清除当前进程的重调度标志，仅将仍可运行的普通进程重新入队，通过调度类选取并出队，队列为空时使用 `idleproc`。更新运行次数，仅在目标变化时调用 `proc_run()`，随后恢复中断状态。
- 验证时先构建内核，再用 QEMU 核对 RR 启动标记、首次用户程序运行和周期性时钟输出。使用已有 fork 测例检查创建、系统调用和回收路径。

### 修复 fork 压测后的内存回收检查

#### [PROMPT]

恢复 Lab 5 的 SLOB `kmalloc_trim()` 并在 `init_main()` 的前后两次内存测量前调用。现有 `forktest` 已输出 `forktest pass.`，随后空闲页数量断言失败。

#### [RELY]

`slob_free()` 将空闲块合并后保留在 SLOB 链表，普通 `kfree()` 不会把这些完整空闲页还给物理页分配器。`lab5-submit` 已有同一链表布局下的回收实现。

#### [GUARANTEE]

完整空闲页返回物理页分配器，部分页范围继续由 SLOB 管理。保持进程数和内存回收断言。

#### [SPECIFICATION]

在本地中断关闭时将 SLOB 游标复位到哨兵，遍历并摘除完整空闲页，保留块首尾的部分页碎片。由 `kmalloc.h` 声明接口，并在 `init_main()` 测量基线和结束时调用。重新运行 `forktest`，预期看到 `forktest pass.` 和 `init check memory pass.`。

## 3．Stride 实现与切换

### [PROMPT]

在 `kern/schedule/default_sched_stride.c` 实现 Stride 调度类，沿用现有调度框架和斜堆接口。实现完成后在 `sched_init()` 选择 `stride_sched_class`。补齐 `priority` 用户程序和系统调用封装，用于观察优先级对 CPU 时间分配的影响。

### [RELY]

- `schedule()` 在 `pick_next()` 返回非空进程后紧接着调用 `dequeue()`。实际运行时，`wakeup_proc()` 负责非当前进程的入队，`schedule()` 负责当前进程重新入队。
- `skew_heap_merge()` 只在比较器返回 `-1` 时选第一个节点。插入和删除均返回新的根，删除完成后由调用者清理被摘除的节点。
- `SYS_gettime` 返回毫秒，`SYS_lab6_set_priority` 设置当前进程优先级。

### [GUARANTEE]

按最小 stride 选择进程，并按优先级增加该进程的 stride。时间片耗尽时触发重调度。堆根、节点成员身份、所属队列指针与进程计数保持一致。小于半个 `uint32_t` 周期的 stride 间距可跨回绕正确比较。恢复运行的进程从当前队列的调度进度进入堆，以免长期睡眠留下的旧值落在比较范围外。

### [SPECIFICATION]

- 实现 `proc_stride_comp_f()` 和 `stride_init()`、`stride_enqueue()`、`stride_dequeue()`、`stride_pick_next()`、`stride_proc_tick()`，将它们注册为名为 `stride_scheduler` 的调度类。初始化堆根、进程计数和队列的 `stride_base`，最大时间片无效时使用默认值。
- 比较器经节点反查 PCB，用无符号差判断顺序并返回 `-1`、`0` 或 `1`。`BIG_STRIDE` 设为 `2^31 - 1`。每次从堆根取进程时，先将它原来的 stride 记为 `stride_base`，再加上步长。优先级为零按一计算，步长最小为一。`pick_next()` 空队列返回空指针，选中节点由随后的 `dequeue()` 摘除。
- 唤醒入队的进程以 `stride_base` 为起点，正在运行的进程重新入队时保留已更新的 stride。入队时检查进程的 `rq` 为空，出队后重置堆节点并清空 `rq`。时间片和 `need_resched` 沿用 RR 的处理规则。
- 在用户库中封装现有两个系统调用。`user/priority.c` 创建优先级为 1 至 5 的子进程，在共同的起止时间内执行相同的计算并输出各进程完成的批次数。父进程等待并检查全部子进程退出。
- 构建并在 QEMU 中运行 `priority`，核对启动时选择的调度类、同一窗口内的五组计数和内存回收输出，用相对批次数观察 CPU 分配比例。
