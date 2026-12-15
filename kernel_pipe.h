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

	The stream object that contains the necessary info of a pipe.
	- The two FCBs, one for writing and one for reading.
	- The condition variables that the reader and writer can wait on.
	- A bounded circular buffer: writing on w_position and reading from r_position.
	- A counter of the bytes in the buffer, to tell a full buffer from an empty one.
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
	@brief Create a new pipe.

	Allocates and initializes a pipe control block. Used by sys_Pipe and by sockets.
	- reader and writer are the FCBs of the two ends.
	- They only mark each end as open (the caller sets up the FCBs themselves).
	- The buffer starts empty.
*/
pipe_cb* create_pipe(FCB* reader, FCB* writer);


/**
	@brief Write to a pipe.

	Writes up to n bytes from buf into the pipe.
	- If the buffer is full, the writer waits until there is space.
	- Returns the number of bytes written (it may be fewer than n).
	- Returns -1 if the read end is closed.
*/
int pipe_write(void* pipecb_t, const char* buf, unsigned int n);


/**
	@brief Read from a pipe.

	Reads up to n bytes from the pipe into buf.
	- If the buffer is empty, the reader waits until there is data.
	- Returns the number of bytes read (it may be fewer than n).
	- Returns 0 (end of data) when the buffer is empty and the write end is closed.
*/
int pipe_read(void* pipecb_t, char* buf, unsigned int n);


/**
	@brief Close the write end of a pipe.

	- Wakes up the waiting readers, so that they see the end of data.
	- If the read end is already closed, frees the pipe.
*/
int pipe_writer_close(void* _pipecb);


/**
	@brief Close the read end of a pipe.

	- Wakes up the waiting writers, so that they return -1.
	- If the write end is already closed, frees the pipe.
*/
int pipe_reader_close(void* _pipecb);

#endif
