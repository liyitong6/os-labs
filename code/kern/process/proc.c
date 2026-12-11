#include <proc.h>
#include <kmalloc.h>
#include <string.h>
#include <sync.h>
#include <pmm.h>
#include <error.h>
#include <sched.h>
#include <elf.h>
#include <vmm.h>
#include <trap.h>
#include <stdio.h>
#include <stdlib.h>
#include <assert.h>
#include <unistd.h>
#include <sbi.h>

/* ------------- process/thread mechanism design&implementation -------------
(an simplified Linux process/thread mechanism )
introduction:
  ucore implements a simple process/thread mechanism. process contains the independent memory sapce, at least one threads
for execution, the kernel data(for management), processor state (for context switch), files(in lab6), etc. ucore needs to
manage all these details efficiently. In ucore, a thread is just a special kind of process(share process's memory).
------------------------------
process state       :     meaning               -- reason
    PROC_UNINIT     :   uninitialized           -- alloc_proc
    PROC_SLEEPING   :   sleeping                -- try_free_pages, do_wait, do_sleep
    PROC_RUNNABLE   :   runnable(maybe running) -- proc_init, wakeup_proc,
    PROC_ZOMBIE     :   almost dead             -- do_exit

-----------------------------
process state changing:

  alloc_proc                                 RUNNING
      +                                   +--<----<--+
      +                                   + proc_run +
      V                                   +-->---->--+
PROC_UNINIT -- proc_init/wakeup_proc --> PROC_RUNNABLE -- try_free_pages/do_wait/do_sleep --> PROC_SLEEPING --
                                           A      +                                                           +
                                           |      +--- do_exit --> PROC_ZOMBIE                                +
                                           +                                                                  +
                                           -----------------------wakeup_proc----------------------------------
-----------------------------
process relations
parent:           proc->parent  (proc is children)
children:         proc->cptr    (proc is parent)
older sibling:    proc->optr    (proc is younger sibling)
younger sibling:  proc->yptr    (proc is older sibling)
-----------------------------
related syscall for process:
SYS_exit        : process exit,                           -->do_exit
SYS_fork        : create child process, dup mm            -->do_fork-->wakeup_proc
SYS_wait        : wait process                            -->do_wait
SYS_exec        : after fork, process execute a program   -->load a program and refresh the mm
SYS_clone       : create child thread                     -->do_fork-->wakeup_proc
SYS_yield       : process flag itself need resecheduling, -- proc->need_sched=1, then scheduler will rescheule this process
SYS_sleep       : process sleep                           -->do_sleep
SYS_kill        : kill process                            -->do_kill-->proc->flags |= PF_EXITING
                                                                 -->wakeup_proc-->do_wait-->do_exit
SYS_getpid      : get the process's pid

*/

// the process set's list
list_entry_t proc_list;

#define HASH_SHIFT 10
#define HASH_LIST_SIZE (1 << HASH_SHIFT)
#define pid_hashfn(x) (hash32(x, HASH_SHIFT))

// has list for process set based on pid
static list_entry_t hash_list[HASH_LIST_SIZE];

// idle proc
struct proc_struct *idleproc = NULL;
// init proc
struct proc_struct *initproc = NULL;
// current proc
struct proc_struct *current = NULL;

static int nr_process = 0;

void kernel_thread_entry(void);
void forkrets(struct trapframe *tf);
void enter_user_frame(struct trapframe *dst, const struct trapframe *src, size_t size)
    __attribute__((noreturn));
void switch_to(struct context *from, struct context *to);

//lab4 2412933: restore process switching for the Lab 6 scheduler
void
proc_run(struct proc_struct *proc)
{
    assert(proc != NULL && current != NULL && proc->state == PROC_RUNNABLE);
    if (proc != current)
    {
        bool intr_flag;
        local_intr_save(intr_flag);
        struct proc_struct *prev = current;
        current = proc;
        if (prev->pgdir != proc->pgdir)
        {
            lsatp(proc->pgdir);
            flush_tlb();
            asm volatile ("fence.i" ::: "memory");
        }
        switch_to(&prev->context, &proc->context);
        local_intr_restore(intr_flag);
    }
}

