#include <stdio.h>
#include <syscall.h>
#include <ulib.h>

#define CHILDREN 5
#define WARMUP_MS 500
#define SAMPLE_MS 3500
#define BATCH_SIZE 4096

//lab6 2413646: compare CPU shares over a common interval.
static void
measure_share(int priority, uint32_t start)
{
    assert(sys_lab6_set_priority(priority) == 0);
    while ((int32_t)((uint32_t)sys_gettime() - start) < 0)
    {
    }

    unsigned int batches = 0;
    while ((uint32_t)sys_gettime() - start < SAMPLE_MS)
    {
        for (unsigned int i = 0; i < BATCH_SIZE; i++)
        {
            asm volatile ("" ::: "memory");
        }
        batches++;
    }
    cprintf("priority %d: %u batches\n", priority, batches);
    exit(0);
}

int
main(void)
{
    int children[CHILDREN];
    uint32_t start = (uint32_t)sys_gettime() + WARMUP_MS;
    for (int i = 0; i < CHILDREN; i++)
    {
        int pid = fork();
        assert(pid >= 0);
        if (pid == 0)
        {
            measure_share(CHILDREN - i, start);
        }
        children[i] = pid;
    }

    cprintf("main: fork ok,now need to wait pids.\n");
    for (int i = 0; i < CHILDREN; i++)
    {
        int status;
        assert(waitpid(children[i], &status) == 0 && status == 0);
    }
    return 0;
}
