#define _GNU_SOURCE
#include <control_event.h>
#include <epoll_loop.h>
#include <tmux.h>
#include <transport.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

struct frame {
	struct frame *next;
	size_t len, pos;
	int fd;
	unsigned char data[];
};

struct request {
	struct request *next;
	tmux_request_t id;
	char *wire;
	size_t len, pos;
	struct timespec deadline;
	tmux_result_cb cb;
	void *arg;
	int done;
	unsigned char *data;
	size_t size;
};

struct subscription {
	struct subscription *next;
	tmux_subscription_t id;
	tmux_event_filter_t filter;
	tmux_event_cb cb;
	void *arg;
	char *name;
	int removed, pending;
};

struct tmux_async {
	tmux_async_options_t opt;
	char *session;
	tmux_state_t state;
	int sock, in, out, dispatching, notified, closing_sent, block, attach,
		draining, service, exit_notified, exit_pending, terminal,
		text_drained;
	int close_status;
	struct timespec deadline, drain_deadline;
	struct tmux_epoll ep;
	struct frame *frames, *frame_tail;
	struct request *requests, *tail, *active;
	size_t count, queued;
	struct subscription *subs;
	uint64_t serial;
	unsigned char imsg[TMUX_IMSG_MAX];
	size_t imsg_len;
	unsigned char *input;
	size_t input_len;
	unsigned long long guard[3];
};

static void refresh(struct tmux_async *c);
static void fmtresult(tmux_async_t *, const tmux_result_t *, void *);

static int cmp(struct timespec a, struct timespec b)
{
	return a.tv_sec != b.tv_sec
		? (a.tv_sec < b.tv_sec ? -1 : 1)
		: (a.tv_nsec < b.tv_nsec ? -1 : a.tv_nsec > b.tv_nsec);
}

static int expired(struct timespec d)
{
	struct timespec n;
	clock_gettime(CLOCK_MONOTONIC, &n);
	return cmp(d, n) <= 0;
}

static void state(struct tmux_async *c, int s, int status)
{
	c->state = s;
	if (c->opt.on_state)
		c->opt.on_state(c, s, status, c->opt.userdata);
}

static int emit(void *v, uint32_t type, const void *data, size_t size, int fd)
{
	struct tmux_async *c = v;

	struct frame *f =
		calloc(1, sizeof *f + sizeof(struct tmux_imsg_header) + size);
	if (!f)
		return TMUX_NOMEM;

	struct tmux_imsg_header h;

	int r = tmux_frame_header(&h, type, size);
	if (r) {
		free(f);
		return r;
	}

	f->len = h.len;
	f->fd = fd < 0 ? -1 : fcntl(fd, F_DUPFD_CLOEXEC, 0);
	if (fd >= 0 && f->fd < 0) {
		free(f);
		return TMUX_IO;
	}
	if (fd >= 0)
		h.len |= UINT32_C(0x80000000);
	memcpy(f->data, &h, sizeof h);
	if (size)
		memcpy(f->data + sizeof h, data, size);

	if (c->frame_tail)
		c->frame_tail->next = f;
	else
		c->frames = f;

	c->frame_tail = f;

	return 0;
}

static void free_request(struct request *r)
{
	if (r->cb == fmtresult)
		free(r->arg);

	free(r->wire);
	free(r->data);
	free(r);
}

static void dropfds(struct tmux_async *c)
{
	if (c->sock >= 0)
		close(c->sock);
	if (c->in >= 0)
		close(c->in);
	if (c->out >= 0)
		close(c->out);

	c->sock = c->in = c->out = -1;
}

static void finish(struct tmux_async *c, int status)
{
	if (c->state == TMUX_CLOSED)
		return;

	dropfds(c);
	while (c->frames) {
		struct frame *f = c->frames;

		c->frames = f->next;
		if (f->fd >= 0)
			close(f->fd);

		free(f);
	}
	c->frame_tail = NULL;
	c->close_status = status;

	c->state = TMUX_CLOSED;
	for (struct request *r = c->requests; r; r = r->next)
		if (!r->done)
			r->done = status ? status : TMUX_DISCONNECTED;
}

/* Once the control connection ends, deliver the text already queued by the
 * server before completing requests and announcing CLOSED. */
static void terminal(struct tmux_async *c, int status)
{
	if (c->terminal || c->state == TMUX_CLOSED)
		return;

	c->terminal = 1;
	c->close_status = status;

	c->state = TMUX_CLOSING;
	if (c->sock >= 0)
		close(c->sock);
	if (c->in >= 0)
		close(c->in);

	c->sock = c->in = -1;
	c->text_drained = c->out < 0;
}

