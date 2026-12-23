#define _GNU_SOURCE
#include <tmux.h>
#include <transport.h>

#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static void write_all(int fd, const void *buf, size_t n)
{
	const char *p = buf;
	while (n) {
		ssize_t k = send(fd, p, n, MSG_NOSIGNAL);
		if (k < 0 && errno == EINTR)
			continue;
		if (k <= 0)
			_exit(10);
		p += k;
		n -= (size_t)k;
	}
}

static int read_exact(int fd, void *buf, size_t n)
{
	int count = 0;
	char *p = buf;
	while (n) {
		int passed = -1;
		ssize_t k = tmux_transport_read(fd, p, n, &passed);
		if (passed >= 0) {
			close(passed);
			count++;
		}
		if (k < 0 && errno == EINTR)
			continue;
		if (k <= 0)
			_exit(11);
		p += k;
		n -= (size_t)k;
	}
	return count;
}

static void consume_command(int fd)
{
	int stdin_seen = 0, stdout_seen = 0;
	for (;;) {
		struct tmux_imsg_header h;
		unsigned char data[TMUX_IMSG_MAX];
		int fds = read_exact(fd, &h, sizeof h);
		int marked = !!(h.len & TMUX_IMSG_FD_MARK);
		h.len &= ~TMUX_IMSG_FD_MARK;
		if (h.len < sizeof h || h.len > sizeof data)
			_exit(12);
		fds += read_exact(fd, data, h.len - sizeof h);
		if (marked != (fds == 1) || fds > 1)
			_exit(14);
		if (h.type == MSG_IDENTIFY_STDIN)
			stdin_seen = marked;
		if (h.type == MSG_IDENTIFY_STDOUT)
			stdout_seen = marked;
		if (h.type == MSG_COMMAND) {
			if (!stdin_seen || !stdout_seen)
				_exit(15);
			return;
		}
	}
}

static size_t frame(unsigned char *p, unsigned type, const void *body, size_t n)
{
	struct tmux_imsg_header h;
	assert(tmux_frame_header(&h, type, n) == TMUX_OK);
	memcpy(p, &h, sizeof h);
	if (n)
		memcpy(p + sizeof h, body, n);
	return sizeof h + n;
}

static void peer(int fd, int scenario)
{
	unsigned char b[512];
	size_t n = 0;
	consume_command(fd);
	if (scenario == 0 || scenario == 1) {
		struct {
			int stream, fd, flags;
		} open = {1, 1, 0};

		struct {
			int stream;
			char text[4];
		} data = {1, {"abc"}};

		int exit_code = 7;
		n += frame(b + n, MSG_WRITE_OPEN, &open, sizeof open);
		n += frame(b + n, MSG_WRITE, &data, sizeof data);
		n += frame(b + n, MSG_EXIT, &exit_code, sizeof exit_code);
		if (scenario == 0) {
			for (size_t i = 0; i < n; i++)
				write_all(fd, b + i, 1);
		} else
			write_all(fd, b, n);
	} else if (scenario == 2 || scenario == 3) {
		struct tmux_imsg_header h = {MSG_EXIT, 16, 8, 0};
		if (scenario == 2)
			h.peerid = 9;
		else
			h.len = 15;
		write_all(fd, &h, sizeof h);
	} else if (scenario == 4) {
		struct timespec t = {0, 250000000};
		nanosleep(&t, NULL);
	} else if (scenario == 5) {
		close(fd);
		_exit(0);
	} else if (scenario == 6) {
		struct {
			int stream, fd, flags;
		} open = {1, 1, 0};

		struct {
			int stream;
			char text[8];
		} data = {1, {"1234567"}};

		n += frame(b + n, MSG_WRITE_OPEN, &open, sizeof open);
		n += frame(b + n, MSG_WRITE, &data, sizeof data);
		write_all(fd, b, n);
	} else if (scenario == 7) {
		int exit_code = 3;
		memcpy(b, &exit_code, sizeof exit_code);
		memcpy(b + sizeof exit_code, "reason", 7);
		unsigned char result[64];
		n = frame(result, MSG_EXIT, b, sizeof exit_code + 7);
		write_all(fd, result, n);
	} else if (scenario == 8) {
		int exit_code = 3;
		memcpy(b, &exit_code, sizeof exit_code);
		memcpy(b + sizeof exit_code, "bad", 3);
		unsigned char result[64];
		n = frame(result, MSG_EXIT, b, sizeof exit_code + 3);
		write_all(fd, result, n);
	} else if (scenario == 9) {
		n = frame(b, MSG_READY, NULL, 0);
		write_all(fd, b, n);
	} else if (scenario == 12) {
		n = frame(b, MSG_EXIT, NULL, 0);
		int descriptors[2] = {STDIN_FILENO, STDOUT_FILENO};
		struct iovec iov = {b, n};

		union {
			struct cmsghdr align;
			char data[CMSG_SPACE(sizeof descriptors)];
		} c = {0};
		struct msghdr msg = {0};
		msg.msg_iov = &iov;
		msg.msg_iovlen = 1;
		msg.msg_control = c.data;
		msg.msg_controllen = sizeof c.data;
		struct cmsghdr *ch = CMSG_FIRSTHDR(&msg);
		ch->cmsg_level = SOL_SOCKET;
		ch->cmsg_type = SCM_RIGHTS;
		ch->cmsg_len = CMSG_LEN(sizeof descriptors);
		memcpy(CMSG_DATA(ch), descriptors, sizeof descriptors);
		if (sendmsg(fd, &msg, MSG_NOSIGNAL) <= 0)
			_exit(16);
	} else if (scenario == 11) {
		n = frame(b, MSG_EXIT, NULL, 0);
		struct timespec delay = {0, 10000000};
		for (size_t i = 0; i < n; i++) {
			if (send(fd, b + i, 1, MSG_NOSIGNAL) <= 0)
				break;
			nanosleep(&delay, NULL);
		}
	} else if (scenario == 10) {
		n = frame(b, MSG_EXIT, NULL, 0);
		write_all(fd, b, n);
	}
	/* Keep the peer alive until the client closes, avoiding reset of unread data.
   */
	char discard[1024];
	while (read(fd, discard, sizeof discard) > 0) {
	}
	close(fd);
	_exit(0);
}