//lab5 function2 2413524 update alloc_proc
// alloc_proc - allocate a PCB and fill every field with a safe default.
static struct proc_struct *
alloc_proc(void)
{
    struct proc_struct *proc = kmalloc(sizeof(struct proc_struct));
    if (proc != NULL)
    {
        proc->state = PROC_UNINIT;
        proc->pid = -1;
        proc->runs = 0;
        proc->kstack = 0;
        proc->need_resched = 0;
        proc->parent = NULL;
        proc->mm = NULL;
        memset(&proc->context, 0, sizeof(struct context));
        proc->tf = NULL;
        // A kernel thread runs on the kernel root page table by default.
        proc->pgdir = boot_pgdir_pa;
        proc->flags = 0;
        list_init(&proc->list_link);
        list_init(&proc->hash_link);
        memset(proc->name, 0, sizeof(proc->name));

        // Lab5 exit/wait and process-relation fields.
        proc->exit_code = 0;
        proc->wait_state = 0;
        proc->cptr = proc->optr = proc->yptr = NULL;

        //lab6 function1-1 2413646: initialize the scheduler fields
        proc->rq = NULL;
        list_init(&proc->run_link);
        proc->time_slice = 0;
        skew_heap_init(&proc->lab6_run_pool);
        proc->lab6_stride = 0;
        proc->lab6_priority = 1;
    }
    return proc;
}

// set_proc_name - set the name of proc
char *
set_proc_name(struct proc_struct *proc, const char *name)
{
    memset(proc->name, 0, sizeof(proc->name));
    return memcpy(proc->name, name, PROC_NAME_LEN);
}

// get_proc_name - get the name of proc
char *
get_proc_name(struct proc_struct *proc)
{
    static char name[PROC_NAME_LEN + 1];
    memset(name, 0, sizeof(name));
    return memcpy(name, proc->name, PROC_NAME_LEN);
}

// set_links - set the relation links of process
static void
set_links(struct proc_struct *proc)
{
    list_add(&proc_list, &(proc->list_link));
    proc->yptr = NULL;
    if ((proc->optr = proc->parent->cptr) != NULL)
    {
        proc->optr->yptr = proc;
    }
    proc->parent->cptr = proc;
    nr_process++;
}

// remove_links - clean the relation links of process
static void
remove_links(struct proc_struct *proc)
{
    list_del(&(proc->list_link));
    if (proc->optr != NULL)
    {
        proc->optr->yptr = proc->yptr;
    }
    if (proc->yptr != NULL)
    {
        proc->yptr->optr = proc->optr;
    }
    else
    {
        proc->parent->cptr = proc->optr;
    }
    nr_process--;
}

// get_pid - alloc a unique pid for process
static int
get_pid(void)
{
    static_assert(MAX_PID > MAX_PROCESS);
    struct proc_struct *proc;
    list_entry_t *list = &proc_list, *le;
    static int next_safe = MAX_PID, last_pid = MAX_PID;
    if (++last_pid >= MAX_PID)
    {
        last_pid = 1;
        goto inside;
    }
    if (last_pid >= next_safe)
    {
    inside:
        next_safe = MAX_PID;
    repeat:
        le = list;
        while ((le = list_next(le)) != list)
        {
            proc = le2proc(le, list_link);
            if (proc->pid == last_pid)
            {
                if (++last_pid >= next_safe)
                {
                    if (last_pid >= MAX_PID)
                    {
                        last_pid = 1;
                    }
                    next_safe = MAX_PID;
                    goto repeat;
                }
            }
            else if (proc->pid > last_pid && next_safe > proc->pid)
            {
                next_safe = proc->pid;
            }
        }
    }
    return last_pid;
}



// forkret -- the first kernel entry point of a new thread/process
// NOTE: the addr of forkret is setted in copy_thread function
//       after switch_to, the current proc will execute here.
static void
forkret(void)
{
    forkrets(current->tf);
}

