
#include <assert.h>
#include "tinyos.h"
#include "kernel_sched.h"
#include "kernel_proc.h"
#include "kernel_streams.h"
#include "kernel_cc.h"


/*
	Allocate and initialize a PTCB, and connect it to its PCB and TCB.
	Must be called with the kernel lock held.
 */
PTCB* acquire_PTCB(PCB* pcb, TCB* tcb, Task task, int argl, void* args) {
	PTCB* ptcb = (PTCB*) xmalloc(sizeof(PTCB));

	ptcb->tcb = tcb;
	ptcb->task = task;
	ptcb->argl = argl;
	ptcb->args = args;

	ptcb->exitval = 0;

	ptcb->exited = 0;
	ptcb->detached = 0;
	ptcb->exit_cv = COND_INIT;

	ptcb->refcount = 0;

	/* PTCB <-> TCB */
	tcb->ptcb = ptcb;

	/* PCB -> PTCB */
	rlnode_init(&ptcb->ptcb_list_node, ptcb);
	rlist_push_back(&pcb->ptcb_list, &ptcb->ptcb_list_node);
	pcb->thread_count++;

	return ptcb;
}


/*
	Remove a PTCB from its process's list and free it.
	Only legal for an exited thread that nobody is joining.
 */
static void destroy_PTCB(PTCB* ptcb) {
	assert(ptcb != NULL);
	assert(ptcb->exited);
	assert(ptcb->tcb == NULL);
	assert(ptcb->refcount == 0);

	rlist_remove(&ptcb->ptcb_list_node);
	free(ptcb);
}


/*
	Return the PTCB for tid, if tid is a thread of the current process,
	or NULL otherwise. The tid is only compared, never dereferenced,
	so this is safe even for garbage values.
 */
static PTCB* find_PTCB(Tid_t tid) {
	if (tid == NOTHREAD)
		return NULL;

	rlnode* node = rlist_find(&CURPROC->ptcb_list, (PTCB*) tid, NULL);

	return (node == NULL) ? NULL : node->ptcb;
}


/*
	This function is provided as an argument to spawn,
	to execute a (non-main) thread of a process.
	Each thread has its own task and arguments, stored in its PTCB.
 */
static void start_process_thread() {
	int exitval;

	PTCB* ptcb = cur_thread()->ptcb;
	Task call = ptcb->task;
	int argl = ptcb->argl;
	void* args = ptcb->args;

	exitval = call(argl, args);
	ThreadExit(exitval);
}


/**
  @brief Create a new thread in the current process.
  */
Tid_t sys_CreateThread(Task task, int argl, void* args)
{
    // 1. Check that the function is valid
	if (task == NULL)
		return NOTHREAD;

	// 2. Get the current process
	PCB* pcb = CURPROC;

	// 3. Create the scheduler thread
	TCB* tcb = spawn_thread(pcb, start_process_thread);

	// 4. Acquire ptcb
	PTCB* ptcb = acquire_PTCB(pcb, tcb, task, argl, args);

	// 5. Make the thread ready to execute (after having initialized it fully!)
	wakeup(tcb);

	// 6. Return the thread ID
	return (Tid_t) ptcb;
}


/**
  @brief Return the Tid of the current thread.
 */
Tid_t sys_ThreadSelf()
{
	return (Tid_t) cur_thread()->ptcb;
}


/**
  @brief Join the given thread.
  */
int sys_ThreadJoin(Tid_t tid, int* exitval)
{
	PTCB* target = find_PTCB(tid);

	/* Legality checks */
	if (target == NULL)                    /* not a thread of this process */
		return -1;
	if (target == cur_thread()->ptcb)      /* cannot join myself */
		return -1;
	if (target->detached)                  /* cannot join a detached thread */
		return -1;

	/* Wait until the thread exits or gets detached */
	target->refcount++;
	while (!target->exited && !target->detached)
		kernel_wait(&target->exit_cv, SCHED_USER);
	target->refcount--;

	/* Detached while we were waiting: error */
	if (target->detached) {
		if (target->exited && target->refcount == 0)
			destroy_PTCB(target);

		return -1;
	}

	if (exitval != NULL)
		*exitval = target->exitval;

	/* The last joiner frees the PTCB; after that the tid is invalid */
	if (target->refcount == 0)
		destroy_PTCB(target);

	return 0;
}


