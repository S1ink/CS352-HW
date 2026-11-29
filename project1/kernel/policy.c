// Project 1C: scheduling policies.
//
// This is the file you modify. The scheduler framework in proc.c
// calls the functions below; it already handles locking and the
// context switch, so a policy only decides which process runs next
// and when the running process should be preempted.
//
// Each policy has an ID. Select one at run time with the
// set_scheduler(id) system call (for example: wl 2 1). To try a
// different setting, such as another quantum, give it its own ID.
//
// Rules for policy code (Section 2.2 of the project document):
//  1. The system has one CPU. These functions run with interrupts off
//     and must not sleep or acquire p->lock (the framework holds the
//     locks it needs).
//  2. policy_pick_next_proc() must only return a RUNNABLE process, or
//     0 if there is none.
//  3. A scheduler meant to be fair must not starve a job: every ready
//     job eventually runs. (Strict priority, ID 2, is the one
//     deliberate exception.)
//  4. A scheduler must not recognize a workload: do not read
//     p->wl_slot, workload IDs, process names, or pids to decide how
//     to treat a process.
//  5. policy_init(id) may be called more than once for the same ID,
//     including at the start of every workload run. Each call must
//     reset all of the scheduler's global state.
//  6. Do not modify the protected files (kernel/workload.c,
//     kernel/workload.h, user/wl.c).

// --- NEW SCHEDULERS -----
// 1. (ID 3) Full MLFQ
// 2. (ID 4) Basic MLFQ

#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "proc.h"
#include "defs.h"

#define SCHED_RR   0 // round robin, 10-tick (100 ms) quantum: stock xv6
#define SCHED_RR1  1 // round robin, 1-tick (10 ms) quantum
#define SCHED_PRIO 2 // strict priority by nice (Project 1B), 10-tick quantum
#define SCHED_MLFQ                                                             \
  3 // mlfq with cross-quantum allotment tracking and prioirty boost
#define SCHED_BASIC_MLFQ 4 // basic mlfq without allotment or priority boost

// Linux CFS weights for nice -20 .. 19, indexed by nice + 20
// (nice 0 has weight 1024). This is the same table user/wl.c uses
// for the fairness metric. For example, a fair-share scheduler can
// advance a process's vrt by (1 << 24) / nice_weight[p->nice + 20]
// for each tick it runs.
const int nice_weight[40] = {
  88761, 71755, 56483, 46273, 36291, 29154, 23254, 18705, 14949, 11916,
  9548,  7620,  6100,  4904,  3906,  3121,  2501,  1991,  1586,  1277,
  1024,  820,   655,   526,   423,   335,   272,   215,   172,   137,
  110,   87,    70,    56,    45,    36,    29,    23,    18,    15,
};

static int quantum = 10; // ticks a process may run before preemption
static int last = -1;    // index in proc[] of the last process chosen

// --- MLFQ --------------------------------------------------------------------

#define MLFQ_BOOST_PERIOD_TICKS 60

// quanta configuration for the 3 levels of the MLFQ schedulers
static const int mlfq_quantum[3] = {15, 10, 2};
static int mlfq_proc_idx[3] = {0, 0, 0};  // last run process for each level
static uint mlfq_last_boost_tick = 0;

// Calculate the queue level of a process given its nice value
static inline int
mlfq_get_level(int nice)
{
  return (nice > 10 ? 0 : (nice <= -10 ? 2 : 1));
}

// Scan all processes and return the highest level queue index
// with a runnable process
static int
mlfq_highest_level(void)
{
  int highest_level = -1;
  for (struct proc *p = proc; p < &proc[NPROC]; p++) {
    if ((p->state == RUNNABLE) && (p->level > highest_level)) {
      highest_level = p->level;
    }
  }
  return highest_level;
}

// Handles rule 5: if the boost duration has passed, bump each
// process' priority and update the boost time
static void
mlfq_handle_boost(void)
{
  const uint now = ticks;
  if (now - mlfq_last_boost_tick < MLFQ_BOOST_PERIOD_TICKS) {
    return;
  }

  mlfq_last_boost_tick = now;
  for (struct proc *p = proc; p < &proc[NPROC]; p++) {
    if (p->state != UNUSED) {
      p->level = (p->start_level > 1 ? p->start_level : 1);
      p->used = 0;
    }
  }
}

// -----------------------------------------------------------------------------

// Called by set_scheduler(id), and again when a workload starts.
// Set up global state for policy id.
// Return 0 if id is a known policy, -1 otherwise.
int
policy_init(int id)
{
  switch (id) {
  case SCHED_RR:
  case SCHED_PRIO:
    quantum = 10;
    break;
  case SCHED_RR1:
    quantum = 1;
    break;
  case SCHED_MLFQ:
    // reset priority boost tracker
    mlfq_last_boost_tick = ticks;
    [[fallthrough]];
  case SCHED_BASIC_MLFQ:
    // quantum for each level don't change and are already hard-coded above
    mlfq_proc_idx[0] = mlfq_proc_idx[1] = mlfq_proc_idx[2] = 0;
    return 0;
  default:
    return -1;
  }
  last = -1;
  return 0;
}