// hash_proc - add proc into proc hash_list
static void
hash_proc(struct proc_struct *proc)
{
    list_add(hash_list + pid_hashfn(proc->pid), &(proc->hash_link));
}

// unhash_proc - delete proc from proc hash_list
static void
unhash_proc(struct proc_struct *proc)
{
    list_del(&(proc->hash_link));
}

// find_proc - find proc frome proc hash_list according to pid
struct proc_struct *
find_proc(int pid)
{
    if (0 < pid && pid < MAX_PID)
    {
        list_entry_t *list = hash_list + pid_hashfn(pid), *le = list;
        while ((le = list_next(le)) != list)
        {
            struct proc_struct *proc = le2proc(le, hash_link);
            if (proc->pid == pid)
            {
                return proc;
            }
        }
    }
    return NULL;
}


// setup_kstack - alloc pages with size KSTACKPAGE as process kernel stack
static int
setup_kstack(struct proc_struct *proc)
{
    struct Page *page = alloc_pages(KSTACKPAGE);
    if (page != NULL)
    {
        proc->kstack = (uintptr_t)page2kva(page);
        return 0;
    }
    return -E_NO_MEM;
}

// put_kstack - free the memory space of process kernel stack
static void
put_kstack(struct proc_struct *proc)
{
    free_pages(kva2page((void *)(proc->kstack)), KSTACKPAGE);
}

// setup_pgdir - alloc one page as PDT
static int
setup_pgdir(struct mm_struct *mm)
{
    struct Page *page;
    if ((page = alloc_page()) == NULL)
    {
        return -E_NO_MEM;
    }
    pde_t *pgdir = page2kva(page);
    memcpy(pgdir, boot_pgdir_va, PGSIZE);

    mm->pgdir = pgdir;
    return 0;
}

// put_pgdir - free the memory space of PDT
static void
put_pgdir(struct mm_struct *mm)
{
    free_page(kva2page(mm->pgdir));
}

//lab5 function3 2413646 update copy_mm
static int
copy_mm(uint32_t clone_flags, struct proc_struct *proc)
{
    struct mm_struct *old_mm = current->mm;
    if (old_mm == NULL)
    {
        return 0;
    }
    if (clone_flags & CLONE_VM)
    {
        mm_count_inc(old_mm);
        proc->mm = old_mm;
        proc->pgdir = current->pgdir;
        return 0;
    }

    struct mm_struct *mm = mm_create();
    if (mm == NULL)
    {
        return -E_NO_MEM;
    }
    int ret = setup_pgdir(mm);
    if (ret != 0)
    {
        mm_destroy(mm);
        return ret;
    }
    ret = dup_mmap(mm, old_mm);
    if (ret != 0)
    {
        exit_mmap(mm);
        put_pgdir(mm);
        mm_destroy(mm);
        return ret;
    }

    set_mm_count(mm, 1);
    proc->mm = mm;
    proc->pgdir = PADDR(mm->pgdir);
    return 0;
}



//lab5 function2 2413646
static void
copy_thread(struct proc_struct *proc, uintptr_t stack, struct trapframe *tf)
{
    uintptr_t kstack_top = proc->kstack + KSTACKSIZE;
    proc->tf = (struct trapframe *)kstack_top - 1;
    *proc->tf = *tf;
    proc->tf->gpr.a0 = 0;
    proc->tf->gpr.sp = (tf->status & SSTATUS_SPP) ? kstack_top : stack;

    // switch_to enters forkret with room below the trapframe for its stack.
    proc->context.sp = (uintptr_t)proc->tf;
    proc->context.ra = (uintptr_t)forkret;
}