static int fd_count(void)
{
	DIR *d = opendir("/proc/self/fd");
	assert(d);
	int n = 0;
	while (readdir(d))
		n++;
	closedir(d);
	return n;
}

static void run(const char *path, int scenario, int expected)
{
	int listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	assert(listener >= 0);
	struct sockaddr_un a = {.sun_family = AF_UNIX};
	strcpy(a.sun_path, path);
	assert(bind(listener, (struct sockaddr *)&a, sizeof a) == 0);
	assert(listen(listener, 1) == 0);
	pid_t child = fork();
	assert(child >= 0);
	if (!child) {
		int fd = accept(listener, NULL, NULL);
		if (fd < 0)
			_exit(13);
		close(listener);
		peer(fd, scenario);
	}
	close(listener);
	tmux_options_t options = {
		.socket_path = path, .timeout_ms = 50, .max_response_bytes = 4};
	if (scenario == 7)
		options.max_response_bytes = 64;
	tmux_client_t *c = tmux_open(&options);
	assert(c);
	tmux_sync_result_t result = {0};
	const char *argv[] = {"display-message", "test"};
	int status = tmux_exec(c, 2, argv, &result);
	if (status != expected)
		fprintf(stderr, "scenario %d expected %d got %d\n", scenario,
			expected, status);
	assert(status == expected);
	if (scenario == 0 || scenario == 1) {
		assert(result.has_exit_code && result.exit_code == 7);
		assert(result.out.size == 4 &&
		       !memcmp(result.out.data, "abc", 4));
	}
	if (scenario == 7) {
		assert(result.has_exit_code && result.exit_code == 3);
		assert(result.err.size == 7 &&
		       !memcmp(result.err.data, "reason\n", 7));
	}
	if (scenario == 10)
		assert(!result.has_exit_code);
	tmux_sync_result_free(&result);
	tmux_close(c);
	int w;
	assert(waitpid(child, &w, 0) == child);
	assert(WIFEXITED(w) && WEXITSTATUS(w) == 0);
	assert(unlink(path) == 0);
}

int main(void)
{
	int pair[2];
	assert(socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair) == 0);
	struct timespec expired = {0, 0};
	struct tmux_imsg_header header;
	unsigned char payload[TMUX_IMSG_MAX];
	assert(tmux_send_message(pair[0], MSG_EXIT, NULL, 0, -1, &expired) ==
	       TMUX_TIMEOUT);
	assert(tmux_frame_header(&header, MSG_EXIT, 0) == TMUX_OK);
	assert(write(pair[1], &header, sizeof header) ==
	       (ssize_t)sizeof header);
	assert(tmux_receive_message(pair[0], &header, payload, &expired) ==
	       TMUX_TIMEOUT);
	close(pair[0]);
	close(pair[1]);
	char dir[] = "/tmp/libtmux-fake-XXXXXX";
	assert(mkdtemp(dir));
	char path[108];
	snprintf(path, sizeof path, "%s/socket", dir);
	int before = fd_count();
	for (int i = 0; i < 2; i++) {
		run(path, 0, TMUX_OK);
		run(path, 1, TMUX_OK);
		run(path, 2, TMUX_VERSION_MISMATCH);
		run(path, 3, TMUX_PROTOCOL);
		run(path, 4, TMUX_TIMEOUT);
		run(path, 5, TMUX_DISCONNECTED);
		run(path, 6, TMUX_LIMIT);
		run(path, 7, TMUX_OK);
		run(path, 8, TMUX_PROTOCOL);
		run(path, 9, TMUX_UNSUPPORTED);
		run(path, 10, TMUX_OK);
		run(path, 11, TMUX_TIMEOUT);
		run(path, 12, TMUX_PROTOCOL);
		assert(fd_count() == before);
	}
	assert(rmdir(dir) == 0);
	return 0;
}
