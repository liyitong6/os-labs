#include <error.h>
#include <stdio.h>
#include <ulib.h>

//lab5 challenge 2413646: keep each observation on a separate user page
static volatile int cow_value __attribute__((aligned(4096)));
static int exit_code_page __attribute__((aligned(4096)));
static volatile int solo_page __attribute__((aligned(4096)));
static const int readonly_probe = 1234;

int main(void)
{
    cow_value = 7;
    exit_code_page = -1;
    solo_page = 11;

    int writer = fork();
    assert(writer >= 0);
    if (writer == 0)
    {
        assert(cow_value == 7);
        cow_value = 9;
        assert(cow_value == 9);
        exit(37);
    }

    // Keep a second mapping alive when waitpid writes to the parent's buffer.
    int observer = fork();
    assert(observer >= 0);
    if (observer == 0)
    {
        for (;;)
        {
            yield();
        }
    }

    assert(waitpid(writer, (int *)&readonly_probe) == -E_INVAL);
    assert(waitpid(writer, &exit_code_page) == 0 && exit_code_page == 37);
    assert(cow_value == 7);
    assert(kill(observer) == 0);
    assert(waitpid(observer, NULL) == 0);

    assert(solo_page == 11);
    solo_page = 12;
    assert(solo_page == 12);
    cprintf("cowtest pass.\n");
    return 0;
}