//lab5 function3 2413646
int
do_fork(uint32_t clone_flags, uintptr_t stack, struct trapframe *tf)
{
    if (tf == NULL || (current->mm == NULL && !(tf->status & SSTATUS_SPP)))
    {
        return -E_INVAL;
    }

    // Copy and publish the child in one single-hart critical section.
    bool intr_flag;
    local_intr_save(intr_flag);
    int ret = -E_NO_FREE_PROC;
    if (nr_process >= MAX_PROCESS)
    {
        goto fork_out;
    }

    ret = -E_NO_MEM;
    struct proc_struct *proc = alloc_proc();
    if (proc == NULL)
    {
        goto fork_out;
    }
    proc->parent = current;
    if ((ret = setup_kstack(proc)) != 0)
    {
        goto bad_fork_cleanup_proc;
    }
    if ((ret = copy_mm(clone_flags, proc)) != 0)
    {
        goto bad_fork_cleanup_kstack;
    }

    copy_thread(proc, stack, tf);
    ret = proc->pid = get_pid();
    hash_proc(proc);
    set_links(proc);
    wakeup_proc(proc);
    goto fork_out;

bad_fork_cleanup_kstack:
    put_kstack(proc);
bad_fork_cleanup_proc:
    kfree(proc);
fork_out:
    local_intr_restore(intr_flag);
    return ret;
}



#define __KERNEL_EXECVE(name, binary, size) ({           \
    cprintf("kernel_execve: pid = %d, name = \"%s\".\n", \
            current->pid, name);                         \
    kernel_execve(name, binary, (size_t)(size));         \
})

#define KERNEL_EXECVE(x) ({                                    \
    extern unsigned char _binary_obj___user_##x##_out_start[], \
        _binary_obj___user_##x##_out_size[];                   \
    __KERNEL_EXECVE(#x, _binary_obj___user_##x##_out_start,    \
                    _binary_obj___user_##x##_out_size);        \
})

#define __KERNEL_EXECVE2(x, xstart, xsize) ({   \
    extern unsigned char xstart[], xsize[];     \
    __KERNEL_EXECVE(#x, xstart, (size_t)xsize); \
})

#define KERNEL_EXECVE2(x, xstart, xsize) __KERNEL_EXECVE2(x, xstart, xsize)


// For lab6, set the process's priority (bigger value will get more CPU time)
void lab6_set_priority(uint32_t priority)
{
    cprintf("set priority to %d\n", priority);
    if (priority == 0)
        current->lab6_priority = 1;
    else
        current->lab6_priority = priority;
}

int
do_yield(void)
{
    current->need_resched = 1;
    return 0;
}

//lab5 function4 2412933: restore process termination requests
int
do_kill(int pid)
{
    bool intr_flag;
    int result = -E_INVAL;
    local_intr_save(intr_flag);
    struct proc_struct *proc = find_proc(pid);
    if (proc != NULL && proc != idleproc && proc != initproc &&
        proc->state != PROC_UNINIT && proc->state != PROC_ZOMBIE) {
        if (proc->flags & PF_EXITING) {
            result = -E_KILLED;
        } else {
            proc->flags |= PF_EXITING;
            if (proc->state == PROC_SLEEPING &&
                (proc->wait_state & WT_INTERRUPTED)) {
                wakeup_proc(proc);
            }
            result = 0;
        }
    }
    local_intr_restore(intr_flag);
    return result;
}

void
cpu_idle(void)
{
    while (1)
    {
        if (current->need_resched)
        {
            schedule();
        }
    }
}

//lab5 function2 2413524 update kernel_thread
// kernel_thread - create a kernel thread that will run fn(arg).
// The hand-built trapframe is consumed by do_fork/copy_thread; s0/s1 hold
// the entry/argument picked up by kernel_thread_entry.
int
kernel_thread(int (*fn)(void *), void *arg, uint32_t clone_flags)
{
    struct trapframe tf;
    memset(&tf, 0, sizeof(struct trapframe));
    tf.gpr.s0 = (uintptr_t)fn;
    tf.gpr.s1 = (uintptr_t)arg;
    // SPP=1: the new thread returns to supervisor mode.
    tf.status = (read_csr(sstatus) | SSTATUS_SPP | SSTATUS_SPIE) & ~SSTATUS_SIE;
    tf.epc = (uintptr_t)kernel_thread_entry;
    return do_fork(clone_flags | CLONE_VM, 0, &tf);
}

