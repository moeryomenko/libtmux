#define _POSIX_C_SOURCE 200809L
#include <tmux.h>

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/time.h>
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
static volatile sig_atomic_t interrupted;

static void on_alarm(int sig)
{
	(void)sig;
	interrupted++;
}

struct test {
	int ready, events, output, result, cancelled, second, final, closed,
		status, death, disconnected;
	tmux_request_t active;
	tmux_subscription_t self, neighbor;
	int self_calls, neighbor_calls, filtered, mismatch;
};

static void state(tmux_async_t *c, int s, int status, void *u)
{
	struct test *t = u;
	(void)c;
	if (s == TMUX_READY) {
		CHECK(status == TMUX_OK);
		t->ready++;
	}
	if (s == TMUX_CLOSED) {
		t->closed++;
		t->status = status;
	}
}

static void event(tmux_async_t *c, const tmux_event_t *e, void *u)
{
	struct test *t = u;
	(void)c;
	if (e->type == TMUX_EVENT_UNKNOWN) {
		if (e->raw.size == 11 &&
		    memcmp(e->raw.data, "%cancel-now", 11) == 0) {
			CHECK(t->active &&
			      tmux_async_cancel(c, t->active) == TMUX_OK);
		} else
			t->events++;
	} else if (e->type == TMUX_EVENT_OUTPUT) {
		static const unsigned char expected[] = {'A', 0, 'B', '\\',
							 'C'};
		CHECK(e->output.pane_id == 1 &&
		      e->output.size == sizeof expected);
		CHECK(memcmp(e->output.data, expected, sizeof expected) == 0);
		t->output++;
	} else
		CHECK(0);
}

static void self_event(tmux_async_t *c, const tmux_event_t *e, void *u)
{
	struct test *t = u;
	CHECK(e->type == TMUX_EVENT_WINDOW_ADD);
	t->self_calls++;
	CHECK(tmux_unsubscribe(c, t->self) == TMUX_OK);
	CHECK(tmux_unsubscribe(c, t->neighbor) == TMUX_OK);
}

static void neighbor_event(tmux_async_t *c, const tmux_event_t *e, void *u)
{
	struct test *t = u;
	(void)c;
	CHECK(e->type == TMUX_EVENT_WINDOW_ADD);
	t->neighbor_calls++;
}

static void filtered_event(tmux_async_t *c, const tmux_event_t *e, void *u)
{
	int *count = u;
	(void)c;
	CHECK(e->type == TMUX_EVENT_WINDOW_ADD && e->has_window &&
	      e->window.id == 8);
	(*count)++;
}

static void result(tmux_async_t *c, const tmux_result_t *r, void *u)
{
	struct test *t = u;
	(void)c;
	if (t->death) {
		CHECK(r->status == TMUX_DISCONNECTED || r->status == TMUX_IO);
		t->disconnected++;
		return;
	}
	if (r->status == TMUX_CANCELLED) {
		t->cancelled++;
		return;
	}
	if (t->second) {
		CHECK(r->status == TMUX_OK && r->size == 6 &&
		      memcmp(r->data, "final\n", 6) == 0);
		t->final++;
		return;
	}
	if (t->result) {
		CHECK(r->status == TMUX_OK && r->size == 7 &&
		      memcmp(r->data, "second\n", 7) == 0);
		t->second++;
		return;
	}
	const char expected[] = "%window-add @99\nvalue\n";
	CHECK(r->status == TMUX_OK && r->size == sizeof expected - 1);
	CHECK(memcmp(r->data, expected, r->size) == 0);
	t->result++;
}

