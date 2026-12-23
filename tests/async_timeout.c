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
	int ready, closed, events, callbacks;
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

static void event(tmux_async_t *c, const tmux_event_t *e, void *u)
{
	struct test *t = u;
	(void)c;
	CHECK(e->type == TMUX_EVENT_UNKNOWN);
	t->events++;
}

static void result(tmux_async_t *c, const tmux_result_t *r, void *u)
{
	struct test *t = u;
	(void)c;
	CHECK(r->status == TMUX_TIMEOUT);
	t->callbacks++;
}

int main(int argc, char **argv)
{
	CHECK(argc == 4);
	int mode = atoi(argv[2]);
	CHECK(mode == 0 || mode == 1);
	int busy = !strcmp(argv[3], "busy");
	struct test t = {0};
	tmux_async_options_t opts = {.socket_path = argv[1],
				     .session = "probe",
				     .loop = (tmux_loop_t)mode,
				     .timeout_ms = 3000,
				     .dispatch_budget = 3,
				     .on_state = state,
				     .userdata = &t};
	tmux_async_t *c = tmux_async_connect(&opts);
	CHECK(c);
	CHECK(tmux_subscribe(c, TMUX_EVENT_UNKNOWN, event, &t));
	int ep = -1;
	if (mode) {
		ep = epoll_create1(EPOLL_CLOEXEC);
		CHECK(ep >= 0);
		struct epoll_event ev = {.events = EPOLLIN};
		CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, tmux_async_fd(c), &ev) == 0);
	}
	int submitted = 0;
	while (!t.callbacks && !t.closed) {
		if (t.ready && !submitted) {
			const char *args[] = {"display-message", "-p", "x"};
			CHECK(tmux_async_submit(c, 3, args, 150, result, &t));
			submitted = 1;
		}
		if (mode) {
			struct epoll_event ev;
			CHECK(epoll_wait(ep, &ev, 1, -1) == 1);
			CHECK(tmux_async_dispatch(c) == TMUX_OK);
		} else {
			struct pollfd fds[TMUX_MAX_POLLFDS];
			int n = tmux_pollfds(c, fds, TMUX_MAX_POLLFDS);
			CHECK(n >= 0 && n <= TMUX_MAX_POLLFDS);
			int timeout = tmux_next_timeout(c);
			CHECK(timeout >= -1);
			CHECK(poll(fds, n, timeout) >= 0);
			CHECK(tmux_dispatch(c, fds, n) == TMUX_OK);
		}
	}
	CHECK(t.ready == 1 && t.callbacks == 1 && t.closed == 0 &&
	      (busy ? t.events > 0 : t.events == 0));
	tmux_async_free(c);
	if (mode)
		close(ep);
	return 0;
}
