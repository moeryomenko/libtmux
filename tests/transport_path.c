#define _GNU_SOURCE
#include <tmux.h>
#include <transport.h>

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int main(void)
{
	setenv("TMUX", "/tmp/a,b,123,4", 1);
	char *p = tmux_socket_path(NULL);
	assert(p && !strcmp(p, "/tmp/a,b"));
	free(p);
	setenv("TMUX", "malformed", 1);
	errno = 0;
	p = tmux_socket_path(NULL);
	assert(!p && errno == EINVAL);
	setenv("TMUX", "/tmp/x,1,x", 1);
	p = tmux_socket_path(NULL);
	assert(!p && errno == EINVAL);
	char dir[] = "/tmp/libtmux-path-XXXXXX";
	assert(mkdtemp(dir));
	char base[256], linkpath[256], expected[256];
	snprintf(base, sizeof base, "%s/tmux-%lu", dir,
		 (unsigned long)getuid());
	snprintf(linkpath, sizeof linkpath, "%s/link", dir);
	assert(mkdir(base, 0700) == 0);
	assert(symlink(dir, linkpath) == 0);
	setenv("TMUX", "", 1);
	setenv("TMUX_TMPDIR", linkpath, 1);
	snprintf(expected, sizeof expected, "%s/tmux-%lu/default", dir,
		 (unsigned long)getuid());
	p = tmux_socket_path(NULL);
	assert(p && !strcmp(p, expected));
	free(p);
	assert(chmod(base, 0701) == 0);
	errno = 0;
	p = tmux_socket_path(NULL);
	assert(!p && errno == EACCES);
	assert(chmod(base, 0700) == 0);
	assert(rmdir(base) == 0);
	errno = 0;
	p = tmux_socket_path(NULL);
	assert(!p && errno == ENOENT);
	assert(unlink(linkpath) == 0);
	assert(rmdir(dir) == 0);
	struct tmux_imsg_header h;
	assert(tmux_frame_header(&h, 200, 16369) == TMUX_LIMIT);
	assert(tmux_frame_header(&h, 200, 0) == 0);
	assert(tmux_frame_validate(&h) == 0);
	h.len = 15;
	assert(tmux_frame_validate(&h) == TMUX_PROTOCOL);
	h.len = 16;
	h.peerid = 9;
	assert(tmux_frame_validate(&h) == TMUX_VERSION_MISMATCH);
	return 0;
}