static void callbacks(struct tmux_async *c)
{
	struct request **p = &c->requests;
	size_t remaining = c->opt.dispatch_budget;
	while (*p && remaining) {
		struct request *r = *p;
		if (!r->done) {
			p = &r->next;
			continue;
		}

		*p = r->next;
		remaining--;

		if (c->tail == r) {
			c->tail = c->requests;
			while (c->tail && c->tail->next)
				c->tail = c->tail->next;
		}
		if (c->active == r)
			c->active = NULL;
		c->count--;
		c->queued -= r->len;

		tmux_result_t result = {r->id, r->done == 1 ? 0 : r->done,
					r->data, r->size};
		if (r->cb)
			r->cb(c, &result, r->arg);
		r->cb = NULL;
		free_request(r);
	}
	if (!c->requests)
		c->tail = NULL;
	else if (!c->tail) {
		c->tail = c->requests;
		while (c->tail->next)
			c->tail = c->tail->next;
	}
	if (c->state == TMUX_CLOSED && !c->notified && !c->requests) {
		c->notified = 1;
		if (c->opt.on_state)
			c->opt.on_state(c, TMUX_CLOSED, c->close_status,
					c->opt.userdata);
	}
}

static void event(struct tmux_async *c, tmux_event_t *e)
{
	for (struct subscription *s = c->subs; s; s = s->next) {
		if (s->removed || s->name || !(s->filter.mask & e->type))
			continue;
		if (s->filter.match_session &&
		    (!e->has_session || s->filter.session_id != e->session.id))
			continue;
		if (s->filter.match_window &&
		    (!e->has_window || s->filter.window_id != e->window.id))
			continue;
		if (s->filter.match_pane &&
		    (!e->has_pane || s->filter.pane_id != e->pane.id))
			continue;

		e->subscription = s->id;
		s->cb(c, e, s->arg);
	}
}

static int guard_line(const unsigned char *p, size_t n, const char *kind,
		      unsigned long long values[3])
{
	size_t k = strlen(kind), i = k;
	if (n <= k || memcmp(p, kind, k) || p[i++] != ' ')
		return 0;
	for (int field = 0; field < 3; field++) {
		unsigned long long v = 0;

		size_t start = i;
		while (i < n && p[i] >= '0' && p[i] <= '9') {
			unsigned digit = p[i++] - '0';
			if (v > (ULLONG_MAX - digit) / 10)
				return 0;
			v = v * 10 + digit;
		}
		if (i == start)
			return 0;

		values[field] = v;
		if (field != 2 && (i == n || p[i++] != ' '))
			return 0;
	}
	return i == n;
}

static int line(struct tmux_async *c, unsigned char *p, size_t n)
{
	char *s = malloc(n + 1);
	if (!s)
		return TMUX_NOMEM;

	memcpy(s, p, n);
	s[n] = 0;

	unsigned long long guard[3] = {0};
	int begin = guard_line(p, n, "%begin", guard);
	int end = !begin && guard_line(p, n, "%end", guard);
	int error = !begin && !end && guard_line(p, n, "%error", guard);

	unsigned long long a = guard[0], b = guard[1], f = guard[2];
	if (c->block) {
		if ((end || error) && a == c->guard[0] && b == c->guard[1] &&
		    f == c->guard[2]) {
			c->block = 0;
			if (c->service) {
				c->service = 0;
			} else if (c->attach) {
				c->attach = 0;

				if (error) {
					free(s);
					return TMUX_COMMAND_ERROR;
				}

				state(c, TMUX_READY, TMUX_OK);
			} else if (c->active) {
				if (!c->active->done)
					c->active->done =
						error ? TMUX_COMMAND_ERROR : 1;
				c->active = NULL;
				c->draining = 0;
			} else if (c->draining)
				c->draining = 0;
		} else if (!c->service && c->active && !c->active->done) {
			struct request *r = c->active;
			if (n + 1 > c->opt.max_response_bytes - r->size) {
				free(s);
				return TMUX_LIMIT;
			}

			unsigned char *q = realloc(r->data, r->size + n + 1);
			if (!q) {
				free(s);
				return TMUX_NOMEM;
			}

			r->data = q;
			memcpy(q + r->size, p, n);
			r->size += n;
			q[r->size++] = 10;
		}
		free(s);

		return 0;
	}
	if (begin) {
		if ((c->attach && f != 0) ||
		    (!c->attach && f != 0 &&
		     ((!c->active && !c->draining) || f != 1))) {
			free(s);
			return TMUX_PROTOCOL;
		}

		c->block = 1;
		c->service = !c->attach && f == 0;
		c->guard[0] = a;
		c->guard[1] = b;
		c->guard[2] = f;

		free(s);

		return 0;
	}

	if (end || error) {
		free(s);
		return TMUX_PROTOCOL;
	}

	tmux_control_event_t e = {0};

	int r = tmux_control_event_decode(p, n, c->opt.max_event_bytes, &e);
	if (!r) {
		if (e.event.type == TMUX_EVENT_FORMAT_CHANGED) {
			for (struct subscription *sub = c->subs; sub;
			     sub = sub->next)
				if (!sub->removed && sub->name &&
				    !strcmp(sub->name, e.event.format.name)) {
					e.event.subscription = sub->id;
					sub->cb(c, &e.event, sub->arg);

					break;
				}
		} else if (e.event.type != TMUX_EVENT_EXIT ||
			   !c->exit_notified) {
			event(c, &e.event);
			if (e.event.type == TMUX_EVENT_EXIT)
				c->exit_notified = 1;
		}
		if (e.event.type == TMUX_EVENT_EXIT)
			terminal(c,
				 c->state == TMUX_CLOSING ? 0
							  : TMUX_DISCONNECTED);

		tmux_control_event_free(&e);
	}

	free(s);

	return r;
}

