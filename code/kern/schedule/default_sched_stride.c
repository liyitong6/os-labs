#include <defs.h>
#include <list.h>
#include <proc.h>
#include <assert.h>
#include <default_sched.h>

#define BIG_STRIDE ((uint32_t)0x7fffffff)

//lab6 function3 2413646: order stride values within a half-range.
static int
proc_stride_comp_f(void *a, void *b)
{
    const struct proc_struct *first = le2proc(a, lab6_run_pool);
    const struct proc_struct *second = le2proc(b, lab6_run_pool);
    uint32_t delta = first->lab6_stride - second->lab6_stride;
    if (delta == 0)
    {
        return 0;
    }
    return delta > BIG_STRIDE ? -1 : 1;
}

static void
stride_init(struct run_queue *rq)
{
    list_init(&rq->run_list);
    rq->lab6_run_pool = NULL;
    rq->stride_base = 0;
    rq->proc_num = 0;
    if (rq->max_time_slice <= 0)
    {
        rq->max_time_slice = MAX_TIME_SLICE;
    }
}

static void
stride_enqueue(struct run_queue *rq, struct proc_struct *proc)
{
    assert(proc->rq == NULL);
    // A newly runnable process joins at the queue's current virtual time.
    if (current != NULL && proc != current)
    {
        proc->lab6_stride = rq->stride_base;
    }
    rq->lab6_run_pool = skew_heap_insert(rq->lab6_run_pool, &proc->lab6_run_pool,
                                        proc_stride_comp_f);
    if (proc->time_slice <= 0 || proc->time_slice > rq->max_time_slice)
    {
        proc->time_slice = rq->max_time_slice;
    }
    proc->rq = rq;
    rq->proc_num++;
}

static void
stride_dequeue(struct run_queue *rq, struct proc_struct *proc)
{
    assert(proc->rq == rq && rq->proc_num > 0);
    rq->lab6_run_pool = skew_heap_remove(rq->lab6_run_pool, &proc->lab6_run_pool,
                                        proc_stride_comp_f);
    skew_heap_init(&proc->lab6_run_pool);
    proc->rq = NULL;
    rq->proc_num--;
}

static struct proc_struct *
stride_pick_next(struct run_queue *rq)
{
    if (rq->lab6_run_pool == NULL)
    {
        return NULL;
    }

    struct proc_struct *proc = le2proc(rq->lab6_run_pool, lab6_run_pool);
    uint32_t priority = proc->lab6_priority;
    uint32_t step = BIG_STRIDE / (priority == 0 ? 1 : priority);
    rq->stride_base = proc->lab6_stride;
    // schedule() removes this root immediately after the selection.
    proc->lab6_stride += step == 0 ? 1 : step;
    return proc;
}

static void
stride_proc_tick(struct run_queue *rq, struct proc_struct *proc)
{
    if (proc->time_slice > 0)
    {
        proc->time_slice--;
    }
    if (proc->time_slice == 0)
    {
        proc->need_resched = 1;
    }
}

struct sched_class stride_sched_class = {
    .name = "stride_scheduler",
    .init = stride_init,
    .enqueue = stride_enqueue,
    .dequeue = stride_dequeue,
    .pick_next = stride_pick_next,
    .proc_tick = stride_proc_tick,
};
