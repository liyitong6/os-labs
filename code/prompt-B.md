# Lab6 B 部分 Prompt

我负责 B 部分，包括 RR 时间片轮转、do_yield()、cpu_idle()，以及合并后的整机评分。环境是 WSL2 Ubuntu 22.04，使用 RISC-V 交叉编译器和 QEMU。

一、RR 调度规格

在 kern/schedule/default_sched.c 中检查这五个接口，并确认它们正确注册到 default_sched_class：

1. RR_init() 初始化就绪队列和进程计数。
2. RR_enqueue() 把可运行进程加入队尾，维护进程归属和队列计数。时间片耗尽或超出队列上限时，按骨架约定重置时间片。检查重复入队时的行为。
3. RR_dequeue() 将属于当前队列的进程移出，复位链表节点并更新计数。检查对错误队列执行出队时的行为。
4. RR_pick_next() 选择队首进程，空队列返回 NULL。选取和出队由各自的接口负责。
5. RR_proc_tick() 处理当前进程的时间片。时间片耗尽时设置 need_resched，由公共调度框架在对应的时机调用 schedule()。

二、进程管理衔接

在 kern/process/proc.c 中检查 do_yield() 和 cpu_idle()。do_yield() 设置当前进程的 need_resched，让它请求重新调度。cpu_idle() 在空闲进程需要重新调度时调用 schedule()。

以 Lab6 现有接口和组内合并代码为基础。保留原有的 lab6 标记和已填写的学号。补丁范围限于 B 负责的代码。如果问题出现在时钟中断、公共调度框架或 Stride 中，请给出具体文件和依据，方便交给对应负责人。

三、验证与交付

1. 检查空队列、多个进程依次入队和选取、队列计数、重复入队、时间片耗尽，以及进程主动让出 CPU 的路径。
2. 先检查 B 涉及的两个源文件是否可交叉编译。整组合并后，在 code/ 下运行：
   make grade QEMU=/opt/qemu/bin/qemu-system-riscv64
3. 区分 RR 自动测试和 QEMU 中实际启用的调度类。当前合并版默认启用 Stride，因此 priority 的批次数用于说明 Stride 的 CPU 份额。若验证 RR 的整机轮转，要确认启动日志显示 RR_scheduler。
4. 输出逐项检查结果、必要的代码补丁，以及实际执行的命令和观察到的结果。遇到问题时，记录报错、定位依据、修复和复测结果。未执行的项目标为待验证。

最后用两个可运行进程举例，解释一个进程耗尽时间片后，如何设置 need_resched、回到队尾，再由队首进程接着运行。用这个例子帮助我准备 RR 部分的答辩。