static long long now_ms(void)
{
	struct timespec ts;
	CHECK(clock_gettime(CLOCK_MONOTONIC, &ts) == 0);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int main(int argc, char **argv)
{
	CHECK(argc == 3 || argc == 4);
	struct sigaction action = {0};
	action.sa_handler = on_alarm;
	sigemptyset(&action.sa_mask);
	CHECK(sigaction(SIGALRM, &action, NULL) == 0);
	int mode = atoi(argv[2]);
	CHECK(mode == 0 || mode == 1);
	struct test t = {0};
	int overflow = argc == 4 && !strcmp(argv[3], "overflow");
	t.death = argc == 4 && !strcmp(argv[3], "death");
	tmux_async_options_t opts = {.socket_path = argv[1],
				     .session = "probe",
				     .loop = (tmux_loop_t)mode,
				     .timeout_ms = 3000,
				     .dispatch_budget = 3,
				     .max_event_bytes = overflow ? 128 : 0,
				     .on_state = state,
				     .userdata = &t};
	tmux_async_t *c = tmux_async_connect(&opts);
	CHECK(c);
	CHECK(tmux_subscribe(c, TMUX_EVENT_UNKNOWN | TMUX_EVENT_OUTPUT, event,
			     &t));
	if (argc == 3) {
		t.self = tmux_subscribe(c, TMUX_EVENT_WINDOW_ADD, self_event,
					&t);
		CHECK(t.self);
		t.neighbor = tmux_subscribe(c, TMUX_EVENT_WINDOW_ADD,
					    neighbor_event, &t);
		CHECK(t.neighbor);
		tmux_event_filter_t filter = {.mask = TMUX_EVENT_WINDOW_ADD,
					      .match_window = true,
					      .window_id = 8};
		CHECK(tmux_subscribe_filtered(c, &filter, filtered_event,
					      &t.filtered));
		filter.window_id = 9;
		CHECK(tmux_subscribe_filtered(c, &filter, filtered_event,
					      &t.mismatch));
	}
	int ep = -1, app_pipe[2] = {-1, -1}, app_ready = 0;
	if (mode) {
		ep = epoll_create1(EPOLL_CLOEXEC);
		CHECK(ep >= 0);
		struct epoll_event ev = {.events = EPOLLIN, .data.u64 = 1};
		CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, tmux_async_fd(c), &ev) == 0);
		CHECK(pipe(app_pipe) == 0);
		ev.data.u64 = 2;
		CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, app_pipe[0], &ev) == 0);
		CHECK(write(app_pipe[1], "x", 1) == 1);
	}
	int submitted = 0, later = 0, active = 0, final = 0;
	long long end = now_ms() + 5000;
	while ((argc == 4 ? !t.closed
			  : (!t.final || t.cancelled != 2 || t.events != 200 ||
			     !t.output)) &&
	       now_ms() < end) {
		if (t.death && t.ready && !submitted) {
			const char *args[] = {"display-message", "-p", "x"};
			for (int i = 0; i < 3; i++)
				CHECK(tmux_async_submit(c, 3, args, 3000,
							result, &t));
			submitted = 1;
		}
		if (argc == 3 && t.ready && !submitted) {
			const char *args[] = {"display-message", "-p", "x"};
			CHECK(tmux_async_submit(c, 3, args, 3000, result, &t));
			submitted = 1;
		}
		if (t.result && !later) {
			const char *args[] = {"display-message", "-p", "x"};
			CHECK(tmux_async_submit(c, 3, args, 2000, result, &t));
			tmux_request_t early =
				tmux_async_submit(c, 3, args, 100, result, &t);
			CHECK(early);
			CHECK(tmux_async_cancel(c, early) == TMUX_OK);
			struct itimerval timer = {0};
			timer.it_value.tv_usec = 50000;
			CHECK(setitimer(ITIMER_REAL, &timer, NULL) == 0);
			later = 1;
		}
		if (t.second && !active) {
			const char *args[] = {"display-message", "-p", "x"};
			t.active =
				tmux_async_submit(c, 3, args, 2000, result, &t);
			CHECK(t.active);
			active = 1;
		}
		if (t.cancelled == 2 && !final) {
			const char *args[] = {"display-message", "-p", "x"};
			CHECK(tmux_async_submit(c, 3, args, 2000, result, &t));
			final = 1;
		}
		if (mode) {
			struct epoll_event ev;
			int n = epoll_wait(ep, &ev, 1, -1);
			if (n < 0 && errno == EINTR)
				continue;
			CHECK(n >= 0);
			if (n && ev.data.u64 == 2) {
				char ch;
				CHECK(read(app_pipe[0], &ch, 1) == 1);
				app_ready++;
			} else if (n) {
				CHECK(ev.data.u64 == 1);
				int rc = tmux_async_dispatch(c);
				CHECK(rc == TMUX_OK || (argc == 4 && rc < 0));
			}
		} else {
			struct pollfd fds[TMUX_MAX_POLLFDS];
			int n = tmux_pollfds(c, fds, TMUX_MAX_POLLFDS);
			CHECK(n >= 0 && n <= TMUX_MAX_POLLFDS);
			int timeout = tmux_next_timeout(c);
			CHECK(timeout >= -1);
			if (timeout < 0 || timeout > 100)
				timeout = 100;
			int ready = poll(fds, n, timeout);
			if (ready < 0 && errno == EINTR)
				continue;
			CHECK(ready >= 0);
			int rc = tmux_dispatch(c, fds, n);
			CHECK(rc == TMUX_OK || (argc == 4 && rc < 0));
		}
	}
	if (argc == 4) {
		CHECK(t.closed == 1 &&
		      (overflow ? t.status == TMUX_LIMIT
				: t.disconnected == 3));
		tmux_async_free(c);
		if (mode) {
			CHECK(app_ready == 1);
			close(app_pipe[0]);
			close(app_pipe[1]);
			close(ep);
		}
		return 0;
	}
	CHECK(t.ready == 1 && t.events == 200 && t.output == 1 &&
	      t.result == 1 && t.cancelled == 2 && t.second == 1 &&
	      t.final == 1 && interrupted > 0);
	CHECK(t.self_calls == 1 && t.neighbor_calls <= 1 && t.filtered == 2 &&
	      t.mismatch == 0);
	tmux_async_free(c);
	if (mode) {
		CHECK(app_ready == 1);
		close(app_pipe[0]);
		close(app_pipe[1]);
		close(ep);
	}
	return 0;
}
