# 提示词 1：Round Robin 时间片轮转调度模块

[PROMPT]
**任务**：修改文件 `kern/schedule/default_sched.c`，实现完整的时间片轮转（Round Robin）调度模块，并定义 `default_sched_class` 将该模块接入通用调度框架。该模块负责运行队列初始化、进程入队与出队、选择下一进程、时钟节拍处理五项操作。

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
