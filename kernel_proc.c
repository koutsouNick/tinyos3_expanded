
#include <assert.h>
#include "kernel_cc.h"
#include "kernel_proc.h"
#include "kernel_streams.h"


/*
 The process table and related system calls:
 - Exec
 - Exit
 - WaitPid
 - GetPid
 - GetPPid

 */

/* The process table */
PCB PT[MAX_PROC];
unsigned int process_count;

PCB* get_pcb(Pid_t pid)
{
  return PT[pid].pstate==FREE ? NULL : &PT[pid];
}

Pid_t get_pid(PCB* pcb)
{
  return pcb==NULL ? NOPROC : pcb-PT;
}

/* Initialize a PCB */
static inline void initialize_PCB(PCB* pcb)
{
  pcb->pstate = FREE;
  pcb->argl = 0;
  pcb->args = NULL;

  for(int i=0;i<MAX_FILEID;i++)
    pcb->FIDT[i] = NULL;

  rlnode_init(& pcb->children_list, NULL);
  rlnode_init(& pcb->exited_list, NULL);
  rlnode_init(& pcb->children_node, pcb);
  rlnode_init(& pcb->exited_node, pcb);
  pcb->child_exit = COND_INIT;

  rlnode_init(& pcb->ptcb_list, NULL);
  pcb->thread_count = 0;
}


static PCB* pcb_freelist;

void initialize_processes()
{
  /* initialize the PCBs */
  for(Pid_t p=0; p<MAX_PROC; p++) {
    initialize_PCB(&PT[p]);
  }

  /* use the parent field to build a free list */
  PCB* pcbiter;
  pcb_freelist = NULL;
  for(pcbiter = PT+MAX_PROC; pcbiter!=PT; ) {
    --pcbiter;
    pcbiter->parent = pcb_freelist;
    pcb_freelist = pcbiter;
  }

  process_count = 0;

  /* Execute a null "idle" process */
  if(Exec(NULL,0,NULL)!=0)
    FATAL("The scheduler process does not have pid==0");
}


/*
  Must be called with kernel_mutex held
*/
PCB* acquire_PCB()
{
  PCB* pcb = NULL;

  if(pcb_freelist != NULL) {
    pcb = pcb_freelist;
    pcb->pstate = ALIVE;
    pcb_freelist = pcb_freelist->parent;
    pcb->exitval = 0;   /* in case no thread ever calls Exit */
    process_count++;
  }

  return pcb;
}

/*
  Must be called with kernel_mutex held
*/
void release_PCB(PCB* pcb)
{
  pcb->pstate = FREE;
  pcb->parent = pcb_freelist;
  pcb_freelist = pcb;
  process_count--;
}


/*
 *
 * Process creation
 *
 */

/*
	This function is provided as an argument to spawn,
	to execute the main thread of a process.
*/
void start_main_thread()
{
  int exitval;

  Task call =  CURPROC->main_task;
  int argl = CURPROC->argl;
  void* args = CURPROC->args;

  exitval = call(argl,args);
  Exit(exitval);
}


/*
	System call to create a new process.
 */
Pid_t sys_Exec(Task call, int argl, void* args)
{
  PCB *curproc, *newproc;

  /* The new process PCB */
  newproc = acquire_PCB();

  if(newproc == NULL) goto finish;  /* We have run out of PIDs! */

  if(get_pid(newproc)<=1) {
    /* Processes with pid<=1 (the scheduler and the init process)
       are parentless and are treated specially. */
    newproc->parent = NULL;
  }
  else
  {
    /* Inherit parent */
    curproc = CURPROC;

    /* Add new process to the parent's child list */
    newproc->parent = curproc;
    rlist_push_front(& curproc->children_list, & newproc->children_node);

    /* Inherit file streams from parent */
    for(int i=0; i<MAX_FILEID; i++) {
       newproc->FIDT[i] = curproc->FIDT[i];
       if(newproc->FIDT[i])
          FCB_incref(newproc->FIDT[i]);
    }
  }


  /* Set the main thread's function */
  newproc->main_task = call;

  /* Copy the arguments to new storage, owned by the new process */
  newproc->argl = argl;
  if(args!=NULL) {
    newproc->args = malloc(argl);
    memcpy(newproc->args, args, argl);
  }
  else
    newproc->args=NULL;

  /*
    Create and wake up the thread for the main function. This must be the last thing
    we do, because once we wakeup the new thread it may run! so we need to have finished
    the initialization of the PCB.
   */
  if(call != NULL) {
    newproc->main_thread = spawn_thread(newproc, start_main_thread);
    acquire_PTCB(newproc, newproc->main_thread, call, argl, newproc->args);
    wakeup(newproc->main_thread);
  }


finish:
  return get_pid(newproc);
}


/* System call */
Pid_t sys_GetPid()
{
  return get_pid(CURPROC);
}


Pid_t sys_GetPPid()
{
  return get_pid(CURPROC->parent);
}


static void cleanup_zombie(PCB* pcb, int* status)
{
  if(status != NULL)
    *status = pcb->exitval;

  rlist_remove(& pcb->children_node);
  rlist_remove(& pcb->exited_node);

  release_PCB(pcb);
}


