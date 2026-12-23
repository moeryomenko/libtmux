#define _POSIX_C_SOURCE 200809L
#include <tmux.h>

#include <assert.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/epoll.h>
#include <unistd.h>

struct ctx {
	int early, ready, closed, calls, late;
};

static void result(tmux_async_t *c, const tmux_result_t *r, void *v)
{
	struct ctx *x = v;
	assert(r->status == TMUX_CANCELLED);
	assert(!x->closed);
	x->calls++;
	if (x->calls < 20) {
		const char *args[] = {"display-message", "-p", "x"};
		tmux_request_t id =
			tmux_async_submit(c, 3, args, 1000, result, x);
		assert(id);
		assert(!tmux_async_cancel(c, id));
	} else
		tmux_async_close(c);
}

static void state(tmux_async_t *c, int s, int status, void *v)
{
	struct ctx *x = v;
	(void)status;
	if (s == TMUX_IDENTIFYING && x->early)
		tmux_async_close(c);
	if (s == TMUX_READY) {
		x->ready++;
		const char *args[] = {"display-message", "-p", "x"};
		tmux_request_t id =
			tmux_async_submit(c, 3, args, 1000, result, x);
		assert(id);
		assert(!tmux_async_cancel(c, id));
	}
	if (s == TMUX_CLOSED) {
		x->closed++;
		if (!x->early)
			assert(x->calls == 20);
	}
}

int main(int argc, char **argv)
{
	assert(argc == 2);
	for (int mode = 0; mode < 2; mode++)
		for (int early = 0; early < 2; early++) {
			struct ctx x = {.early = early};
			tmux_async_options_t o = {.socket_path = argv[1],
						  .session = "probe",
						  .loop = mode,
						  .dispatch_budget = 3,
						  .on_state = state,
						  .userdata = &x};
			tmux_async_t *c = tmux_async_connect(&o);
			assert(c);
			int ep = -1;
			if (mode) {
				ep = epoll_create1(EPOLL_CLOEXEC);
				assert(ep >= 0);
				struct epoll_event ev = {.events = EPOLLIN};
				assert(!epoll_ctl(ep, EPOLL_CTL_ADD,
						  tmux_async_fd(c), &ev));
			}
			for (int i = 0; i < 1000 && !tmux_async_closed(c);
			     i++) {
				int before = x.calls;
				if (mode) {
					struct epoll_event ev;
					int n = epoll_wait(ep, &ev, 1, 100);
					assert(n >= 0);
					if (n)
						assert(!tmux_async_dispatch(c));
				} else {
					struct pollfd p[TMUX_MAX_POLLFDS];
					int n = tmux_pollfds(c, p,
							     TMUX_MAX_POLLFDS);
					int t = tmux_next_timeout(c);
					if (t < 0 || t > 100)
						t = 100;
					assert(poll(p, n, t) >= 0);
					assert(!tmux_dispatch(c, p, n));
				}
				assert(x.calls - before <= 3);
			}
			assert(x.closed == 1);
			assert(x.ready == !early);
			if (ep >= 0)
				close(ep);
			tmux_async_free(c);
		}
	puts("PASS callback budget and identifying close");
}
