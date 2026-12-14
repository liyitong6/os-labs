# 提示词 1 · Lab7 同步基础设施理解与前序 RR 回归

## [PROMPT]

你在 riscv64-ucore Lab7「同步互斥」项目中负责模块三及前序回归。先检查实际源码，再按照下面的规格完成三项工作。

1. **分析 Lab7 已有的内核同步基础设施。** 阅读信号量、等待队列和调度相关源码，用两个线程说明一次 `down(&sem)` 阻塞、`up(&sem)` 唤醒，以及被唤醒线程重新获得 CPU 的完整过程。模块三的交付是可供实验报告使用的源码分析。
2. **在工程里补齐 Lab6 到 Lab7 的前序代码。** 在 `kern/schedule/default_sched.c` 核对并补齐 RR 五个函数和 `default_sched_class`，在 `kern/process/proc.c` 核对并补齐 `do_yield()` 和 `cpu_idle()`。查看骨架的 Lab6 迁移标记，保留原有标记和公开接口。已有同名实现时先按规格检查，只修改确有缺失或不符的部分。
3. **验证两处源文件和调用链。** 交付实际代码改动及验证结果，写明源文件、函数、命令和观察结果。代码写入范围限于上述两个文件中的指定函数。同步机制、公共调度器、Stride、管程和哲学家就餐代码作为阅读和联调上下文。

以下源码路径相对于包含 `Makefile` 的 Lab7 源码目录。仓库以 `code/` 保存源码时，从 `code/` 进入。

## [RELY]

- `kern/schedule/sched.h` 定义 `struct sched_class`、`struct run_queue` 和 `MAX_TIME_SLICE`，当前骨架的时间片上限为 `5`。RR 使用 `run_list`、`proc_num` 和 `max_time_slice`。
- `kern/process/proc.h` 中 RR 相关的进程字段是 `rq`、`run_link`、`time_slice`、`need_resched`。进程初次入队前应由前序进程初始化令 `rq == NULL`，并用 `list_init()` 初始化 `run_link`。如发现缺口，记录函数和位置，交给公共前序迁移负责人。
- `kern/schedule/sched.c` 的 `sched_init()` 已将 `default_sched_class` 绑定为默认调度类。公共调度路径组织入队、选取、出队和切换，已有包装逻辑排除 `idleproc` 入队。`run_timer_list()` 会调用 `sched_class_proc_tick(current)`。队列操作使用框架已提供的临界区。
- 复用 `list_init()`、`list_add_before()`、`list_del_init()`、`list_next()`、`list_empty()` 和 `le2proc()`。Stride 专用字段为 `lab6_run_pool`、`lab6_stride` 和 `lab6_priority`，由相应调度类处理。
- 信号量和等待队列的接口以 `kern/sync/sem.h`、`kern/sync/wait.h` 为准。分析时核对 `sem.c`、`wait.c`、`sync.h`、`kern/driver/intr.c`，以及 `sched.c` 中的 `wakeup_proc()`。实际骨架声明如下。

```c
void sem_init(semaphore_t *sem, int value);
void down(semaphore_t *sem);
void up(semaphore_t *sem);
bool try_down(semaphore_t *sem);

void wait_queue_init(wait_queue_t *queue);
void wait_current_set(wait_queue_t *queue, wait_t *wait, uint32_t wait_state);
void wakeup_wait(wait_queue_t *queue, wait_t *wait, uint32_t wakeup_flags, bool del);
void wakeup_first(wait_queue_t *queue, uint32_t wakeup_flags, bool del);
```

## [GUARANTEE]

在 `kern/schedule/default_sched.c` 中提供以下五个文件内函数和一个调度类实例。实例名是 `default_sched_class`，其 `name` 字段为 `"RR_scheduler"`，五个函数指针对应各 RR 函数。

```c
static void RR_init(struct run_queue *rq);
static void RR_enqueue(struct run_queue *rq, struct proc_struct *proc);
static void RR_dequeue(struct run_queue *rq, struct proc_struct *proc);
static struct proc_struct *RR_pick_next(struct run_queue *rq);
static void RR_proc_tick(struct run_queue *rq, struct proc_struct *proc);

struct sched_class default_sched_class;
```

在 `kern/process/proc.c` 中实现以下既有接口。`cpu_idle()` 的不返回约定沿用 `proc.h`。

```c
int do_yield(void);
void cpu_idle(void);
```

交付时提供模块三的五问分析、相应源码位置、两个文件的代码差异，以及执行过的验证。验证记录按实际结果写明源码检查、主机测试、RISC-V 交叉编译或 QEMU 运行各自覆盖的内容。

## [SPECIFICATION]

### 1. 模块三 · 信号量、等待队列与调度