static Pid_t wait_for_specific_child(Pid_t cpid, int* status)
{

  /* Legality checks */
  if((cpid<0) || (cpid>=MAX_PROC)) {
    cpid = NOPROC;
    goto finish;
  }

  PCB* parent = CURPROC;
  PCB* child = get_pcb(cpid);
  if( child == NULL || child->parent != parent)
  {
    cpid = NOPROC;
    goto finish;
  }

  /* Ok, child is a legal child of mine. Wait for it to exit. */
  while(child->pstate == ALIVE)
    kernel_wait(& parent->child_exit, SCHED_USER);

  cleanup_zombie(child, status);

finish:
  return cpid;
}


static Pid_t wait_for_any_child(int* status)
{
  Pid_t cpid;

  PCB* parent = CURPROC;

  /* Make sure I have children! */
  int no_children, has_exited;
  while(1) {
    no_children = is_rlist_empty(& parent->children_list);
    if( no_children ) break;

    has_exited = ! is_rlist_empty(& parent->exited_list);
    if( has_exited ) break;

    kernel_wait(& parent->child_exit, SCHED_USER);
  }

  if(no_children)
    return NOPROC;

  PCB* child = parent->exited_list.next->pcb;
  assert(child->pstate == ZOMBIE);
  cpid = get_pid(child);
  cleanup_zombie(child, status);

  return cpid;
}


Pid_t sys_WaitChild(Pid_t cpid, int* status)
{
  /* Wait for specific child. */
  if(cpid != NOPROC) {
    return wait_for_specific_child(cpid, status);
  }
  /* Wait for any child */
  else {
    return wait_for_any_child(status);
  }

}


void sys_Exit(int exitval) {
  PCB *curproc = CURPROC;

  /* First, store the exit status of the process */
  curproc->exitval = exitval;

  /* The init task must wait until all child processes exit */
  if(get_pid(curproc)==1) {
    while(sys_WaitChild(NOPROC,NULL)!=NOPROC);
  }

  /*
    Terminate the calling thread. If it is the last thread of the
    process, ThreadExit also cleans up the process.
   */
  sys_ThreadExit(exitval);
}



/*
 *
 * The process information stream (OpenInfo)
 *
 */

/*
	The stream object of an info stream. It contains:
	- The record being returned to the caller.
	- A cursor: the next entry of the process table to look at.
	Each stream has its own cursor, so two streams can be read at the same time.
*/
typedef struct procinfo_control_block {
  procinfo info;      /* the record being returned */
  int pcb_cursor;     /* the next PT entry to look at */
} procinfo_cb;


/*
	Read the next record of an info stream.
	- Skips the free PCBs; alive and zombie processes are both returned.
	- Returns 0 (end of data) after the last process.
	- Copies at most size bytes, so it never writes past the caller's buffer.
*/
static int procinfo_read(void* _cb, char* buf, unsigned int size)
{
  procinfo_cb* cb = (procinfo_cb*) _cb;

  /* Skip free PCBs */
  while(cb->pcb_cursor < MAX_PROC && PT[cb->pcb_cursor].pstate == FREE)
    cb->pcb_cursor++;

  /* No more processes: end of data */
  if(cb->pcb_cursor == MAX_PROC)
    return 0;

  /* Fill in the record for this PCB */
  PCB* pcb = &PT[cb->pcb_cursor];
  procinfo* info = &cb->info;

  /* Start from a clean record, so nothing is left over from the previous process */
  memset(info, 0, sizeof(procinfo));

  info->pid = cb->pcb_cursor;
  info->ppid = get_pid(pcb->parent);          /* NOPROC if parentless */
  info->alive = (pcb->pstate == ALIVE);
  info->thread_count = pcb->thread_count;
  info->main_task = pcb->main_task;
  info->argl = pcb->argl;                     /* the real length */

  /* Only the first PROCINFO_MAX_ARGS_SIZE bytes fit. Also, a zombie has no args left */
  int argl_adjusted = (pcb->args == NULL) ? 0 : pcb->argl;
  if(argl_adjusted > PROCINFO_MAX_ARGS_SIZE)
    argl_adjusted = PROCINFO_MAX_ARGS_SIZE;
  if(argl_adjusted > 0)
    memcpy(info->args, pcb->args, argl_adjusted);

  cb->pcb_cursor++;

  /* Return one record (or as much of it as fits in buf) */
  unsigned int infosize = (size < sizeof(procinfo)) ? size : sizeof(procinfo);
  memcpy(buf, info, infosize);
  return infosize;
}


/*
	Close an info stream.
	- Only the stream object needs freeing as nobody else uses it.
*/
static int procinfo_close(void* _cb)
{
  free(_cb);
  return 0;
}


/*
	The operations of an info stream.
	- It can only be read and closed.
*/
static file_ops procinfo_file_ops = {
  .Open = NULL,
  .Read = procinfo_read,
  .Write = NULL,
  .Close = procinfo_close
};


/*
	Open a stream of information about the processes (for OpenInfo() in tinyos.h).
	- The cursor starts at the beginning of the process table.
	- Fails only if the process has no free fids.
*/
Fid_t sys_OpenInfo()
{
  Fid_t fid;
  FCB* fcb;

  if(!FCB_reserve(1, &fid, &fcb))
    return NOFILE;

  procinfo_cb* cb = (procinfo_cb*) xmalloc(sizeof(procinfo_cb));
  cb->pcb_cursor = 0;

  fcb->streamobj = cb;
  fcb->streamfunc = &procinfo_file_ops;

  return fid;
}
