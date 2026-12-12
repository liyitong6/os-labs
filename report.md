# Lab6 进程调度实验报告

## 0. 小组分工

| 成员 | 学号 | 负责内容 |
| --- | --- | --- |
| A | 2413524 | Round Robin 调度模块（`default_sched.c` 五个接口）；从 Lab5 复用并补齐进程生命周期相关函数（`proc_init`、`kernel_thread`、`load_icode`、`do_execve`、`do_exit`、`do_wait`）；撰写实验报告 |
| B | 2412933 | 调度框架衔接：`proc_run`、`cpu_idle`、`do_yield`、`do_kill`、`switch_to`、Trap 返回路径与系统调用分发 |
| C | 2413646 | Stride 调度模块（`default_sched_stride.c`）、物理/虚拟内存依赖、`do_fork`、`copy_mm`、`copy_thread`、`priority.c` 与系统调用封装 |

## 1. 本章整体逻辑梳理

到 Lab5 为止，内核已经有了物理内存管理、页表、中断异常处理以及用户进程的创建与回收，但调度部分一直比较粗糙：`schedule()` 直接写在 `proc.c` 里，每次都是线性遍历全局进程链表，挑一个 `PROC_RUNNABLE` 的进程切过去。调度逻辑和进程管理混在一起，也没法切换不同的调度算法。

Lab6 做的事情就是把调度从 `proc.c` 里独立出来，拆成“通用框架”和“具体算法”两层。整个实验按下面的步骤推进：

1. **补回前序实验代码**：Lab6 是在前几次实验基础上继续开发的，工程里标有 `lab2` 到 `lab5` 注释的位置需要把之前写好的内存管理、Trap 和进程创建/回收代码填回来，先把底子搭好。
2. **接入调度框架**：在 `alloc_proc()` 中初始化新增的调度字段，让新建 PCB 有确定的初始状态；同时修改时钟中断处理分支，把每次时钟节拍通过 `sched_class_proc_tick()` 转给当前调度器。
3. **实现 Round Robin（RR）**：按照 `struct sched_class` 定义的五个接口在 `default_sched.c` 里实现时间片轮转，熟悉框架是怎么通过函数指针驱动具体算法的。
4. **实现 Stride 并设为默认调度器**：在 `default_sched_stride.c` 里用斜堆维护优先队列，按优先级分配步长和 CPU 份额，然后在 `sched_init()` 中把全局调度类切到 `stride_sched_class`，最后用 `priority.c` 跑一下看实际比例对不对。

核心其实就是 `sched_class`（接口约束）和 `run_queue`（就绪队列容器）这两组结构，加上 Trap 返回用户态前对 `need_resched` 的检查。框架只管“什么时候该切、怎么切换上下文”，算法只管“就绪进程怎么存、下一个挑谁”，两边通过函数指针解耦。

## 2. 实验环境与工程结构

- 开发环境：WSL2 Ubuntu，`riscv64-unknown-elf-gcc`（15.1.0），QEMU 4.1.1。
- 仓库分支 `lab6`，内核源码在 `code/` 下，各部分提示词在 `materials/` 中，汇总版为根目录的 `prompt.md`。

和调度直接相关的核心文件如下：

| 文件 | 作用 |
| --- | --- |
| `kern/schedule/sched.h` | 定义 `sched_class`、`run_queue`、`MAX_TIME_SLICE` |
| `kern/schedule/sched.c` | 通用调度框架：`sched_init`、`wakeup_proc`、`schedule` 及节拍转发接口 |
| `kern/schedule/default_sched.c` | RR 调度模块，定义 `default_sched_class`（A 负责） |
| `kern/schedule/default_sched_stride.c` | Stride 调度模块，定义 `stride_sched_class`（C 负责） |
| `kern/process/proc.c` | PCB、进程生命周期、`alloc_proc`、`proc_run`、`cpu_idle` 等 |
| `kern/process/switch.S` | `switch_to`，保存和恢复内核态上下文 |
| `kern/trap/trap.c` | 中断异常分发、时钟节拍转发及 Trap 返回前的调度检查点 |
| `user/priority.c` | 测量五个不同优先级子进程 CPU 份额的用户态测试程序 |

