#define _POSIX_C_SOURCE 200809L
#include <tmux.h>

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/resource.h>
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
	int ready, closed, completed, cancelled, failed, command_errors,
		recursive, format_ready, format_base, format_new,
		format_removed, format_calls, close_status;
	tmux_loop_t loop;
};

static void state(tmux_async_t *c, int s, int status, void *arg)
{
	struct test *t = arg;
	(void)c;
	if (s == TMUX_READY) {
		CHECK(status == TMUX_OK);
		t->ready++;
	}
	if (s == TMUX_CLOSED) {
		t->closed++;
		t->close_status = status;
	}
}

static void result(tmux_async_t *c, const tmux_result_t *r, void *arg)
{
	struct test *t = arg;
	t->completed++;
	if (r->status == TMUX_CANCELLED)
		t->cancelled++;
	else if (r->status == TMUX_COMMAND_ERROR)
		t->command_errors++;
	else if (r->status != TMUX_OK)
		t->failed++;
	if (!t->recursive) {
		t->recursive = 1;
		CHECK((t->loop == TMUX_LOOP_EXTERNAL
			       ? tmux_dispatch(c, NULL, 0)
			       : tmux_async_dispatch(c)) == TMUX_REENTRANT);
	}
}

static void format_event(tmux_async_t *c, const tmux_event_t *e, void *arg)
{
	struct test *t = arg;
	(void)c;
	t->format_calls++;
	CHECK(e->status == TMUX_OK);
	if (e->type == TMUX_EVENT_FORMAT_READY)
		t->format_ready++;
	else if (e->type == TMUX_EVENT_FORMAT_REMOVED)
		t->format_removed++;
	else if (e->type == TMUX_EVENT_FORMAT_CHANGED) {
		CHECK(e->format.value);
		if (!strcmp(e->format.value, "base"))
			t->format_base++;
		if (!strcmp(e->format.value, "contract_renamed"))
			t->format_new++;
	} else
		CHECK(0);
}

