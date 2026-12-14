#ifndef __KERNEL_PIPE_H
#define __KERNEL_PIPE_H

#include "tinyos.h"
#include "kernel_streams.h"

/**
	@file kernel_pipe.h
	@brief Pipes: a one-directional byte stream with a read end and a write end.
*/

/** @brief Size of a pipe's buffer, in bytes (tinyos.h allows 4 to 16 kbytes) */
#define PIPE_BUFFER_SIZE 8192

/**
	@brief The pipe control block.

	The stream object shared by the two FCBs of a pipe. The data live in
	a bounded circular buffer: the writer adds bytes at @c w_position,
	the reader takes them from @c r_position, both wrapping around.
*/
typedef struct pipe_control_block {
	FCB *reader;          /**< @brief FCB of the read end (NULL once closed) */
	FCB *writer;          /**< @brief FCB of the write end (NULL once closed) */

	CondVar has_space;    /**< @brief Writers wait here while the buffer is full */
	CondVar has_data;     /**< @brief Readers wait here while the buffer is empty */

	int w_position;       /**< @brief Where the next byte will be written */
	int r_position;       /**< @brief Where the next byte will be read from */
	int word_count;       /**< @brief Number of bytes currently in the buffer */

	char BUFFER[PIPE_BUFFER_SIZE];  /**< @brief The circular byte buffer */
} pipe_cb;

/**
	@brief Allocate and initialize a pipe whose ends are the given FCBs.

	Used by @c sys_Pipe and by sockets. The FCB pointers only mark each end
	as open (non-NULL); the pipe does not set up the FCBs themselves.
*/
pipe_cb* create_pipe(FCB* reader, FCB* writer);

int pipe_write(void* pipecb_t, const char* buf, unsigned int n);
int pipe_read(void* pipecb_t, char* buf, unsigned int n);
int pipe_writer_close(void* _pipecb);
int pipe_reader_close(void* _pipecb);

#endif
