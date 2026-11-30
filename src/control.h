/*
 * The driver's control socket, $XDG_RUNTIME_DIR/bosto-driver.sock: a
 * SOCK_SEQPACKET socket that takes one request per connection and sends one
 * reply (see display_request() for the requests). Only the user running the
 * driver can connect.
 */
#ifndef BOSTO_CONTROL_H
#define BOSTO_CONTROL_H

#include <stddef.h>

#define CONTROL_MSG_MAX 256

/* Returns 0, or -1 if XDG_RUNTIME_DIR is not set. */
int control_socket_path(char *buf, size_t len);

/*
 * Listening socket for the driver, or -1 with errno set (EADDRINUSE: another
 * driver is answering there). Replaces a socket left behind by a crash.
 */
int control_listen(const char *path);

typedef void (*control_handler)(void *ctx, const char *request, char *reply, size_t len);

/* Accepts one waiting client and answers its request through handler. */
void control_serve(int listen_fd, control_handler handler, void *ctx);

/*
 * Sends one request to the driver and waits for its reply.
 * Returns 0, or -1 with errno set (ENOENT/ECONNREFUSED: driver not running).
 */
int control_request(const char *path, const char *request, char *reply, size_t len,
		    int timeout_ms);

#endif
