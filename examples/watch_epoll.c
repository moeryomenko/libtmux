// Standalone consumer of the proposed libtmux API. Adapt to the final tmux.h.
// Run with SOCKET SESSION. Press Ctrl-C to unsubscribe and disconnect.
#define _GNU_SOURCE
#include <tmux.h>

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/epoll.h>
#include <sys/signalfd.h>
#include <unistd.h>

struct app {
	tmux_subscription_t windows, output, format;
	tmux_request_t request;
	bool stopping, failed;
};

static void on_removed(tmux_async_t *c, const tmux_event_t *event, void *ctx)
{
	struct app *a = ctx;
	if (event->type == TMUX_EVENT_FORMAT_REMOVED &&
	    event->status == TMUX_OK)
		puts("format removal confirmed");
	else {
		fprintf(stderr, "format removal failed: %d\n", event->status);
		a->failed = true;
	}
	tmux_async_close(c);
}

static void stop(tmux_async_t *c, struct app *a)
{
	if (a->stopping)
		return;
	a->stopping = true;
	if (a->request && tmux_async_cancel(c, a->request) < 0)
		a->failed = true;
	if (a->windows && tmux_unsubscribe(c, a->windows) < 0)
		a->failed = true;
	if (a->output && tmux_unsubscribe(c, a->output) < 0)
		a->failed = true;
	if (a->format) {
		if (tmux_format_unsubscribe_ex(c, a->format, on_removed, a) ==
		    TMUX_OK)
			return;
		a->failed = true;
	}
	tmux_async_close(c);
}

static void on_event(tmux_async_t *c, const tmux_event_t *e, void *ctx)
{
	struct app *a = ctx;
	if (a->stopping)
		return;
	if (e->status != TMUX_OK) {
		fprintf(stderr, "subscription error %d\n", e->status);
		a->failed = true;
		stop(c, a);

		return;
	}
	switch (e->type) {
	case TMUX_EVENT_WINDOW_ADD:
		printf("added @%u\n", e->window.id);

		break;
	case TMUX_EVENT_WINDOW_CLOSE:
		printf("closed @%u\n", e->window.id);

		break;
	case TMUX_EVENT_WINDOW_RENAMED:
		printf("renamed @%u %s\n", e->window.id, e->window.name);

		break;
	case TMUX_EVENT_OUTPUT:
		printf("pane %%%u: %zu bytes\n", e->output.pane_id,
		       e->output.size);

		break;
	case TMUX_EVENT_FORMAT_READY:
		puts("format subscription confirmed");

		break;
	case TMUX_EVENT_FORMAT_CHANGED:
		printf("active window: %s\n", e->format.value);

		break;
	default:
		break;
	}
}

static void on_result(tmux_async_t *c, const tmux_result_t *r, void *ctx)
{
	struct app *a = ctx;

	a->request = 0;
	if (r->status == TMUX_CANCELLED && a->stopping)
		return;
	if (r->status != TMUX_OK) {
		fprintf(stderr, "list-windows failed: %d\n", r->status);
		a->failed = true;
		if (!a->stopping && !tmux_async_closed(c))
			stop(c, a);

		return;
	}
	if (r->size)
		fwrite(r->data, 1, r->size, stdout);
	putchar('\n');
}

