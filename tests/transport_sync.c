#define _GNU_SOURCE
#include <tmux.h>

#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv)
{
	(void)argc;
	tmux_options_t o = {.socket_path = argv[1]};
	tmux_client_t *c = tmux_open(&o);
	assert(c);
	tmux_sync_result_t r = {0};
	int s = tmux_list_sessions(c, NULL, &r);
	assert(!s && r.has_exit_code && !r.exit_code && r.out.size);
	tmux_sync_result_free(&r);
	s = tmux_list_windows(c, "$0", NULL, &r);
	assert(!s && r.has_exit_code && !r.exit_code && r.out.size);
	tmux_sync_result_free(&r);
	s = tmux_list_panes(c, "@0", NULL, &r);
	assert(!s && r.has_exit_code && !r.exit_code && r.out.size);
	tmux_sync_result_free(&r);
	s = tmux_send_keys(c, "%0", "-hi \"quoted\" ;end;", &r);
	assert(!s && r.has_exit_code && !r.exit_code);
	tmux_sync_result_free(&r);
	const char *capture[] = {"capture-pane", "-p", "-t", "%0"};
	s = tmux_exec(c, 4, capture, &r);
	assert(!s && r.has_exit_code && !r.exit_code);
	assert(memmem(r.out.data, r.out.size, "-hi \"quoted\" ;end;",
		      strlen("-hi \"quoted\" ;end;")));
	tmux_sync_result_free(&r);
	const char *bad[] = {"not-a-command"};
	s = tmux_exec(c, 1, bad, &r);
	assert(!s && r.has_exit_code && r.exit_code && r.err.size);
	tmux_sync_result_free(&r);
	s = tmux_split_window(c, "%0", TMUX_VERTICAL, &r);
	assert(!s && r.has_exit_code && !r.exit_code);
	tmux_sync_result_free(&r);
	tmux_close(c);
	return 0;
}
