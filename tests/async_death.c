#define _POSIX_C_SOURCE 200809L
#include <tmux.h>

#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/epoll.h>
#include <time.h>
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
	tmux_request_t ids[3];
	int seen[3];
};

static void state(tmux_async_t *c, int state, int status, void *u)
{
	struct test *t = u;
	(void)c;
	if (state == TMUX_READY) {
		CHECK(status == TMUX_OK);
		t->ready++;
	}
	if (state == TMUX_CLOSED)
		t->closed++;
}

static void result(tmux_async_t *c, const tmux_result_t *r, void *u)
{
	struct test *t = u;
	(void)c;
	CHECK(r->status == TMUX_OK || r->status == TMUX_DISCONNECTED ||
	      r->status == TMUX_IO);
	int i;
	for (i = 0; i < 3 && t->ids[i] != r->id; i++) {
	}
	CHECK(i < 3 && !t->seen[i]);
	t->seen[i] = 1;
	t->completed++;
}

static long long now_ms(void)
{
	struct timespec ts;
	CHECK(clock_gettime(CLOCK_MONOTONIC, &ts) == 0);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int main(int argc, char **argv)
{
	CHECK(argc == 3);
	int mode = atoi(argv[2]);
	CHECK(mode == 0 || mode == 1);
	struct test t = {0};
	tmux_async_options_t opts = {.socket_path = argv[1],
				     .session = "death",
				     .loop = (tmux_loop_t)mode,
				     .timeout_ms = 3000,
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
	int submitted = 0;
	long long end = now_ms() + 7000;
	while (!t.closed && now_ms() < end) {
		if (t.ready && !submitted) {
			const char *args[] = {"wait-for",
					      "libtmux-never-signalled"};
			for (int i = 0; i < 3; i++) {
				t.ids[i] = tmux_async_submit(c, 2, args, 5000,
							     result, &t);
				CHECK(t.ids[i]);
			}
			submitted = 1;
			puts("queued");
			fflush(stdout);
		}
		if (mode) {
			struct epoll_event ev;
			int n = epoll_wait(ep, &ev, 1, 100);
			CHECK(n >= 0);
			if (n) {
				int rc = tmux_async_dispatch(c);
				CHECK(rc == TMUX_OK || rc == TMUX_IO ||
				      rc == TMUX_DISCONNECTED);
			}
		} else {
			struct pollfd fds[TMUX_MAX_POLLFDS];
			int n = tmux_pollfds(c, fds, TMUX_MAX_POLLFDS);
			CHECK(n >= 0 && n <= TMUX_MAX_POLLFDS);
			int timeout = tmux_next_timeout(c);
			CHECK(timeout >= -1);
			if (timeout < 0 || timeout > 100)
				timeout = 100;
			CHECK(poll(fds, n, timeout) >= 0);
			int rc = tmux_dispatch(c, fds, n);
			CHECK(rc == TMUX_OK || rc == TMUX_IO ||
			      rc == TMUX_DISCONNECTED);
		}
	}
	CHECK(t.ready == 1 && submitted && t.closed == 1 && t.completed == 3);
	tmux_async_free(c);
	if (mode)
		close(ep);
	puts("PASS: server death completes queued requests");
	return 0;
}
