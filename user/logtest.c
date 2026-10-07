#include <stdarg.h>

#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/param.h"
#include "user/user.h"

void vprintf(int, const char*, va_list);

#define LONG_WORK  200000000 // roughly 10 ticks of CPU work
#define SHORT_WORK 20000000  // roughly 1 tick of CPU work

// Turn logging off, report a failure, and exit, so that a failed test
// never leaves kernel logging enabled.
void fail(const char* fmt, ...)
{
    va_list ap;

    stopLogging();
    printf("logtest: FAIL ");
    va_start(ap, fmt);
    vprintf(1, fmt, ap);
    va_end(ap);
    printf("\n");
    exit(1);
}

// Call nice(pid, inc) and fail the test unless it returns want.
void expect_nice(int pid, int inc, int want)
{
    int got = nice(pid, inc);
    if (got != want)
        fail("nice(%d, %d) = %d, expected %d", pid, inc, got, want);
}

// Wait for a child and fail the test unless it exited with status 0.
void expect_child_ok(const char* what)
{
    int status;
    if (wait(&status) < 0 || status != 0)
        fail("%s", what);
}

void spin(int n)
{
    for (volatile int j = 0; j < n; j++)
        ;
}

// What a worker child sends back to the parent.
struct report
{
    int pid;
    int start; // tick when the child began its work
    int end;   // tick when the child finished its work
};

// Fork a child that blocks on gate until the parent releases it, then
// (if token is not 0) waits on or signals token, spins for work
// iterations, and writes a report to rep.
// token_mode: 0 = none, 1 = read a byte first, 2 = write a byte after.
int spawn_worker(int gate[2], int rep[2], int token[2], int token_mode,
                 int work)
{
    int pid = fork();
    if (pid < 0)
        fail("fork");
    if (pid == 0)
    {
        struct report r;
        char c;

        close(gate[1]);
        close(rep[0]);
        read(gate[0], &c, 1); // wait until our nice value is set

        r.pid = getpid();
        r.start = uptime();
        if (token_mode == 1)
            read(token[0], &c, 1);
        spin(work);
        if (token_mode == 2)
            write(token[1], "t", 1);
        r.end = uptime();

        write(rep[1], &r, sizeof(r));
        exit(0);
    }
    return pid;
}

void read_report(int rep[2], struct report* r)
{
    if (read(rep[0], r, sizeof(*r)) != sizeof(*r))
        fail("reading child report");
}

// Row 2: increments of each sign, clamping, exact bounds, and overflow.
void test_nice_self(void)
{
    int pid = getpid();

    expect_nice(pid, 0, 0); // starts at 0

    expect_nice(pid, 5, 5);   // positive
    expect_nice(pid, -8, -3); // negative
    expect_nice(pid, 0, -3);  // zero leaves value unchanged

    expect_nice(pid, 100, NICE_MAX);  // clamp high
    expect_nice(pid, 1, NICE_MAX);    // stays at top
    expect_nice(pid, -100, NICE_MIN); // clamp low
    expect_nice(pid, -1, NICE_MIN);   // stays at bottom

    expect_nice(pid, 20, 0);         // back to 0
    expect_nice(pid, 19, NICE_MAX);  // exactly reaches top
    expect_nice(pid, -39, NICE_MIN); // exactly reaches bottom

    expect_nice(pid, 2147483647, NICE_MAX);      // INT_MAX, no overflow
    expect_nice(pid, -2147483647 - 1, NICE_MIN); // INT_MIN, no overflow

    expect_nice(pid, 20, 0);
    printf("logtest clamp: OK\n");
}

// Row 1: a forked child starts at 0, and nice works on another process.
void test_nice_fork(void)
{
    int to_child[2], to_parent[2];
    int start;
    char c;

    expect_nice(getpid(), 4, 4); // parent is non-zero before forking

    if (pipe(to_child) < 0 || pipe(to_parent) < 0)
        fail("pipe");

    int child = fork();
    if (child < 0)
        fail("fork");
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
        fail("child started at %d, expected 0", start);

    expect_nice(child, 7, 7); // set another (sleeping) process's value
    write(to_child[1], "x", 1);
    close(to_child[1]);
    close(to_parent[0]);
    expect_child_ok("child did not see nice 7");

    expect_nice(getpid(), 0, 4); // parent unaffected by child
    expect_nice(getpid(), -4, 0);
    printf("logtest fork: OK\n");
}

// Row 3: pids that are not live processes return NICE_ERR.
void test_nice_bad_pid(void)
{
    expect_nice(0, 1, NICE_ERR);
    expect_nice(-1, 1, NICE_ERR);
    expect_nice(99999, 1, NICE_ERR);

    // zombie: child has exited but has not been waited for yet
    int child = fork();
    if (child < 0)
        fail("fork");
    if (child == 0)
        exit(0);
    pause(10);
    expect_nice(child, 1, NICE_ERR);
    expect_child_ok("zombie child");

    // reaped: slot has been freed
    expect_nice(child, 1, NICE_ERR);
    printf("logtest badpid: OK\n");
}