static int snapshot(struct tmux_async *c, struct pollfd *p)
{
	int n = 0;
	if (c->sock >= 0)
		p[n++] = (struct pollfd){
			c->sock,
			POLLIN |
				((c->state == TMUX_CONNECTING || c->frames)
					 ? POLLOUT
					 : 0),
			0};
	if (c->out >= 0)
		p[n++] = (struct pollfd){c->out, POLLIN, 0};
	if (c->in >= 0)
		p[n++] = (struct pollfd){
			c->in,
			((c->active && c->active->pos < c->active->len) ||
			 (c->state == TMUX_CLOSING && !c->closing_sent))
				? POLLOUT
				: 0,
			0};
	return n;
}

static int timeout(struct tmux_async *c, struct timespec *d)
{
	int has = 0;

	if (!c->terminal &&
	    (c->state == TMUX_CONNECTING || c->state == TMUX_IDENTIFYING ||
	     c->state == TMUX_ATTACHING || c->state == TMUX_CLOSING)) {
		*d = c->deadline;
		has = 1;
	}
	if (c->draining && (!has || cmp(c->drain_deadline, *d) < 0)) {
		*d = c->drain_deadline;
		has = 1;
	}
	for (struct request *r = c->requests; r; r = r->next)
		if (!r->done && (!has || cmp(r->deadline, *d) < 0)) {
			*d = r->deadline;
			has = 1;
		}
	for (struct request *r = c->requests; r; r = r->next)
		if (r->done) {
			*d = (struct timespec){0, 1};
			return 1;
		}
	if (c->state == TMUX_CLOSED && !c->notified) {
		*d = (struct timespec){0, 1};
		return 1;
	}
	if (c->terminal && !c->text_drained) {
		*d = (struct timespec){0, 1};
		return 1;
	}
	if (c->input_len && memchr(c->input, 10, c->input_len)) {
		*d = (struct timespec){0, 1};
		return 1;
	}
	return has;
}

static void refresh(struct tmux_async *c)
{
	if (c->opt.loop == TMUX_LOOP_EPOLL) {
		struct pollfd p[TMUX_MAX_POLLFDS];
		struct timespec d;

		int n = snapshot(c, p);
		if (tmux_epoll_update(&c->ep, p, n, timeout(c, &d) ? &d : NULL))
			finish(c, TMUX_IO);
	}
}

static int setup(struct tmux_async *c)
{
	int a[2], b[2];
	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0,
		       a))
		return TMUX_IO;
	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0,
		       b)) {
		close(a[0]);

		close(a[1]);

		return TMUX_IO;
	}
	c->in = a[0];
	c->out = b[0];
	fcntl(a[1], F_SETFL, 0);
	fcntl(b[1], F_SETFL, 0);
	int r = tmux_build_identify(0x32000, a[1], b[1], emit, c);
	close(a[1]);

	close(b[1]);

	if (r)
		return r;

	const char *args[] = {"attach-session", "-E", "-f",
			      "ignore-size",	"-t", c->session};

	r = tmux_build_command(6, args, emit, c);
	if (!r)
		c->attach = 1;

	return r;
}

static void select_active(struct tmux_async *c)
{
	if (c->state != TMUX_READY || c->active || c->draining)
		return;
	for (struct request *r = c->requests; r; r = r->next)
		if (!r->done) {
			c->active = r;
			break;
		}
}