以 `sem_init(&sem, 0)` 为例，回答以下五问。

1. **`semaphore_t` 的作用。** 说明可用资源计数 `value` 与 `wait_queue` 如何配合，指出 `sem_init()` 如何调用 `wait_queue_init()`。
2. **`wait_queue_t` 的作用。** 说明 `wait_t` 怎样关联线程和记录唤醒原因，解释 `wait_current_set()` 如何将当前线程设为 `PROC_SLEEPING`、设置 `wait_state` 并登记等待项。
3. **`down()` 的阻塞条件。** `value > 0` 时减一后返回。资源不足时按 `WT_KSEM` 登记等待，恢复原中断状态，再调用 `schedule()`。说明当前实现由队列记录等待者，以及 `try_down()` 在资源不足时立即返回 `false` 的行为。
4. **`up()` 的两个分支。** 队列为空时递增 `value`。有等待者时，`__up()` 取队首并调用 `wakeup_wait()`，通过删除参数摘除该等待项，记录唤醒标志，再由 `wakeup_proc()` 将线程变为 `PROC_RUNNABLE`。在这个分支将许可交给等待者，可用计数保持原值。另说明 `wakeup_first()` 如何封装取队首与唤醒。
5. **唤醒后怎样继续。** 以 T1 执行 `down()`、T2 执行 `up()` 的顺序说明从睡眠到就绪，再到调度器选中 T1 的全过程。T1 恢复后从 `schedule()` 的调用点继续，说明 `wait_current_del()` 如何避免重复摘除，以及如何检查 `wakeup_flags`。

结合 `local_intr_save()`、`local_intr_restore()` 和 RISC-V `sstatus.SIE`，说明计数与队列操作受保护的范围。用 Markdown 表格或步骤记录 T1 的状态和 `value` 的变化。

### 2. RR 时间片轮转

| 函数 | 前置条件与后置行为 |
| --- | --- |
| `RR_init()` | 调用方提供有效运行队列。初始化 `run_list`，将 `proc_num` 置零。原 `max_time_slice` 为正时沿用该值，非正时设置为 `MAX_TIME_SLICE`。 |
| `RR_enqueue()` | 进程应未加入运行队列，`rq == NULL` 且 `run_link` 为空。遇到重复入队或节点已挂链时直接返回。正常路径把 `run_link` 插入队尾，更新 `proc->rq`，并令 `proc_num` 加一。剩余时间片位于 `1` 到 `max_time_slice` 时沿用原值，其余情况重置为 `max_time_slice`。 |
| `RR_dequeue()` | 进程属于该队列、链表节点已挂入且 `proc_num > 0` 时，用 `list_del_init()` 摘除节点并复位，令 `proc->rq = NULL`、`proc_num` 减一。错误队列、未入队节点或计数为零时直接返回。 |
| `RR_pick_next()` | 空队列返回 `NULL`。非空队列通过 `le2proc()` 返回队首进程。实际出队由 `RR_dequeue()` 执行。 |
| `RR_proc_tick()` | 时间片为正时减一，耗尽或已经为零时将 `need_resched` 置一。后续时钟到来时零时间片依然为零。这个函数只处理当前进程的时间片和重调度标记，实际切换由公共调度路径处理。 |

### 3. 进程衔接

- `do_yield()` 将 `current->need_resched` 置一并返回 `0`。具体何时切换由已有的公共调度路径决定。
- `cpu_idle()` 进入空闲循环，在 `current->need_resched` 为真时调用 `schedule()`。调用点和公开接口以现有源码为准。

### 4. 验证与输出

1. 检查空队列、三个进程的 FIFO 顺序、重复入队、错误出队、队列归属与计数、时间片耗尽后回队尾，以及 `do_yield()` / `cpu_idle()` 的触发条件。以 P1、P2、P3 为例说明 P1 时间片耗尽后从队尾重新等待，P2 成为下一候选。
2. 在有 `riscv64-unknown-elf-gcc` 的环境里，通过项目 Makefile 单独编译这两个对象文件。用 `file` 确认产物架构，记录实际 QEMU 版本。以下为本项目使用的验证命令，QEMU 路径按机器实际安装位置填写。

   ```bash
   make IGNORE_ALLDEPS='obj/.+' obj/kern/schedule/default_sched.o obj/kern/process/proc.o
   file obj/kern/schedule/default_sched.o obj/kern/process/proc.o
   /opt/qemu/bin/qemu-system-riscv64 --version
   ```

3. 说明规格如何由前置条件、后置状态和边界分支写出。遇到真实 Bug 时，记录触发条件、实际现象、定位、修复和复测。将交叉编译、QEMU 版本检查和组内合并后的整机运行分别记录。待执行的项目标记为待验证。