// Row 4: two children with equal nice values take turns.
void test_rr(void)
{
    int gate[2], rep[2];
    int pids[2];
    struct report r[2];

    startLogging();
    expect_nice(getpid(), -20, NICE_MIN); // keep the CPU while setting up
    if (pipe(gate) < 0 || pipe(rep) < 0)
        fail("pipe");

    for (int i = 0; i < 2; i++)
        pids[i] = spawn_worker(gate, rep, 0, 0, LONG_WORK);
    for (int i = 0; i < 2; i++)
        expect_nice(pids[i], 5, 5);
    write(gate[1], "xx", 2);

    read_report(rep, &r[0]);
    read_report(rep, &r[1]);
    expect_child_ok("rr child");
    expect_child_ok("rr child");
    expect_nice(getpid(), 20, 0);
    stopLogging();

    printf("logtest rr: pid %d ticks %d-%d, pid %d ticks %d-%d\n", r[0].pid,
           r[0].start, r[0].end, r[1].pid, r[1].start, r[1].end);
    // with round-robin, the second child starts before the first finishes
    if (r[1].start >= r[0].end)
        fail("pid %d started at %d, after pid %d finished at %d", r[1].pid,
             r[1].start, r[0].pid, r[0].end);
    printf("logtest rr: OK\n");
}

// Round-robin among equal nice values must survive a higher-priority
// process waking up every tick. The parent (nice -20) wakes from pause(1)
// repeatedly while two nice-5 children run; both children should start
// before either finishes.
void test_rr_wake(void)
{
    int gate[2], rep[2];
    int pids[2];
    struct report r[2];

    startLogging();
    expect_nice(getpid(), -20, NICE_MIN);
    if (pipe(gate) < 0 || pipe(rep) < 0)
        fail("pipe");

    for (int i = 0; i < 2; i++)
        pids[i] = spawn_worker(gate, rep, 0, 0, LONG_WORK);
    for (int i = 0; i < 2; i++)
        expect_nice(pids[i], 5, 5);
    write(gate[1], "xx", 2);

    for (int i = 0; i < 20; i++)
        pause(1); // wake every tick, dispatching ahead of the children

    read_report(rep, &r[0]);
    read_report(rep, &r[1]);
    expect_child_ok("rrwake child");
    expect_child_ok("rrwake child");
    expect_nice(getpid(), 20, 0);
    stopLogging();

    printf("logtest rrwake: pid %d ticks %d-%d, pid %d ticks %d-%d\n",
           r[0].pid, r[0].start, r[0].end, r[1].pid, r[1].start, r[1].end);
    if (r[1].start >= r[0].end)
        fail("pid %d started at %d, after pid %d finished at %d", r[1].pid,
             r[1].start, r[0].pid, r[0].end);
    printf("logtest rrwake: OK\n");
}

// Row 5: raising a running child's nice value takes effect immediately.
void test_dynamic(void)
{
    int gate[2], rep[2];
    int a, b;
    struct report first, second;

    startLogging();
    expect_nice(getpid(), -20, NICE_MIN);
    if (pipe(gate) < 0 || pipe(rep) < 0)
        fail("pipe");

    a = spawn_worker(gate, rep, 0, 0, LONG_WORK);
    b = spawn_worker(gate, rep, 0, 0, LONG_WORK);
    expect_nice(a, 5, 5);
    expect_nice(b, 5, 5);
    write(gate[1], "xx", 2);

    pause(2);              // let A and B share the CPU for a while
    expect_nice(a, 5, 10); // A is now lower priority than B

    read_report(rep, &first);
    read_report(rep, &second);
    expect_child_ok("dynamic child");
    expect_child_ok("dynamic child");
    expect_nice(getpid(), 20, 0);
    stopLogging();

    printf("logtest dynamic: A=%d ticks %d-%d, B=%d ticks %d-%d\n", a,
           first.pid == a ? first.start : second.start,
           first.pid == a ? first.end : second.end, b,
           first.pid == b ? first.start : second.start,
           first.pid == b ? first.end : second.end);
    if (first.pid != b)
        fail("A (pid %d) finished before B (pid %d)", a, b);
    printf("logtest dynamic: OK\n");
}

// Row 6: a failing test must not leave logging enabled.
void test_leak(void)
{
    startLogging();
    fail("simulated failure with logging on");
}

// Row 7: with logging off, nice and dispatches print nothing.
void test_silent(void)
{
    printf("logtest silent: no kernel messages expected below\n");
    expect_nice(getpid(), 1, 1);

    int pid = fork();
    if (pid < 0)
        fail("fork");
    if (pid == 0)
        exit(0);
    expect_child_ok("silent child");

    expect_nice(getpid(), -1, 0);
    printf("logtest silent: OK\n");
}

