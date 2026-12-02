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
void switch_to(struct context *from, struct context *to);

static int init_main(void *arg);
static int user_main(void *arg);
static int load_icode(struct mm_struct *mm, unsigned char *binary, size_t size);

//lab4 请补充你在lab4中的代码
/* BEGIN LAB5 B: 2412933 */
void cpu_idle(void) {
    //lab4 dependency 2412933
    for (;;) {
        if (current->need_resched) {
            schedule();
        }
    }
}

void proc_run(struct proc_struct *proc) {
    //lab4 dependency 2412933
    assert(proc != NULL && current != NULL);
    assert(proc->state == PROC_RUNNABLE);
    if (proc != current) {
        bool intr_flag;
        local_intr_save(intr_flag);
        struct proc_struct *prev = current;
        current = proc;
        asm volatile ("" ::: "memory");
        uintptr_t target_satp = ((uintptr_t)SATP_MODE_SV39 << 60) |
                                (proc->pgdir >> RISCV_PGSHIFT);
        write_csr(satp, target_satp);
        flush_tlb();
        asm volatile ("" ::: "memory");
        switch_to(&prev->context, &proc->context);
        local_intr_restore(intr_flag);
    }
}

int do_yield(void) {
    //lab5 function4 2412933
    assert(current != NULL);
    current->need_resched = 1;
    /* trap() schedules after the syscall; injected tests also require this. */
    return 0;
}

int do_kill(int pid) {
    //lab5 function4 2412933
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
/* END LAB5 B */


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
        memset(proc->name, 0, sizeof(proc->name));

        // Lab5 exit/wait and process-relation fields.
        proc->exit_code = 0;
        proc->wait_state = 0;
        proc->cptr = proc->optr = proc->yptr = NULL;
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
    tf.status = (read_csr(sstatus) | SSTATUS_SPP | SSTATUS_SPIE);
    return do_fork(clone_flags | CLONE_VM, 0, &tf);
}

