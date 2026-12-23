#ifndef LIBTMUX_PUBLIC_TMUX_H
#define LIBTMUX_PUBLIC_TMUX_H

/* Proposed Linux C17 interface. No tmux server or imsg headers required.
 * One owner thread per handle. Separate handles may run concurrently.
 * Strings are NUL-terminated. Byte spans may contain NUL; NULL is valid
 * for empty spans. Zero-initialize options; unused fields must be zero.
 * All timeouts are milliseconds on CLOCK_MONOTONIC. Input 0 selects a
 * finite library default; negative input is invalid. No automatic replay.
 */
#include <poll.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__GNUC__) || defined(__clang__)
#define TMUX_API __attribute__((visibility("default")))
#else
#define TMUX_API
#endif

typedef struct tmux_client tmux_client_t;
typedef struct tmux_async tmux_async_t;
typedef uint64_t tmux_request_t;
typedef uint64_t tmux_subscription_t;
typedef uint64_t tmux_event_mask_t;

typedef enum {
	TMUX_OK = 0,
	TMUX_INVALID = -1,
	TMUX_NOMEM = -2,
	TMUX_IO = -3,
	TMUX_TIMEOUT = -4,
	TMUX_PROTOCOL = -5,
	TMUX_VERSION_MISMATCH = -6,
	TMUX_CANCELLED = -7,
	TMUX_DISCONNECTED = -8,
	TMUX_COMMAND_ERROR = -9,
	TMUX_QUEUE_FULL = -10,
	TMUX_LIMIT = -11,
	TMUX_BAD_STATE = -12,
	TMUX_WRONG_LOOP = -13,
	TMUX_NOT_FOUND = -14,
	TMUX_REENTRANT = -15,
	TMUX_UNSUPPORTED = -16,
	TMUX_PEER_MISMATCH = -17
} tmux_status_t;

/* Static string. last_error is thread-local, set on NULL/zero handle or
 * token returns. Read immediately. Other fallible calls return status
 * directly unless explicitly documented otherwise. */
TMUX_API const char *tmux_strerror(int status);
TMUX_API int tmux_last_error(void);

typedef struct {
	const unsigned char *data;
	size_t size;
} tmux_bytes_t;

/* Synchronous API. open copies options and resolves the socket path.
 * NULL options or NULL socket_path use TMUX, then the default socket.
 * Each command connects independently. No persistent server attachment.
 * argc >= 1, argv[0] is the command name; no NULL arguments. */
typedef struct {
	const char *socket_path;
	int timeout_ms;
	size_t max_response_bytes; /* combined stdout and stderr, 0 = default */
} tmux_options_t;

typedef struct {
	tmux_bytes_t out;
	tmux_bytes_t err;
	int exit_code;
	bool has_exit_code;
} tmux_sync_result_t;

typedef enum {
	TMUX_HORIZONTAL,
	TMUX_VERTICAL
} tmux_split_direction_t;

TMUX_API tmux_client_t *tmux_open(const tmux_options_t *options);
TMUX_API void tmux_close(tmux_client_t *client);

/* Use a fresh zeroed result. Free after success or failure before reuse.
 * Free resets fields and accepts NULL. A nonzero remote exit code is a
 * completed exchange (TMUX_OK); inspect has_exit_code and exit_code. */
TMUX_API void tmux_sync_result_free(tmux_sync_result_t *result);
TMUX_API int tmux_exec(tmux_client_t *client, int argc, const char *const *argv,
		       tmux_sync_result_t *result);
TMUX_API int tmux_list_sessions(tmux_client_t *client, const char *format,
				tmux_sync_result_t *result);
TMUX_API int tmux_list_windows(tmux_client_t *client, const char *session,
			       const char *format, tmux_sync_result_t *result);
TMUX_API int tmux_list_panes(tmux_client_t *client, const char *window,
			     const char *format, tmux_sync_result_t *result);
/* List format NULL selects an explicit -F including the object's ID.
 * Targets are required; prefer exact $session, @window and %pane IDs.
 * HORIZONTAL = -h, VERTICAL = -v. send_keys is literal, without Enter. */
TMUX_API int tmux_split_window(tmux_client_t *client, const char *pane,
			       tmux_split_direction_t direction,
			       tmux_sync_result_t *result);
TMUX_API int tmux_send_keys(tmux_client_t *client, const char *pane,
			    const char *text, tmux_sync_result_t *result);