/**
  @brief Detach the given thread.
  */
int sys_ThreadDetach(Tid_t tid)
{
	PTCB* target = find_PTCB(tid);

	if (target == NULL)       /* not a thread of this process */
		return -1;
	if (target->exited)       /* exited threads cannot be detached */
		return -1;

	if (!target->detached) {
		target->detached = 1;

		/* Wake up any joiners, so that they return with an error */
		kernel_broadcast(&target->exit_cv);
	}

	return 0;
}


/*
	Called by the last thread of a process, to turn the process
	into a zombie and release its resources.
 */
static void process_cleanup(PCB* pcb)
{
	if (get_pid(pcb) != 1) {
		PCB* initpcb = get_pcb(1);

		/* Reparent any children of the exiting process to init */
		while (!is_rlist_empty(&pcb->children_list)) {
			rlnode* child = rlist_pop_front(&pcb->children_list);
			child->pcb->parent = initpcb;
			rlist_push_front(&initpcb->children_list, child);
		}

		/* Add exited children to init's exited list and signal init */
		if (!is_rlist_empty(&pcb->exited_list)) {
			rlist_append(&initpcb->exited_list, &pcb->exited_list);
			kernel_broadcast(&initpcb->child_exit);
		}

		/* Put me into my parent's exited list */
		rlist_push_front(&pcb->parent->exited_list, &pcb->exited_node);
		kernel_broadcast(&pcb->parent->child_exit);
	}

	assert(is_rlist_empty(&pcb->children_list));
	assert(is_rlist_empty(&pcb->exited_list));

	/* Release the args data */
	if (pcb->args != NULL) {
		free(pcb->args);
		pcb->args = NULL;
	}

	/* Clean up FIDT */
	for (int i = 0; i < MAX_FILEID; i++) {
		if (pcb->FIDT[i] != NULL) {
			FCB_decref(pcb->FIDT[i]);
			pcb->FIDT[i] = NULL;
		}
	}

	/* Free the remaining PTCBs (exited threads that were never joined) */
	while (!is_rlist_empty(&pcb->ptcb_list))
		destroy_PTCB(pcb->ptcb_list.next->ptcb);

	/* Disconnect my main_thread */
	pcb->main_thread = NULL;

	/* Now, mark the process as exited */
	pcb->pstate = ZOMBIE;
}


/**
  @brief Terminate the current thread.
  */
void sys_ThreadExit(int exitval)
{
	TCB* tcb = cur_thread();
	PTCB* ptcb = tcb->ptcb;
	PCB* pcb = tcb->owner_pcb;

	assert(ptcb != NULL);
	assert(!ptcb->exited);
	assert(pcb->thread_count > 0);

	// Save the thread's exit status
	ptcb->exitval = exitval;
	ptcb->exited = 1;
	ptcb->tcb = NULL;
	tcb->ptcb = NULL;

	if (pcb->main_thread == tcb)
		pcb->main_thread = NULL;

	pcb->thread_count--;

	// Wake threads waiting for this thread to exit
	kernel_broadcast(&ptcb->exit_cv);

	// Destroy detached threads when nobody references them
	if (ptcb->detached && ptcb->refcount == 0)
		destroy_PTCB(ptcb);

	/* The last thread out cleans up the process */
	if (pcb->thread_count == 0)
		process_cleanup(pcb);

	/* Bye-bye cruel world */
	kernel_sleep(EXITED, SCHED_USER);
}
