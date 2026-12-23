#ifndef LIBTMUX_CONTROL_EVENT_H
#define LIBTMUX_CONTROL_EVENT_H
#include <tmux.h>

#include <stddef.h>

/* Input excludes newline. max_len bounds input and both allocations. On success,
 * event pointers remain valid until free; malformed lines become UNKNOWN.
 * Initialize output with {0}, and free it before reusing it. */
typedef struct {
	tmux_event_t event;
	unsigned char *raw_storage;
	char *fields_storage;
} tmux_control_event_t;

int tmux_control_event_decode(const unsigned char *line, size_t len,
			      size_t max_len, tmux_control_event_t *out);
void tmux_control_event_free(tmux_control_event_t *out);
#endif