/* Persistent Control Mode. The chosen loop cannot change during use. */
typedef enum {
	TMUX_LOOP_EXTERNAL = 0,
	TMUX_LOOP_EPOLL = 1
} tmux_loop_t;

typedef enum {
	TMUX_CONNECTING,
	TMUX_IDENTIFYING,
	TMUX_ATTACHING,
	TMUX_READY,
	TMUX_CLOSING,
	TMUX_CLOSED
} tmux_state_t;

typedef void (*tmux_state_cb)(tmux_async_t *, int state, int status, void *);

typedef struct {
	const char *socket_path;
	const char *session; /* required existing session */
	tmux_loop_t loop;
	int timeout_ms; /* connect through ready */
	tmux_state_cb on_state;
	void *userdata;
	int close_timeout_ms;
	int drain_timeout_ms;
	size_t max_requests;
	size_t max_queue_bytes;
	size_t max_response_bytes;
	size_t max_event_bytes;
	size_t dispatch_budget; /* messages per dispatch; zero limits = finite defaults */
} tmux_async_options_t;

/* Copies options and strings, borrows userdata. Callbacks run only in
 * dispatch. READY follows successful attach. CLOSED is the last callback.
 * Connect returns NULL on immediate failure; deferred errors go to on_state.
 * Continue pumping after idempotent close until closed. Accepted requests
 * complete before CLOSED. Forced free outside dispatch abandons outstanding
 * callbacks and releases all resources immediately. Never free in callbacks. */
TMUX_API tmux_async_t *tmux_async_connect(const tmux_async_options_t *options);
TMUX_API tmux_state_t tmux_async_state(const tmux_async_t *client);
TMUX_API bool tmux_async_closed(const tmux_async_t *client);
TMUX_API void tmux_async_close(tmux_async_t *client);
TMUX_API void tmux_async_free(tmux_async_t *client);

typedef struct {
	tmux_request_t id;
	int status; /* TMUX_COMMAND_ERROR for %error; no synthetic exit code */
	const unsigned char *data; /* command block only, no guard lines */
	size_t size;
} tmux_result_t;

typedef void (*tmux_result_cb)(tmux_async_t *, const tmux_result_t *, void *);

/* Submit in READY. Copies argc/argv on acceptance; rejects unrepresentable
 * arguments. Nonzero ID means one deferred completion, including timeout
 * or disconnect, except forced free. The deadline includes queue time.
 * Cancellation ends local waiting, not necessarily execution on the server.
 * Unknown/completed IDs return TMUX_NOT_FOUND. Callback payloads and their
 * nested pointers are borrowed for the duration of that callback only. */
TMUX_API tmux_request_t tmux_async_submit(tmux_async_t *client, int argc,
					  const char *const *argv,
					  int timeout_ms,
					  tmux_result_cb callback,
					  void *userdata);
TMUX_API int tmux_async_cancel(tmux_async_t *client, tmux_request_t id);

typedef enum {
	TMUX_EVENT_WINDOW_ADD = 1u << 0,
	TMUX_EVENT_WINDOW_CLOSE = 1u << 1,
	TMUX_EVENT_WINDOW_RENAMED = 1u << 2,
	TMUX_EVENT_LAYOUT_CHANGE = 1u << 3,
	TMUX_EVENT_WINDOW_PANE_CHANGED = 1u << 4,
	TMUX_EVENT_SESSION_CHANGED = 1u << 5,
	TMUX_EVENT_SESSIONS_CHANGED = 1u << 6,
	TMUX_EVENT_OUTPUT = 1u << 7,
	TMUX_EVENT_EXTENDED_OUTPUT = 1u << 8,
	TMUX_EVENT_EXIT = 1u << 9,
	TMUX_EVENT_UNKNOWN = 1u << 10,
	TMUX_EVENT_FORMAT_READY = 1u << 11,
	TMUX_EVENT_FORMAT_CHANGED = 1u << 12,
	TMUX_EVENT_FORMAT_ERROR = 1u << 13,
	TMUX_EVENT_FORMAT_REMOVED = 1u << 14
} tmux_event_type_t;

/* IDs omit their prefix. Zero is a valid ID. Fields with has_* false
 * carry no ID. raw preserves the notification without its line terminator.
 * Successful rename and format change always have a non-NULL name/value. */
