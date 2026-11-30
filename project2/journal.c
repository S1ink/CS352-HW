/*
 * Implements a journaling "pipeline" with 3 worker threads and 3 intermediate
 *  queuing buffers. Resource synchronization is accomplished using only semaphores:
 * For each buffer, only a single thread can modify its contents at a time as 
 *  protected by the 'mutex' semaphore which only has a single resource. This is
 *  locked (sem_wait) before reads/writes and unlocked (sem_post) after.
 * Buffer slot availablity is tracked in a synchronized fasion using two additional
 *  semaphores - one which tracks the number of empty slots and one which tracks the
 *  number of occupied slots. When a thread wants to put data in the queue, it must
 *  first wait for the 'empty' semaphore to have an available resource, then posts
 *  a resource to the 'full' semaphore. The opposite occurs in the data extraction
 *  case. In the worst case for either operation when only a single resource is
 *  available, the first semaphore wait guarantees the current thread has exclusive
 *  access for the intended operation, thus no other threads can be performing the
 *  same operation until another resource is published. Likewise, the 'mutex'
 *  semaphore guarantees only one thread is ever reading or writing the raw buffer
 *  at a time since it can only be aquired by a single thread at a time. Finally,
 *  the resource tracking semaphores never gain or lose resources since each
 *  operation contains exactly one wait on one of the resource trackers and exactly
 *  one post on the other resource tracker.
 * Each thread runs an infinite loop which waits for an input resource (write id)
 *  to become available, issues relevant writes for the id, waits for the correct
 *  number of write completions (tracked by semaphores specific to each thread),
 *  then queues the id in the output buffer. In the case of the last thread a 
 *  call to write_complete() is issued instead since it is the end of the pipeline.
 * Threads acheive maximum concurrency since they are always processing data as
 *  long as they have available input and are not waiting on block service I/O.
 *  For example, once all writes complete in any thread, the worker puts the
 *  write id in the output FIFO, then returns to check if any additional work
 *  is available in the input FIFO, then continues to process it (in an endless
 *  loop).
 */

#include <stdio.h>
#include <semaphore.h>
#include <pthread.h>
#include "journal.h"


// --- FIFO Buffer -------------------------------------------------------------

typedef struct
{
    int items[BUFFER_SIZE];
    int head, tail; /* remove at head, insert at tail */
    sem_t mutex;    /* 1: protects items, head and tail */
    sem_t empty;    /* free slots, starts at BUFFER_SIZE */
    sem_t full;     /* filled slots, starts at 0 */
} buffer_t;

/* Initializes buffer head/tail pointers and semaphores */
void buffer_init(buffer_t* b)
{
    b->head = 0;
    b->tail = 0;
    sem_init(&b->mutex, 0, 1);
    sem_init(&b->empty, 0, BUFFER_SIZE);
    sem_init(&b->full, 0, 0);
}

/* Get the next output or wait until one arrives */
int buffer_get(buffer_t* b)
{
    sem_wait(&b->full);
    sem_wait(&b->mutex);
    int id = b->items[b->head];
    b->head = (b->head + 1) % BUFFER_SIZE;
    sem_post(&b->mutex);
    sem_post(&b->empty);

    return id;
}

/* Place the resource in the queue when space is availabe (blocks until then)
 * If `report_stuck` is 1, logs an error when the buffer is full. */
void buffer_put(buffer_t *b, int write_id, int report_stuck)
{
    if (sem_trywait(&b->empty) != 0) /* no free slot right now */
    {
        if (report_stuck)
        {
            printf("thread stuck because of full buffer\n");
        }
        sem_wait(&b->empty); /* block until a slot frees */
    }
    sem_wait(&b->mutex);
    b->items[b->tail] = write_id;
    b->tail = (b->tail + 1) % BUFFER_SIZE;
    sem_post(&b->mutex);
    sem_post(&b->full);
}


// --- Threads and Resources ---------------------------------------------------

static buffer_t buffer1, buffer2, buffer3;
static pthread_t thread1, thread2, thread3;
static sem_t stage1_done, stage2_done, stage3_done;

void* thread1_worker(void*);
void* thread2_worker(void*);
void* thread3_worker(void*);


/* This function can be used to initialize the semaphores, buffers and
 * threads. */
void init_journal(void) {
    sem_init(&stage1_done, 0, 0);
    sem_init(&stage2_done, 0, 0);
    sem_init(&stage3_done, 0, 0);

    buffer_init(&buffer1);
    buffer_init(&buffer2);
    buffer_init(&buffer3);

    pthread_create(&thread1, NULL, thread1_worker, NULL);
    pthread_create(&thread2, NULL, thread2_worker, NULL);
    pthread_create(&thread3, NULL, thread3_worker, NULL);
}

/* Called by the file system to request writing data to persistent storage.
 * This simple version does not correctly deal with concurrency. It issues
 * all writes in the correct order, but it assumes issued writes always
 * complete immediately and therefore it doesn't wait for each phase to
 * complete. */
void request_write(int write_id)
{
    buffer_put(&buffer1, write_id, 0);
}

/* Takes requests from buffer 1, issues the four stage-1 writes,
 * waits for them all to be completed, then queues the request
 * on buffer 2. */
void* thread1_worker(void*)
{
    for(;;)
    {
        int write_id = buffer_get(&buffer1);

        issue_write_data(write_id);
        issue_journal_txb(write_id);
        issue_journal_bitmap(write_id);
        issue_journal_inode(write_id);
        for(int i = 0; i < 4; i++)
        {
            sem_wait(&stage1_done);
        }

        buffer_put(&buffer2, write_id, 1);
    }

    return NULL;
}

/* Takes requests from buffer 2, issues the TxE write, waits
 * for it to complete, then queues the request on buffer 3. */
void* thread2_worker(void*)
{
    for(;;)
    {
        int write_id = buffer_get(&buffer2);

        issue_journal_txe(write_id);
        sem_wait(&stage2_done);

        buffer_put(&buffer3, write_id, 1);
    }
}

/* Takes requests from buffer 3, issues the two stage-3 writes,
 * waits for them all to be completed, then calls write_complete()
 * for the request id. */
void* thread3_worker(void*)
{
    for(;;)
    {
        int write_id = buffer_get(&buffer3);

        issue_write_bitmap(write_id);
        issue_write_inode(write_id);
        for(int i = 0; i < 2; i++)
        {
            sem_wait(&stage3_done);
        }

        // tell the file system that the write is complete
        write_complete(write_id);
    }
}

/* Completion functions. The block service calls each one when the matching
 * write has reached persistent storage (e.g., it is physically written to
 * disk). In this simple version each one only sets its flag.
 * (void)write_id tells the compiler that write_id is unused on purpose;
 * your version will need it. */
void journal_txb_complete(int write_id) {
    (void)write_id;
    sem_post(&stage1_done);
}

void journal_bitmap_complete(int write_id) {
    (void)write_id;
    sem_post(&stage1_done);
}

void journal_inode_complete(int write_id) {
    (void)write_id;
    sem_post(&stage1_done);
}

void write_data_complete(int write_id) {
    (void)write_id;
    sem_post(&stage1_done);
}

void journal_txe_complete(int write_id) {
    (void)write_id;
    sem_post(&stage2_done);
}

void write_bitmap_complete(int write_id) {
    (void)write_id;
    sem_post(&stage3_done);
}

void write_inode_complete(int write_id) {
    (void)write_id;
    sem_post(&stage3_done);
}
