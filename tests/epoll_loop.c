#define _POSIX_C_SOURCE 200809L
#include <epoll_loop.h>

#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/epoll.h>
#include <unistd.h>

int main(void)
{
	struct tmux_epoll loop;
	struct epoll_event event = {0}, ready;
	struct pollfd input, result, duplicate[2];
	struct timespec immediate = {0, 1};
	int outer, pipes[2], borrowed;
	char byte = 'x';

	assert(tmux_epoll_open(&loop) == TMUX_OK);
	borrowed = tmux_epoll_fd(&loop);
	assert(borrowed >= 0);
	outer = epoll_create1(EPOLL_CLOEXEC);
	assert(outer >= 0);
	event.events = EPOLLIN;
	event.data.fd = borrowed;
	assert(epoll_ctl(outer, EPOLL_CTL_ADD, borrowed, &event) == 0);
	assert(epoll_wait(outer, &ready, 1, 0) == 0);
	assert(tmux_epoll_update(&loop, NULL, 0, &immediate) == TMUX_OK);
	assert(epoll_wait(outer, &ready, 1, 1000) == 1);
	assert(ready.data.fd == borrowed);
	assert(tmux_epoll_collect(&loop, NULL, 0) == 0);
	assert(epoll_wait(outer, &ready, 1, 0) == 0);
	assert(tmux_epoll_update(&loop, NULL, 0, NULL) == TMUX_OK);
	assert(pipe(pipes) == 0);
	input.fd = pipes[0];
	input.events = POLLIN;
	input.revents = 123;
	assert(tmux_epoll_update(&loop, &input, 1, NULL) == TMUX_OK);
	assert(input.revents == 123);
	assert(tmux_epoll_fd(&loop) == borrowed);
	assert(epoll_wait(outer, &ready, 1, 0) == 0);
	assert(write(pipes[1], &byte, 1) == 1);
	assert(epoll_wait(outer, &ready, 1, 1000) == 1);
	assert(tmux_epoll_collect(&loop, NULL, 0) == TMUX_LIMIT);
	assert(tmux_epoll_collect(&loop, &result, 1) == 1);
	assert(result.fd == pipes[0] && (result.revents & POLLIN));
	assert(epoll_wait(outer, &ready, 1, 0) == 1);
	assert(read(pipes[0], &byte, 1) == 1);
	assert(epoll_wait(outer, &ready, 1, 0) == 0);
	duplicate[0] = input;
	duplicate[1] = input;
	assert(tmux_epoll_update(&loop, duplicate, 2, NULL) == TMUX_INVALID);
	assert(tmux_epoll_update(&loop, NULL, 0, NULL) == TMUX_OK);
	assert(write(pipes[1], &byte, 1) == 1);
	assert(epoll_wait(outer, &ready, 1, 0) == 0);
	assert(tmux_epoll_update(&loop, &input, 1, NULL) == TMUX_OK);
	assert(epoll_wait(outer, &ready, 1, 1000) == 1);
	assert(tmux_epoll_collect(&loop, &result, 1) == 1);
	assert(result.revents & POLLIN);
	assert(read(pipes[0], &byte, 1) == 1);
	/* A non-epollable regular file makes update fail without closing the
     * borrowed epoll fd or leaving the previous pipe registered. */
	input.fd = open("/dev/null", O_RDONLY);
	assert(input.fd >= 0);
	assert(tmux_epoll_update(&loop, &input, 1, NULL) == TMUX_IO);
	assert(tmux_epoll_fd(&loop) == borrowed);
	assert(write(pipes[1], &byte, 1) == 1);
	assert(epoll_wait(outer, &ready, 1, 0) == 0);
	assert(tmux_epoll_update(&loop, NULL, 0, &immediate) == TMUX_OK);
	assert(epoll_wait(outer, &ready, 1, 1000) == 1);
	assert(tmux_epoll_collect(&loop, NULL, 0) == 0);
	close(input.fd);
	close(pipes[0]);
	close(pipes[1]);
	close(outer);
	tmux_epoll_close(&loop);
	tmux_epoll_close(&loop);
	assert(tmux_epoll_fd(&loop) == TMUX_BAD_STATE);
	puts("epoll_loop: ok");
	return 0;
}