## 3. 功能模块一：调度器框架准备

### 3.1 任务一：`alloc_proc()` 更新

Lab6 在 `struct proc_struct` 里新加了运行队列指针、链表节点、时间片以及 Stride 相关的字段。如果不初始化，后续调度器操作链表或斜堆时就会踩到未定义的内存。我们在 `alloc_proc()` 保留 Lab2–5 初始化的基础上补上了这几行：

```c
//lab6 function1-1 2413646: initialize the scheduler fields
proc->rq = NULL;
list_init(&proc->run_link);
proc->time_slice = 0;
skew_heap_init(&proc->lab6_run_pool);
proc->lab6_stride = 0;
proc->lab6_priority = 1;
```

这里有两点需要注意：一是新分配的 PCB 此时还没有进入任何就绪队列，所以 `rq` 必须置 `NULL`，链表节点和斜堆节点只做空初始化，真正入队要等后面的 `wakeup_proc`；二是 `lab6_priority` 默认设为 1 而不是 0，防止进程没调 `lab6_set_priority` 时，Stride 计算步长 `BIG_STRIDE / priority` 发生除零错误。

### 3.2 任务二：`interrupt_handler()` 更新

抢占式调度靠时钟中断推动。`IRQ_S_TIMER` 分支在原来重设闹钟、累加 `ticks` 的基础上，增加了向调度器报时的逻辑：

```c
case IRQ_S_TIMER:
    clock_set_next_event();
    ticks++;
    if (current != NULL) {
        sched_class_proc_tick(current);
    }
    if (ticks % TICK_NUM == 0) {
        print_ticks();
    }
    break;
```

中断处理里故意不写死具体算法。虽然 RR 和 Stride 对时间片的扣减方式一致（都是 `time_slice` 减 1，归零置 `need_resched`），但各自维护的数据结构不同，因此中断层只管调用 `sched_class_proc_tick()`，把实际操作交给当前挂载的 `sched_class`。其余软中断、外部中断分支保持不变。

### 3.3 任务三：调度器框架分析

#### 3.3.1 `struct sched_class` 接口与调用时机

```c
struct sched_class {
    const char *name;
    void (*init)(struct run_queue *rq);
    void (*enqueue)(struct run_queue *rq, struct proc_struct *proc);
    void (*dequeue)(struct run_queue *rq, struct proc_struct *proc);
    struct proc_struct *(*pick_next)(struct run_queue *rq);
    void (*proc_tick)(struct run_queue *rq, struct proc_struct *proc);
};
```

- `init`：在 `sched_init()` 中调用一次，用来初始化队列容器并设置 `max_time_slice`。
- `enqueue`：进程变成可运行状态、需要放回就绪队列时调用。主要有两个入口：一是 `wakeup_proc()` 唤醒非当前进程，二是 `schedule()` 把时间片耗尽但仍为 `PROC_RUNNABLE` 的当前进程重新放回队列。
- `dequeue`：`schedule()` 通过 `pick_next` 选出下一个进程后立刻调用，把它从就绪队列里摘出来，避免正在跑的进程还留在队列中。
- `pick_next`：在 `schedule()` 中调用，挑出最该运行的进程；队列空时返回 `NULL`，框架随后会切换到 `idleproc`。
- `proc_tick`：每次时钟中断由 `sched_class_proc_tick()` 触发，扣减当前进程的时间片，并在耗尽时置位 `need_resched`。

用函数指针表而不是直接调用固定函数，是为了把调度流程和具体算法拆开。`sched.c` 里的关中断、入队、挑选、出队、切换这些框架动作是不变的，而“用链表还是斜堆、按 FIFO 还是按 stride 选进程”属于可替换的策略。有了 `sched_class`，换算法只要新建一个实例挂上去就行，框架代码一行不用改；如果写死函数名，每次换算法都得去改 `sched.c`。

#### 3.3.2 Lab5 与 Lab6 的 `run_queue` 对比

Lab5 没有专门的运行队列结构，调度直接扫全局 `proc_list`。Lab6 新增了 `struct run_queue`：

