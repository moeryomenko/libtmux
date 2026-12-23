#define _GNU_SOURCE
#include <tmux.h>
#include <transport.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

int tmux_make_deadline(int ms, struct timespec *d)
{
	if (ms < 0)
		return TMUX_INVALID;
	if (clock_gettime(CLOCK_MONOTONIC, d))
		return TMUX_IO;
	if (!ms)
		ms = 5000;

	d->tv_sec += ms / 1000;

	d->tv_nsec += (long)(ms % 1000) * 1000000;
	if (d->tv_nsec >= 1000000000) {
		d->tv_sec++;
		d->tv_nsec -= 1000000000;
	}

	return TMUX_OK;
}

static int check_deadline(const struct timespec *deadline)
{
	struct timespec now;
	if (clock_gettime(CLOCK_MONOTONIC, &now))
		return TMUX_IO;
	if (now.tv_sec > deadline->tv_sec ||
	    (now.tv_sec == deadline->tv_sec &&
	     now.tv_nsec >= deadline->tv_nsec))
		return TMUX_TIMEOUT;

	return TMUX_OK;
}

static int wait_fd(int fd, short events, const struct timespec *d)
{
	for (;;) {
		struct timespec n;
		if (clock_gettime(CLOCK_MONOTONIC, &n))
			return TMUX_IO;
		long long ns =
			(long long)(d->tv_sec - n.tv_sec) * 1000000000LL +
			d->tv_nsec - n.tv_nsec;
		if (ns <= 0)
			return TMUX_TIMEOUT;

		long long m = (ns + 999999) / 1000000;

		struct pollfd p = {fd, events, 0};
		int r = poll(&p, 1, m > INT_MAX ? INT_MAX : (int)m);
		if (r > 0)
			return TMUX_OK;
		if (!r)
			return TMUX_TIMEOUT;
		if (errno != EINTR)
			return TMUX_IO;
	}
}

char *tmux_socket_path(const char *path)
{
	if (path)
		return strdup(path);

	const char *env = getenv("TMUX");
	if (env && *env) {
		const char *last = strrchr(env, ',');
		if (!last || !last[1]) {
			errno = EINVAL;
			return NULL;
		}
		for (const char *p = last + 1; *p; p++)
			if (*p < '0' || *p > '9') {
				errno = EINVAL;
				return NULL;
			}
		const char *middle = last;
		while (middle > env && middle[-1] != ',')
			middle--;
		if (middle == env || middle == last || middle - 1 == env) {
			errno = EINVAL;
			return NULL;
		}
		for (const char *p = middle; p < last; p++)
			if (*p < '0' || *p > '9') {
				errno = EINVAL;
				return NULL;
			}
		return strndup(env, (size_t)(middle - env - 1));
	}
	const char *tmp = getenv("TMUX_TMPDIR");
	char *resolved = NULL;
	if (tmp && *tmp)
		resolved = realpath(tmp, NULL);
	if (!resolved)
		resolved = realpath("/tmp", NULL);
	if (!resolved)
		return NULL;
	char *base = NULL;
	if (asprintf(&base, "%s/tmux-%lu", resolved, (unsigned long)getuid()) <
	    0) {
		free(resolved);
		return NULL;
	}
	free(resolved);

	struct stat st;
	if (lstat(base, &st) < 0) {
		int error = errno;
		free(base);
		errno = error;
		return NULL;
	}
	if (!S_ISDIR(st.st_mode) || st.st_uid != getuid() || (st.st_mode & 7)) {
		free(base);
		errno = EACCES;
		return NULL;
	}
	char *result = NULL;
	if (asprintf(&result, "%s/default", base) < 0) {
		free(base);
		return NULL;
	}
	free(base);

	return result;
}

int tmux_connect_start(const char *path, int *out)
{
	struct sockaddr_un a = {.sun_family = AF_UNIX};
	size_t n = strlen(path);
	if (!n || n >= sizeof a.sun_path)
		return TMUX_INVALID;

	memcpy(a.sun_path, path, n + 1);
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return TMUX_IO;
	if (connect(fd, (struct sockaddr *)&a, sizeof a) < 0 &&
	    errno != EINPROGRESS) {
		close(fd);
		return TMUX_IO;
	}
	*out = fd;

	return TMUX_OK;
}

int tmux_connect_finish(int fd)
{
	int error = 0;

	socklen_t len = sizeof error;
	if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &len) || error)
		return TMUX_IO;
	struct ucred cred;

	len = sizeof cred;
	if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) ||
	    cred.uid != getuid())
		return TMUX_PEER_MISMATCH;
	return TMUX_OK;
}

int tmux_frame_header(struct tmux_imsg_header *h, uint32_t type, size_t size)
{
	if (size > TMUX_IMSG_MAX - sizeof *h)
		return TMUX_LIMIT;
	*h = (struct tmux_imsg_header){type, (uint32_t)(size + sizeof *h),
				       TMUX_PROTOCOL_VERSION, (uint32_t)-1};
	return TMUX_OK;
}

