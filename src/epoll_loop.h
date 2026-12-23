#ifndef LIBTMUX_EPOLL_LOOP_H
#define LIBTMUX_EPOLL_LOOP_H

#include <tmux.h>

#include <poll.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

struct tmux_epoll {
	int epoll_fd;
	int timer_fd;
	struct pollfd snapshot[TMUX_MAX_POLLFDS];
	uint64_t generation[TMUX_MAX_POLLFDS];
	uint64_t next_generation;
	size_t count;
};

/* open initializes the object even on failure. close is valid after open,
 * including failed open, and may be repeated. The returned epoll fd is
 * borrowed and remains stable until close. */
int tmux_epoll_open(struct tmux_epoll *loop);
void tmux_epoll_close(struct tmux_epoll *loop);
int tmux_epoll_fd(const struct tmux_epoll *loop);

/* Snapshot fds must be unique, nonnegative, and support epoll. Interests are
 * POLLIN/POLLOUT only; error and hangup are always reported. deadline uses
 * absolute CLOCK_MONOTONIC time, NULL disarms, {0,1} wakes immediately.
 * On a registration or timer error all transport registrations are cleared;
 * the epoll and timer fds remain open so the caller can finish closing. */
int tmux_epoll_update(struct tmux_epoll *loop, const struct pollfd *snapshot,
		      size_t count, const struct timespec *deadline);

/* Nonblocking. Returns the snapshot count with revents set, including when
 * only the timer fired. cap must hold the whole snapshot; insufficient cap
 * returns TMUX_LIMIT without consuming readiness. */
int tmux_epoll_collect(struct tmux_epoll *loop, struct pollfd *out, size_t cap);
#endif