```c
struct run_queue {
    list_entry_t run_list;            // RR 使用的双向链表
    unsigned int proc_num;
    int max_time_slice;
    skew_heap_entry_t *lab6_run_pool; // Stride 使用的斜堆根
    uint32_t stride_base;
};
```

同一个结构体里同时放了 `run_list` 和 `lab6_run_pool`，因为两种算法对容器的需求不同：RR 只需要按 FIFO 顺序排队，双向链表在队尾插、队首取都是 $O(1)$；Stride 每次都要找当前 `stride` 最小的进程，用斜堆能把插入、删除和取最小值的开销控制在均摊 $O(\log n)$，省去遍历整个就绪队列的代价。这两个字段在实际使用时是互斥的，具体用哪个由当前挂载的调度类决定。

#### 3.3.3 `sched_init()`、`wakeup_proc()`、`schedule()` 的解耦方式

- `sched_init()`：初始化全局唯一的 `rq`，指定当前使用的调度类（本工程最后设为 `stride_sched_class`），配置 `max_time_slice`，再调用 `sched_class->init(rq)`。
- `wakeup_proc()`：在关中断保护下将进程状态改为 `PROC_RUNNABLE`，如果该进程不是当前正在运行的 `current`，就通过 `sched_class_enqueue()` 把它塞进就绪队列。
- `schedule()`：先清掉 `current->need_resched`，若当前进程依然可运行就入队；接着通过 `pick_next` 选出下一任，选到则 `dequeue`，选不到就退回 `idleproc`；最后调用 `proc_run()` 完成切换。

这三个函数全程只认 `sched_class` 指针，代码里没有任何 `if (RR) ... else if (Stride) ...` 的分支判断，算法内部用什么结构对框架完全透明。

#### 3.3.4 内核启动到调度器初始化的顺序

`kern_init()` 里的启动链路大致是：物理内存初始化 $\rightarrow$ 虚拟内存初始化 $\rightarrow$ `sched_init()`（绑定调度类、初始化 `rq`，打印 `sched class: stride_scheduler`） $\rightarrow$ `proc_init()`（创建 `idleproc` 并将 `current` 指向它，随后用 `kernel_thread` 创建 `initproc`） $\rightarrow$ 开启时钟中断 $\rightarrow$ 进入 `cpu_idle()`。

调度类和框架的关联在编译期和初始化期两步完成：先在算法模块里定义一个全局 `struct sched_class` 实例，把五个接口指向本文件的 `static` 函数；然后在 `sched_init()` 里把全局指针 `sched_class` 赋值为这个实例的地址。

#### 3.3.5 一次完整调度流程与 `need_resched` 的作用

被动抢占调度的典型路径如下：

```
用户进程运行
  │ 时钟中断（IRQ_S_TIMER）
  ▼
trapentry.S 保存现场到 trapframe，切入内核态
  ▼
trap() → trap_dispatch() → interrupt_handler()
  │ 重设下次时钟中断，ticks++
  ▼
sched_class_proc_tick(current) → sched_class->proc_tick()
  │ time_slice--；减到 0 时置 current->need_resched = 1
  ▼
逐层返回 trap()，判断来自用户态（!in_kernel）
  │ 检查到 current->need_resched == 1
  ▼
schedule()
  │ need_resched 清 0
  │ 当前进程仍为 RUNNABLE → sched_class_enqueue(current) 放回队列
  │ pick_next() 选出 next → dequeue(next) 摘除
  ▼
proc_run(next)：切换 satp 页表与 TLB，switch_to 切换内核寄存器上下文
  ▼
next 从自己的内核栈恢复执行，trapentry.S 还原其 trapframe，sret 回到用户态
```

`need_resched` 起到一个**延迟调度标志**的作用。在中断处理函数深处直接做上下文切换很容易把内核栈或锁状态搞乱，所以时钟中断（以及 `do_yield`）只负责打个标记，等中断或系统调用的善后工作全处理完、即将从 `trap()` 返回用户态时再统一检查并触发 `schedule()`，切换时机干净且可控。

#### 3.3.6 扩展新算法的改动范围