static void on_state(tmux_async_t *c, int state, int status, void *ctx)
{
	struct app *a = ctx;
	if (status != TMUX_OK) {
		fprintf(stderr, "connection error %d\n", status);
		a->failed = true;
	}
	if (state == TMUX_CLOSED) {
		puts("disconnected");
		return;
	}
	if (state != TMUX_READY || a->stopping)
		return;

	const char *args[] = {"list-windows", "-F",
			      "#{window_id} #{window_name}"};

	const tmux_format_options_t fmt = {.name = "active_window",
					   .target = TMUX_FORMAT_ACTIVE_WINDOW,
					   .format = "#{window_name}"};

	a->windows =
		tmux_subscribe(c,
			       TMUX_EVENT_WINDOW_ADD | TMUX_EVENT_WINDOW_CLOSE |
				       TMUX_EVENT_WINDOW_RENAMED,
			       on_event, a);

	a->output = tmux_subscribe(c, TMUX_EVENT_OUTPUT, on_event, a);
	if (a->windows && a->output)
		a->format = tmux_format_subscribe(c, &fmt, on_event, a);
	if (a->format)
		a->request = tmux_async_submit(c, 3, args, 1500, on_result, a);
	if (!a->request) {
		fputs("could not initialize watcher\n", stderr);
		a->failed = true;
		stop(c, a);
	}
}

static int handle_signal(int fd, tmux_async_t *c, struct app *a)
{
	struct signalfd_siginfo info;

	ssize_t n = read(fd, &info, sizeof info);
	if (n < 0 && (errno == EINTR || errno == EAGAIN))
		return 0;
	if (n != (ssize_t)sizeof info)
		return -1;

	stop(c, a);

	return 0;
}

static int run(tmux_async_t *c, int sigfd, struct app *a)
{
	enum {
		CLIENT = 1,
		SIGNAL
	};

	int fd = tmux_async_fd(c);
	if (fd < 0)
		return -1;
	int ep = epoll_create1(EPOLL_CLOEXEC);
	if (ep < 0)
		return -1;

	int rc = -1;
	struct epoll_event reg = {.events = EPOLLIN, .data.u64 = SIGNAL};
	if (epoll_ctl(ep, EPOLL_CTL_ADD, sigfd, &reg) < 0)
		goto done;
	reg.data.u64 = CLIENT;
	if (epoll_ctl(ep, EPOLL_CTL_ADD, fd, &reg) < 0)
		goto done;

	while (!tmux_async_closed(c)) {
		struct epoll_event ev[2];

		int n = epoll_wait(ep, ev, 2, -1);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			goto done;
		}
		for (int i = 0; i < n && !tmux_async_closed(c); ++i) {
			if (ev[i].data.u64 == CLIENT) {
				if (tmux_async_dispatch(c) < 0)
					goto done;
			} else if ((ev[i].events & (EPOLLERR | EPOLLHUP)) ||
				   handle_signal(sigfd, c, a) < 0) {
				goto done;
			}
		}
	}
	rc = 0;

done:
	// Closing the outer epoll drops both registrations. The client owns fd.
	close(ep);

	return rc;
}

int main(int argc, char **argv)
{
	if (setvbuf(stdout, NULL, _IOLBF, 0) != 0)
		return EXIT_FAILURE;
	if (argc != 3) {
		fprintf(stderr, "usage: %s SOCKET SESSION\n", argv[0]);
		return EXIT_FAILURE;
	}
	sigset_t mask;

	sigemptyset(&mask);
	sigaddset(&mask, SIGINT);
	sigaddset(&mask, SIGTERM);
	if (sigprocmask(SIG_BLOCK, &mask, NULL) < 0) {
		perror("sigprocmask");
		return EXIT_FAILURE;
	}
	int sigfd = signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);
	if (sigfd < 0) {
		perror("signalfd");
		return EXIT_FAILURE;
	}
	struct app app = {0};
	const tmux_async_options_t opts = {.socket_path = argv[1],
					   .session = argv[2],
					   .timeout_ms = 3000,
					   .loop = TMUX_LOOP_EPOLL,
					   .on_state = on_state,
					   .userdata = &app};
	tmux_async_t *client = tmux_async_connect(&opts);
	if (!client) {
		fputs("cannot initialize client\n", stderr);
		close(sigfd);
		return EXIT_FAILURE;
	}
	int rc = run(client, sigfd, &app);
	if (rc < 0)
		fputs("event loop failed\n", stderr);
	tmux_async_free(client);

	close(sigfd);
	return rc < 0 || app.failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
