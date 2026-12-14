
#include "tinyos.h"
#include "kernel_socket.h"
#include "kernel_streams.h"
#include "kernel_pipe.h"
#include "kernel_cc.h"
#include <iso646.h>


/* The listener of each port; NULL when the port has none */
static socket_cb* PORT_MAP[MAX_PORT + 1] = { NULL };



/* Drop one reference to a socket; the last one frees it */
static void socket_decref(socket_cb* s)
{
	s->refcount--;
	if (s->refcount == 0)
		free(s);
}



static int socket_read(void* _scb, char* buf, unsigned int n)
{
	socket_cb* s = (socket_cb*) _scb;

	if (s->type != SOCKET_PEER || s->peer_s.read_pipe == NULL)
		return -1;

	return pipe_read(s->peer_s.read_pipe, buf, n);
}


static int socket_write(void* _scb, const char* buf, unsigned int n)
{
	socket_cb* s = (socket_cb*) _scb;

	if (s->type != SOCKET_PEER || s->peer_s.write_pipe == NULL)
		return -1;

	return pipe_write(s->peer_s.write_pipe, buf, n);
}



static int socket_close(void* _scb)
{
	socket_cb* s = (socket_cb*) _scb;

	switch (s->type) {
    	case SOCKET_LISTENER:
    		/* Free the port */
    		PORT_MAP[s->port] = NULL;

    		/* Turn down every pending request: their Connect will fail */
    		while (!is_rlist_empty(&s->listener_s.queue)) {
    			connection_request* req = rlist_pop_front(&s->listener_s.queue)->obj;
    			kernel_signal(&req->connected_cv);
    		}

    		/* Wake every Accept: they will see the listener is gone */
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

	/* The FCB's reference is gone */
	socket_decref(s);
	return 0;
}



static file_ops socket_file_ops = {
	.Open = NULL,
	.Read = socket_read,
	.Write = socket_write,
	.Close = socket_close
};



/* Return the socket behind fid, or NULL if fid is not a socket */
static socket_cb* get_socket(Fid_t fid)
{
	FCB* fcb = get_fcb(fid);
	if (fcb == NULL || fcb->streamfunc != &socket_file_ops)
		return NULL;
	return (socket_cb*) fcb->streamobj;
}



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



int sys_Listen(Fid_t sock)
{
	socket_cb* s = get_socket(sock);

	if (s == NULL)                      /* not a socket */
		return -1;
	if (s->port == NOPORT)              /* not bound to a port */
		return -1;
	if (PORT_MAP[s->port] != NULL)      /* the port already has a listener */
		return -1;
	if (s->type != SOCKET_UNBOUND)      /* already a listener or a peer (already initialized) */
		return -1;

	s->type = SOCKET_LISTENER;
	rlnode_init(&s->listener_s.queue, NULL);
	s->listener_s.req_available = COND_INIT;

	PORT_MAP[s->port] = s;

	return 0;
}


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
		/* No fids left: leave the request for a later Accept */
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

	/* Tell Connect it succeeded */
	req->admitted = 1;
	kernel_signal(&req->connected_cv);

	socket_decref(l);
	return fid;
}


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

	/* Wait until Accept admits us, the listener goes away, or time runs out */
	while (!req->admitted && PORT_MAP[port] == l) {
		if (!kernel_timedwait(&req->connected_cv, SCHED_PIPE, t))
			break;   /* timed out */
	}

	int admitted = req->admitted;

	/* Not admitted: take the request out of the queue (no effect if already out) */
	if (!admitted)
		rlist_remove(&req->queue_node);

	free(req);
	socket_decref(cli);

	return admitted ? 0 : -1;
}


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