//lab5 function4 2413524: release_current_mm - release the current user address space
static void
release_current_mm(void)
{
    struct mm_struct *mm = current->mm;
    if (mm == NULL)
    {
        return;
    }

    // Keep executing on the shared kernel mappings while freeing the old root.
    current->pgdir = boot_pgdir_pa;
    asm volatile ("" ::: "memory");
    lsatp(boot_pgdir_pa);
    flush_tlb();
    asm volatile ("" ::: "memory");
    current->mm = NULL;

    assert(mm_count(mm) > 0);
    if (mm_count_dec(mm) == 0)
    {
        exit_mmap(mm);
        put_pgdir(mm);
        mm_destroy(mm);
    }
}

//lab5 function4 2413524: do_exit - turn current into a zombie and yield the CPU
int
do_exit(int error_code)
{
    if (current == idleproc || current == initproc)
    {
        panic("idle and init cannot exit");
    }

    intr_disable();
    release_current_mm();
    current->exit_code = error_code;
    current->wait_state = 0;
    current->state = PROC_ZOMBIE;

    struct proc_struct *parent = current->parent;
    if (parent != NULL && parent->state == PROC_SLEEPING && parent->wait_state == WT_CHILD)
    {
        wakeup_proc(parent);
    }

    while (current->cptr != NULL)
    {
        struct proc_struct *child = current->cptr;
        current->cptr = child->optr;
        if (current->cptr != NULL)
        {
            current->cptr->yptr = NULL;
        }

        // Only the family links change. The child stays registered under its PID.
        child->parent = initproc;
        child->yptr = NULL;
        child->optr = initproc->cptr;
        if (child->optr != NULL)
        {
            child->optr->yptr = child;
        }
        initproc->cptr = child;

        if (child->state == PROC_ZOMBIE && initproc->state == PROC_SLEEPING &&
            initproc->wait_state == WT_CHILD)
        {
            wakeup_proc(initproc);
        }
    }

    schedule();
    panic("zombie process returned from schedule");
}

//lab5 function2 2413524: do_wait - wait for and reclaim a zombie child
int
do_wait(int pid, int *code_store)
{
    struct mm_struct *mm = current->mm;
    if (pid != 0 && find_proc(pid) == NULL)
    {
        return -E_BAD_PROC;
    }

    bool intr_flag;
    local_intr_save(intr_flag);
    for (;;)
    {
        if (current->flags & PF_EXITING)
        {
            return do_exit(-E_KILLED);
        }

        struct proc_struct *proc = current->cptr;
        struct proc_struct *target = NULL;
        bool has_child = 0;

        while (proc != NULL)
        {
            if (pid == 0 || proc->pid == pid)
            {
                has_child = 1;
                if (proc->state == PROC_ZOMBIE)
                {
                    target = proc;
                    break;
                }
            }
            proc = proc->optr;
        }

        if (target != NULL)
        {
            // A zombie must have already released its user address space.
            assert(target->mm == NULL);

            if (code_store != NULL)
            {
                // COW-aware unified user write path; never dereference directly.
                if (!copy_to_user(mm, code_store, &target->exit_code,
                                  sizeof(int)))
                {
                    local_intr_restore(intr_flag);
                    return -E_INVAL;
                }
            }

            put_kstack(target);
            remove_links(target);
            unhash_proc(target);
            kfree(target);
            local_intr_restore(intr_flag);
            return 0;
        }

        if (!has_child)
        {
            local_intr_restore(intr_flag);
            return -E_BAD_PROC;
        }

        // No zombie yet: sleep until a child exits.
        current->state = PROC_SLEEPING;
        current->wait_state = WT_CHILD;
        schedule();
    }
}

