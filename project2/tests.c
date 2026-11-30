/*
 * tests.c -- your tests for journal.c, no-GenAI path
 * COM S 3520 Project 2 (Fall 2026)
 *
 * It comes from project2-noai.zip on Canvas, together with the complete
 * block service, and replaces the starter tests.c in the folder you cloned.
 *
 * Build and run:
 *   make tests            build ./tests
 *   ./tests               run every test once
 *   ./tests NAME          run one test
 *   ./tests all 7 100     run every test 100 times, seeds 7 to 106
 *   make simple           run every test on the simple version
 *
 * The two tests below, protocol_random and fifo, are complete examples.
 * Read them line by line (Section 3.2), then write hold_each_kind,
 * pipeline and fill_count (Section 3.3).
 *
 * Adding a test:
 *   1. Write a function static void t_NAME(void), like t_fifo below.
 *   2. Above it, write a comment that names the rule it checks.
 *   3. Add it, with its name and a one-line description, to the tests table
 *      above main.
 * Section 2.6 of the handout lists the tests your tests.c must contain;
 * testlib.h and blockservice.h list the helpers.
 *
 * Rules for every test (Section 2.6):
 *   - Call bs_mode (if needed) and then init_journal once, at the start.
 *   - Use each write_id once, from 1 to 100000.
 *   - Use only the functions in journal.h, blockservice.h and testlib.h:
 *     the autograder builds your tests with its own copy of this
 *     blockservice.c and testlib.c.
 *   - When writes are held, make the requests with start_client, not
 *     request: a test thread stuck in request_write never reaches
 *     bs_release.
 *   - End every test by releasing any holds, waiting for every request with
 *     wait_for_writes, and calling check_protocol(BS_CHECK_ALL_DONE), adding
 *     BS_CHECK_FIFO when one client makes all the requests. A test that
 *     returns with writes still pending checks less than it seems, and can
 *     pass on one machine and fail on another.
 */
#include <pthread.h>
#include <semaphore.h>
#include <stdio.h>
#include "testlib.h"

/* Project path. No-GenAI path: this must be 1 (no-GenAI handout,
 * Section 3.1). GenAI path: 0.
 * The autograder reads this line to choose your rubric, and ./tests prints
 * the path it says on its first line. */
#define NO_GENAI_PATH 1

/* Shorthand for BUFFER_SIZE (journal.h), handy when a test checks a count
 * that depends on the buffer size, as fill_count does. */
#define B BUFFER_SIZE

/* Example. Rule: the journaling protocol (Sections 2.1 and 2.4). With writes
 * completing later and in random order, every request finishes, no step
 * starts before the step it depends on has completed, at most one request
 * is in each stage, and write_complete is called in request order. Fails on
 * the simple version, which assumes every write completes immediately. */
static void t_protocol_random(void) {
    bs_mode(BS_ASYNC);          /* before init_journal */
    init_journal();
    start_client(1, 60);        /* a background thread requests 1 to 60 */
    wait_for_writes(60);
    check_protocol(BS_CHECK_ALL_DONE | BS_CHECK_FIFO);
}

/* Example. Rule: FIFO. Requests finish in the order they were made, even
 * when their writes complete in a different order: here the data writes of
 * requests 1 to 3 are held and released in reverse order. */
static void t_fifo(void) {
    bs_mode(BS_ASYNC);
    init_journal();
    for (int id = 1; id <= 3; id++)
        bs_hold(BS_DATA, id);
    start_client(1, 6);
    bs_wait_quiet();            /* everything that can finish, finishes */
    for (int id = 3; id >= 1; id--) {
        bs_release(BS_DATA, id);
        bs_wait_quiet();
    }
    wait_for_writes(6);
    check_protocol(BS_CHECK_ALL_DONE | BS_CHECK_FIFO);
}

/* Tests that holding each kind of block write in {BS_DATA, BS_TXB, BS_JBITMAP, BS_JINODE}
 * causes all subsequent write requests to not finish until the hold is released. */
