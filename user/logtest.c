#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/param.h"
#include "user/user.h"

// Call nice(pid, inc) and fail the test unless it returns want.
void expect_nice(int pid, int inc, int want)
{
    int got = nice(pid, inc);
    if (got != want)
    {
        printf("logtest: FAIL nice(%d, %d) = %d, expected %d\n", pid, inc,
               got, want);
        exit(1);
    }
}

// Wait for a child and fail the test unless it exited with status 0.
void expect_child_ok(const char* what)
{
    int status;
    if (wait(&status) < 0 || status != 0)
    {
        printf("logtest: FAIL %s\n", what);
        exit(1);
    }
}

void test_logging(void)
{
    for (int i = 0; i < 2; i++)
    {
        if (startLogging() != 0)
        {
            printf("logtest: startLogging failed\n");
            exit(1);
        }

        printf("logtest: logging is on (round %d)\n", i + 1);

        if (stopLogging() != 0)
        {
            printf("logtest: stopLogging failed\n");
            exit(1);
        }

        printf("logtest: logging is off (round %d)\n", i + 1);
    }
}

// Increments of each sign, clamping, exact bounds, and overflow.
void test_nice_self(void)
{
    int pid = getpid();

    expect_nice(pid, 0, 0); // starts at 0

    expect_nice(pid, 5, 5);   // positive
    expect_nice(pid, -8, -3); // negative
    expect_nice(pid, 0, -3);  // zero leaves value unchanged

    expect_nice(pid, 100, NICE_MAX); // clamp high
    expect_nice(pid, 1, NICE_MAX);   // stays at top
    expect_nice(pid, -100, NICE_MIN); // clamp low
    expect_nice(pid, -1, NICE_MIN);   // stays at bottom

    expect_nice(pid, 20, 0);          // back to 0
    expect_nice(pid, 19, NICE_MAX);   // exactly reaches top
    expect_nice(pid, -39, NICE_MIN);  // exactly reaches bottom

    expect_nice(pid, 2147483647, NICE_MAX);      // INT_MAX, no overflow
    expect_nice(pid, -2147483647 - 1, NICE_MIN); // INT_MIN, no overflow

    expect_nice(pid, 20, 0); // reset for later tests
    printf("logtest: nice on self OK\n");
}

// A forked child starts at 0, and nice works on another live process.
void test_nice_fork(void)
{
    int to_child[2], to_parent[2];
    int start;
    char c;

    expect_nice(getpid(), 4, 4); // parent is non-zero before forking

    if (pipe(to_child) < 0 || pipe(to_parent) < 0)
    {
        printf("logtest: FAIL pipe\n");
        exit(1);
    }

    int child = fork();
    if (child < 0)
    {
        printf("logtest: FAIL fork\n");
        exit(1);
    }
    if (child == 0)
    {
        close(to_child[1]);
        close(to_parent[0]);

        // report our starting value before the parent changes it
        start = nice(getpid(), 0);
        write(to_parent[1], &start, sizeof(start));

        // block until the parent has changed our nice value
        read(to_child[0], &c, 1);
        exit(nice(getpid(), 0) == 7 ? 0 : 1);
    }

    close(to_child[0]);
    close(to_parent[1]);

    // not inherited from parent
    if (read(to_parent[0], &start, sizeof(start)) != sizeof(start) ||
        start != 0)
    {
        printf("logtest: FAIL child started at %d, expected 0\n", start);
        exit(1);
    }

    expect_nice(child, 7, 7); // set another (sleeping) process's value
    write(to_child[1], "x", 1);
    close(to_child[1]);
    close(to_parent[0]);
    expect_child_ok("child did not see nice 7");

    expect_nice(getpid(), 0, 4); // parent unaffected by child
    expect_nice(getpid(), -4, 0);
    printf("logtest: nice across fork OK\n");
}

// Pids that are not live processes return NICE_ERR.
void test_nice_bad_pid(void)
{
    expect_nice(0, 1, NICE_ERR);
    expect_nice(-1, 1, NICE_ERR);
    expect_nice(99999, 1, NICE_ERR);

    // zombie: child has exited but has not been waited for yet
    int child = fork();
    if (child < 0)
    {
        printf("logtest: FAIL fork\n");
        exit(1);
    }
    if (child == 0)
        exit(0);
    pause(10);
    expect_nice(child, 1, NICE_ERR);
    expect_child_ok("zombie child");

    // reaped: slot has been freed
    expect_nice(child, 1, NICE_ERR);
    printf("logtest: nice on bad pids OK\n");
}

// nice prints a kernel message only while logging is enabled.
void test_nice_logging(void)
{
    int pid = getpid();

    printf("logtest: logging off, expect no kernel message:\n");
    expect_nice(pid, 1, 1);

    startLogging();
    printf("logtest: logging on, expect \"nice set to 2 for %d\":\n", pid);
    expect_nice(pid, 1, 2);
    stopLogging();

    expect_nice(pid, -2, 0);
}

int main(int argc, char** argv)
{
    test_logging();
    test_nice_self();
    test_nice_fork();
    test_nice_bad_pid();
    test_nice_logging();

    printf("logtest: OK\n");
    exit(0);
}
