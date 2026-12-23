#define _GNU_SOURCE
#include <tmux.h>
#include <transport.h>

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/un.h>
#include <unistd.h>

struct tmux_client {
	char *path;
	int timeout;
	size_t max;
};

static _Thread_local int last_error;

void tmux_set_last_error(int e)
{
	last_error = e;
}

int tmux_last_error(void)
{
	return last_error;
}

const char *tmux_strerror(int s)
{
	switch (s) {
	case TMUX_OK:
		return "success";
	case TMUX_INVALID:
		return "invalid argument";
	case TMUX_NOMEM:
		return "out of memory";
	case TMUX_IO:
		return "I/O error";
	case TMUX_TIMEOUT:
		return "timeout";
	case TMUX_PROTOCOL:
		return "protocol error";
	case TMUX_VERSION_MISMATCH:
		return "protocol version mismatch";
	case TMUX_CANCELLED:
		return "cancelled";
	case TMUX_DISCONNECTED:
		return "disconnected";
	case TMUX_COMMAND_ERROR:
		return "command error";
	case TMUX_QUEUE_FULL:
		return "queue full";
	case TMUX_LIMIT:
		return "limit exceeded";
	case TMUX_BAD_STATE:
		return "bad state";
	case TMUX_WRONG_LOOP:
		return "wrong loop";
	case TMUX_NOT_FOUND:
		return "not found";
	case TMUX_REENTRANT:
		return "reentrant call";
	case TMUX_UNSUPPORTED:
		return "unsupported";
	case TMUX_PEER_MISMATCH:
		return "peer mismatch";
	default:
		return "unknown error";
	}
}

tmux_client_t *tmux_open(const tmux_options_t *o)
{
	if (o && o->timeout_ms < 0) {
		last_error = TMUX_INVALID;
		return NULL;
	}
	tmux_client_t *c = calloc(1, sizeof *c);
	if (!c) {
		last_error = TMUX_NOMEM;
		return NULL;
	}
	errno = 0;
	c->path = tmux_socket_path(o ? o->socket_path : NULL);
	if (!c->path) {
		free(c);
		last_error = errno == EINVAL ? TMUX_INVALID
			: errno == ENOMEM    ? TMUX_NOMEM
					     : TMUX_IO;
		return NULL;
	}
	if (!*c->path ||
	    strlen(c->path) >= sizeof(((struct sockaddr_un *)0)->sun_path)) {
		free(c->path);
		free(c);

		last_error = TMUX_INVALID;
		return NULL;
	}
	c->timeout = o ? o->timeout_ms : 0;
	c->max = o && o->max_response_bytes ? o->max_response_bytes
					    : 8 * 1024 * 1024;
	last_error = TMUX_OK;

	return c;
}

void tmux_close(tmux_client_t *c)
{
	if (c) {
		free(c->path);
		free(c);
	}
}

void tmux_sync_result_free(tmux_sync_result_t *r)
{
	if (r) {
		free((void *)r->out.data);
		free((void *)r->err.data);
		memset(r, 0, sizeof *r);
	}
}

static int append(tmux_bytes_t *b, const unsigned char *p, size_t n, size_t max,
		  size_t used)
{
	if (used > max || n > max - used)
		return TMUX_LIMIT;
	if (!n)
		return TMUX_OK;

	unsigned char *q = realloc((void *)b->data, b->size + n);
	if (!q)
		return TMUX_NOMEM;

	memcpy(q + b->size, p, n);
	b->data = q;
	b->size += n;

	return TMUX_OK;
}