static int drive(struct tmux_async *c, const struct pollfd *p, size_t n)
{
	if (c->dispatching)
		return TMUX_REENTRANT;

	c->dispatching = 1;

	short sock = 0, in = 0, out = 0;

	for (size_t i = 0; i < n; i++) {
		if (p[i].fd == c->sock)
			sock |= p[i].revents;
		if (p[i].fd == c->in)
			in |= p[i].revents;
		if (p[i].fd == c->out)
			out |= p[i].revents;
	}

	int err = 0;
	if (c->state == TMUX_CONNECTING &&
	    (sock & (POLLOUT | POLLERR | POLLHUP))) {
		err = tmux_connect_finish(c->sock);
		if (!err) {
			state(c, TMUX_IDENTIFYING, 0);
			if (c->state == TMUX_IDENTIFYING)
				err = setup(c);
		}
	}
	if (!err && c->frames && (sock & POLLOUT)) {
		while (c->frames) {
			struct frame *f = c->frames;
			ssize_t k = tmux_transport_write(
				c->sock, f->data + f->pos, f->len - f->pos,
				f->pos ? -1 : f->fd);
			if (k > 0) {
				f->pos += (size_t)k;
				if (f->pos == f->len) {
					c->frames = f->next;
					if (!c->frames)
						c->frame_tail = NULL;
					if (f->fd >= 0)
						close(f->fd);

					free(f);

					continue;
				}
			} else if (k < 0 && errno == EINTR)
				continue;
			else if (k < 0 &&
				 (errno == EAGAIN || errno == EWOULDBLOCK))
				break;
			else
				err = TMUX_IO;
			break;
		}
		if (!c->frames && c->state == TMUX_IDENTIFYING)
			state(c, TMUX_ATTACHING, 0);
	}
	if (!err && c->sock >= 0 && (sock & (POLLIN | POLLHUP | POLLERR))) {
		size_t binary_budget = c->opt.dispatch_budget;
		while (binary_budget) {
			struct tmux_imsg_header h;

			size_t target = sizeof h;

			if (c->imsg_len >= sizeof h) {
				memcpy(&h, c->imsg, sizeof h);

				err = tmux_frame_validate(&h);
				if (err)
					break;

				target = h.len;
			}
			if (c->imsg_len == target && c->imsg_len >= sizeof h) {
				if (h.type == MSG_EXIT ||
				    h.type == MSG_SHUTDOWN ||
				    h.type == MSG_DETACH ||
				    h.type == MSG_DETACHKILL) {
					c->exit_pending = 1;
					err = emit(c, MSG_EXITING, NULL, 0, -1);
				} else if (h.type == MSG_EXITED) {
					terminal(c,
						 c->state == TMUX_CLOSING
							 ? 0
							 : TMUX_DISCONNECTED);
				} else if (h.type == MSG_FLAGS &&
					   h.len ==
						   sizeof h +
							   sizeof(uint64_t)) {
					/* Server reports client flags after attachment. */
				} else if (h.type != MSG_READY) {
					err = TMUX_UNSUPPORTED;
				}
				c->imsg_len = 0;
				binary_budget--;

				if (err || c->state == TMUX_CLOSED ||
				    c->terminal)
					break;

				continue;
			}
			int fd = -1;

			ssize_t k = tmux_transport_read(
				c->sock, c->imsg + c->imsg_len,
				target - c->imsg_len, &fd);
			if (fd >= 0) {
				close(fd);

				err = TMUX_PROTOCOL;

				break;
			}

			if (k > 0) {
				c->imsg_len += (size_t)k;
				continue;
			}
			if (!k) {
				terminal(c,
					 c->state == TMUX_CLOSING
						 ? 0
						 : TMUX_DISCONNECTED);

				break;
			}
			if (errno == EINTR)
				continue;
			if (errno == EAGAIN || errno == EWOULDBLOCK)
				break;
			err = TMUX_IO;

			break;
		}
	}
	if (!err && !c->terminal && (in & (POLLERR | POLLHUP | POLLNVAL)))
		terminal(c, c->state == TMUX_CLOSING ? 0 : TMUX_DISCONNECTED);
	if (!err && c->out >= 0 &&
	    (!c->input_len || !memchr(c->input, 10, c->input_len)) &&
	    (c->terminal || (out & (POLLIN | POLLHUP | POLLERR)))) {
		unsigned char buf[8192];

		ssize_t k = read(c->out, buf, sizeof buf);
		if (k > 0) {
			size_t limit = c->opt.max_event_bytes >
					c->opt.max_response_bytes
				? c->opt.max_event_bytes
				: c->opt.max_response_bytes;
			limit = limit > SIZE_MAX - sizeof buf
				? SIZE_MAX
				: limit + sizeof buf;
			if (c->input_len > limit ||
			    (size_t)k > limit - c->input_len)
				err = TMUX_LIMIT;
			else {
				unsigned char *q = realloc(
					c->input, c->input_len + (size_t)k);
				if (!q)
					err = TMUX_NOMEM;
				else {
					c->input = q;
					memcpy(q + c->input_len, buf,
					       (size_t)k);
					c->input_len += (size_t)k;
				}
			}
		} else if (!k) {
			if (!c->terminal)
				terminal(c,
					 c->state == TMUX_CLOSING
						 ? 0
						 : TMUX_DISCONNECTED);

			c->text_drained = 1;
		} else if (errno == EAGAIN || errno == EWOULDBLOCK) {
			if (c->terminal)
				c->text_drained = 1;
		} else if (errno != EINTR)
			err = TMUX_IO;
	}
	size_t budget = c->opt.dispatch_budget;
	while (!err && budget--) {
		unsigned char *e = c->input_len
			? memchr(c->input, 10, c->input_len)
			: NULL;
		if (!e)
			break;

		size_t len = (size_t)(e - c->input);
		err = line(c, c->input, len);
		memmove(c->input, e + 1, c->input_len - len - 1);
		c->input_len -= len + 1;
	}
	if (!err && c->terminal && c->text_drained &&
	    (!c->input_len || !memchr(c->input, 10, c->input_len))) {
		if (c->input_len)
			err = TMUX_PROTOCOL;
		else {
			if (c->exit_pending && !c->exit_notified) {
				tmux_event_t e = {.type = TMUX_EVENT_EXIT};
				event(c, &e);
				c->exit_notified = 1;
			}

			finish(c, c->close_status);
		}
	}
	if (!err && c->state != TMUX_CLOSED && !c->terminal) {
		if ((c->state == TMUX_CONNECTING ||
		     c->state == TMUX_IDENTIFYING ||
		     c->state == TMUX_ATTACHING || c->state == TMUX_CLOSING) &&
		    expired(c->deadline))
			err = TMUX_TIMEOUT;
		if (c->draining && expired(c->drain_deadline))
			err = TMUX_TIMEOUT;
		for (struct request *r = c->requests; r; r = r->next)
			if (!r->done && expired(r->deadline)) {
				r->done = TMUX_TIMEOUT;
				if (r == c->active && r->pos == r->len) {
					c->active = NULL;
					c->draining = 1;
					tmux_make_deadline(
						c->opt.drain_timeout_ms,
						&c->drain_deadline);
				} else if (r == c->active && r->pos) {
					finish(c, TMUX_DISCONNECTED);
				} else if (r == c->active)
					c->active = NULL;
			}
	}
	select_active(c);
	if (!err && c->in >= 0 && (in & POLLOUT)) {
		if (c->active && c->active->pos < c->active->len) {
			struct request *r = c->active;
			ssize_t k = send(c->in, r->wire + r->pos,
					 r->len - r->pos, MSG_NOSIGNAL);
			if (k > 0)
				r->pos += (size_t)k;
			else if (k < 0 && errno != EINTR && errno != EAGAIN &&
				 errno != EWOULDBLOCK)
				err = TMUX_IO;
		} else if (c->state == TMUX_CLOSING && !c->closing_sent) {
			ssize_t k = send(c->in, "\n", 1, MSG_NOSIGNAL);
			if (k == 1)
				c->closing_sent = 1;
			else if (k < 0 && errno != EINTR && errno != EAGAIN &&
				 errno != EWOULDBLOCK)
				err = TMUX_IO;
		}
	}
	if (err) {
		finish(c, err);
	}

	callbacks(c);

	struct subscription **sp = &c->subs;
	while (*sp) {
		struct subscription *sub = *sp;
		if (sub->removed && !sub->pending) {
			*sp = sub->next;
			free(sub->name);
			free(sub);
		} else
			sp = &sub->next;
	}

	select_active(c);
	c->dispatching = 0;
	refresh(c);

	return 0;
}

