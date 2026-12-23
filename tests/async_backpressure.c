#define _POSIX_C_SOURCE 200809L
#include <tmux.h>

#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <unistd.h>
#define CHECK(x)                                                               \
	do {                                                                   \
		if (!(x)) {                                                    \
			fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__,     \
				#x);                                           \
			exit(1);                                               \
		}                                                              \
	} while (0)

struct test {
	int ready, closed, completed;
};

static void state(tmux_async_t *c, int s, int status, void *u)
{
	struct test *t = u;
	(void)c;
	if (s == TMUX_READY) {
		CHECK(status == TMUX_OK);
		t->ready++;
	}
	if (s == TMUX_CLOSED)
		t->closed++;
}

static void result(tmux_async_t *c, const tmux_result_t *r, void *u)
{
	struct test *t = u;
	(void)c;
	CHECK(r->status == TMUX_OK && r->size == 3 &&
	      !memcmp(r->data, "ok\n", 3));
	t->completed++;
}

int main(int argc, char **argv)
{
	CHECK(argc == 3);
	int mode = atoi(argv[2]);
	CHECK(mode == 0 || mode == 1);
	struct test t = {0};
	tmux_async_options_t opts = {.socket_path = argv[1],
				     .session = "probe",
				     .loop = (tmux_loop_t)mode,
				     .timeout_ms = 3000,
				     .max_queue_bytes = 2097152,
				     .on_state = state,
				     .userdata = &t};
	tmux_async_t *c = tmux_async_connect(&opts);
	CHECK(c);
	int ep = -1;
	if (mode) {
		ep = epoll_create1(EPOLL_CLOEXEC);
		CHECK(ep >= 0);
		struct epoll_event ev = {.events = EPOLLIN};
		CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, tmux_async_fd(c), &ev) == 0);
	}
	int submitted = 0, blocked = 0;
	while (!t.completed && !t.closed) {
		if (t.ready && !submitted) {
			char *large = malloc(524289);
			CHECK(large);
			memset(large, 'x', 524288);
			large[524288] = 0;
			const char *args[] = {"display-message", "-p", large};
			CHECK(tmux_async_submit(c, 3, args, 4000, result, &t));
			free(large);
			submitted = 1;
		}
		if (mode) {
			struct epoll_event ev;
			int n = epoll_wait(ep, &ev, 1, -1);
			CHECK(n == 1);
			CHECK(tmux_async_dispatch(c) == TMUX_OK);
		} else {
			struct pollfd fds[TMUX_MAX_POLLFDS];
			int n = tmux_pollfds(c, fds, TMUX_MAX_POLLFDS);
			CHECK(n >= 0 && n <= TMUX_MAX_POLLFDS);
			int timeout = tmux_next_timeout(c);
			CHECK(timeout >= -1);
			if (timeout < 0 || timeout > 20)
				timeout = 20;
			int ready = poll(fds, n, timeout);
			CHECK(ready >= 0);
			if (submitted && !ready) {
				for (int i = 0; i < n; i++)
					if (fds[i].events & POLLOUT)
						blocked = 1;
			}
			CHECK(tmux_dispatch(c, fds, n) == TMUX_OK);
		}
	}
	CHECK(t.ready == 1 && t.completed == 1 && t.closed == 0 &&
	      (mode || blocked));
	if (mode) {
		struct epoll_event ev;
		CHECK(epoll_wait(ep, &ev, 1, 50) == 0);
	} else {
		struct pollfd fds[TMUX_MAX_POLLFDS];
		int n = tmux_pollfds(c, fds, TMUX_MAX_POLLFDS);
		CHECK(n >= 0 && n <= TMUX_MAX_POLLFDS);
		for (int i = 0; i < n; i++)
			CHECK(!(fds[i].events & POLLOUT));
	}
	tmux_async_free(c);
	if (mode)
		close(ep);
	return 0;
}