//lab5 function2 2413524: alloc_user_pages - allocate and zero user pages
static int
alloc_user_pages(struct mm_struct *mm, uintptr_t start, uintptr_t end, uint32_t perm)
{
    for (uintptr_t va = start; va < end; va += PGSIZE)
    {
        struct Page *page = pgdir_alloc_page(mm->pgdir, va, perm | PTE_U);
        if (page == NULL)
        {
            return -E_NO_MEM;
        }
        memset(page2kva(page), 0, PGSIZE);
    }
    return 0;
}

//lab5 function2 2413524: load_segment - map and copy one ELF segment
static int
load_segment(struct mm_struct *mm, const unsigned char *binary, size_t size,
             const struct proghdr *ph)
{
    const uintptr_t stack_bottom = USTACKTOP - USTACKSIZE;
    if (ph->p_filesz > ph->p_memsz || ph->p_offset > size ||
        ph->p_filesz > size - ph->p_offset)
    {
        return -E_INVAL_ELF;
    }
    if (ph->p_memsz == 0)
    {
        return 0;
    }
    if (ph->p_va < USERBASE || ph->p_va >= stack_bottom ||
        ph->p_memsz > stack_bottom - ph->p_va)
    {
        return -E_INVAL_ELF;
    }

    uintptr_t start = ROUNDDOWN(ph->p_va, PGSIZE);
    uintptr_t end = ROUNDUP(ph->p_va + ph->p_memsz, PGSIZE);
    list_entry_t *list = &mm->mmap_list;
    for (list_entry_t *le = list_next(list); le != list; le = list_next(le))
    {
        struct vma_struct *vma = le2vma(le, list_link);
        if (start < vma->vm_end && vma->vm_start < end)
        {
            return -E_INVAL_ELF;
        }
    }

    uint32_t vm_flags = 0, perm = 0;
    if (ph->p_flags & ELF_PF_R)
    {
        vm_flags |= VM_READ;
        perm |= PTE_R;
    }
    if (ph->p_flags & ELF_PF_W)
    {
        vm_flags |= VM_WRITE;
        perm |= PTE_W;
    }
    if (ph->p_flags & ELF_PF_X)
    {
        vm_flags |= VM_EXEC;
        perm |= PTE_X;
    }
    if (perm == 0 || ((perm & PTE_W) && !(perm & PTE_R)))
    {
        return -E_INVAL_ELF;
    }

    int ret = mm_map(mm, start, end - start, vm_flags, NULL);
    if (ret != 0)
    {
        return ret;
    }
    if ((ret = alloc_user_pages(mm, start, end, perm)) != 0)
    {
        return ret;
    }

    // The backing pages are already zero, including the bytes beyond p_filesz.
    for (size_t copied = 0; copied < ph->p_filesz;)
    {
        uintptr_t va = ph->p_va + copied;
        size_t chunk = PGSIZE - PGOFF(va);
        if (chunk > ph->p_filesz - copied)
        {
            chunk = ph->p_filesz - copied;
        }
        char *dst = page2kva(get_page(mm->pgdir, va, NULL));
        memcpy(dst + PGOFF(va), binary + ph->p_offset + copied, chunk);
        copied += chunk;
    }
    return 0;
}