tmux_async_t *tmux_async_connect(const tmux_async_options_t *o)
{
	int r = TMUX_INVALID;

	if (!o || !o->session || !*o->session || o->timeout_ms < 0 ||
	    o->close_timeout_ms < 0 || o->drain_timeout_ms < 0 ||
	    (o->loop != TMUX_LOOP_EXTERNAL && o->loop != TMUX_LOOP_EPOLL))
		goto fail;

	struct tmux_async *c = calloc(1, sizeof *c);
	if (!c) {
		r = TMUX_NOMEM;
		goto fail;
	}

	c->sock = c->in = c->out = -1;
	c->ep.epoll_fd = c->ep.timer_fd = -1;
	c->opt = *o;
	c->opt.max_requests = o->max_requests ? o->max_requests : 128;
	c->opt.max_queue_bytes =
		o->max_queue_bytes ? o->max_queue_bytes : 1048576;
	c->opt.max_response_bytes =
		o->max_response_bytes ? o->max_response_bytes : 1048576;
	c->opt.max_event_bytes =
		o->max_event_bytes ? o->max_event_bytes : 1048576;
	c->opt.dispatch_budget = o->dispatch_budget ? o->dispatch_budget : 128;
	c->session = strdup(o->session);
	char *path = tmux_socket_path(o->socket_path);
	if (!c->session || !path) {
		r = !c->session		  ? TMUX_NOMEM
			: errno == EINVAL ? TMUX_INVALID
			: errno == ENOMEM ? TMUX_NOMEM
					  : TMUX_IO;
		free(path);

		goto bad;
	}
	r = tmux_make_deadline(o->timeout_ms, &c->deadline);
	if (!r)
		r = tmux_connect_start(path, &c->sock);

	free(path);

	if (r)
		goto bad;
	if (o->loop == TMUX_LOOP_EPOLL && (r = tmux_epoll_open(&c->ep)))
		goto bad;

	c->state = TMUX_CONNECTING;

	refresh(c);
	if (c->state == TMUX_CLOSED) {
		r = c->close_status;
		goto bad;
	}

	return c;

bad:
	tmux_async_free(c);

fail:
	tmux_set_last_error(r);
	return NULL;
}