int tmux_exec(tmux_client_t *c, int argc, const char *const *argv,
	      tmux_sync_result_t *r)
{
	if (!c || !r || argc < 1 || !argv)
		return TMUX_INVALID;
	for (int i = 0; i < argc; i++)
		if (!argv[i])
			return TMUX_INVALID;

	struct timespec deadline;

	int st = tmux_make_deadline(c->timeout, &deadline);
	if (st)
		return st;

	int fd = tmux_connect_socket(c->path, &deadline);
	if (fd < 0)
		return fd;
	if ((st = tmux_identify(fd, 0x10000, &deadline)) ||
	    (st = tmux_send_command(fd, argc, argv, &deadline)))
		goto done;

	int open_stream[2] = {0, 0};
	unsigned char data[TMUX_IMSG_MAX];
	struct tmux_imsg_header h;
	for (;;) {
		st = tmux_receive_message(fd, &h, data, &deadline);
		if (st)
			break;

		size_t n = h.len - sizeof h;
		if (h.type == MSG_EXIT) {
			if (n && n < sizeof(int)) {
				st = TMUX_PROTOCOL;
				break;
			}
			if (n >= sizeof(int)) {
				memcpy(&r->exit_code, data, sizeof(int));
				r->has_exit_code = true;
			}
			if (n > sizeof(int)) {
				size_t reason_len = n - sizeof(int);
				if (data[n - 1] != 0 ||
				    memchr(data + sizeof(int), 0,
					   reason_len - 1)) {
					st = TMUX_PROTOCOL;
					break;
				}
				st = append(&r->err, data + sizeof(int),
					    reason_len - 1, c->max,
					    r->out.size + r->err.size);
				if (!st)
					st = append(&r->err,
						    (const unsigned char *)"\n",
						    1, c->max,
						    r->out.size + r->err.size);
				if (st)
					break;
			}
			st = TMUX_OK;

			break;
		}
		if (h.type == MSG_WRITE_OPEN) {
			struct {
				int stream, fd, flags;
			} m;

			if (n < sizeof m) {
				st = TMUX_PROTOCOL;
				break;
			}

			memcpy(&m, data, sizeof m);

			struct {
				int stream, error;
			} reply = {m.stream, 0};

			if (m.stream < 1 || m.stream > 2 || m.fd != m.stream ||
			    n != sizeof m || open_stream[m.stream - 1])
				reply.error = EBADF;
			else
				open_stream[m.stream - 1] = 1;
			st = tmux_send_message(fd, MSG_WRITE_READY, &reply,
					       sizeof reply, -1, &deadline);
			if (st)
				break;
			if (reply.error) {
				st = TMUX_UNSUPPORTED;
				break;
			}
		} else if (h.type == MSG_WRITE) {
			int stream;

			if (n < sizeof stream) {
				st = TMUX_PROTOCOL;
				break;
			}

			memcpy(&stream, data, sizeof stream);
			if (stream < 1 || stream > 2 ||
			    !open_stream[stream - 1]) {
				st = TMUX_PROTOCOL;
				break;
			}

			st = append(stream == 1 ? &r->out : &r->err,
				    data + sizeof stream, n - sizeof stream,
				    c->max, r->out.size + r->err.size);
			if (st)
				break;
		} else if (h.type == MSG_WRITE_CLOSE) {
			int stream;

			if (n != sizeof stream) {
				st = TMUX_PROTOCOL;
				break;
			}

			memcpy(&stream, data, sizeof stream);
			if (stream < 1 || stream > 2 ||
			    !open_stream[stream - 1]) {
				st = TMUX_PROTOCOL;
				break;
			}

			open_stream[stream - 1] = 0;
			struct {
				int stream, error;
			} reply = {stream, 0};

			st = tmux_send_message(fd, MSG_WRITE_DONE, &reply,
					       sizeof reply, -1, &deadline);
			if (st)
				break;
		} else if (h.type == MSG_READ_OPEN) {
			struct {
				int stream, fd;
			} m;

			if (n < sizeof m) {
				st = TMUX_PROTOCOL;
				break;
			}

			memcpy(&m, data, sizeof m);

			struct {
				int stream, error;
			} reply = {m.stream, EBADF};

			st = tmux_send_message(fd, MSG_READ_DONE, &reply,
					       sizeof reply, -1, &deadline);
			if (st)
				break;

			st = TMUX_UNSUPPORTED;

			break;
		} else if (h.type == MSG_READY || h.type == MSG_DETACH ||
			   h.type == MSG_DETACHKILL || h.type == MSG_SHELL ||
			   h.type == MSG_EXEC || h.type == MSG_LOCK ||
			   h.type == MSG_SUSPEND) {
			st = TMUX_UNSUPPORTED;
			break;
		} else if (h.type == MSG_SHUTDOWN) {
			st = TMUX_DISCONNECTED;
			break;
		} else {
			st = TMUX_PROTOCOL;
			break;
		}
	}
done:
	close(fd);

	return st;
}

int tmux_list_sessions(tmux_client_t *c, const char *f, tmux_sync_result_t *r)
{
	const char *a[] = {"list-sessions", "-F",
			   f ? f : "#{session_id} #{session_name}"};

	return tmux_exec(c, 3, a, r);
}

int tmux_list_windows(tmux_client_t *c, const char *t, const char *f,
		      tmux_sync_result_t *r)
{
	if (!t || !*t)
		return TMUX_INVALID;

	const char *a[] = {"list-windows", "-t", t, "-F",
			   f ? f : "#{window_id} #{window_name}"};

	return tmux_exec(c, 5, a, r);
}

int tmux_list_panes(tmux_client_t *c, const char *t, const char *f,
		    tmux_sync_result_t *r)
{
	if (!t || !*t)
		return TMUX_INVALID;

	const char *a[] = {"list-panes", "-t", t, "-F", f ? f : "#{pane_id}"};

	return tmux_exec(c, 5, a, r);
}

int tmux_split_window(tmux_client_t *c, const char *p, tmux_split_direction_t d,
		      tmux_sync_result_t *r)
{
	if (!p || !*p || (d != TMUX_HORIZONTAL && d != TMUX_VERTICAL))
		return TMUX_INVALID;

	const char *a[] = {"split-window", d == TMUX_HORIZONTAL ? "-h" : "-v",
			   "-t", p};

	return tmux_exec(c, 4, a, r);
}

int tmux_send_keys(tmux_client_t *c, const char *p, const char *text,
		   tmux_sync_result_t *r)
{
	if (!p || !*p || !text)
		return TMUX_INVALID;

	const char *a[] = {"send-keys", "-l", "-t", p, "--", text};

	return tmux_exec(c, 6, a, r);
}