如果要再加一种新算法，只需要新建一个 `.c` 文件实现五个接口、导出一个 `struct sched_class` 变量，最后改一下 `sched_init()` 里的指针赋值即可。`sched.c`、`trap.c` 和 `proc.c` 都不用动。之所以改起来这么轻，就是因为框架只面向 `sched_class` 这五个统一接口编程，把队列组织和挑选规则全关在了各算法模块内部。

## 4. 功能模块二：Round Robin 调度算法（A 负责）

### 4.1 提示词设计思路

完整提示词采用 `[PROMPT]`/`[RELY]`/`[GUARANTEE]`/`[SPECIFICATION]` 四段式结构，正文见仓库根目录 `prompt.md` 的“A 部分（2413524）”和 `materials/prompt_A.md`。写 prompt 时主要控制了两点：

- **边界与契约写死在 `[SPECIFICATION]` 里**：每个接口先明确前置和后置条件，再拆出容易写漏的 Case。比如 `RR_enqueue` 专门拆出“时间片合法”和“时间片 $\le 0$ 或越界需重置”两种情况；`RR_proc_tick` 拆出“扣减后仍大于 0”和“扣减后归零置 `need_resched`”。空队列返回 `NULL`、禁止重复入队、出队前检查归属等边界都直接写清楚，不留模糊空间。
- **上下文依赖写全在 `[RELY]` 与 `[GUARANTEE]` 里**：`[PROMPT]` 限定只改 `default_sched.c` 中的 `lab6 function2` 区域；`[RELY]` 把工程里真实存在的字段名、链表宏（`list_add_before`、`list_del_init`、`le2proc`）以及“`idleproc` 不会传给 `enqueue`”这一框架前提列出来，防止模型自己编造 API；`[GUARANTEE]` 则明确禁止引入锁和触碰 Stride 字段。

### 4.2 Lab5 与 Lab6 中 `schedule()` 的实现差异

Lab5 的 `schedule()` 直接在全局 `proc_list` 上转圈找第一个 `PROC_RUNNABLE` 的进程，没有时间片概念，也没有运行队列。Lab6 把它改成了通过调度类间接调用的形式，实现如下：

```c
void schedule(void) {
    bool intr_flag;
    local_intr_save(intr_flag);
    current->need_resched = 0;
    if (current->state == PROC_RUNNABLE) {
        sched_class_enqueue(current);
    }
    struct proc_struct *next = sched_class_pick_next();
    if (next != NULL) {
        sched_class_dequeue(next);
    } else {
        next = idleproc;
    }
    next->runs++;
    if (next != current) {
        proc_run(next);
    }
    local_intr_restore(intr_flag);
}
```

如果不把 `schedule()` 改成上面这种通过 `sched_class_*` 间接调用的形式，调度算法就没法从 `proc.c` 里剥离出去，就绪队列的计数和节点状态也无处维护；同时 Lab6 显式补上了 `next == NULL` 时回退 `idleproc` 的分支，避免了无进程可跑时行为不确定的问题。

### 4.3 RR 各接口实现与关键细节

`default_sched.c` 最终代码（标注 `//lab6 function2 2413524`）：

```c
static void RR_init(struct run_queue *rq) {
    list_init(&rq->run_list);
    rq->proc_num = 0;
    if (rq->max_time_slice <= 0) {
        rq->max_time_slice = MAX_TIME_SLICE;
    }
}

static void RR_enqueue(struct run_queue *rq, struct proc_struct *proc) {
    assert(proc->rq == NULL && list_empty(&proc->run_link));
    if (proc->time_slice <= 0 || proc->time_slice > rq->max_time_slice) {
        proc->time_slice = rq->max_time_slice;
    }
    list_add_before(&rq->run_list, &proc->run_link);
    proc->rq = rq;
    rq->proc_num++;
}

static void RR_dequeue(struct run_queue *rq, struct proc_struct *proc) {
    assert(proc->rq == rq && !list_empty(&proc->run_link) && rq->proc_num > 0);
    list_del_init(&proc->run_link);
    proc->rq = NULL;
    rq->proc_num--;
}

static struct proc_struct *RR_pick_next(struct run_queue *rq) {
    if (list_empty(&rq->run_list)) {
        return NULL;
    }
    return le2proc(list_next(&rq->run_list), run_link);
}

static void RR_proc_tick(struct run_queue *rq, struct proc_struct *proc) {
    if (proc->time_slice > 0) {
        proc->time_slice--;
    }
    if (proc->time_slice <= 0) {
        proc->need_resched = 1;
    }
}
```