tmux_state_t tmux_async_state(const tmux_async_t *c)
{
	return c ? c->state : TMUX_CLOSED;
}

bool tmux_async_closed(const tmux_async_t *c)
{
	return !c || (c->state == TMUX_CLOSED && c->notified);
}

void tmux_async_free(tmux_async_t *c)
{
	if (!c || c->dispatching)
		return;

	dropfds(c);

	tmux_epoll_close(&c->ep);
	while (c->frames) {
		struct frame *f = c->frames;

		c->frames = f->next;
		if (f->fd >= 0)
			close(f->fd);

		free(f);
	}
	while (c->requests) {
		struct request *r = c->requests;
		c->requests = r->next;
		free_request(r);
	}
	while (c->subs) {
		struct subscription *s = c->subs;
		c->subs = s->next;
		free(s->name);
		free(s);
	}

	free(c->session);
	free(c->input);
	free(c);
}

void tmux_async_close(tmux_async_t *c)
{
	if (!c || c->state >= TMUX_CLOSING)
		return;
	if (c->state != TMUX_READY) {
		finish(c, 0);
		refresh(c);

		return;
	}
	if (c->active && c->active->pos && c->active->pos < c->active->len) {
		finish(c, TMUX_DISCONNECTED);
		refresh(c);

		return;
	}

	c->state = TMUX_CLOSING;

	tmux_make_deadline(c->opt.close_timeout_ms, &c->deadline);
	for (struct request *r = c->requests; r; r = r->next)
		if (!r->done)
			r->done = TMUX_DISCONNECTED;
	c->active = NULL;
	refresh(c);
}

static char *quote(int argc, const char *const *argv, size_t *len, int *error,
		   size_t limit)
{
	if (argc < 1 || argc > 1000 || !argv) {
		*error = TMUX_INVALID;
		return NULL;
	}
	size_t n = 1;
	for (int i = 0; i < argc; i++) {
		if (!argv[i]) {
			*error = TMUX_INVALID;
			return NULL;
		}
		if (n > limit || limit - n < (size_t)(2 + (i != 0))) {
			*error = TMUX_QUEUE_FULL;
			return NULL;
		}
		n += 2 + (i != 0);
		for (const unsigned char *q = (const unsigned char *)argv[i];
		     *q; q++) {
			if (*q == '\n' || *q == '\r') {
				*error = TMUX_INVALID;
				return NULL;
			}
			size_t add = 1 + (*q == '\\' || *q == '"' || *q == '$');
			if (add > limit - n) {
				*error = TMUX_QUEUE_FULL;
				return NULL;
			}
			n += add;
		}
	}
	if (n == SIZE_MAX) {
		*error = TMUX_LIMIT;
		return NULL;
	}
	char *p = malloc(n + 1);
	if (!p) {
		*error = TMUX_NOMEM;
		return NULL;
	}
	size_t j = 0;

	for (int i = 0; i < argc; i++) {
		if (i)
			p[j++] = ' ';

		p[j++] = '"';

		for (const unsigned char *s = (const unsigned char *)argv[i];
		     *s; s++) {
			if (*s == '\\' || *s == '"' || *s == '$')
				p[j++] = '\\';

			p[j++] = (char)*s;
		}

		p[j++] = '"';
	}

	p[j++] = '\n';
	p[j] = 0;
	*len = j;

	return p;
}

tmux_request_t tmux_async_submit(tmux_async_t *c, int argc,
				 const char *const *argv, int ms,
				 tmux_result_cb cb, void *arg)
{
	int err = TMUX_INVALID;

	if (!c || !cb || ms < 0)
		goto fail;
	if (c->state != TMUX_READY) {
		err = TMUX_BAD_STATE;
		goto fail;
	}

	size_t len;

	if (c->count >= c->opt.max_requests) {
		err = TMUX_QUEUE_FULL;
		goto fail;
	}

	char *wire = quote(argc, argv, &len, &err,
			   c->opt.max_queue_bytes - c->queued);
	if (!wire)
		goto fail;
	if (c->count >= c->opt.max_requests ||
	    len > c->opt.max_queue_bytes - c->queued) {
		free(wire);

		err = TMUX_QUEUE_FULL;

		goto fail;
	}

	struct request *r = calloc(1, sizeof *r);
	if (!r) {
		free(wire);

		err = TMUX_NOMEM;

		goto fail;
	}

	r->wire = wire;
	r->len = len;
	r->cb = cb;
	r->arg = arg;

	r->id = ++c->serial;
	if (!r->id)
		r->id = ++c->serial;

	tmux_make_deadline(ms, &r->deadline);
	if (c->tail)
		c->tail->next = r;
	else
		c->requests = r;

	c->tail = r;
	c->count++;
	c->queued += len;
	select_active(c);
	refresh(c);

	return r->id;

fail:
	tmux_set_last_error(err);

	return 0;
}

