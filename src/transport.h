#ifndef LIBTMUX_TRANSPORT_H
#define LIBTMUX_TRANSPORT_H
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <time.h>
#define TMUX_IMSG_MAX 16384
#define TMUX_IMSG_FD_MARK UINT32_C(0x80000000)
#define TMUX_PROTOCOL_VERSION 8

struct tmux_imsg_header {
	uint32_t type, len, peerid, pid;
};

enum tmux_message {
	MSG_VERSION = 12,
	MSG_IDENTIFY_FLAGS = 100,
	MSG_IDENTIFY_TERM,
	MSG_IDENTIFY_TTYNAME,
	MSG_IDENTIFY_OLDCWD,
	MSG_IDENTIFY_STDIN,
	MSG_IDENTIFY_ENVIRON,
	MSG_IDENTIFY_DONE,
	MSG_IDENTIFY_CLIENTPID,
	MSG_IDENTIFY_CWD,
	MSG_IDENTIFY_FEATURES,
	MSG_IDENTIFY_STDOUT,
	MSG_IDENTIFY_LONGFLAGS,
	MSG_IDENTIFY_TERMINFO,
	MSG_COMMAND = 200,
	MSG_DETACH,
	MSG_DETACHKILL,
	MSG_EXIT,
	MSG_EXITED,
	MSG_EXITING,
	MSG_LOCK,
	MSG_READY,
	MSG_RESIZE,
	MSG_SHELL,
	MSG_SHUTDOWN,
	MSG_OLDSTDERR,
	MSG_OLDSTDIN,
	MSG_OLDSTDOUT,
	MSG_SUSPEND,
	MSG_UNLOCK,
	MSG_WAKEUP,
	MSG_EXEC,
	MSG_FLAGS,
	MSG_READ_OPEN = 300,
	MSG_READ,
	MSG_READ_DONE,
	MSG_WRITE_OPEN,
	MSG_WRITE,
	MSG_WRITE_READY,
	MSG_WRITE_CLOSE,
	MSG_READ_CANCEL,
	MSG_WRITE_DONE
};

/* Protocol layout based on tmux 3.8a, f07aba2f99e150d262f28844c2ccd6a8a34fb809,
 * tmux-protocol.h and compat/imsg.h; native ABI and protocol version 8. */
/* Nonblocking primitives return positive bytes, 0 for EOF, or -1 with errno.
 * A descriptor is sent only with the first successful send. */
ssize_t tmux_transport_write(int fd, const void *buf, size_t size, int send_fd);
ssize_t tmux_transport_read(int fd, void *buf, size_t size, int *received_fd);
int tmux_frame_header(struct tmux_imsg_header *h, uint32_t type, size_t size);
int tmux_frame_validate(const struct tmux_imsg_header *h);
int tmux_connect_start(const char *path, int *fd);
int tmux_connect_finish(int fd);
char *tmux_socket_path(const char *explicit_path);
int tmux_connect_socket(const char *path, const struct timespec *deadline);
int tmux_send_message(int fd, uint32_t type, const void *data, size_t size,
		      int send_fd, const struct timespec *deadline);
int tmux_receive_message(int fd, struct tmux_imsg_header *header,
			 unsigned char *data, const struct timespec *deadline);
/* Emit copies immediately; the callback must duplicate descriptors it queues.
 */
typedef int (*tmux_emit_fn)(void *, uint32_t, const void *, size_t, int);
int tmux_build_identify(uint64_t flags, int stdin_fd, int stdout_fd,
			tmux_emit_fn emit, void *context);
int tmux_build_command(int argc, const char *const *argv, tmux_emit_fn emit,
		       void *context);
int tmux_identify(int fd, uint64_t flags, const struct timespec *deadline);
int tmux_send_command(int fd, int argc, const char *const *argv,
		      const struct timespec *deadline);
int tmux_make_deadline(int timeout_ms, struct timespec *deadline);
void tmux_set_last_error(int status);
#endif