// Called when a process is created, and for every process when the
// policy changes or a workload starts. Initialize any per-process
// policy fields.
void
policy_proc_init(struct proc *p)
{
  p->qticks = 0;
  // Level 0 is the lowest queue (Q0); Q2 is the highest. An MLFQ must
  // set the starting level from p->nice here: workload_start() calls
  // this for every process after the jobs' nice values are set.
  switch (sched_current) {
  case SCHED_MLFQ:
    p->used = 0;  // reset allotment
    [[fallthrough]];
  case SCHED_BASIC_MLFQ: {
    // Rule 3 for basic and full MLFQ - level determined by nice value
    p->start_level = p->level = mlfq_get_level(p->nice);
    break;
  }
  default: {
    p->level = 0;
  }
  }
  p->used = 0;
  p->vrt = 0;
}

// Round robin: the next RUNNABLE process after the last one chosen,
// scanning proc[] in a circle so no process is starved.
static struct proc *
pick_rr(void)
{
  for (int i = 1; i <= NPROC; i++) {
    struct proc *p = &proc[(last + i) % NPROC];
    if (p->state == RUNNABLE) {
      last = p - proc;
      return p;
    }
  }
  return 0;
}

// Strict priority: a RUNNABLE process with the lowest nice value;
// processes with equal nice take turns in round-robin order.
static struct proc *
pick_prio(void)
{
  int best = 100;

  for (struct proc *p = proc; p < &proc[NPROC]; p++) {
    if (p->state == RUNNABLE && p->nice < best) {
      best = p->nice;
    }
  }
  for (int i = 1; i <= NPROC; i++) {
    struct proc *p = &proc[(last + i) % NPROC];
    if (p->state == RUNNABLE && p->nice == best) {
      last = p - proc;
      return p;
    }
  }
  return 0;
}

// Basic MLFQ: the next process follows round-robin order
// in the highest queue with any runnable processes
static struct proc *
pick_basic_mlfq(void)
{
  // Rule 1: higher level gets priority
  int highest_level = mlfq_highest_level();
  if (highest_level >= 0) {
    int *last = &mlfq_proc_idx[highest_level];
    for (int i = 1; i <= NPROC; i++) {
      // Rule 2: round-robin for processes on the same level
      struct proc *p = &proc[(*last + i) % NPROC];
      if ((p->state == RUNNABLE) && (p->level == highest_level)) {
        *last = (p - proc);
        return p;
      }
    }
  }
  return 0;
}

// Full MLFQ: handles updating processes in case of a priority
// boost event, then follows the same decision-making as basic MLFQ
static inline struct proc *
pick_mlfq(void)
{
  mlfq_handle_boost();
  return pick_basic_mlfq();
}

// Choose the next process to run, or return 0 if none is RUNNABLE.
struct proc *
policy_pick_next_proc(void)
{
  switch (sched_current) {
  case SCHED_PRIO:
    return pick_prio();
  case SCHED_MLFQ:
    return pick_mlfq();
  case SCHED_BASIC_MLFQ:
    return pick_basic_mlfq();
  default:
    return pick_rr();
  }
}

// Called just before the framework switches to p.
void
policy_dispatch(struct proc *p)
{
  p->qticks = 0; // a new quantum starts
}

// Called on every timer tick while p is running.
// Return 1 to preempt p, or 0 to let it keep running.
// A process is charged only for ticks that arrive while it is running.
// A loop of pause(1) wakes at a tick, runs briefly, and sleeps again
// before the next one, so it is never charged and cannot test a rule
// such as an allotment kept across sleeps. A test that is charged must
// keep the CPU across a tick, for example by spinning until uptime()
// changes before each pause(1); workload jobs are charged correctly.
int
policy_tick(struct proc *p)
{
  p->qticks++;
  switch (sched_current) {
  // Full MLFQ: increment allotment used ticks, handle priority boost,
  // then handle level demotion if allotment is fully used
  case SCHED_MLFQ: {
    p->used++;
    mlfq_handle_boost();
    // Rule 4: demote if allotment is fully used
    // allotment doesn't allow further demotion when at base queue level
    if (p->level > 0 && p->used >= mlfq_quantum[p->level]) {
      // p->level = (p->level > 0 ? p->level - 1 : 0);
      p->level--;
      p->used = 0;
      return 1;
    }
    // Full MLFQ needs to run basic MLFQ checks as well
    [[fallthrough]];
  }
  // Basic MLFQ: demote the process' level if the quantum has been used,
  // or deschedule it if there is any higher-level runnable process
  case SCHED_BASIC_MLFQ: {
    // Rule 4: demote if time slice fully used
    if (p->qticks >= mlfq_quantum[p->level]) {
      p->level = (p->level > 0 ? p->level - 1 : 0);
      p->used = 0;
      return 1;
    }
    // Handle rule 1
    if (mlfq_highest_level() > p->level) {
      return 1;
    }
    return 0;
  }
  default: {
    return p->qticks >= quantum;
  }
  }
}

// Called when p wakes from sleep (for example, when its simulated I/O
// or a pause() ends) and becomes RUNNABLE again. Use it to decide how
// a waking process re-enters the policy; for example, a fair-share or
// stride policy may move a process that slept a long time up to the
// current minimum, so it cannot claim the CPU for the time it slept.
void
policy_wakeup(struct proc *p)
{
}

// Called whenever p's nice value changes.
void
policy_nice(struct proc *p)
{
  switch (sched_current) {
  // Basic and full MLFQ rule 6: Change the process' level if it is
  // different from the starting level based on nice value
  case SCHED_MLFQ:
  case SCHED_BASIC_MLFQ: {
    int new_level = mlfq_get_level(p->nice);
    if (p->start_level != new_level) {
      p->start_level = p->level = new_level;
      p->used = 0;
    }
  }
  default: {
  }
  }
}