int tmux_async_cancel(tmux_async_t *c, tmux_request_t id)
{
	if (!c || !id)
		return TMUX_INVALID;
	for (struct request *r = c->requests; r; r = r->next)
		if (r->id == id && !r->done) {
			r->done = TMUX_CANCELLED;
			if (r == c->active) {
				if (r->pos == r->len) {
					c->active = NULL;
					c->draining = 1;
					tmux_make_deadline(
						c->opt.drain_timeout_ms,
						&c->drain_deadline);
				} else if (r->pos)
					finish(c, TMUX_DISCONNECTED);
				else
					c->active = NULL;
			}
			refresh(c);

			return 0;
		}
	return TMUX_NOT_FOUND;
}

tmux_subscription_t tmux_subscribe_filtered(tmux_async_t *c,
					    const tmux_event_filter_t *f,
					    tmux_event_cb cb, void *arg)
{
	if (!c || !f || !f->mask || !cb || c->state >= TMUX_CLOSING) {
		tmux_set_last_error(TMUX_INVALID);
		return 0;
	}

	struct subscription *s = calloc(1, sizeof *s);
	if (!s) {
		tmux_set_last_error(TMUX_NOMEM);
		return 0;
	}

	s->id = ++c->serial;
	if (!s->id)
		s->id = ++c->serial;

	s->filter = *f;
	s->cb = cb;
	s->arg = arg;
	s->next = c->subs;
	c->subs = s;

	return s->id;
}

tmux_subscription_t tmux_subscribe(tmux_async_t *c, tmux_event_mask_t mask,
				   tmux_event_cb cb, void *arg)
{
	tmux_event_filter_t f = {.mask = mask};
	return tmux_subscribe_filtered(c, &f, cb, arg);
}

int tmux_unsubscribe(tmux_async_t *c, tmux_subscription_t id)
{
	if (!c || !id)
		return TMUX_INVALID;
	for (struct subscription **p = &c->subs; *p; p = &(*p)->next) {
		struct subscription *s = *p;
		if (s->id == id && !s->name && !s->removed) {
			if (c->dispatching)
				s->removed = 1;
			else {
				*p = s->next;
				free(s);
			}

			return 0;
		}
	}

	return TMUX_NOT_FOUND;
}

int tmux_pollfds(tmux_async_t *c, struct pollfd *out, size_t cap)
{
	if (!c || (!out && cap))
		return TMUX_INVALID;
	if (c->opt.loop != TMUX_LOOP_EXTERNAL)
		return TMUX_WRONG_LOOP;
	struct pollfd p[TMUX_MAX_POLLFDS];
	int n = snapshot(c, p);
	if (cap >= (size_t)n && out)
		memcpy(out, p, (size_t)n * sizeof *p);

	return n;
}

int tmux_next_timeout(tmux_async_t *c)
{
	if (!c)
		return TMUX_INVALID;
	if (c->opt.loop != TMUX_LOOP_EXTERNAL)
		return TMUX_WRONG_LOOP;

	struct timespec d, n;
	if (!timeout(c, &d))
		return -1;
	clock_gettime(CLOCK_MONOTONIC, &n);
	long long sec = d.tv_sec - n.tv_sec;

	long ns = d.tv_nsec - n.tv_nsec;
	if (ns < 0) {
		sec--;
		ns += 1000000000L;
	}

	if (sec < 0)
		return 0;
	if (sec > INT_MAX / 1000)
		return INT_MAX;
	long long ms = sec * 1000LL + (ns + 999999) / 1000000;
	if (ms < 0)
		return 0;
	return ms > INT_MAX ? INT_MAX : (int)ms;
}

int tmux_dispatch(tmux_async_t *c, const struct pollfd *p, size_t n)
{
	if (!c || (!p && n))
		return TMUX_INVALID;
	if (c->opt.loop != TMUX_LOOP_EXTERNAL)
		return TMUX_WRONG_LOOP;

	return drive(c, p, n);
}

int tmux_async_fd(const tmux_async_t *c)
{
	if (!c)
		return TMUX_INVALID;
	if (c->opt.loop != TMUX_LOOP_EPOLL)
		return TMUX_WRONG_LOOP;

	return tmux_epoll_fd(&c->ep);
}

int tmux_async_dispatch(tmux_async_t *c)
{
	if (!c)
		return TMUX_INVALID;
	if (c->opt.loop != TMUX_LOOP_EPOLL)
		return TMUX_WRONG_LOOP;
	if (c->dispatching)
		return TMUX_REENTRANT;
	struct pollfd p[TMUX_MAX_POLLFDS];
	int n = tmux_epoll_collect(&c->ep, p, TMUX_MAX_POLLFDS);
	return n < 0 ? n : drive(c, p, (size_t)n);
}

struct fmtop {
	struct subscription *sub;
	tmux_event_cb cb;
	void *arg;
	int remove;
};

