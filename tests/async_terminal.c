#define _POSIX_C_SOURCE 200809L
#include <tmux.h>

#include <assert.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/epoll.h>
#include <unistd.h>

struct ctx {
	int events, closed;
};

static void state(tmux_async_t *c, int s, int status, void *v)
{
	struct ctx *x = v;
	(void)c;
	(void)status;
	if (s == TMUX_CLOSED) {
		assert(x->events == 2000);
		x->closed++;
	}
}

static void event(tmux_async_t *c, const tmux_event_t *e, void *v)
{
	struct ctx *x = v;
	(void)c;
	assert(!x->closed);
	if (e->type == TMUX_EVENT_UNKNOWN)
		x->events++;
}

int main(int argc, char **argv)
{
	assert(argc == 3);
	int mode = atoi(argv[2]);
	struct ctx x = {0};
	tmux_async_options_t o = {.socket_path = argv[1],
				  .session = "probe",
				  .loop = mode,
				  .dispatch_budget = 3,
				  .on_state = state,
				  .userdata = &x};
	tmux_async_t *c = tmux_async_connect(&o);
	assert(c);
	assert(tmux_subscribe(c, TMUX_EVENT_UNKNOWN, event, &x));
	int ep = -1;
	if (mode) {
		ep = epoll_create1(EPOLL_CLOEXEC);
		struct epoll_event ev = {.events = EPOLLIN};
		assert(!epoll_ctl(ep, EPOLL_CTL_ADD, tmux_async_fd(c), &ev));
	}
	for (int i = 0; i < 10000 && !tmux_async_closed(c); i++) {
		if (mode) {
			struct epoll_event ev;
			int n = epoll_wait(ep, &ev, 1, 100);
			assert(n >= 0);
			if (n)
				assert(!tmux_async_dispatch(c));
		} else {
			struct pollfd p[TMUX_MAX_POLLFDS];
			int n = tmux_pollfds(c, p, TMUX_MAX_POLLFDS),
			    t = tmux_next_timeout(c);
			if (t < 0 || t > 100)
				t = 100;
			assert(poll(p, n, t) >= 0);
			assert(!tmux_dispatch(c, p, n));
		}
	}
	assert(x.closed == 1 && x.events == 2000);
	tmux_async_free(c);
	if (ep >= 0)
		close(ep);
	puts("PASS terminal drain");
}