static long long now_ms(void)
{
	struct timespec ts;
	CHECK(clock_gettime(CLOCK_MONOTONIC, &ts) == 0);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void pump(tmux_async_t *c, tmux_loop_t loop, int ep)
{
	if (loop == TMUX_LOOP_EPOLL) {
		struct epoll_event ev;
		int n = epoll_wait(ep, &ev, 1, 100);
		CHECK(n >= 0);
		if (n)
			CHECK(tmux_async_dispatch(c) == TMUX_OK);
	} else {
		struct pollfd fds[TMUX_MAX_POLLFDS];
		int n = tmux_pollfds(c, fds, TMUX_MAX_POLLFDS);
		int timeout = tmux_next_timeout(c);
		CHECK(n >= 0 && n <= TMUX_MAX_POLLFDS && timeout >= -1);
		if (timeout < 0 || timeout > 100)
			timeout = 100;
		CHECK(poll(fds, (nfds_t)n, timeout) >= 0);
		CHECK(tmux_dispatch(c, fds, (size_t)n) == TMUX_OK);
	}
}

static void until(tmux_async_t *c, struct test *t, int ep, const int *value,
		  int target)
{
	long long end = now_ms() + 5000;
	while (*value < target && now_ms() < end)
		pump(c, t->loop, ep);
	if (*value < target)
		fprintf(stderr,
			"timeout: mode=%d ready=%d closed=%d close_status=%d completed=%d format_ready=%d base=%d new=%d removed=%d\n",
			t->loop, t->ready, t->closed, t->close_status,
			t->completed, t->format_ready, t->format_base,
			t->format_new, t->format_removed);
	CHECK(*value >= target);
}

static int fd_count(void)
{
	DIR *dir = opendir("/proc/self/fd");
	CHECK(dir);
	int n = 0;
	struct dirent *entry;
	while ((entry = readdir(dir)))
		if (strcmp(entry->d_name, ".") && strcmp(entry->d_name, ".."))
			n++;
	CHECK(closedir(dir) == 0);
	return n;
}

int main(int argc, char **argv)
{
	CHECK(argc == 3);
	int before = fd_count();
	struct rlimit original, limited;
	CHECK(getrlimit(RLIMIT_NOFILE, &original) == 0);
	int marker = open("/dev/null", O_RDONLY | O_CLOEXEC);
	CHECK(marker >= 0);
	limited = original;
	limited.rlim_cur = (rlim_t)marker + 2;
	CHECK(limited.rlim_cur <= original.rlim_cur &&
	      setrlimit(RLIMIT_NOFILE, &limited) == 0);
	CHECK(close(marker) == 0);
	tmux_async_options_t limited_opts = {.socket_path = argv[1],
					     .session = argv[2],
					     .loop = TMUX_LOOP_EPOLL,
					     .timeout_ms = 3000};
	tmux_async_t *partial = tmux_async_connect(&limited_opts);
	CHECK(setrlimit(RLIMIT_NOFILE, &original) == 0);
	CHECK(!partial && tmux_last_error() == TMUX_IO);
	CHECK(fd_count() == before);
	for (int cycle = 0; cycle < 3; cycle++)
		for (int mode = 0; mode < 2; mode++) {
			struct test t = {.loop = (tmux_loop_t)mode};
			tmux_async_options_t opts = {.socket_path = argv[1],
						     .session = argv[2],
						     .loop = t.loop,
						     .timeout_ms = 3000,
						     .on_state = state,
						     .userdata = &t};
			tmux_async_t *c = tmux_async_connect(&opts);
			CHECK(c);
			int ep = -1, fd = -1;
			if (mode) {
				CHECK(tmux_pollfds(c, NULL, 0) ==
				      TMUX_WRONG_LOOP);
				CHECK(tmux_next_timeout(c) == TMUX_WRONG_LOOP);
				CHECK(tmux_dispatch(c, NULL, 0) ==
				      TMUX_WRONG_LOOP);
				fd = tmux_async_fd(c);
				CHECK(fd >= 0);
				ep = epoll_create1(EPOLL_CLOEXEC);
				CHECK(ep >= 0);
				struct epoll_event ev = {.events = EPOLLIN,
							 .data.u64 = 1};
				CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev) ==
				      0);
			} else {
				CHECK(tmux_async_fd(c) == TMUX_WRONG_LOOP);
				CHECK(tmux_async_dispatch(c) ==
				      TMUX_WRONG_LOOP);
				int n = tmux_pollfds(c, NULL, 0);
				CHECK(n > 0);
				struct pollfd p = {.fd = -777,
						   .events = 123,
						   .revents = 42};
				CHECK(tmux_pollfds(c, &p, 0) == n);
				CHECK(p.fd == -777 && p.events == 123 &&
				      p.revents == 42);
			}
			until(c, &t, ep, &t.ready, 1);
			const char *injected[] = {"display-message", "-p",
						  "first\nsecond"};
			CHECK(!tmux_async_submit(c, 3, injected, 3000, result,
						 &t));
			if (cycle == 0) {
				tmux_format_options_t fmt = {
					.name = "contract_format",
					.target = TMUX_FORMAT_ACTIVE_WINDOW,
					.format = "#{window_name}"};
				tmux_subscription_t token =
					tmux_format_subscribe(c, &fmt,
							      format_event, &t);
				CHECK(token);
				until(c, &t, ep, &t.format_ready, 1);
				until(c, &t, ep, &t.format_base, 1);
				const char *rename[] = {
					"rename-window", "-t",
					"probe:", "contract_renamed"};
				CHECK(tmux_async_submit(c, 4, rename, 3000,
							result, &t));
				until(c, &t, ep, &t.completed, 1);
				until(c, &t, ep, &t.format_new, 1);
				CHECK(tmux_format_unsubscribe_ex(
					      c, token, format_event, &t) ==
				      TMUX_OK);
				until(c, &t, ep, &t.format_removed, 1);
				int calls = t.format_calls;
				const char *restore[] = {"rename-window", "-t",
							 "probe:", "base"};
				CHECK(tmux_async_submit(c, 4, restore, 3000,
							result, &t));
				until(c, &t, ep, &t.completed, 2);
				long long end = now_ms() + 1500;
				while (now_ms() < end)
					pump(c, t.loop, ep);
				CHECK(t.format_calls == calls);
				t.completed = 0;
			}
			const char *args[] = {"display-message", "-p",
					      "async-contract"};
			tmux_request_t one =
				tmux_async_submit(c, 3, args, 3000, result, &t);
			CHECK(one);
			tmux_request_t two =
				tmux_async_submit(c, 3, args, 3000, result, &t);
			CHECK(two);
			CHECK(tmux_async_cancel(c, two) == TMUX_OK);
			CHECK(tmux_async_submit(c, 3, args, 3000, result, &t));
			const char *bad[] = {"libtmux-invalid-command"};
			CHECK(tmux_async_submit(c, 1, bad, 3000, result, &t));
			until(c, &t, ep, &t.completed, 4);
			CHECK(t.cancelled == 1 && t.failed == 0 &&
			      t.command_errors == 1);
			CHECK(tmux_async_cancel(c, one) == TMUX_NOT_FOUND);
			if (mode)
				CHECK(tmux_async_fd(c) == fd);
			tmux_async_close(c);
			until(c, &t, ep, &t.closed, 1);
			CHECK(t.ready == 1 && t.closed == 1 &&
			      t.completed == 4);
			if (mode) {
				CHECK(epoll_ctl(ep, EPOLL_CTL_DEL, fd, NULL) ==
				      0);
				close(ep);
			}
			tmux_async_free(c);
			CHECK(fd_count() == before);
		}
	for (int mode = 0; mode < 2; mode++) {
		struct test t = {.loop = (tmux_loop_t)mode};
		tmux_async_options_t opts = {
			.socket_path = argv[1],
			.session = "libtmux-session-does-not-exist",
			.loop = t.loop,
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
			CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, tmux_async_fd(c),
					&ev) == 0);
		}
		until(c, &t, ep, &t.closed, 1);
		CHECK(t.ready == 0 && t.closed == 1 &&
		      t.close_status == TMUX_COMMAND_ERROR);
		tmux_async_free(c);
		if (mode)
			close(ep);
		CHECK(fd_count() == before);
	}
	puts("PASS: async loop contract, failed attach and callback cancellation");
	return 0;
}