static void fmtresult(tmux_async_t *c, const tmux_result_t *r, void *v)
{
	struct fmtop *op = v;

	tmux_event_t e = {0};

	e.subscription = op->sub->id;
	e.status = r->status;

	e.type = r->status ? TMUX_EVENT_FORMAT_ERROR
			   : (op->remove ? TMUX_EVENT_FORMAT_REMOVED
					 : TMUX_EVENT_FORMAT_READY);

	e.format.name = op->sub->name;
	if (op->cb)
		op->cb(c, &e, op->arg);
	else if (r->status)
		event(c, &e);
	if (r->status && !op->remove)
		op->sub->removed = 1;

	op->sub->pending--;
	free(op);
}

tmux_subscription_t tmux_format_subscribe(tmux_async_t *c,
					  const tmux_format_options_t *o,
					  tmux_event_cb cb, void *arg)
{
	if (!c || !o || !o->name || !*o->name || !o->format || !cb ||
	    o->target > TMUX_FORMAT_ALL_PANES || o->target < 0) {
		tmux_set_last_error(TMUX_INVALID);
		return 0;
	}
	for (const char *p = o->name; *p; p++)
		if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
		      (*p >= '0' && *p <= '9') || *p == '_' || *p == '-')) {
			tmux_set_last_error(TMUX_INVALID);
			return 0;
		}
	for (struct subscription *s = c->subs; s; s = s->next)
		if (s->name && !s->removed && !strcmp(s->name, o->name)) {
			tmux_set_last_error(TMUX_INVALID);
			return 0;
		}

	char target[32];

	switch (o->target) {
	case TMUX_FORMAT_SESSION:
		target[0] = 0;

		break;
	case TMUX_FORMAT_ACTIVE_WINDOW:
		target[0] = 0;

		break;
	case TMUX_FORMAT_ACTIVE_PANE:
		target[0] = 0;

		break;
	case TMUX_FORMAT_WINDOW:
		snprintf(target, sizeof target, "@%u", o->id);

		break;
	case TMUX_FORMAT_PANE:
		snprintf(target, sizeof target, "%%%u", o->id);

		break;
	case TMUX_FORMAT_ALL_WINDOWS:
		snprintf(target, sizeof target, "@*");

		break;
	case TMUX_FORMAT_ALL_PANES:
		snprintf(target, sizeof target, "%%*");

		break;
	default:
		return 0;
	}

	size_t avail = c->opt.max_queue_bytes - c->queued;
	size_t name_len =
		strnlen(o->name, avail == SIZE_MAX ? avail : avail + 1);
	size_t format_len =
		strnlen(o->format, avail == SIZE_MAX ? avail : avail + 1);
	size_t target_len = strlen(target);
	if (name_len > avail || format_len > avail - name_len ||
	    target_len > avail - name_len - format_len ||
	    avail - name_len - format_len - target_len < 2) {
		tmux_set_last_error(TMUX_QUEUE_FULL);
		return 0;
	}
	char *spec = NULL;
	if (asprintf(&spec, "%s:%s:%s", o->name, target, o->format) < 0) {
		tmux_set_last_error(TMUX_NOMEM);
		return 0;
	}

	struct subscription *s = calloc(1, sizeof *s);

	struct fmtop *op = calloc(1, sizeof *op);
	if (!s || !op || !(s->name = strdup(o->name))) {
		free(spec);

		free(op);

		free(s);

		tmux_set_last_error(TMUX_NOMEM);

		return 0;
	}

	s->id = ++c->serial;
	s->cb = cb;
	s->arg = arg;
	op->sub = s;
	op->cb = cb;
	op->arg = arg;

	const char *argv[] = {"refresh-client", "-B", spec};
	tmux_request_t id = tmux_async_submit(c, 3, argv, 0, fmtresult, op);

	free(spec);

	if (!id) {
		free(s->name);
		free(s);

		free(op);

		return 0;
	}

	s->pending++;
	s->next = c->subs;
	c->subs = s;

	return s->id;
}

int tmux_format_unsubscribe_ex(tmux_async_t *c, tmux_subscription_t token,
			       tmux_event_cb cb, void *arg)
{
	if (!c || !token)
		return TMUX_INVALID;

	struct subscription *s = c->subs;
	while (s && (s->id != token || !s->name || s->removed))
		s = s->next;
	if (!s)
		return TMUX_NOT_FOUND;

	struct fmtop *op = calloc(1, sizeof *op);
	if (!op)
		return TMUX_NOMEM;

	op->sub = s;
	op->cb = cb;
	op->arg = arg;
	op->remove = 1;

	const char *argv[] = {"refresh-client", "-B", s->name};
	if (!tmux_async_submit(c, 3, argv, 0, fmtresult, op)) {
		int e = tmux_last_error();

		free(op);

		return e;
	}

	s->pending++;
	s->removed = 1;

	return 0;
}

int tmux_format_unsubscribe(tmux_async_t *c, tmux_subscription_t id)
{
	return tmux_format_unsubscribe_ex(c, id, NULL, NULL);
}