// Row 8: H (nice 0) waits on a token that only L (nice 19) sends, while
// M (nice 10) spins. Strict priority makes H wait for M to finish.
void test_inversion(void)
{
    int gate[2], rep[2], token[2];
    int h, m, l;
    struct report r, hr = {0}, mr = {0}, lr = {0};

    expect_nice(getpid(), -20, NICE_MIN);
    if (pipe(gate) < 0 || pipe(rep) < 0 || pipe(token) < 0)
        fail("pipe");

    h = spawn_worker(gate, rep, token, 1, 0);
    m = spawn_worker(gate, rep, 0, 0, LONG_WORK);
    l = spawn_worker(gate, rep, token, 2, SHORT_WORK);
    expect_nice(h, 0, 0);
    expect_nice(m, 10, 10);
    expect_nice(l, 19, 19);
    write(gate[1], "xxx", 3);

    for (int i = 0; i < 3; i++)
    {
        read_report(rep, &r);
        if (r.pid == h)
            hr = r;
        else if (r.pid == m)
            mr = r;
        else
            lr = r;
    }
    for (int i = 0; i < 3; i++)
        expect_child_ok("inversion child");
    expect_nice(getpid(), 20, 0);

    printf("logtest inversion: H(nice 0) done at %d, M(nice 10) done at %d, "
           "L(nice 19) done at %d\n",
           hr.end, mr.end, lr.end);
    if (hr.end >= mr.end)
        printf("logtest inversion: observed (H waited for M)\n");
    else
        printf("logtest inversion: not observed\n");
}

// The scheduler runs the lowest nice value first, so the +5 child must
// finish before the +10 child gets the CPU. Assumes CPUS=1.
void test_nice_sched(void)
{
    int start[2], done[2];
    int pids[2];
    int incs[2] = {10, 5};
    int first;

    startLogging(); // show each nice value as it is set

    expect_nice(getpid(), -20, NICE_MIN); // keep the CPU while setting up

    if (pipe(start) < 0 || pipe(done) < 0)
        fail("pipe");

    for (int i = 0; i < 2; i++)
    {
        pids[i] = fork();
        if (pids[i] < 0)
            fail("fork");
        if (pids[i] == 0)
        {
            char c;
            int pid = getpid();
            close(start[1]);
            close(done[0]);
            read(start[0], &c, 1); // wait until our nice value is set

            printf("logtest: child %d running with nice %d\n", pid,
                   nice(pid, 0));
            spin(SHORT_WORK); // CPU-bound work spanning many time slices
            printf("logtest: child %d finished\n", pid);

            write(done[1], &pid, sizeof(pid));
            exit(0);
        }
    }

    close(start[0]);
    close(done[1]);
    for (int i = 0; i < 2; i++)
        expect_nice(pids[i], incs[i], incs[i]);
    write(start[1], "xx", 2); // release both children
    close(start[1]);

    if (read(done[0], &first, sizeof(first)) != sizeof(first))
        fail("reading finish order");
    close(done[0]);
    for (int i = 0; i < 2; i++)
        expect_child_ok("scheduling child");

    if (first != pids[1])
        fail("child %d (nice 10) finished before child %d (nice 5)", pids[0],
             pids[1]);

    expect_nice(getpid(), 20, 0);
    stopLogging();
    printf("logtest: nice scheduling OK\n");
}

// Log scheduler dispatches while a nice-10 child does busy work.
void demo_logging(void)
{
    startLogging();

    int pid = fork();
    if (pid < 0)
    {
        printf("logtest: fork failed\n");
        exit(1);
    }
    if (pid == 0)
    {
        nice(getpid(), 10);
        spin(LONG_WORK); // busy work
        exit(0);
    }

    wait(0); // keep logging on while the child is alive
    stopLogging();
}

struct
{
    char* name;
    void (*fn)(void);
} tests[] = {
    {"priority", test_nice_sched},
    {"fork", test_nice_fork},
    {"clamp", test_nice_self},
    {"badpid", test_nice_bad_pid},
    {"rr", test_rr},
    {"rrwake", test_rr_wake},
    {"dynamic", test_dynamic},
    {"leak", test_leak},
    {"silent", test_silent},
    {"inversion", test_inversion},
};

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        demo_logging();
        exit(0);
    }

    for (int i = 0; i < sizeof(tests) / sizeof(tests[0]); i++)
    {
        if (strcmp(argv[1], tests[i].name) == 0)
        {
            tests[i].fn();
            exit(0);
        }
    }

    printf("usage: logtest [");
    for (int i = 0; i < sizeof(tests) / sizeof(tests[0]); i++)
        printf("%s%s", i ? "|" : "", tests[i].name);
    printf("]\n");
    exit(1);
}