- **队尾入队**：ucore 的链表是带哨兵头节点的环形双向链表，`list_add_before(&rq->run_list, &proc->run_link)` 直接把新节点插在头节点之前，也就是队列末尾，维持 FIFO 顺序。
- **选与取分离**：`RR_pick_next` 只用 `list_next` 看一眼队首并用 `le2proc` 算出 PCB 地址，不做删除；出队由外层的 `RR_dequeue` 完成。
- **时间片与状态同步**：`enqueue` 遇到耗尽或越界的时间片会重置为 `max_time_slice`（5 个节拍）；`proc_tick` 先判正再减，防止减成负数。每次入队/出队都会同步更新 `run_link`、`proc->rq` 和 `rq->proc_num`，并用 `assert` 挡住重复入队或跨队列出队。
- **idleproc**：框架层的 `sched_class_enqueue` 已经过滤掉了 `idleproc`，模块内部不用再单独判断。

### 4.4 `make grade` 验证与 QEMU 运行现象

执行 `make grade QEMU=/opt/qemu-4.1.1/bin/qemu-system-riscv64` 的输出：

```
lab6 injection complete
priority:                (5.1s)
  -check result:                               -RR Scheduler:                             OK
  -Stride Scheduler:                         OK
OK
  -check output:                             OK
Total Score: 60/60
```

评分脚本会先通过 `inject.py` 在 `sched_init()` 末尾注入单元测试，构造模拟队列和 PCB 直接测试 RR 和 Stride 五个接口的边界行为；随后运行 `priority` 用户程序，校验内核启动信息、优先级设置、进程正常退出以及内存无泄漏。四项检查全部通过，得分 60/60。

在 QEMU 里跑 `make qemu` 时，能看到内核启动后先打印 `sched class: stride_scheduler`，接着 `kernel_execve` 跑完用户程序后输出 `all user-mode processes have quit.` 和 `init check memory pass.`。之后没有其他用户进程可运行，系统切回 `idleproc` 空转，每隔 100 次时钟中断打印一次 `100 ticks`。

### 4.5 RR 的特点与时间片长度的影响

RR 的好处是逻辑简单、绝对公平，只要进程处于就绪态，等有限个时间片轮转就能跑上，不会饥饿；缺点是不区分进程缓急，无法给高优先级任务更多 CPU 份额，而且每次切换都要保存/恢复上下文、切页表并刷新 TLB，有一定固定开销。

时间片 `MAX_TIME_SLICE` 的取值是一对权衡：
- **太短**：上下文切换过于频繁，CPU 大量时间花在进出内核和缓存/TLB 失效上，有效吞吐下降。
- **太长**：进程排队等待变久，交互体验变卡；极端情况下时间片无限大，RR 就退化成了非抢占的 FIFO。

工程默认取 `MAX_TIME_SLICE = 5`，算是兼顾响应速度和切换开销的折中值。

### 4.6 拓展思考：优先级 RR 与多核支持

如果把 RR 改成支持优先级，prompt 里需要在 `[RELY]` 中引入 `lab6_priority` 及其合法范围，在 `[SPECIFICATION]` 中把队首出队的规则改成按优先级挑选（或者高优先级进程每轮给更多时间片），同时补充“同优先级仍按 FIFO”“动态改优先级后如何调整队列”以及防饥饿的老化（aging）机制——如果不写明老化，模型写出来的优先级队列很容易让低优先级进程彻底饿死。