typedef struct {
	tmux_event_type_t type;
	int status;
	tmux_subscription_t subscription;
	tmux_bytes_t raw;
	bool has_session, has_window, has_pane;

	struct {
		unsigned id;
		const char *name;
	} session;

	struct {
		unsigned id;
		const char *name;
	} window;

	struct {
		unsigned id;
	} pane;

	struct {
		const char *layout, *visible_layout, *flags;
	} layout;

	struct {
		unsigned pane_id;
		const unsigned char *data;
		size_t size;
		uint64_t age_ms; /* extended output only */
	} output;

	struct {
		const char *name, *value;
	} format;

	const char *reason; /* optional exit reason or diagnostic */
} tmux_event_t;

typedef void (*tmux_event_cb)(tmux_async_t *, const tmux_event_t *, void *);

typedef struct {
	tmux_event_mask_t mask;
	bool match_session, match_window, match_pane;
	unsigned session_id, window_id, pane_id;
} tmux_event_filter_t;

/* Local subscriptions may precede READY. Filters are copied; all enabled
 * IDs must be present and equal. Tokens are nonzero and client-local.
 * Submit, unsubscribe (including self) and close are callback-safe.
 * No new invocation of an unsubscribed handler may begin. */
TMUX_API tmux_subscription_t tmux_subscribe(tmux_async_t *client,
					    tmux_event_mask_t mask,
					    tmux_event_cb callback,
					    void *userdata);
TMUX_API tmux_subscription_t
tmux_subscribe_filtered(tmux_async_t *client, const tmux_event_filter_t *filter,
			tmux_event_cb callback, void *userdata);
TMUX_API int tmux_unsubscribe(tmux_async_t *client, tmux_subscription_t token);

typedef enum {
	TMUX_FORMAT_SESSION,
	TMUX_FORMAT_ACTIVE_WINDOW,
	TMUX_FORMAT_ACTIVE_PANE,
	TMUX_FORMAT_WINDOW,
	TMUX_FORMAT_PANE,
	TMUX_FORMAT_ALL_WINDOWS,
	TMUX_FORMAT_ALL_PANES
} tmux_format_target_t;

typedef struct {
	const char *name; /* unique live name per client */
	tmux_format_target_t target;
	unsigned id; /* WINDOW or PANE only */
	const char *format;
} tmux_format_options_t;

/* READY only. Copy strings. Active targets use the current session's
 * format context. Server acknowledgements deliver FORMAT_READY or
 * FORMAT_ERROR. Zero token = immediate rejection. Removal immediately
 * silences the original handler on acceptance. Use _ex for a distinct
 * one-shot confirmation (FORMAT_REMOVED or FORMAT_ERROR); otherwise
 * asynchronous removal errors go to local FORMAT_ERROR subscribers. */
TMUX_API tmux_subscription_t tmux_format_subscribe(
	tmux_async_t *client, const tmux_format_options_t *options,
	tmux_event_cb callback, void *userdata);
TMUX_API int tmux_format_unsubscribe(tmux_async_t *client,
				     tmux_subscription_t token);
TMUX_API int tmux_format_unsubscribe_ex(tmux_async_t *client,
					tmux_subscription_t token,
					tmux_event_cb completion,
					void *userdata);

/* External loop. Borrowed FDs, fresh snapshot after each mutation or dispatch.
 * Returns required count; no partial writes if cap is too small. NULL/0 queries
 * capacity. Timeout: -1 infinite, 0 ready, positive ms rounded up. On timeout
 * dispatch the snapshot with zero revents. Never dispatch recursively. */
#define TMUX_MAX_POLLFDS 16
TMUX_API int tmux_pollfds(tmux_async_t *client, struct pollfd *out, size_t cap);
TMUX_API int tmux_next_timeout(tmux_async_t *client);
TMUX_API int tmux_dispatch(tmux_async_t *client, const struct pollfd *fds,
			   size_t n);

/* EPOLL mode. Register once for level-triggered EPOLLIN. The borrowed inner
 * epoll FD remains stable until free. Never read or close it. Both dispatch
 * variants return TMUX_OK or a negative error; wrong mode = TMUX_WRONG_LOOP.
 * EPOLL mode manages its own timerfd, including pending userspace work. */
TMUX_API int tmux_async_fd(const tmux_async_t *client);
TMUX_API int tmux_async_dispatch(tmux_async_t *client);

#undef TMUX_API
#ifdef __cplusplus
}
#endif
#endif
