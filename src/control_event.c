#include <control_event.h>

#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static char *token(char **remaining)
{
	char *start = *remaining;

	char *end;

	if (!start || !*start)
		return NULL;
	end = strchr(start, ' ');
	if (end) {
		*end = '\0';
		*remaining = end + 1;
	} else {
		*remaining = NULL;
	}
	return start;
}

static int number(const char *text, char prefix, uint64_t max, uint64_t *value)
{
	uint64_t result = 0;

	if (!text || (prefix && *text++ != prefix) || !*text)
		return 0;
	for (; *text; text++) {
		unsigned digit;

		if (*text < '0' || *text > '9')
			return 0;

		digit = (unsigned)(*text - '0');
		if (result > (max - digit) / 10)
			return 0;

		result = result * 10 + digit;
	}

	*value = result;

	return 1;
}

static int id(char *text, char prefix, unsigned *out)
{
	uint64_t value;

	if (!number(text, prefix, UINT_MAX, &value))
		return 0;
	*out = (unsigned)value;

	return 1;
}

static int output_data(char *text, tmux_event_t *event)
{
	unsigned char *src = (unsigned char *)text;
	unsigned char *dst = (unsigned char *)text;

	while (*src) {
		if (*src == '\\') {
			unsigned value;

			if (!src[1] || !src[2] || !src[3] || src[1] < '0' ||
			    src[1] > '7' || src[2] < '0' || src[2] > '7' ||
			    src[3] < '0' || src[3] > '7')
				return 0;

			value = (unsigned)(src[1] - '0') * 64 +
				(unsigned)(src[2] - '0') * 8 +
				(unsigned)(src[3] - '0');
			if (value > 255)
				return 0;

			*dst++ = (unsigned char)value;
			src += 4;
		} else {
			*dst++ = *src++;
		}
	}

	event->output.data = (unsigned char *)text;
	event->output.size = (size_t)(dst - (unsigned char *)text);

	return 1;
}

void tmux_control_event_free(tmux_control_event_t *out)
{
	if (!out)
		return;

	free(out->raw_storage);
	free(out->fields_storage);
	memset(out, 0, sizeof(*out));
}

