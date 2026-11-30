#include "control.h"

#include <errno.h>
#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

/* A client sends its request right after connecting; never stall the pen on one. */
#define SERVE_TIMEOUT_MS 200

int control_socket_path(char *buf, size_t len)
{
	const char *dir = getenv("XDG_RUNTIME_DIR");

	if (!dir || !*dir)
		return -1;
	return snprintf(buf, len, "%s/bosto-driver.sock", dir) < (int)len ? 0 : -1;
}

static int make_address(const char *path, struct sockaddr_un *sa)
{
	memset(sa, 0, sizeof(*sa));
	sa->sun_family = AF_UNIX;
	if (strlen(path) >= sizeof(sa->sun_path)) {
		errno = ENAMETOOLONG;
		return -1;
	}
	strcpy(sa->sun_path, path);
	return 0;
}

static void close_keep_errno(int fd)
{
	int saved = errno;
	close(fd);
	errno = saved;
}

static bool someone_listens(const struct sockaddr_un *sa)
{
	int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return false;
	bool alive = connect(fd, (const struct sockaddr *)sa, sizeof(*sa)) == 0;
	close(fd);
	return alive;
}

int control_listen(const char *path)
{
	struct sockaddr_un sa;

	if (make_address(path, &sa) < 0)
		return -1;
	int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -1;
	if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
		if (errno != EADDRINUSE || someone_listens(&sa)) {
			close_keep_errno(fd);
			return -1;
		}
		unlink(path); /* left behind by a driver that did not exit cleanly */
		if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
			close_keep_errno(fd);
			return -1;
		}
	}
	if (chmod(path, 0600) < 0 || listen(fd, 4) < 0) {
		close_keep_errno(fd);
		unlink(path);
		return -1;
	}
	return fd;
}

void control_serve(int listen_fd, control_handler handler, void *ctx)
{
	char request[CONTROL_MSG_MAX], reply[CONTROL_MSG_MAX];
	struct ucred cred;
	socklen_t cred_len = sizeof(cred);

	int fd = accept4(listen_fd, NULL, NULL, SOCK_CLOEXEC);
	if (fd < 0)
		return;
	if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &cred_len) < 0 ||
	    cred.uid != geteuid()) {
		close(fd);
		return;
	}
	struct pollfd p = { .fd = fd, .events = POLLIN };
	if (poll(&p, 1, SERVE_TIMEOUT_MS) == 1) {
		ssize_t n = recv(fd, request, sizeof(request) - 1, MSG_DONTWAIT);
		if (n > 0) {
			request[n] = '\0';
			request[strcspn(request, "\r\n")] = '\0';
			handler(ctx, request, reply, sizeof(reply));
			send(fd, reply, strlen(reply), MSG_DONTWAIT | MSG_NOSIGNAL);
		}
	}
	close(fd);
}

int control_request(const char *path, const char *request, char *reply, size_t len,
		    int timeout_ms)
{
	struct sockaddr_un sa;

	if (make_address(path, &sa) < 0)
		return -1;
	int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -1;
	if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0 ||
	    send(fd, request, strlen(request), MSG_NOSIGNAL) < 0)
		goto fail;

	struct pollfd p = { .fd = fd, .events = POLLIN };
	int ready = poll(&p, 1, timeout_ms);
	if (ready <= 0) {
		if (ready == 0)
			errno = ETIMEDOUT;
		goto fail;
	}
	ssize_t n = recv(fd, reply, len - 1, 0);
	if (n <= 0) {
		if (n == 0)
			errno = ECONNRESET;
		goto fail;
	}
	reply[n] = '\0';
	close(fd);
	return 0;

fail:
	close_keep_errno(fd);
	return -1;
}
