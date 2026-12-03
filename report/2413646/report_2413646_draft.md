# Lab5 用户进程与 COW 实现小结（2413646）

## 1. 完成范围

本次接通了用户进程的首次启动、`fork()`、退出与等待，并补齐这些路径依赖的物理页分配、页表维护和内核内存回收。COW 部分负责在 `fork()` 时建立父子共享映射、处理建表失败，以及让内核在写回用户缓冲区前准备好可写映射。这里沿用 B 实现的系统调用分发、调度与 Trap 返回、COW 写缺页处理。具体实现提示见 [prompt_2413646.md](prompt_2413646.md)。

## 2. 用户进程生命周期

### 2.1 首次运行

`proc_init()` 让 `idle` 接管启动栈，再创建 `init`。新线程的内核栈中有首次执行所需的 `trapframe`，调度时通过 `switch_to()`、`forkret` 和 Trap 恢复路径进入 `kernel_thread_entry`。`init` 再启动执行 `user_main()` 的子进程，读取与当前构建目标对应的 ELF。装载器为各段建立映射、复制文件内容、清零 BSS 并准备用户栈，新映像就绪后才切换页表，由 `sret` 进入用户 ELF 入口。 [进程初始化](../../code/kern/process/proc.c#L980) · [ELF 装载](../../code/kern/process/proc.c#L747) · [首次进入用户态](../../code/kern/process/entry.S#L13)

### 2.2 复制、退出与等待

`fork()` 为子进程复制用户现场，并把子进程的 `a0` 设为 0。父进程的 `a0` 得到子 PID，父子从 `ecall` 后的同一条用户指令继续。普通 `fork()` 为子进程建立独立页表，物理数据页根据 COW 规则共享。 [地址空间复制](../../code/kern/process/proc.c#L387) · [用户现场复制](../../code/kern/process/proc.c#L433)

`do_exit()` 先切回内核页表，再释放用户地址空间引用、记录退出码并进入僵尸态。它唤醒等待子进程的父进程，并把孤儿交给 `init`。父进程在 `do_wait()` 中把检查子进程与进入睡眠放在同一临界区，避免错过唤醒。发现僵尸后先尝试写回退出码，成功才解除进程登记并释放子进程的内核栈和 PCB，因此写回失败时父进程可以重新等待同一个子进程。 [退出](../../code/kern/process/proc.c#L526) · [等待与回收](../../code/kern/process/proc.c#L579)

### 2.3 内存回收

物理页分配器沿用队友 A 在 lab5 分支提交的 Best-Fit 实现。页表部分补齐 COW 共享映射并修正分级页表回收。回收某个 VMA 时，只有整个下级页表为空才能释放对应页表页。批量 `forktest` 曾使 PMM 的空闲页数比基线少两页，GDB 同时在 SLOB 空闲链表中找到了两张完整空闲页。`init` 在启动用户进程之前和全部用户进程退出之后调用 `kmalloc_trim()`，将这类整页交回 PMM，再比较空闲页数与内核分配量。 [物理页分配](../../code/kern/mm/default_pmm.c) · [页表回收](../../code/kern/mm/pmm.c#L386) · [SLOB 整页回收](../../code/kern/mm/kmalloc.c#L197)

## 3. COW 设计

### 3.1 权限、写入和提交顺序

`VM_WRITE` 是 VMA 允许的操作，`PTE_W` 是 CPU 在当前页表项上能否直接写，`PTE_COW` 记录该映射需要在合法写入前解除 COW。普通 `fork()` 在子页表中复用已有物理页，对可写映射清除 `PTE_W` 并设置 `PTE_COW`，真正只读的页按原权限共享。所有子映射建好后，才修改父 PTE 并刷新本地 TLB。建表失败时撤销已建立的子映射和相应引用，父 PTE 还处于原状态。 [子映射](../../code/kern/mm/pmm.c#L428) · [父映射提交](../../code/kern/mm/vmm.c#L208)

用户存储触发缺页时，`cow_resolve_write()` 检查 VMA 和当前 PTE，按物理页引用数决定复制或原地恢复，成功后让原存储指令重试。内核写回退出码时走 `copy_to_user()`，在 `memcpy()` 前检查整个目标缓冲区并准备 COW 映射。目标检查失败时没有目标字节被写入。当前实验配置为单 hart，关键页表和引用计数操作受本地中断临界区保护。 [缺页分发](../../code/kern/trap/trap.c#L136) · [COW 处理](../../code/kern/mm/cow.c#L12) · [内核写回](../../code/kern/mm/vmm.c#L281)

### 3.2 状态图

状态按一条用户映射跟踪，`ref` 指该映射所指物理页的引用数。共享页分离后，写入方转入私有可写，旧页剩余映射按新的引用数继续保持共享 COW 或转入单引用 COW。

```mermaid
stateDiagram-v2
    state "私有可写 W=1 COW=0" as Writable
    state "共享 COW W=0 COW=1 ref>1" as Shared
    state "单引用 COW W=0 COW=1 ref=1" as Single
    state "真正只读 W=0 COW=0" as ReadOnly
    state "映射已解除" as Unmapped

    [*] --> Writable: 装载可写段
    [*] --> ReadOnly: 装载只读段
    Writable --> Shared: fork 成功，父子共享
    Writable --> Writable: fork 建表失败，撤销子映射
    Shared --> Writable: 合法写入，复制到私有页
    Shared --> Shared: 合法写入但分配失败，保留旧映射
    Shared --> Single: 其他映射退出或分离，ref 降到 1
    Single --> Writable: 合法写入，原地恢复写权限
    Single --> Shared: 再次 fork，共享同一页
    ReadOnly --> ReadOnly: fork 保留只读权限
    ReadOnly --> ReadOnly: 写请求被拒绝
    Writable --> Unmapped: 退出或替换地址空间
    Shared --> Unmapped: 解除这一条映射
    Single --> Unmapped: 退出或替换地址空间
    ReadOnly --> Unmapped: 解除这一条映射
```

移除本映射会减少相应物理页的引用，物理页在最后一条引用移除后才释放。图中的分配失败表示缺页处理返回错误时保留原映射。用户缺页路径会按内存不足处理并结束进程，随后由退出路径移除映射。 [缺页失败处理](../../code/kern/trap/trap.c#L136)

### 3.3 Dirty COW 何时错误放行

Dirty COW（CVE-2016-5195）的竞态发生在 Linux 内核为写入请求处理 COW 之后、重新查页表取得目标页之前。对于私有只读映射，旧版 `get_user_pages()` 在缺页处理报告已完成 COW 后，会清除这次查页请求的 `FOLL_WRITE`，让下一次查询可以取到写入所需的私有副本。**如果这个副本对应的映射在重查前已经失效，重查就可能看到原来的只读页。** 此时 `FOLL_WRITE` 已经被清除，查询按读权限接受当前页，但上层调用者仍要执行写入。错误放行发生在这次重查，后果是写入可能落到原页。 [Dirty COW FAQ](https://dirtycow.ninja/) · [Linux 修复提交](https://github.com/torvalds/linux/commit/19be0eaffa3ac7d8eb6784ad9bdbc7d67ed8e619)

### 3.4 Linux 修复与 uCore 的处理

Linux 修复保留 `FOLL_WRITE`，用独立的 `FOLL_COW` 记录缺页处理已完成 COW。重查时，如果当前 PTE 已经可写，就可以取得该页。对于内核发起的强制写，如果当前 PTE 仍不可写，只有本次请求确实完成过 COW，而且**当前 PTE** 的脏位能确认这一状态时才放行。这样，之前完成过 COW 的记录无法单独让重查取得一张只读原页。 [Linux 修复提交](https://github.com/torvalds/linux/commit/19be0eaffa3ac7d8eb6784ad9bdbc7d67ed8e619)

uCore 的 `waitpid()` 写回路径先核对目标 VMA 的 `VM_WRITE`，再检查当前 PTE。已有 `PTE_W` 的合法映射可直接使用，带 `PTE_COW` 的合法映射须先处理写权限。处理时，引用数大于 1 就复制到新页，引用数为 1 就在原页恢复写权限。`copy_to_user()` 只有在目标准备成功后才执行 `memcpy()`。真正只读的目标会在检查时被拒绝，`do_wait()` 返回 `-E_INVAL`，退出码未写入，子进程仍可被后续合法调用回收。 [VMA 权限检查](../../code/kern/mm/vmm.c#L379) · [COW 写入校验](../../code/kern/mm/cow.c#L59) · [内核写回](../../code/kern/mm/vmm.c#L281) · [等待与回收](../../code/kern/process/proc.c#L614)

## 4. 测试用例与运行

### 4.1 在 uCore 中模拟权限判定并验证

这里把问题转成一个能在 Lab5 运行的回归：**内核收到写回请求时，真正只读的目标能否被错误接受？** 状态图里对应的结果是「真正只读 → 拒绝写入，保持原状态」。`cowtest` 让子进程以退出码 `37` 结束，然后让父进程用两个不同的地址接收同一个退出码。只读地址模拟需要被拒绝的写请求，合法 COW 地址用来验证修复逻辑也能正常完成应该允许的写入。另一个子进程保持存活，使第二次写回时目标页仍有多个引用。下面是用例的原有断言。 [cowtest.c](../../code/user/cowtest.c#L17)

```c
assert(waitpid(writer, (int *)&readonly_probe) == -E_INVAL);
assert(waitpid(writer, &exit_code_page) == 0 && exit_code_page == 37);
assert(cow_value == 7);
```

第一条确认只读目标被拒绝，第二条同时确认第一次失败没有提前回收子进程、合法缓冲区确实收到 `37`。第三条检查子进程此前把自己的值改成 `9` 后，父进程仍读到原值 `7`。这个可执行回归验证的是 uCore 的权限判定和写回隔离，Linux 的竞态发生条件见第 3.3 节。 [断言源码](../../code/user/cowtest.c#L38)

| 检查 | 用例如何触发 | 预期 |
| --- | --- | --- |
| 用户写隔离 | 父页中的值初始为 7，子进程写 9 | 子读到 9，父仍读到 7。 |
| 只读目标拒绝 | 先让 `waitpid()` 用真正只读地址接收退出码 | 返回 `-E_INVAL`，目标子进程仍可被下一次合法等待回收。 |
| 内核写入 COW 缓冲区 | 观察子进程继续存活并保留一条映射，父进程改用合法共享缓冲区 | `waitpid()` 成功，父缓冲区收到 37。 |
| 单引用的首次写入 | 回收两个子进程后，父进程写自己仍带 COW 标记的页 | 写入成功。物理地址是否保持不变由 GDB 观测确认。 |

全部断言通过后才输出 `cowtest pass.`。用户态断言验证返回值与数据隔离，GDB 页表记录验证这些结果确实经过共享、分离和原地恢复三种路径。随后由 `init` 检查用户进程和内存回收。 [cowtest.c](../../code/user/cowtest.c#L38) · [回收检查](../../code/kern/process/proc.c#L959)

### 4.2 运行命令

在已配置 RISC-V GCC 和 QEMU 的 WSL 终端执行：

```bash
cd /mnt/d/OS-Lab/osprojects/lab5/code
export GCCPREFIX=/opt/riscv/toolchain/bin/riscv64-unknown-elf-
export PATH="/opt/riscv/qemu-4.1.1/bin:${GCCPREFIX%/*}:$PATH"
```

官方评分运行 13 项。如果 Windows 检出把 `tools/grade.sh` 转成了 CRLF，先执行 `sed -i 's/\r$//' tools/grade.sh` 将其恢复为 LF，然后运行：

```bash
DEFS=-DDEBUG_GRADE make grade
```

COW 专项和 Dirty COW 权限回归共用下面一次启动：

```bash
make build-cowtest && make qemu
```

看到 `cowtest pass.` 和 `init check memory pass.`，说明用例断言和进程退出后的内存回收检查均已通过。

### 4.3 已有结果与截图

13 个官方用例为 **130/130**，另有 `cowtest`、`exit` 和 `forktest` 的运行结果及内存回收通过记录。GDB 确认了父子共享时 PTE 指向相同物理页、合法写入后写入方换页、只读映射无 `W/COW` 位，以及单引用恢复时物理地址不变。通过注入一次 `-E_NO_MEM` 检查了建表失败回滚，父 PTE 保持原样，暂增的引用由 2 回到 1。
