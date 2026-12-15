#include "tinyos.h"
#include "kernel_socket.h"
#include "kernel_streams.h"
#include "kernel_pipe.h"
#include "kernel_cc.h"

/*
	The port map: the listener of each port.
	- Ports go from 1 to MAX_PORT, so the array is indexed directly by port (0 is NOPORT).
	- NULL means the port has no listener.
	- Only Listen() adds a socket here, and only closing that listener removes it.
*/
static socket_cb* PORT_MAP[MAX_PORT + 1] = { NULL };


/*
	Drop one reference to a socket.
	- The FCB holds one reference, and every Accept() or Connect() sleeping on it holds one more.
	- The last one to let go frees the socket.
*/
static void socket_decref(socket_cb* s)
{
	s->refcount--;
	if (s->refcount == 0)
		free(s);
}


/*
	Read from a socket.
	- Only a peer can read, and only while its read direction is not shut down.
	- Everything else (blocking, end of data) is the pipe's behaviour.
*/
static int socket_read(void* _scb, char* buf, unsigned int n)
{
	socket_cb* s = (socket_cb*) _scb;

	if (s->type != SOCKET_PEER || s->peer_s.read_pipe == NULL)
		return -1;

	return pipe_read(s->peer_s.read_pipe, buf, n);
}


/*
	Write to a socket.
	- Only a peer can write, and only while its write direction is not shut down.
	- Everything else (blocking, peer gone) is the pipe's behaviour.
*/
static int socket_write(void* _scb, const char* buf, unsigned int n)
{
	socket_cb* s = (socket_cb*) _scb;

	if (s->type != SOCKET_PEER || s->peer_s.write_pipe == NULL)
		return -1;

	return pipe_write(s->peer_s.write_pipe, buf, n);
}


/*
	Close a socket (called when no fid points to it any more).
	- A listener frees its port and wakes everyone waiting on it:
	  pending Connect() calls and sleeping Accept() calls, which will fail.
	- A peer closes its end of each pipe that is still open, so the other
	  side sees the end of data (Read) or an error (Write).
	- An unbound socket has nothing to clean up.
	- Finally the FCB's reference is dropped.
*/
static int socket_close(void* _scb)
{
	socket_cb* s = (socket_cb*) _scb;

	switch (s->type) {
	case SOCKET_LISTENER:
		/* Free the port */
		PORT_MAP[s->port] = NULL;

		/* Turn down every pending request: their Connect() will fail */
		while (!is_rlist_empty(&s->listener_s.queue)) {
			connection_request* req = rlist_pop_front(&s->listener_s.queue)->obj;
			kernel_signal(&req->connected_cv);
		}

		/* Wake every Accept(): they will see the listener is gone */
		kernel_broadcast(&s->listener_s.req_available);
		break;

	case SOCKET_PEER:
		/* Close our end of each pipe that is still open */
		if (s->peer_s.write_pipe != NULL) {
			pipe_writer_close(s->peer_s.write_pipe);
			s->peer_s.write_pipe = NULL;
		}
		if (s->peer_s.read_pipe != NULL) {
			pipe_reader_close(s->peer_s.read_pipe);
			s->peer_s.read_pipe = NULL;
		}
		break;

	case SOCKET_UNBOUND:
		break;
	}

	socket_decref(s);
	return 0;
}


/*
	The operations of a socket.
	- One table for every socket: the functions check the socket's type themselves.
*/
static file_ops socket_file_ops = {
	.Open = NULL,
	.Read = socket_read,
	.Write = socket_write,
	.Close = socket_close
};


/*
	Return the socket behind a fid, or NULL.
	- NULL if the fid is not valid, or if it is not a socket.
	- Only socket FCBs point to socket_file_ops, so that tells them apart.
*/
static socket_cb* get_socket(Fid_t fid)
{
	FCB* fcb = get_fcb(fid);
	if (fcb == NULL || fcb->streamfunc != &socket_file_ops)
		return NULL;
	return (socket_cb*) fcb->streamobj;
}


/*
	Create a socket (for Socket() in tinyos.h).
	- It starts unbound, with the given port (which may be NOPORT).
	- Fails if the port is illegal or the process has no free fids.
*/
Fid_t sys_Socket(port_t port)
{
	if (port < NOPORT || port > MAX_PORT)
		return NOFILE;

	Fid_t fid;
	FCB* fcb;
	if (!FCB_reserve(1, &fid, &fcb))
		return NOFILE;

	socket_cb* s = (socket_cb*) xmalloc(sizeof(socket_cb));
	s->refcount = 1;           /* the FCB's reference */
	s->fcb = fcb;
	s->type = SOCKET_UNBOUND;
	s->port = port;
	rlnode_init(&s->unbound_s.unbound_socket, s);

	fcb->streamobj = s;
	fcb->streamfunc = &socket_file_ops;

	return fid;
}


/*
	Make a socket the listener of its port (for Listen() in tinyos.h).
	- The four checks are the four errors mentioned in tinyos.h.
	- The listener data (queue and condition variable) is set up here,
	  because only now is the socket known to be a listener.
*/
int sys_Listen(Fid_t sock)
{
	socket_cb* s = get_socket(sock);

	if (s == NULL)                      /* not a socket */
		return -1;
	if (s->port == NOPORT)              /* not bound to a port */
		return -1;
	if (PORT_MAP[s->port] != NULL)      /* the port already has a listener */
		return -1;
	if (s->type != SOCKET_UNBOUND)      /* already a listener or a peer */
		return -1;

	s->type = SOCKET_LISTENER;
	rlnode_init(&s->listener_s.queue, NULL);
	s->listener_s.req_available = COND_INIT;

	PORT_MAP[s->port] = s;

	return 0;
}


