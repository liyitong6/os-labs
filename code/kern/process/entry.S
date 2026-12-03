#include <riscv.h>

.text
.globl kernel_thread_entry
kernel_thread_entry:        # void kernel_thread(void)
	move a0, s1
	jalr s0

	jal do_exit

    //lab5 function2 2413646: install the first user frame without using the C stack
    .globl enter_user_frame
enter_user_frame:
    // a0 = canonical frame, a1 = staged frame, a2 = frame size in bytes.
    // The destination is at or above the source. Copy backward in case they overlap.
1:
    addi a2, a2, -REGBYTES
    add t0, a1, a2
    LOAD t1, 0(t0)
    add t0, a0, a2
    STORE t1, 0(t0)
    bnez a2, 1b
    j forkrets
