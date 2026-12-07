#ifndef __KERNEL_PROC_H
#define __KERNEL_PROC_H

/**
  @file kernel_proc.h
  @brief The process table and process management.

  @defgroup proc Processes
  @ingroup kernel
  @brief The process table and process management.

  This file defines the PCB structure and basic helpers for
  process access.

  @{
*/

#include "tinyos.h"
#include "kernel_sched.h"

/**
  @brief PID state

  A PID can be either free (no process is using it), ALIVE (some running process is
  using it), or ZOMBIE (a zombie process is using it).
  */
typedef enum pid_state_e {
  FREE,   /**< @brief The PID is free and available */
  ALIVE,  /**< @brief The PID is given to a process */
  ZOMBIE  /**< @brief The PID is held by a zombie */
} pid_state;

/**
  @brief Process Thread Control Block.

  One PTCB exists for every thread of a process. It outlives the TCB:
  it is kept after the thread exits, until the thread is joined or the
  process is cleaned up. This is why the Tid_t of a thread is the address
  of its PTCB.
 */
typedef struct process_thread_control_block {
  TCB* tcb;               /**< @brief The thread's TCB (NULL after the thread exits) */

  Task task;              /**< @brief The thread's function */
  int argl;               /**< @brief The thread's argument length */
  void* args;             /**< @brief The thread's argument pointer */

  int exitval;            /**< @brief The exit value of the thread */

  int exited;             /**< @brief 1 if the thread has exited */
  int detached;           /**< @brief 1 if the thread is detached */
  CondVar exit_cv;        /**< @brief Joiners wait here until the thread exits or is detached */

  unsigned int refcount;  /**< @brief Number of threads currently joining this thread */

  rlnode ptcb_list_node;  /**< @brief Intrusive node for @c PCB::ptcb_list */
} PTCB;

/**
  @brief Process Control Block.

  This structure holds all information pertaining to a process.
 */
typedef struct process_control_block {
  pid_state  pstate;      /**< @brief The pid state for this PCB */

  PCB* parent;            /**< @brief Parent's pcb. */
  int exitval;            /**< @brief The exit value of the process */

  TCB* main_thread;       /**< @brief The main thread */
  Task main_task;         /**< @brief The main thread's function */
  int argl;               /**< @brief The main thread's argument length */
  void* args;             /**< @brief The main thread's argument string */

  rlnode children_list;   /**< @brief List of children */
  rlnode exited_list;     /**< @brief List of exited children */

  rlnode children_node;   /**< @brief Intrusive node for @c children_list */
  rlnode exited_node;     /**< @brief Intrusive node for @c exited_list */

  CondVar child_exit;     /**< @brief Condition variable for @c WaitChild.

                             This condition variable is  broadcast each time a child
                             process terminates. It is used in the implementation of
                             @c WaitChild() */

  FCB* FIDT[MAX_FILEID];  /**< @brief The fileid table of the process */

  rlnode ptcb_list;           /**< @brief List of the PTCBs of this process */
  unsigned int thread_count;  /**< @brief Number of threads that have not exited yet */


} PCB;


/**
  @brief Create a PTCB for thread @c tcb of process @c pcb, and link it
  to both. Must be called with the kernel lock held.
*/
PTCB* acquire_PTCB(PCB* pcb, TCB* tcb, Task task, int argl, void* args);


/**
  @brief Initialize the process table.

  This function is called during kernel initialization, to initialize
  any data structures related to process creation.
*/
void initialize_processes();

/**
  @brief Get the PCB for a PID.

  This function will return a pointer to the PCB of
  the process with a given PID. If the PID does not
  correspond to a process, the function returns @c NULL.

  @param pid the pid of the process
  @returns A pointer to the PCB of the process, or NULL.
*/
PCB* get_pcb(Pid_t pid);

/**
  @brief Get the PID of a PCB.

  This function will return the PID of the process
  whose PCB is pointed at by @c pcb. If the pcb does not
  correspond to a process, the function returns @c NOPROC.

  @param pcb the pcb of the process
  @returns the PID of the process, or NOPROC.
*/
Pid_t get_pid(PCB* pcb);

/** @} */

#endif
