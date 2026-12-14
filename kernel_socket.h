#ifndef __KERNEL_SOCKET_H
#define __KERNEL_SOCKET_H

#include "tinyos.h"
#include "kernel_streams.h"
#include "kernel_pipe.h"

/**
	@file kernel_socket.h
	@brief Local sockets: connection-based, two-way streams built on pipes.
*/

/** @brief The three kinds of socket */
typedef enum {
	SOCKET_UNBOUND,    /**< @brief Just created: not listening, not connected */
	SOCKET_LISTENER,   /**< @brief Waits for connections on its port (Listen) */
	SOCKET_PEER        /**< @brief One end of a connection */
} socket_type;

typedef struct socket_control_block socket_cb;



/** @brief Data of an unbound socket */
typedef struct unbound_socket {
	rlnode unbound_socket;     /**< @brief Node for a list of unbound sockets (unused) */
} unbound_socket;

/** @brief Data of a listening socket */
typedef struct listener_socket {
	rlnode queue;              /**< @brief Pending connection requests */
	CondVar req_available;     /**< @brief Accept waits here for a request */
} listener_socket;

/** @brief Data of a connected (peer) socket */
typedef struct peer_socket {
	socket_cb* peer;           /**< @brief The socket at the other end */
	pipe_cb* write_pipe;       /**< @brief We write here, the peer reads (NULL after shutdown) */
	pipe_cb* read_pipe;        /**< @brief The peer writes here, we read (NULL after shutdown) */
} peer_socket;



/**
	@brief Socket Control Block: the stream object of a socket's FCB.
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
	@brief A request from Connect, waiting in a listener's queue for Accept.
*/
typedef struct connection_request {
	int admitted;              /**< @brief Set to 1 by Accept once the connection is made */
	socket_cb* peer;           /**< @brief The socket that called Connect */

	CondVar connected_cv;      /**< @brief Connect waits here for Accept */
	rlnode queue_node;         /**< @brief Node in the listener's queue */
} connection_request;

#endif