目前的单核代码也不能直接跑在多核上。工程里只有一个全局 `rq` 和一个 `current`，入队出队没加锁，启动也只开了一个 hart。要改多核支持，至少要在 prompt 里补充：per-CPU 的运行队列和 `current` 指针、保护队列操作的自旋锁、核间负载均衡（`sched.h` 里注释留下的 `load_balance`/`get_proc` 就是干这个的）、唤醒空闲核的核间中断（IPI），以及 CPU 亲和性约束。

## 5. 功能模块三：Stride Scheduling（C 负责）

### 5.1 提示词设计

完整提示词见 `prompt.md` 的“C 部分（2413646）”及 `materials/prompt_2413646.md`，按“前序依赖补全”“框架接入”“Stride 实现”三个子任务分别编写，同样使用四段式结构。

### 5.2 提示词中对关键约束的描述

- **调度与步长规则**：每次挑选 `lab6_stride` 最小的进程运行，选中后累加步长 `pass = BIG_STRIDE / priority`。prompt 显式规定 `priority == 0` 时按 1 处理，且步长至少为 1，防止除零或步长为 0 导致某个进程一直霸占堆顶。
- **斜堆操作约束**：规定以 `skew_heap` 作为优先队列，`proc->lab6_run_pool` 为节点、`rq->lab6_run_pool` 为堆根，仅允许调用 `skew_heap_insert`、`skew_heap_remove`、`skew_heap_init`，并要求堆根指针、`proc->rq` 和 `rq->proc_num` 严格同步。
- **32 位无符号回绕处理**：`lab6_stride` 不断累加必然会溢出回绕，不能直接用 `<` 或 `>` 比较大小。prompt 要求比较器通过计算无符号差值 `delta = a->lab6_stride - b->lab6_stride`，再判断差值是否超过半个周期（`BIG_STRIDE = 0x7fffffff`）：
  ```c
  static int proc_stride_comp_f(void *a, void *b) {
      const struct proc_struct *first = le2proc(a, lab6_run_pool);
      const struct proc_struct *second = le2proc(b, lab6_run_pool);
      uint32_t delta = first->lab6_stride - second->lab6_stride;
      if (delta == 0) return 0;
      return delta > BIG_STRIDE ? -1 : 1;
  }
  ```
- **接口职责**：五个接口和 RR 保持一致，`pick_next` 利用“外层 `schedule()` 选完后会立刻调用 `dequeue`”这一前提，在选中进程后只更新其 `lab6_stride` 而不自己删节点。

从单元测试和 `make grade` 的结果来看，模型生成的代码完全符合这些约束，Stride 检查项顺利通过。

### 5.3 无符号回绕比较的两个问题

1. **为什么任意两进程的 stride 之差不超过 `BIG_STRIDE`**：设队列里允许的最大步长为 `PASS_MAX`。每次调度只给当前 `stride` 最小的那个进程加一次步长，加完后它最多从队头往后跨出一个 `PASS_MAX` 的距离。所以任意时刻队列中最大与最小 `stride` 的差值满足 $STRIDE_{\max} - STRIDE_{\min} \le PASS_{\max}$。因为规定了优先级 $\ge 1$，最大步长就是 $BIG\_STRIDE / 1 = BIG\_STRIDE$，差值不会超过这个上限。
2. **32 位无符号整数下 `BIG_STRIDE` 为何取 `0x7fffffff`**：32 位无符号数的表示范围是 $0 \sim 2^{32}-1$，`0x7fffffff`（即 $2^{31}-1$）刚好卡在一半的位置。只要两者的理论差值不超过半个周期，做无符号减法 `a - b` 后，结果小于等于 `0x7fffffff` 就说明 `a >= b`，大于 `0x7fffffff`（对应补码里的负数）就说明 `a < b`，溢出回绕不会弄反大小关系。

### 5.4 为什么时间片数目与优先级成正比

设进程 $i$ 的优先级为 $p_i$，每次被选中时 `lab6_stride` 增加 $c / p_i$（其中 $c = \text{BIG\_STRIDE}$）。每次总是挑 `stride` 最小的进程跑，这意味着落后的进程总会被优先补上，经过足够多轮调度后，所有活跃进程的 `stride` 都会保持在同一个虚拟时间水平 $T$ 附近（彼此差距不超过一个步长）。因此进程 $i$ 的被调度次数 $n_i$ 满足：