//lab5 function2 2413524: load_icode - build a fresh user address space from ELF
static int
load_icode(const unsigned char *binary, size_t size, struct mm_struct **mm_store,
           uintptr_t *entry_store)
{
    enum { ELFCLASS64 = 2, ELFDATA2LSB = 1, EV_CURRENT = 1, ET_EXEC = 2, EM_RISCV = 243 };
    struct elfhdr elf;
    if (size < sizeof(elf))
    {
        return -E_INVAL_ELF;
    }
    memcpy(&elf, binary, sizeof(elf));
    if (elf.e_magic != ELF_MAGIC || elf.e_elf[0] != ELFCLASS64 ||
        elf.e_elf[1] != ELFDATA2LSB || elf.e_elf[2] != EV_CURRENT ||
        elf.e_type != ET_EXEC || elf.e_machine != EM_RISCV ||
        elf.e_version != EV_CURRENT || elf.e_ehsize != sizeof(elf) ||
        elf.e_phentsize != sizeof(struct proghdr) || elf.e_phnum == 0 ||
        elf.e_phoff < sizeof(elf) || elf.e_phoff > size ||
        elf.e_phnum > (size - elf.e_phoff) / sizeof(struct proghdr) || (elf.e_entry & 1))
    {
        return -E_INVAL_ELF;
    }

    struct mm_struct *mm = mm_create();
    if (mm == NULL)
    {
        return -E_NO_MEM;
    }
    int ret = setup_pgdir(mm);
    if (ret != 0)
    {
        goto bad_mm;
    }

    bool entry_found = 0;
    for (size_t i = 0; i < elf.e_phnum; i++)
    {
        struct proghdr ph;
        memcpy(&ph, binary + elf.e_phoff + i * sizeof(ph), sizeof(ph));
        if (ph.p_type != ELF_PT_LOAD)
        {
            continue;
        }
        if ((ret = load_segment(mm, binary, size, &ph)) != 0)
        {
            goto bad_mmap;
        }
        if ((ph.p_flags & ELF_PF_X) && elf.e_entry >= ph.p_va &&
            elf.e_entry - ph.p_va < ph.p_filesz)
        {
            entry_found = 1;
        }
    }
    if (!entry_found)
    {
        ret = -E_INVAL_ELF;
        goto bad_mmap;
    }

    uintptr_t bottom = USTACKTOP - USTACKSIZE;
    if ((ret = mm_map(mm, bottom, USTACKSIZE, VM_READ | VM_WRITE | VM_STACK, NULL)) != 0 ||
        (ret = alloc_user_pages(mm, bottom + PGSIZE, USTACKTOP, PTE_R | PTE_W)) != 0)
    {
        goto bad_mmap;
    }

    *mm_store = mm;
    *entry_store = elf.e_entry;
    return 0;

bad_mmap:
    exit_mmap(mm);
    put_pgdir(mm);
bad_mm:
    mm_destroy(mm);
    return ret;
}

//lab5 function2 2413524: exec_user_readable - validate user-readable pointers
static bool
exec_user_readable(struct mm_struct *mm, uintptr_t start, size_t size)
{
    if (size == 0 || start < USERBASE || start >= USERTOP || size > USERTOP - start ||
        !user_mem_check(mm, start, size, 0))
    {
        return 0;
    }
    const pte_t required = PTE_V | PTE_U | PTE_R;
    for (uintptr_t va = ROUNDDOWN(start, PGSIZE); va < start + size; va += PGSIZE)
    {
        pte_t *ptep = get_pte(mm->pgdir, va, 0);
        if (ptep == NULL || (*ptep & required) != required)
        {
            return 0;
        }
    }
    return 1;
}

//lab5 function2 2413524: do_execve - replace the process image
int
do_execve(const char *name, size_t len, unsigned char *binary, size_t size)
{
    if (name == NULL || len == 0 || binary == NULL || current->tf == NULL)
    {
        return -E_INVAL;
    }
    struct mm_struct *old_mm = current->mm;
    if (old_mm != NULL && (!exec_user_readable(old_mm, (uintptr_t)name, len) ||
                           !exec_user_readable(old_mm, (uintptr_t)binary, size)))
    {
        return -E_INVAL;
    }

    char new_name[PROC_NAME_LEN + 1] = {0};
    memcpy(new_name, name, len < PROC_NAME_LEN ? len : PROC_NAME_LEN);
    struct mm_struct *mm;
    uintptr_t entry;
    int ret = load_icode(binary, size, &mm, &entry);
    if (ret != 0)
    {
        return ret;
    }

    bool intr_flag;
    local_intr_save(intr_flag);
    release_current_mm();
    set_mm_count(mm, 1);
    current->mm = mm;
    current->pgdir = PADDR(mm->pgdir);
    asm volatile ("" ::: "memory");
    lsatp(current->pgdir);
    flush_tlb();
    asm volatile ("fence.i" ::: "memory");
    set_proc_name(current, new_name);

    struct trapframe *tf = current->tf;
    memset(tf, 0, sizeof(*tf));
    tf->epc = entry;
    tf->gpr.sp = USTACKTOP;
    tf->status = (read_csr(sstatus) | SSTATUS_SPIE | SSTATUS_SUM) & ~(SSTATUS_SPP | SSTATUS_SIE);
    local_intr_restore(intr_flag);
    return 0;
}