int tmux_frame_validate(const struct tmux_imsg_header *h)
{
	if (h->len < sizeof *h || h->len > TMUX_IMSG_MAX)
		return TMUX_PROTOCOL;
	if (h->type == MSG_VERSION ||
	    (h->peerid & 255) != TMUX_PROTOCOL_VERSION)
		return TMUX_VERSION_MISMATCH;
	return TMUX_OK;
}

ssize_t tmux_transport_write(int fd, const void *buf, size_t size, int send_fd)
{
	struct iovec iov = {(void *)buf, size};

	struct msghdr msg = {0};

	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;

	union {
		struct cmsghdr align;
		char data[CMSG_SPACE(sizeof(int))];
	} c;

	if (send_fd >= 0) {
		memset(&c, 0, sizeof c);

		msg.msg_control = c.data;
		msg.msg_controllen = sizeof c.data;
		struct cmsghdr *ch = CMSG_FIRSTHDR(&msg);
		ch->cmsg_level = SOL_SOCKET;
		ch->cmsg_type = SCM_RIGHTS;
		ch->cmsg_len = CMSG_LEN(sizeof(int));
		memcpy(CMSG_DATA(ch), &send_fd, sizeof send_fd);
	}
	return sendmsg(fd, &msg, MSG_NOSIGNAL);
}

ssize_t tmux_transport_read(int fd, void *buf, size_t size, int *received_fd)
{
	struct iovec iov = {buf, size};

	struct msghdr msg = {0};

	union {
		struct cmsghdr align;
		char data[CMSG_SPACE(sizeof(int) * 16)];
	} c;

	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;
	msg.msg_control = c.data;
	msg.msg_controllen = sizeof c.data;

	if (received_fd)
		*received_fd = -1;
	ssize_t n = recvmsg(fd, &msg, MSG_CMSG_CLOEXEC);
	if (n < 0)
		return n;

	int count = 0, malformed = 0;
	for (struct cmsghdr *ch = CMSG_FIRSTHDR(&msg); ch;
	     ch = CMSG_NXTHDR(&msg, ch)) {
		if (ch->cmsg_level == SOL_SOCKET &&
		    ch->cmsg_type == SCM_RIGHTS &&
		    ch->cmsg_len >= CMSG_LEN(0)) {
			size_t bytes = ch->cmsg_len - CMSG_LEN(0);
			if (!bytes || bytes % sizeof(int))
				malformed = 1;

			size_t num = bytes / sizeof(int);
			int *fds = (int *)CMSG_DATA(ch);
			for (size_t i = 0; i < num; i++) {
				if (received_fd && !count)
					*received_fd = fds[i];
				else
					close(fds[i]);

				count++;
			}
		} else {
			malformed = 1;
		}
	}
	if ((msg.msg_flags & MSG_CTRUNC) || count > 1 || malformed) {
		if (received_fd && *received_fd >= 0) {
			close(*received_fd);
			*received_fd = -1;
		}
		errno = EPROTO;
		return -1;
	}
	return n;
}

int tmux_connect_socket(const char *path, const struct timespec *deadline)
{
	int fd;

	int r = tmux_connect_start(path, &fd);
	if (r)
		return r;
	r = wait_fd(fd, POLLOUT, deadline);
	if (!r)
		r = tmux_connect_finish(fd);
	if (r) {
		close(fd);
		return r;
	}

	return fd;
}

int tmux_send_message(int fd, uint32_t type, const void *data, size_t size,
		      int send_fd, const struct timespec *deadline)
{
	if (size > TMUX_IMSG_MAX - sizeof(struct tmux_imsg_header))
		return TMUX_LIMIT;
	unsigned char buf[TMUX_IMSG_MAX];
	struct tmux_imsg_header h;

	int r = tmux_frame_header(&h, type, size);
	if (r)
		return r;
	if (send_fd >= 0)
		h.len |= TMUX_IMSG_FD_MARK;
	memcpy(buf, &h, sizeof h);
	if (size)
		memcpy(buf + sizeof h, data, size);

	size_t pos = 0, total = sizeof h + size;
	while (pos < total) {
		r = check_deadline(deadline);
		if (r)
			return r;

		ssize_t n = tmux_transport_write(fd, buf + pos, total - pos,
						 pos ? -1 : send_fd);
		if (n > 0) {
			pos += (size_t)n;
			continue;
		}
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
			r = wait_fd(fd, POLLOUT, deadline);
			if (r)
				return r;

			continue;
		}
		return TMUX_IO;
	}
	return TMUX_OK;
}