$$n_i \cdot \frac{c}{p_i} \approx T \implies n_i \approx \frac{T}{c}\,p_i$$

即调度次数 $n_i$ 与优先级 $p_i$ 成正比。因为每次分到的时间片上限相同，各进程最终拿到的 CPU 运行时间也就和优先级成正比。

### 5.5 `priority` 实测结果

在 QEMU 中运行 `priority`，五个子进程在同一个 3.5 秒统计窗口内跑相同的空转循环，优先级分别设为 1 到 5，实测输出如下：

```
kernel_execve: pid = 2, name = "priority".
main: fork ok,now need to wait pids.
set priority to 1
set priority to 2
set priority to 3
set priority to 4
set priority to 5
priority 5: 854957 batches
priority 4: 678748 batches
priority 3: 498810 batches
priority 2: 323433 batches
priority 1: 151871 batches
all user-mode processes have quit.
init check memory pass.
```

以优先级 1 为基准，五个进程的计数比值约为 `1 : 2.13 : 3.28 : 4.47 : 5.63`，和理论值 `1 : 2 : 3 : 4 : 5` 基本吻合。高优先级略微偏高一点，主要是受 `fork` 创建先后顺序、3.5 秒窗口边界以及系统调用开销的影响，整体线性比例关系非常明显。

## 6. 调试过程中遇到的问题与解决

1. **缺少 `enter_user_frame` 导致链接报错**：`kernel_execve` 用到了 `enter_user_frame`，但 Lab6 基础代码里没有提供，编译能过但链接报未定义符号。我们在 `kern/process/entry.S` 中补回了这段汇编（标注 `2413524`），采用从高地址向低地址反向逐字拷贝的方式，防止目标地址不低于源地址时出现内存覆盖，拷贝完再跳往 `forkrets`。
2. **`kmalloc_trim` 缺失导致内存校验失败**：刚从 Lab5 把 `init_main` 搬过来时，由于 Lab6 的 SLOB 分配器里没有 `kmalloc_trim`，为了过编译先暂时删掉了这行调用，结果导致内存页计数检查过不去。后来 C 同学在 `kmalloc.c` 里恢复了 `kmalloc_trim`（把 SLOB 持有的完整空闲页还给物理页分配器），在 `init_main` 统计空闲页前后重新加上调用，最终顺利输出 `init check memory pass.`。
3. **RR 代码合并时的学号标记冲突**：合代码时发现 `default_sched.c` 里已经有一版完整的 RR 实现，但注释里写的是 B 同学的学号。对照指导书逐个核对了队列初始化、时间片重置、断言检查和空队列返回逻辑，确认无误后没有推倒重写，直接将标注改为 `2413524`。
4. **交互运行 QEMU 报磁盘镜像缺失**：直接运行 `make run-nox-priority` 会因为缺少一个未生成的 swap 镜像而报错 `Must specify either driver or file`。换用评分脚本里的启动参数 `-machine virt -nographic -bios default -kernel bin/ucore.img` 直接拉起构建好的内核镜像后恢复正常。
5. **自动化脚本中 `git push` 挂起**：在非交互 shell 中执行 `git push` 时，因为等待 GitHub 凭据输入而一直卡住（GitHub 已停用账号密码认证）。之后改为在本地终端配置 `credential.helper store` 配合 Personal Access Token 手动推送，脚本里不再自动执行 push。

## 7. 实验实现与 OS 原理的对应关系