//lab5 function2 2413524: kernel_execve - first kernel-to-user transition helper
static int
kernel_execve(const char *name, unsigned char *binary, size_t size)
{
    struct trapframe initial;
    struct trapframe *old_tf = current->tf;
    bool intr_flag;
    local_intr_save(intr_flag);
    current->tf = &initial;
    int ret = do_execve(name, strlen(name), binary, size);
    if (ret != 0)
    {
        current->tf = old_tf;
        local_intr_restore(intr_flag);
        return ret;
    }

    struct trapframe *stack_tf = (struct trapframe *)(current->kstack + KSTACKSIZE) - 1;
    current->tf = stack_tf;
    // Moving to the top can overwrite live C frames. The assembly handoff does not return.
    enter_user_frame(stack_tf, &initial, sizeof(initial));
}

//lab5 function2 2413524: user_main - select and run the user program
static int
user_main(void *arg)
{
    (void)arg;
#ifdef TEST
    return KERNEL_EXECVE2(TEST, TESTSTART, TESTSIZE);
#else
    return KERNEL_EXECVE(hello);
#endif
}

//lab5 function2 2413524: init_main - pid 1 reclamation loop
static int
init_main(void *arg)
{
    (void)arg;
    kmalloc_trim();
    size_t free_before = nr_free_pages();
    size_t allocated_before = kallocated();
    if (kernel_thread(user_main, NULL, 0) <= 0)
    {
        panic("cannot create user_main");
    }

    int ret;
    while ((ret = do_wait(0, NULL)) == 0)
    {
    }
    assert(ret == -E_BAD_PROC);
    cprintf("all user-mode processes have quit.\n");
    assert(initproc->cptr == NULL && nr_process == 2);
    kmalloc_trim();
    assert(nr_free_pages() == free_before && kallocated() == allocated_before);
    cprintf("init check memory pass.\n");

#ifdef DEBUG_GRADE
    sbi_shutdown();
#endif

    for (;;)
    {
        bool intr_flag;
        local_intr_save(intr_flag);
        current->state = PROC_SLEEPING;
        current->wait_state = WT_CHILD;
        schedule();
        local_intr_restore(intr_flag);
    }
}

//lab5 2413524 proc_init
// proc_init - initialise the process/hash lists, bring up idleproc, then
// create the first kernel thread running init_main.
void
proc_init(void)
{
    // set_proc_name reads PROC_NAME_LEN bytes from the input buffer.
    static const char idle_name[PROC_NAME_LEN + 1] = "idle";
    static const char init_name[PROC_NAME_LEN + 1] = "init";
    int i;
    list_init(&proc_list);
    for (i = 0; i < HASH_LIST_SIZE; i++)
    {
        list_init(hash_list + i);
    }

    if ((idleproc = alloc_proc()) == NULL)
    {
        panic("cannot alloc idleproc.\n");
    }
    idleproc->pid = 0;
    idleproc->state = PROC_RUNNABLE;
    idleproc->kstack = (uintptr_t)bootstack;
    idleproc->need_resched = 1;
    set_proc_name(idleproc, idle_name);
    nr_process++;
    current = idleproc;

    int pid = kernel_thread(init_main, NULL, 0);
    if (pid <= 0)
    {
        panic("create init_main failed.\n");
    }
    initproc = find_proc(pid);
    assert(initproc != NULL && initproc->pid == 1 && initproc->parent == idleproc);
    set_proc_name(initproc, init_name);
}