/*
	Wait for a connection and accept it (for Accept() in tinyos.h).
	- Sleeps until a request is in the queue, or the listener is closed.
	- Creates a new socket for the server's side; the listener stays a listener.
	- Connects the two sockets with two pipes, then wakes the client.
*/
Fid_t sys_Accept(Fid_t lsock)
{
	socket_cb* l = get_socket(lsock);

	if (l == NULL || l->type != SOCKET_LISTENER)
		return NOFILE;

	/* Keep the listener alive while we sleep, even if it is closed */
	l->refcount++;

	/* Wait for a request, unless the listener gets closed */
	while (is_rlist_empty(&l->listener_s.queue) && PORT_MAP[l->port] == l)
		kernel_wait(&l->listener_s.req_available, SCHED_PIPE);

	/* Closed while we were waiting */
	if (PORT_MAP[l->port] != l) {
		socket_decref(l);
		return NOFILE;
	}

	/* The new server-side socket */
	Fid_t fid = sys_Socket(l->port);
	if (fid == NOFILE) {
		/* No fids left: leave the request for a later Accept() */
		socket_decref(l);
		return NOFILE;
	}

	connection_request* req = rlist_pop_front(&l->listener_s.queue)->obj;

	socket_cb* srv = get_socket(fid);
	socket_cb* cli = req->peer;

	/* Two pipes, one per direction */
	pipe_cb* to_srv = create_pipe(srv->fcb, cli->fcb);    /* client writes, server reads */
	pipe_cb* to_cli = create_pipe(cli->fcb, srv->fcb);    /* server writes, client reads */

	srv->type = SOCKET_PEER;
	srv->peer_s.peer = cli;
	srv->peer_s.read_pipe = to_srv;
	srv->peer_s.write_pipe = to_cli;

	cli->type = SOCKET_PEER;
	cli->peer_s.peer = srv;
	cli->peer_s.read_pipe = to_cli;
	cli->peer_s.write_pipe = to_srv;

	/* Tell Connect() it succeeded (last: the client may use the pipes at once, so they have to be ready) */
	req->admitted = 1;
	kernel_signal(&req->connected_cv);

	socket_decref(l);
	return fid;
}


/*
	Connect to the listener of a port (for Connect() in tinyos.h).
	- Puts a request in the listener's queue and wakes one Accept().
	- Sleeps until the request is admitted, the listener is closed,
	  or the timeout expires.
	- The request is freed before returning, whatever the result.
*/
int sys_Connect(Fid_t sock, port_t port, timeout_t timeout)
{
	socket_cb* cli = get_socket(sock);

	if (cli == NULL || cli->type != SOCKET_UNBOUND)
		return -1;
	if (port <= NOPORT || port > MAX_PORT)
		return -1;

	socket_cb* l = PORT_MAP[port];
	if (l == NULL)                      /* nobody listens on that port */
		return -1;

	/* Build the request and queue it at the listener */
	connection_request* req = (connection_request*) xmalloc(sizeof(connection_request));
	req->admitted = 0;
	req->peer = cli;
	req->connected_cv = COND_INIT;
	rlnode_init(&req->queue_node, req);

	rlist_push_back(&l->listener_s.queue, &req->queue_node);
	kernel_signal(&l->listener_s.req_available);

	/* Keep our socket alive while we sleep */
	cli->refcount++;

	/* timeout is in msec; the scheduler counts in usec. Negative = forever */
	TimerDuration t = ((long) timeout < 0) ? NO_TIMEOUT : (TimerDuration) timeout * 1000;

	/* Wait until Accept() admits us, the listener goes away, or time runs out */
	while (!req->admitted && PORT_MAP[port] == l) {
		if (!kernel_timedwait(&req->connected_cv, SCHED_PIPE, t))
			break;   /* timed out */
	}

	int admitted = req->admitted;

	/* Not admitted: take the request out of the queue */
	if (!admitted)
		rlist_remove(&req->queue_node);

	free(req);
	socket_decref(cli);

	return admitted ? 0 : -1;
}


/*
	Shut down one or both directions of a connection (for ShutDown() in tinyos.h).
	- Closes our end of the matching pipe, so the peer gets the pipe's rules:
	  shutting down READ makes the peer's Write() fail,
	  shutting down WRITE makes the peer's Read() return 0 after the remaining data.
	- Setting the pipe to NULL makes our own Read()/Write() fail, and makes a
	  second ShutDown() of the same direction do nothing (the end isn't closed
	  twice, which would free the pipe twice or corrupt it).
*/
int sys_ShutDown(Fid_t sock, shutdown_mode how)
{
	socket_cb* s = get_socket(sock);

	if (s == NULL || s->type != SOCKET_PEER)
		return -1;

	if ((how == SHUTDOWN_READ || how == SHUTDOWN_BOTH) && s->peer_s.read_pipe != NULL) {
		pipe_reader_close(s->peer_s.read_pipe);
		s->peer_s.read_pipe = NULL;
	}

	if ((how == SHUTDOWN_WRITE || how == SHUTDOWN_BOTH) && s->peer_s.write_pipe != NULL) {
		pipe_writer_close(s->peer_s.write_pipe);
		s->peer_s.write_pipe = NULL;
	}

	return 0;
}