static int read_exact(int fd, void *buffer, size_t size,
		      const struct timespec *d)
{
	size_t p = 0;
	while (p < size) {
		int r = check_deadline(d);
		if (r)
			return r;

		int received = -1;

		ssize_t n = tmux_transport_read(fd, (char *)buffer + p,
						size - p, &received);
		if (received >= 0) {
			close(received);
			return TMUX_PROTOCOL;
		}

		if (n > 0) {
			p += (size_t)n;
			continue;
		}
		if (!n)
			return TMUX_DISCONNECTED;
		if (errno == EINTR)
			continue;
		if (errno == EAGAIN || errno == EWOULDBLOCK) {
			int r = wait_fd(fd, POLLIN, d);
			if (r)
				return r;

			continue;
		}
		return errno == EPROTO ? TMUX_PROTOCOL : TMUX_IO;
	}
	return TMUX_OK;
}

int tmux_receive_message(int fd, struct tmux_imsg_header *h,
			 unsigned char *data, const struct timespec *d)
{
	int r = read_exact(fd, h, sizeof *h, d);
	if (r)
		return r;

	r = tmux_frame_validate(h);
	if (r)
		return r;

	return read_exact(fd, data, h->len - sizeof *h, d);
}

struct sync_emitter {
	int fd;
	const struct timespec *deadline;
};

static int emit_sync(void *context, uint32_t type, const void *data,
		     size_t size, int fd)
{
	struct sync_emitter *emitter = context;

	return tmux_send_message(emitter->fd, type, data, size, fd,
				 emitter->deadline);
}

int tmux_build_identify(uint64_t flags, int input, int output,
			tmux_emit_fn emit, void *context)
{
	int r, zero = 0;

	pid_t pid = getpid();
	char *cwd = getcwd(NULL, 0);
	if (!cwd)
		cwd = strdup("/");
	if (!cwd)
		return TMUX_NOMEM;
#define EMIT(t, p, n, f)                                                       \
	do {                                                                   \
		r = emit(context, t, p, n, f);                                 \
		if (r)                                                         \
			goto done;                                             \
	} while (0)
	EMIT(MSG_IDENTIFY_LONGFLAGS, &flags, sizeof flags, -1);
	EMIT(MSG_IDENTIFY_TERM, "unknown", 8, -1);
	EMIT(MSG_IDENTIFY_FEATURES, &zero, sizeof zero, -1);
	EMIT(MSG_IDENTIFY_TTYNAME, "", 1, -1);
	EMIT(MSG_IDENTIFY_CWD, cwd, strlen(cwd) + 1, -1);
	EMIT(MSG_IDENTIFY_STDIN, NULL, 0, input);
	EMIT(MSG_IDENTIFY_STDOUT, NULL, 0, output);
	EMIT(MSG_IDENTIFY_CLIENTPID, &pid, sizeof pid, -1);
	EMIT(MSG_IDENTIFY_DONE, NULL, 0, -1);
done:
	free(cwd);

	return r;
#undef EMIT
}

int tmux_identify(int fd, uint64_t flags, const struct timespec *deadline)
{
	int nullfd = open("/dev/null", O_RDWR | O_CLOEXEC);
	if (nullfd < 0)
		return TMUX_IO;

	struct sync_emitter emitter = {fd, deadline};
	int r = tmux_build_identify(flags, nullfd, nullfd, emit_sync, &emitter);
	close(nullfd);

	return r;
}

int tmux_build_command(int argc, const char *const *argv, tmux_emit_fn emit,
		       void *context)
{
	if (argc < 1 || !argv)
		return TMUX_INVALID;
	if (argc > 1000)
		return TMUX_LIMIT;

	size_t len = sizeof argc;
	for (int i = 0; i < argc; i++) {
		if (!argv[i])
			return TMUX_INVALID;

		size_t n = strlen(argv[i]) + 1;
		if (n > 1 && argv[i][n - 2] == ';')
			n++;
		if (n > TMUX_IMSG_MAX - sizeof(struct tmux_imsg_header) - len)
			return TMUX_LIMIT;
		len += n;
	}
	unsigned char b[TMUX_IMSG_MAX];
	memcpy(b, &argc, sizeof argc);

	size_t pos = sizeof argc;

	for (int i = 0; i < argc; i++) {
		size_t n = strlen(argv[i]);
		if (n && argv[i][n - 1] == ';') {
			memcpy(b + pos, argv[i], n - 1);
			pos += n - 1;
			b[pos++] = '\\';
			b[pos++] = ';';
			b[pos++] = 0;
		} else {
			memcpy(b + pos, argv[i], n + 1);
			pos += n + 1;
		}
	}

	return emit(context, MSG_COMMAND, b, len, -1);
}

int tmux_send_command(int fd, int argc, const char *const *argv,
		      const struct timespec *deadline)
{
	struct sync_emitter emitter = {fd, deadline};
	return tmux_build_command(argc, argv, emit_sync, &emitter);
}
