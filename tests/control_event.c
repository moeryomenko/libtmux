#include <control_event.h>

#include <assert.h>
#include <stdio.h>
#include <string.h>

static tmux_control_event_t parse(const char *s, tmux_event_type_t type)
{
	tmux_control_event_t x = {0};
	size_t n = strlen(s);
	assert(tmux_control_event_decode((const unsigned char *)s, n, n, &x) ==
	       TMUX_OK);
	assert(x.event.type == type);
	assert(x.event.raw.size == n && !memcmp(x.event.raw.data, s, n));
	return x;
}

int main(void)
{
	tmux_control_event_t x;
	const unsigned char expected[] = {'A', 0, '\\', '\n', 255};

	const struct {
		const char *line;
		tmux_event_type_t type;
	} cases[] = {
		{"%window-add @0", TMUX_EVENT_WINDOW_ADD},
		{"%unlinked-window-add @1", TMUX_EVENT_WINDOW_ADD},
		{"%window-close @1", TMUX_EVENT_WINDOW_CLOSE},
		{"%unlinked-window-close @1", TMUX_EVENT_WINDOW_CLOSE},
		{"%window-renamed @1 name with spaces",
		 TMUX_EVENT_WINDOW_RENAMED},
		{"%unlinked-window-renamed @1 ", TMUX_EVENT_WINDOW_RENAMED},
		{"%layout-change @1 a b *", TMUX_EVENT_LAYOUT_CHANGE},
		{"%layout-change @1 a b ", TMUX_EVENT_LAYOUT_CHANGE},
		{"%window-pane-changed @1 %2", TMUX_EVENT_WINDOW_PANE_CHANGED},
		{"%session-changed $0 name with spaces",
		 TMUX_EVENT_SESSION_CHANGED},
		{"%sessions-changed", TMUX_EVENT_SESSIONS_CHANGED},
		{"%exit", TMUX_EVENT_EXIT},
		{"%exit reason", TMUX_EVENT_EXIT},
		{"%future hi", TMUX_EVENT_UNKNOWN},
		{"%window-add @429496729600", TMUX_EVENT_UNKNOWN},
		{"%window-add @-1", TMUX_EVENT_UNKNOWN},
		{"%window-add @1 extra", TMUX_EVENT_UNKNOWN},
		{"%window-renamed @1", TMUX_EVENT_UNKNOWN},
		{"%output %1 \\400", TMUX_EVENT_UNKNOWN},
		{"%output %1 \\00", TMUX_EVENT_UNKNOWN},
		{"%extended-output %1 18446744073709551616 : a",
		 TMUX_EVENT_UNKNOWN},
		{"%subscription-changed n $1 - 0 - : x", TMUX_EVENT_UNKNOWN},
		{"%subscription-changed n $1 @2 0 %3 x", TMUX_EVENT_UNKNOWN}};

	size_t i;
	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		x = parse(cases[i].line, cases[i].type);
		tmux_control_event_free(&x);
	}
	x = parse("%output %0 A\\000\\134\\012\\377", TMUX_EVENT_OUTPUT);
	assert(x.event.has_pane && x.event.pane.id == 0 &&
	       x.event.output.size == sizeof(expected));
	assert(!memcmp(x.event.output.data, expected, sizeof(expected)));
	tmux_control_event_free(&x);
	x = parse("%extended-output %2 18446744073709551615 : ",
		  TMUX_EVENT_EXTENDED_OUTPUT);
	assert(x.event.output.age_ms == UINT64_MAX && x.event.output.size == 0);
	tmux_control_event_free(&x);
	x = parse("%subscription-changed n $0 @1 8 %2 :  a b",
		  TMUX_EVENT_FORMAT_CHANGED);
	assert(x.event.has_session && x.event.has_window && x.event.has_pane &&
	       x.event.session.id == 0);
	assert(!strcmp(x.event.format.name, "n") &&
	       !strcmp(x.event.format.value, " a b"));
	tmux_control_event_free(&x);
	x = parse("%subscription-changed n $1 - - - : ",
		  TMUX_EVENT_FORMAT_CHANGED);
	assert(x.event.has_session && !x.event.has_window &&
	       !x.event.has_pane && !strcmp(x.event.format.value, ""));
	tmux_control_event_free(&x);
	assert(tmux_control_event_decode((const unsigned char *)"abc", 3, 2,
					 &x) == TMUX_LIMIT);
	{
		const unsigned char b[] = {'%', 'x', 0, 'y'};
		assert(tmux_control_event_decode(b, sizeof(b), sizeof(b), &x) ==
		       TMUX_OK);
		assert(x.event.type == TMUX_EVENT_UNKNOWN &&
		       !memcmp(x.event.raw.data, b, sizeof(b)));
		tmux_control_event_free(&x);
	}
	puts("control_event: ok");
	return 0;
}
