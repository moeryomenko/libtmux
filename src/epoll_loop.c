#define _POSIX_C_SOURCE 200809L
#include <epoll_loop.h>

#include <errno.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/timerfd.h>
#include <unistd.h>

static int control(int epoll_fd, int operation, int fd,
		   struct epoll_event *event)
{
	int result;
	do {
		result = epoll_ctl(epoll_fd, operation, fd, event);
	} while (result < 0 && errno == EINTR);
	return result;
}

void tmux_epoll_close(struct tmux_epoll *loop)
{
	if (!loop)
		return;
	if (loop->timer_fd >= 0)
		close(loop->timer_fd);
	if (loop->epoll_fd >= 0)
		close(loop->epoll_fd);

	loop->timer_fd = -1;
	loop->epoll_fd = -1;
	loop->count = 0;
}

int tmux_epoll_open(struct tmux_epoll *loop)
{
	struct epoll_event event = {0};

	if (!loop)
		return TMUX_INVALID;

	memset(loop, 0, sizeof(*loop));
	loop->epoll_fd = -1;
	loop->timer_fd = -1;
	loop->epoll_fd = epoll_create1(EPOLL_CLOEXEC);
	if (loop->epoll_fd < 0)
		return TMUX_IO;
	loop->timer_fd =
		timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
	if (loop->timer_fd < 0)
		goto fail;
	event.events = EPOLLIN;
	event.data.u64 = 0;
	if (control(loop->epoll_fd, EPOLL_CTL_ADD, loop->timer_fd, &event) < 0)
		goto fail;
	return TMUX_OK;

fail:
	tmux_epoll_close(loop);

	return TMUX_IO;
}

int tmux_epoll_fd(const struct tmux_epoll *loop)
{
	if (!loop || loop->epoll_fd < 0)
		return TMUX_BAD_STATE;

	return loop->epoll_fd;
}

static int contains_fd(const struct pollfd *snapshot, size_t count, int fd)
{
	size_t i;
	for (i = 0; i < count; i++) {
		if (snapshot[i].fd == fd)
			return 1;
	}

	return 0;
}

int tmux_epoll_update(struct tmux_epoll *loop, const struct pollfd *snapshot,
		      size_t count, const struct timespec *deadline)
{
	struct itimerspec timer = {0};

	size_t i, j;

	if (!loop || loop->epoll_fd < 0)
		return TMUX_BAD_STATE;
	if (count > TMUX_MAX_POLLFDS)
		return TMUX_LIMIT;
	if ((count && !snapshot) ||
	    (deadline &&
	     (deadline->tv_sec < 0 || deadline->tv_nsec < 0 ||
	      deadline->tv_nsec >= 1000000000L)))
		return TMUX_INVALID;
	for (i = 0; i < count; i++) {
		if (snapshot[i].fd < 0 || snapshot[i].fd == loop->timer_fd ||
		    snapshot[i].fd == loop->epoll_fd ||
		    (snapshot[i].events & ~(POLLIN | POLLOUT)))
			return TMUX_INVALID;
		for (j = 0; j < i; j++) {
			if (snapshot[i].fd == snapshot[j].fd)
				return TMUX_INVALID;
		}
	}
	for (i = 0; i < loop->count; i++) {
		if (!contains_fd(snapshot, count, loop->snapshot[i].fd) &&
		    control(loop->epoll_fd, EPOLL_CTL_DEL, loop->snapshot[i].fd,
			    NULL) < 0 &&
		    errno != ENOENT && errno != EBADF)
			goto fail;
	}
	for (i = 0; i < count; i++) {
		struct epoll_event event = {0};
		int operation =
			contains_fd(loop->snapshot, loop->count, snapshot[i].fd)
			? EPOLL_CTL_MOD
			: EPOLL_CTL_ADD;

		if (snapshot[i].events & POLLIN)
			event.events |= EPOLLIN;
		if (snapshot[i].events & POLLOUT)
			event.events |= EPOLLOUT;
		if (++loop->next_generation == 0)
			++loop->next_generation;

		event.data.u64 = loop->next_generation;
		if (control(loop->epoll_fd, operation, snapshot[i].fd, &event) <
		    0) {
			if (operation != EPOLL_CTL_MOD || errno != ENOENT ||
			    control(loop->epoll_fd, EPOLL_CTL_ADD,
				    snapshot[i].fd, &event) < 0)
				goto fail;
		}
		loop->generation[i] = event.data.u64;
	}
	if (deadline)
		timer.it_value = *deadline;
	if (timerfd_settime(loop->timer_fd, TFD_TIMER_ABSTIME, &timer, NULL) <
	    0)
		goto fail;
	if (count)
		memcpy(loop->snapshot, snapshot, count * sizeof(*snapshot));
	for (i = 0; i < count; i++)
		loop->snapshot[i].revents = 0;

	loop->count = count;

	return TMUX_OK;

fail:
	/* Discard both the old and partially installed registration sets. */
	for (i = 0; i < loop->count; i++)
		(void)control(loop->epoll_fd, EPOLL_CTL_DEL,
			      loop->snapshot[i].fd, NULL);
	for (i = 0; i < count; i++)
		(void)control(loop->epoll_fd, EPOLL_CTL_DEL, snapshot[i].fd,
			      NULL);
	memset(&timer, 0, sizeof(timer));
	(void)timerfd_settime(loop->timer_fd, TFD_TIMER_ABSTIME, &timer, NULL);
	loop->count = 0;

	return TMUX_IO;
}

int tmux_epoll_collect(struct tmux_epoll *loop, struct pollfd *out, size_t cap)
{
	struct epoll_event events[TMUX_MAX_POLLFDS + 1];
	int received, i;

	size_t j;

	if (!loop || loop->epoll_fd < 0)
		return TMUX_BAD_STATE;
	if (cap < loop->count)
		return TMUX_LIMIT;
	if (loop->count && !out)
		return TMUX_INVALID;
	do {
		received = epoll_wait(loop->epoll_fd, events,
				      TMUX_MAX_POLLFDS + 1, 0);
	} while (received < 0 && errno == EINTR);
	if (received < 0)
		return TMUX_IO;

	if (loop->count)
		memcpy(out, loop->snapshot, loop->count * sizeof(*out));
	for (i = 0; i < received; i++) {
		if (events[i].data.u64 == 0) {
			uint64_t expirations;

			ssize_t n;
			do {
				n = read(loop->timer_fd, &expirations,
					 sizeof(expirations));
			} while (n < 0 && errno == EINTR);
			if (n < 0 && errno != EAGAIN)
				return TMUX_IO;
			if (n >= 0 && n != (ssize_t)sizeof(expirations))
				return TMUX_IO;

			continue;
		}
		for (j = 0; j < loop->count; j++) {
			if (loop->generation[j] != events[i].data.u64)
				continue;
			if (events[i].events & EPOLLIN)
				out[j].revents |= POLLIN;
			if (events[i].events & EPOLLOUT)
				out[j].revents |= POLLOUT;
			if (events[i].events & EPOLLERR)
				out[j].revents |= POLLERR;
			if (events[i].events & EPOLLHUP)
				out[j].revents |= POLLHUP;
			break;
		}
	}
	return (int)loop->count;
}