| 实验实现 | 对应的 OS 原理 | 两者关系与实现取舍 |
| --- | --- | --- |
| `sched_class` 函数指针 | 机制与策略分离 | 将“何时切换”的框架机制与“选谁运行”的调度策略剥离，思想与 Linux 调度类一致 |
| `run_queue`、`proc_num` | 就绪队列 | 实验用双向链表（RR）或斜堆（Stride）组织就绪进程，并附带了进程计数与最大时间片字段 |
| 时钟中断 + `proc_tick` | 抢占式调度、定时器中断 | 周期性时钟中断夺回 CPU 控制权；时钟本身只转发节拍，是否抢占交由算法的 `proc_tick` 决定 |
| `need_resched` | 延迟调度、调度点 | 避免在任意中断嵌套深度强行切换，只在 Trap 返回用户态前的安全点检查并执行 `schedule()` |
| `switch_to`、`context` | 上下文切换 | 只保存/恢复 `ra`、`sp`、`s0`–`s11` 等 callee-saved 寄存器，caller-saved 寄存器由 C 调用约定压栈保护 |
| `trapframe` | 中断现场与特权级切换 | 硬件与汇编协作保存全部通用寄存器及 `sstatus`/`sepc` 等 CSR，支撑用户态与内核态切换 |
| RR 五接口 | 时间片轮转（RR） | 标准的 FIFO 队列加上固定时间片上限，靠时钟中断保证不会饿死 |
| Stride、`BIG_STRIDE` | 公平份额 / 比例共享调度 | 通过虚拟步长累加和无符号半周期差值比较，实现近似按权重分配 CPU 时间 |
| 斜堆 `skew_heap` | 优先队列 | 选用均摊 $O(\log n)$ 且不需要维护严格平衡因子的斜堆，比手写红黑树或数组堆更轻量 |
| 进程四状态转换 | 进程状态模型 | 精简为 `UNINIT`/`SLEEPING`/`RUNNABLE`/`ZOMBIE`，运行态不单设状态值，直接用 `current` 指针标识 |
| `do_fork` / `copy_mm` | 进程创建与地址空间复制 | 未实现写时复制（COW），直接逐页复制父进程内存空间，逻辑简单但开销更大 |
| `do_exit` / `do_wait` / `ZOMBIE` | 进程终止与孤儿回收 | 子进程退出后保留 PCB 变为僵尸态等待父进程回收，父进程先退出则由 `initproc` 接管 |

## 8. 原理中有但本实验未涵盖的内容

- **多处理器（SMP）调度**：单 hart 环境下不存在 per-CPU 运行队列、自旋锁竞争、核间中断（IPI）、负载均衡和 CPU 缓存亲和性，`sched.h` 里仅在注释中预留了相关接口。
- **实时调度与优先级反转**：诸如 RM、EDF 等硬实时算法，以及互斥锁导致的优先级继承/天花板协议，本实验均未涉及。
- **多级反馈队列（MLFQ）与老化机制**：`lab6_priority` 是静态设置的，没有根据运行行为动态升降优先级或防止低优先级饥饿的老化策略。
- **Linux CFS 调度器**：基于红黑树和 `vruntime` 的完全公平调度器（以及 cgroup 带宽控制等）属于选做 Challenge，未在本实验实现。
- **写时复制（COW）与页表共享**：`fork` 仍采用全量拷贝页的方式，没有利用只读页故障做按需复制。
- **I/O 密集型与计算型任务区分**：实验里没有真实的磁盘等块设备 I/O，无法模拟阻塞唤醒后优先调度 I/O 型任务以提高外设利用率的场景。
- **空闲节能与精细指标测量**：`cpu_idle()` 是纯忙等循环，没有使用 RISC-V 的 `wfi` 指令让核心休眠省电；测试也只测了 `priority` 的批次数比例，没有系统统计平均周转时间、响应时间或 Jain 公平指数。
- **内核态抢占**：实验中的内核线程和系统调用执行期间不可抢占，现代内核里的内核抢占点、中断线程化与 RCU 等机制未涉及。

## 9. 实验结论

本次实验在补全 Lab2–5 依赖的基础上，把调度模块从 `proc.c` 中解耦出来，先后完成了 RR 和 Stride 两个调度类并通过 `sched_init()` 切换生效。`make grade` 跑出了 60/60 的满分，`priority` 测试中五个不同优先级进程的运行批次数比例接近 `1 : 2 : 3 : 4 : 5`，验证了 Stride 按权重分配 CPU 份额的效果。从工程角度来看，这次实验让我把函数指针解耦、时钟节拍驱动 `need_resched` 延迟抢占、以及无符号整数回绕比较这几个核心机制真正在代码里跑通并串联了起来。
