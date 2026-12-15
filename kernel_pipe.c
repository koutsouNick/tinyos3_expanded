
#include "tinyos.h"
#include "kernel_pipe.h"
#include "kernel_streams.h"
#include "kernel_cc.h"

/*
	The operations of the two ends of a pipe.
	- The read end can only Read and Close.
	- The write end can only Write and Close.
	- A missing operation (NULL) makes the system call return -1.
*/
static file_ops reader_file_ops = {
	.Open = NULL,
	.Read = pipe_read,
	.Write = NULL,
	.Close = pipe_reader_close
};

static file_ops writer_file_ops = {
	.Open = NULL,
	.Read = NULL,
	.Write = pipe_write,
	.Close = pipe_writer_close
};


pipe_cb* create_pipe(FCB* reader, FCB* writer)
{
	pipe_cb* p = (pipe_cb*) xmalloc(sizeof(pipe_cb));

	p->reader = reader;
	p->writer = writer;
	p->has_space = COND_INIT;
	p->has_data = COND_INIT;
	p->w_position = 0;
	p->r_position = 0;
	p->word_count = 0;

	return p;
}


/*
	Create a pipe (for Pipe() in tinyos.h).
	- Reserves two fids and two FCBs: fid[0] for the read end, fid[1] for the write end.
	- Both FCBs point to the same pipe control block, with different operations.
	- Fails only if the process has no free fids.
*/
int sys_Pipe(pipe_t* pipe)
{
	Fid_t fid[2];
	FCB* fcb[2];

	/* Nothing to undo if this fails: reserve before allocating the pipe */
	if (!FCB_reserve(2, fid, fcb))
		return -1;

	pipe_cb* p = create_pipe(fcb[0], fcb[1]);

	/* Both FCBs share the same pipe, with different operations */
	fcb[0]->streamobj = p;
	fcb[0]->streamfunc = &reader_file_ops;
	fcb[1]->streamobj = p;
	fcb[1]->streamfunc = &writer_file_ops;

	pipe->read = fid[0];
	pipe->write = fid[1];

	return 0;
}


int pipe_write(void* pipecb_t, const char* buf, unsigned int n)
{
	pipe_cb* p = (pipe_cb*) pipecb_t;

	/* Wait while the buffer is full, unless the reader is gone */
	while (p->reader != NULL && p->word_count == PIPE_BUFFER_SIZE)
		kernel_wait(&p->has_space, SCHED_PIPE);

	/* Nobody will ever read this: error */
	if (p->reader == NULL)
		return -1;

	/* Copy as many bytes as fit (at least 1, since the buffer is not full) */
	unsigned int count = 0;
	while (count < n && p->word_count < PIPE_BUFFER_SIZE) {
		p->BUFFER[p->w_position] = buf[count];
		p->w_position = (p->w_position + 1) % PIPE_BUFFER_SIZE;
		p->word_count++;
		count++;
	}

	/* There is data now: wake up the readers */
	kernel_broadcast(&p->has_data);

	return count;
}


int pipe_read(void* pipecb_t, char* buf, unsigned int n)
{
	pipe_cb* p = (pipe_cb*) pipecb_t;

	/* Wait while the buffer is empty, unless the writer is gone */
	while (p->writer != NULL && p->word_count == 0)
		kernel_wait(&p->has_data, SCHED_PIPE);

	/* Empty and no writer: end of data */
	if (p->word_count == 0)
		return 0;

	/* Copy as many bytes as are available, up to n */
	unsigned int count = 0;
	while (count < n && p->word_count > 0) {
		buf[count] = p->BUFFER[p->r_position];
		p->r_position = (p->r_position + 1) % PIPE_BUFFER_SIZE;
		p->word_count--;
		count++;
	}

	/* There is space now: wake up the writers */
	kernel_broadcast(&p->has_space);

	return count;
}


int pipe_writer_close(void* _pipecb)
{
	pipe_cb* p = (pipe_cb*) _pipecb;

	if (p->reader == NULL) {
		/* Reader already closed: last one out, free the pipe */
		free(p);
	} else {
		/* Reader still open: mark writer gone and wake blocked readers */
		p->writer = NULL;
		kernel_broadcast(&p->has_data);
	}

	return 0;
}


int pipe_reader_close(void* _pipecb)
{
	pipe_cb* p = (pipe_cb*) _pipecb;

	if (p->writer == NULL) {
		/* Writer already closed: last one out, free the pipe */
		free(p);
	} else {
		/* Writer still open: mark reader gone and wake blocked writers */
		p->reader = NULL;
		kernel_broadcast(&p->has_space);
	}

	return 0;
}