//lab5 2413524 proc_init
// proc_init - initialise the process/hash lists, bring up idleproc, then
// create the first kernel thread running init_main.
void
proc_init(void)
{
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
    idleproc->kstack = (uintptr_t)bootstacktop;
    idleproc->need_resched = 1;
    set_proc_name(idleproc, "idle");
    nr_process++;
    current = idleproc;

    int pid = kernel_thread(init_main, "Hello world!!", 0);
    if (pid <= 0)
    {
        panic("create init_main failed.\n");
    }
    initproc = find_proc(pid);
    set_proc_name(initproc, "init");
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

//lab5 function3 YOUR CODE update copy_mm



//lab5 function2 2413524
// do_wait - wait for a child (pid==0 means any child), reclaim its zombie
// resources and optionally return its exit code.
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

//lab5 function3 YOUR CODE


//lab5 function4 2413524
// do_exit - terminate the current process. It never returns: tear down the
// user address space, become a zombie, reparent children, wake the parent
// and then switch away.
int
do_exit(int error_code)
{
    if (current == idleproc)
    {
        panic("idleproc exit.\n");
    }
    if (current == initproc)
    {
        panic("initproc exit.\n");
    }

    struct mm_struct *mm = current->mm;
    if (mm != NULL)
    {
        // Switch to the kernel page table before freeing the active one.
        lsatp(boot_pgdir_pa);
        current->pgdir = boot_pgdir_pa;

        exit_mmap(mm);
        put_pgdir(mm);
        set_mm_count(mm, 0);
        mm_destroy(mm);
        current->mm = NULL;
    }

    current->state = PROC_ZOMBIE;
    current->exit_code = error_code;

    bool intr_flag;
    local_intr_save(intr_flag);
    {
        struct proc_struct *parent = current->parent;

        // Reparent every child to initproc and splice it into init's list.
        struct proc_struct *child = current->cptr;
        while (child != NULL)
        {
            struct proc_struct *next = child->optr;
            child->parent = initproc;
            child->yptr = NULL;
            child->optr = initproc->cptr;
            if (initproc->cptr != NULL)
            {
                initproc->cptr->yptr = child;
            }
            initproc->cptr = child;
            if (child->state == PROC_ZOMBIE)
            {
                wakeup_proc(initproc);
            }
            child = next;
        }
        current->cptr = NULL;

        if (parent != NULL)
        {
            wakeup_proc(parent);
        }
    }
    local_intr_restore(intr_flag);

    schedule();
    panic("do_exit will not return!! %d.\n", current->pid);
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


//lab5 function2 2413524
// load_icode - parse an in-memory ELF, map its segments and user stack,
// and build the trapframe that returns to user mode.
static int
load_icode(struct mm_struct *mm, unsigned char *binary, size_t size)
{
    assert(mm != NULL);
    pde_t *pgdir = mm->pgdir;

    struct elfhdr *elf = (struct elfhdr *)binary;
    if (elf->e_magic != ELF_MAGIC)
    {
        return -E_INVAL_ELF;
    }
    if (elf->e_phoff == 0 || elf->e_phnum == 0)
    {
        return -E_INVAL_ELF;
    }
    if (elf->e_phoff + (size_t)elf->e_phnum * sizeof(struct proghdr) > size)
    {
        return -E_INVAL_ELF;
    }

    struct proghdr *ph = (struct proghdr *)(binary + elf->e_phoff);
    int i;
    for (i = 0; i < elf->e_phnum; i++)
    {
        struct proghdr *seg = ph + i;
        if (seg->p_type != ELF_PT_LOAD || seg->p_memsz == 0)
        {
            continue;
        }

        // Convert ELF flags to VM and PTE permissions.
        uint32_t vm_flags = 0;
        uint32_t perm = PTE_U;
        if (seg->p_flags & ELF_PF_R)
        {
            vm_flags |= VM_READ;
            perm |= PTE_R;
        }
        if (seg->p_flags & ELF_PF_W)
        {
            vm_flags |= VM_WRITE;
            perm |= PTE_W;
        }
        if (seg->p_flags & ELF_PF_X)
        {
            vm_flags |= VM_EXEC;
            perm |= PTE_X;
        }
        // A writable Sv39 PTE must also be readable.
        if (perm & PTE_W)
        {
            perm |= PTE_R;
        }

        uintptr_t va = ROUNDDOWN(seg->p_va, PGSIZE);
        uintptr_t end = ROUNDUP(seg->p_va + seg->p_memsz, PGSIZE);

        // The image is linked below USERBASE: add the VMA directly rather
        // than through mm_map's USER_ACCESS gate.
        struct vma_struct *vma = vma_create(va, end, vm_flags);
        if (vma == NULL)
        {
            return -E_NO_MEM;
        }
        insert_vma_struct(mm, vma);

        // Allocate and zero every page first; this also clears BSS/partials.
        for (uintptr_t t = va; t < end; t += PGSIZE)
        {
            struct Page *page = pgdir_alloc_page(pgdir, t, perm);
            if (page == NULL)
            {
                return -E_NO_MEM;
            }
            memset(page2kva(page), 0, PGSIZE);
        }

        // Copy file-backed bytes; the remaining memsz is zeroed BSS.
        memcpy((void *)seg->p_va, binary + seg->p_offset, seg->p_filesz);
    }

    // User stack: build the VMA and allocate every page (no demand paging).
    uintptr_t stack_bottom = USTACKTOP - USTACKSIZE;
    struct vma_struct *stack_vma =
        vma_create(stack_bottom, USTACKTOP, VM_READ | VM_WRITE | VM_STACK);
    if (stack_vma == NULL)
    {
        return -E_NO_MEM;
    }
    insert_vma_struct(mm, stack_vma);
    for (uintptr_t t = stack_bottom; t < USTACKTOP; t += PGSIZE)
    {
        if (pgdir_alloc_page(pgdir, t, PTE_USER) == NULL)
        {
            return -E_NO_MEM;
        }
    }

    // Build the trapframe at the top of the kernel stack.
    struct trapframe *tf = (struct trapframe *)(current->kstack +
                                               KSTACKSIZE - sizeof(struct trapframe));
    memset(tf, 0, sizeof(struct trapframe));
    tf->gpr.sp = USTACKTOP;
    tf->epc = elf->e_entry;
    // SPP=0 (user mode), SPIE=1 (interrupts on after sret); keep SUM etc.
    tf->status = (read_csr(sstatus) & ~SSTATUS_SPP) | SSTATUS_SPIE;
    current->tf = tf;
    return 0;
}

// do_execve - load a new program into the current process.
int
do_execve(const char *name, size_t len, unsigned char *binary, size_t size)
{
    struct mm_struct *mm = current->mm;
    char local_name[PROC_NAME_LEN + 1];
    memset(local_name, 0, sizeof(local_name));
    unsigned char *kbuf;

    if (mm != NULL)
    {
        // User syscall: stage name and binary before releasing the old mm.
        if (len > PROC_NAME_LEN)
        {
            len = PROC_NAME_LEN;
        }
        if (!copy_from_user(mm, local_name, name, len, 0))
        {
            return -E_INVAL;
        }
        kbuf = kmalloc(size);
        if (kbuf == NULL)
        {
            return -E_NO_MEM;
        }
        if (!copy_from_user(mm, kbuf, binary, size, 0))
        {
            kfree(kbuf);
            return -E_INVAL;
        }
    }
    else
    {
        // First kernel boot: name/binary are kernel pointers, use directly.
        if (len > PROC_NAME_LEN)
        {
            len = PROC_NAME_LEN;
        }
        memcpy(local_name, name, len);
        kbuf = binary;
    }

    struct mm_struct *new_mm = mm_create();
    if (new_mm == NULL)
    {
        goto bad_cleanup;
    }
    if (setup_pgdir(new_mm) != 0)
    {
        mm_destroy(new_mm);
        goto bad_cleanup;
    }

    int ret = load_icode(new_mm, kbuf, size);
    if (mm != NULL)
    {
        kfree(kbuf);
    }
    if (ret != 0)
    {
        put_pgdir(new_mm);
        mm_destroy(new_mm);
        return ret;
    }

    if (mm != NULL)
    {
        // Switch to the kernel page table, then tear down the old space.
        lsatp(boot_pgdir_pa);
        exit_mmap(mm);
        put_pgdir(mm);
        set_mm_count(mm, 0);
        mm_destroy(mm);
    }

    current->mm = new_mm;
    set_mm_count(new_mm, 1);
    current->pgdir = PADDR(new_mm->pgdir);
    lsatp(current->pgdir);
    set_proc_name(current, local_name);
    return 0;

bad_cleanup:
    if (mm != NULL)
    {
        kfree(kbuf);
    }
    return -E_NO_MEM;
}

// kernel_execve - kernel-side entry used by the first user-program launch.
static int
kernel_execve(const char *name, unsigned char *binary, size_t size)
{
    int ret = do_execve(name, strlen(name), binary, size);
    if (ret != 0)
    {
        return ret;
    }
    // Explicit restore: move to the frame and return to user mode.
    forkrets(current->tf);
    panic("kernel_execve failed.\n");
}

// user_main - kernel thread that execs the first user program.
static int
user_main(void *arg)
{
    KERNEL_EXECVE(exit);
    panic("user_main execve failed.\n");
}

// init_main - the second kernel thread: start user_main and reap children.
static int
init_main(void *arg)
{
    cprintf("Hello world!!\n");
    int ret = kernel_thread(user_main, NULL, 0);
    if (ret != 0)
    {
        panic("kernel_thread failed.\n");
    }
    while (do_wait(0, NULL) == 0)
    {
        ;
    }
    cprintf("init_main exit.\n");
    return 0;
}