static void t_hold_each_kind(void)
{
    int txe_count = 0;
    int next_req_num = 1;

    bs_mode(BS_ASYNC);
    init_journal();

#define HOLD_KIND(kind) \
    bs_hold(kind, next_req_num); \
    start_client(next_req_num, 3); \
    bs_wait_quiet(); \
    txe_count = bs_issued(BS_TXE, next_req_num); \
    TEST_ASSERT(txe_count == 0, "TxE count was not 0 for " #kind); \
    bs_release(kind, next_req_num); \
    next_req_num += 3; \
    wait_for_writes(next_req_num - 1);

    HOLD_KIND(BS_DATA)
    HOLD_KIND(BS_TXB)
    HOLD_KIND(BS_JBITMAP)
    HOLD_KIND(BS_JINODE)

#undef HOLD_KIND

    check_protocol(BS_CHECK_ALL_DONE);
}

/* Tests that holding one request's TxE still lets a later request finish all step
 * 1 and 2 writes, and that releasing the hold lets all requests finish. */
static void t_pipeline(void)
{
    bs_mode(BS_ASYNC);
    init_journal();

    bs_hold(BS_TXE, 1);
    start_client(1, 2);
    bs_wait_quiet();

    int req2_data_completes = bs_completed(BS_DATA, 2);
    int req2_txb_completes = bs_completed(BS_TXB, 2);
    int req2_jbitmap_completes = bs_completed(BS_JBITMAP, 2);
    int req2_jinode_completes = bs_completed(BS_JINODE, 2);
    int req2_txe_issued = bs_issued(BS_TXE, 2);
    TEST_ASSERT(req2_data_completes == 1, "Request 2 did not complete BS_DATA write");
    TEST_ASSERT(req2_txb_completes == 1, "Request 2 did not commplete BS_TXB write");
    TEST_ASSERT(req2_jbitmap_completes == 1, "Request 2 did not complete BS_JBITMAP write");
    TEST_ASSERT(req2_jinode_completes == 1, "Request 2 did not complete BS_JINODE write");
    TEST_ASSERT(req2_txe_issued == 0, "Request 2 incorrectly issued BS_TXE write");

    bs_release(BS_TXE, 1);
    wait_for_writes(2);
    bs_check_protocol(BS_CHECK_ALL_DONE | BS_CHECK_FIFO);
}

/* Checks that the pipeline becomes fully saturated when one stage is blocked,
 * and that unblocking allows it to recover. Also tests that the expected
 * number of data writes and completed calls to request_write were made. */
static void t_fill_count(void)
{
    bs_mode(BS_ASYNC);
    init_journal();

    bs_hold(BS_TXE, 1);
    start_client(1, 3 * BUFFER_SIZE + 5);
    bs_wait_quiet();

    int data_writes_issued = bs_issued(BS_DATA, BS_ANY);
    int returned_clients = clients_returned();

    TEST_ASSERT(
        data_writes_issued == 6,
        "Incorrect number of data writes (%d)", data_writes_issued);
    TEST_ASSERT(
        returned_clients == 10,
        "Incorrect number of returned clients (%d)", returned_clients);
    TEST_ASSERT(
        output_contains("thread stuck because of full buffer"),
        "Stuck thread didn't issue error print");

    bs_release(BS_TXE, 1);
    wait_for_writes(3 * BUFFER_SIZE + 5);
    bs_check_protocol(BS_CHECK_ALL_DONE | BS_CHECK_FIFO);
}

/* The tests: { name, function, one-line description }. */
static const test_t tests[] = {
    { "protocol_random", t_protocol_random,
      "random completion order: protocol, all done, FIFO" },
    { "fifo", t_fifo,
      "write_complete in request order" },
    { "hold_each_kind", t_hold_each_kind,
      "each kind restricts all writes from finishing" },
    { "pipeline", t_pipeline,
      "holding at one stage lets previous stages finish additional work, and nothing more" },
    { "fill_count", t_fill_count, 
      "holding part of the pipeline causes the rest to fill as expected" }
};

int main(int argc, char **argv) {
    printf("Path: %s (NO_GENAI_PATH is %d in tests.c)\n",
           NO_GENAI_PATH ? "no-GenAI" : "GenAI", NO_GENAI_PATH);
    int ntests = (int)(sizeof tests / sizeof tests[0]);
    return run_tests(tests, ntests, argc, argv);
}
