/*
 * journal.c -- the simple version from the project handout
 * COM S 3520 Project 2 (Fall 2026)
 *
 * This version issues every write in the correct order, but it assumes
 * that each issued write completes immediately (before the issue call
 * returns). It does not wait for anything, so it is wrong as soon as writes
 * complete later or out of order. Your first tests show it (Section 2.3).
 *
 * TODO (Section 2.4, Documentation): when you replace this simple version with
 * your pipeline, replace this comment with a description of your overall
 * approach: how your threads avoid race conditions and how they achieve
 * maximum concurrency.
 */
#include <stdio.h>
#include <semaphore.h>
#include "journal.h"

static sem_t done;          // counts completed writes
static sem_t one_at_a_time; // counts requests to the journal

/* This function can be used to initialize the semaphores, buffers and
 * threads. */
void init_journal(void) {
    sem_init(&done, 0, 0);
    sem_init(&one_at_a_time, 0, 1);
}

/* Called by the file system to request writing data to persistent storage.
 * This simple version does not correctly deal with concurrency. It issues
 * all writes in the correct order, but it assumes issued writes always
 * complete immediately and therefore it doesn't wait for each phase to
 * complete. */
void request_write(int write_id) {
    sem_wait(&one_at_a_time);

    issue_write_data(write_id);
    issue_journal_txb(write_id);
    issue_journal_bitmap(write_id);
    issue_journal_inode(write_id);
    for(int i = 0; i < 4; i++)
    {
        sem_wait(&done);
    }

    issue_journal_txe(write_id);
    sem_wait(&done);

    issue_write_bitmap(write_id);
    issue_write_inode(write_id);
    for(int i = 0; i < 2; i++)
    {
        sem_wait(&done);
    }

    // tell the file system that the write is complete
    write_complete(write_id);
    sem_post(&one_at_a_time);
}

/* Completion functions. The block service calls each one when the matching
 * write has reached persistent storage (e.g., it is physically written to
 * disk). In this simple version each one only sets its flag.
 * (void)write_id tells the compiler that write_id is unused on purpose;
 * your version will need it. */
void journal_txb_complete(int write_id) {
    (void)write_id;
    sem_post(&done);
}

void journal_bitmap_complete(int write_id) {
    (void)write_id;
    sem_post(&done);
}

void journal_inode_complete(int write_id) {
    (void)write_id;
    sem_post(&done);
}

void write_data_complete(int write_id) {
    (void)write_id;
    sem_post(&done);
}

void journal_txe_complete(int write_id) {
    (void)write_id;
    sem_post(&done);
}

void write_bitmap_complete(int write_id) {
    (void)write_id;
    sem_post(&done);
}

void write_inode_complete(int write_id) {
    (void)write_id;
    sem_post(&done);
}
