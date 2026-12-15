#ifndef __KERNEL_SOCKET_H
#define __KERNEL_SOCKET_H

#include "tinyos.h"
#include "kernel_streams.h"
#include "kernel_pipe.h"

/**
	@file kernel_socket.h
	@brief Local sockets: connection-based, two-way streams built on pipes.
*/

/**
	@brief The three kinds of socket.

	A socket starts unbound and changes kind at most once.
	- Listen() turns it into a listener.
	- A successful Connect() or Accept() turns it into a peer.
*/
typedef enum {
	SOCKET_UNBOUND,    /**< @brief Just created: not listening, not connected */
	SOCKET_LISTENER,   /**< @brief Waits for connections on its port (Listen) */
	SOCKET_PEER        /**< @brief One end of a connection */
} socket_type;


/* Forward declaration: peer_socket points to a socket_cb, which contains a peer_socket */
typedef struct socket_control_block socket_cb;


/**
	@brief The data of an unbound socket.

	- Let the kernel keep a list of the unbound sockets.
*/
typedef struct unbound_socket {
	rlnode unbound_socket;     /**< @brief Node for a list of unbound sockets */
} unbound_socket;


/**
	@brief The data of a listening socket.

	- A queue of the connection requests that wait to be accepted.
	- A condition variable that Accept() waits on while the queue is empty.
*/
typedef struct listener_socket {
	rlnode queue;              /**< @brief Pending connection requests */
	CondVar req_available;     /**< @brief Accept waits here for a request */
} listener_socket;


/**
	@brief The data of a peer socket (connected).

	- The socket at the other end of the connection.
	- Two pipes, one per direction (our write_pipe is the peer's read_pipe).
	- A pipe becomes NULL when its direction is shut down.
*/
typedef struct peer_socket {
	socket_cb* peer;           /**< @brief The socket at the other end */
	pipe_cb* write_pipe;       /**< @brief We write here, the peer reads (NULL after shutdown) */
	pipe_cb* read_pipe;        /**< @brief The peer writes here, we read (NULL after shutdown) */
} peer_socket;


/**
	@brief The socket control block.

	The stream object of a socket's FCB. It contains:
	- What every socket has: its kind, its port, its FCB and a reference count.
	- The data of its kind, in a union: a socket is never two kinds at once,
	  and the variable type says which member is valid.
	- The reference count keeps the socket alive while Accept or Connect sleep on it,
	  even if it is closed in the meantime.
*/
struct socket_control_block {
	unsigned int refcount;     /**< @brief Its FCB + threads sleeping in Accept/Connect on it */
	FCB* fcb;                  /**< @brief The socket's FCB */
	socket_type type;          /**< @brief Unbound, listener or peer */
	port_t port;               /**< @brief The port it is bound to, or NOPORT */

	union {
		unbound_socket unbound_s;     /**< @brief Valid when type == SOCKET_UNBOUND */
		listener_socket listener_s;   /**< @brief Valid when type == SOCKET_LISTENER */
		peer_socket peer_s;           /**< @brief Valid when type == SOCKET_PEER */
	};
};


/**
	@brief A connection request.

	Created by Connect and put in the listener's queue, until Accept takes it. It contains:
	- The socket that called Connect, so that Accept knows whom to connect.
	- A flag that Accept sets once the connection is made.
	- A condition variable that Connect waits on.
	- It lives only as long as the Connect call that created it.
*/
typedef struct connection_request {
	int admitted;              /**< @brief Set to 1 by Accept once the connection is made */
	socket_cb* peer;           /**< @brief The socket that called Connect */
	CondVar connected_cv;      /**< @brief Connect waits here for Accept */
	rlnode queue_node;         /**< @brief Node in the listener's queue */
} connection_request;

#endif