int tmux_control_event_decode(const unsigned char *line, size_t len,
			      size_t max_len, tmux_control_event_t *out)
{
	tmux_event_t *event;

	char *remaining, *kind;

	uint64_t value;

	if (!out || (!line && len))
		return TMUX_INVALID;

	memset(out, 0, sizeof(*out));
	if (len > max_len || len == SIZE_MAX)
		return TMUX_LIMIT;
	out->raw_storage = malloc(len + 1);

	out->fields_storage = malloc(len + 1);
	if (!out->raw_storage || !out->fields_storage) {
		tmux_control_event_free(out);
		return TMUX_NOMEM;
	}
	if (len) {
		memcpy(out->raw_storage, line, len);
		memcpy(out->fields_storage, line, len);
	}

	out->raw_storage[len] = 0;
	out->fields_storage[len] = 0;
	event = &out->event;
	event->raw.data = out->raw_storage;
	event->raw.size = len;
	event->type = TMUX_EVENT_UNKNOWN;

	if (memchr(out->fields_storage, '\0', len) ||
	    memchr(out->fields_storage, '\n', len) ||
	    memchr(out->fields_storage, '\r', len))
		return TMUX_OK;

	remaining = out->fields_storage;

	kind = token(&remaining);
	if (!kind)
		return TMUX_OK;
	if (!strcmp(kind, "%sessions-changed")) {
		if (!remaining)
			event->type = TMUX_EVENT_SESSIONS_CHANGED;
	} else if (!strcmp(kind, "%exit")) {
		event->type = TMUX_EVENT_EXIT;
		event->reason = remaining;
	} else if (!strcmp(kind, "%window-add") ||
		   !strcmp(kind, "%unlinked-window-add") ||
		   !strcmp(kind, "%window-close") ||
		   !strcmp(kind, "%unlinked-window-close") ||
		   !strcmp(kind, "%window-renamed") ||
		   !strcmp(kind, "%unlinked-window-renamed")) {
		int rename = strstr(kind, "renamed") != NULL;
		char *window_id = token(&remaining);

		if (!id(window_id, '@', &event->window.id) ||
		    (rename ? !remaining : remaining != NULL))
			goto unknown;
		event->has_window = true;
		if (rename) {
			event->window.name = remaining;
			event->type = TMUX_EVENT_WINDOW_RENAMED;
		} else if (strstr(kind, "add")) {
			event->type = TMUX_EVENT_WINDOW_ADD;
		} else {
			event->type = TMUX_EVENT_WINDOW_CLOSE;
		}
	} else if (!strcmp(kind, "%session-changed")) {
		char *session_id = token(&remaining);
		if (!id(session_id, '$', &event->session.id) || !remaining)
			goto unknown;
		event->has_session = true;
		event->session.name = remaining;
		event->type = TMUX_EVENT_SESSION_CHANGED;
	} else if (!strcmp(kind, "%window-pane-changed")) {
		char *window_id = token(&remaining);

		char *pane_id = token(&remaining);
		if (!id(window_id, '@', &event->window.id) ||
		    !id(pane_id, '%', &event->pane.id) || remaining)
			goto unknown;
		event->has_window = true;
		event->has_pane = true;
		event->type = TMUX_EVENT_WINDOW_PANE_CHANGED;
	} else if (!strcmp(kind, "%layout-change")) {
		char *window_id = token(&remaining);
		char *layout = token(&remaining);

		char *visible_layout = token(&remaining);
		if (!id(window_id, '@', &event->window.id) || !layout ||
		    !visible_layout || !remaining || strchr(remaining, ' '))
			goto unknown;
		event->has_window = true;
		event->layout.layout = layout;
		event->layout.visible_layout = visible_layout;
		event->layout.flags = remaining;
		event->type = TMUX_EVENT_LAYOUT_CHANGE;
	} else if (!strcmp(kind, "%output") ||
		   !strcmp(kind, "%extended-output")) {
		int extended = !strcmp(kind, "%extended-output");

		char *pane_id = token(&remaining);
		if (!id(pane_id, '%', &event->pane.id) || !remaining)
			goto unknown;
		if (extended) {
			char *age = token(&remaining);
			char *separator = token(&remaining);

			if (!number(age, 0, UINT64_MAX, &value) || !separator ||
			    strcmp(separator, ":") || !remaining)
				goto unknown;
			event->output.age_ms = value;
		}
		if (!output_data(remaining, event))
			goto unknown;
		event->has_pane = true;
		event->output.pane_id = event->pane.id;
		if (extended)
			event->type = TMUX_EVENT_EXTENDED_OUTPUT;
		else
			event->type = TMUX_EVENT_OUTPUT;
	} else if (!strcmp(kind, "%subscription-changed")) {
		char *name = token(&remaining);
		char *session_id = token(&remaining);
		char *window_id = token(&remaining);
		char *window_index = token(&remaining);

		char *pane_id = token(&remaining);
		if (!name || !*name ||
		    !id(session_id, '$', &event->session.id) || !window_id ||
		    !window_index || !pane_id || !remaining ||
		    remaining[0] != ':' || remaining[1] != ' ')
			goto unknown;
		event->has_session = true;
		if (strcmp(window_id, "-")) {
			if (!id(window_id, '@', &event->window.id) ||
			    !number(window_index, 0, UINT_MAX, &value))
				goto unknown;
			event->has_window = true;
			if (strcmp(pane_id, "-")) {
				if (!id(pane_id, '%', &event->pane.id))
					goto unknown;
				event->has_pane = true;
			}
		} else if (strcmp(window_index, "-") || strcmp(pane_id, "-")) {
			goto unknown;
		}
		event->format.name = name;
		event->format.value = remaining + 2;
		event->type = TMUX_EVENT_FORMAT_CHANGED;
	}
	return TMUX_OK;

unknown:
	{
		tmux_bytes_t raw = event->raw;
		memset(event, 0, sizeof(*event));
		event->raw = raw;
		event->type = TMUX_EVENT_UNKNOWN;
	}

	return TMUX_OK;
}
