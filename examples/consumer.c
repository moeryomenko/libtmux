// Build: cc -std=c17 consumer.c -o consumer $(pkg-config --cflags --libs libtmux)
// Usage: ./consumer SOCKET [SESSION]
// List sessions, or list windows in a specific session. No server is started.
#include <tmux.h>

#include <stdio.h>
#include <stdlib.h>

static int write_bytes(FILE *stream, tmux_bytes_t bytes)
{
	if (bytes.size &&
	    fwrite(bytes.data, 1, bytes.size, stream) != bytes.size)
		return -1;

	return fflush(stream);
}

int main(int argc, char **argv)
{
	if ((argc != 2 && argc != 3) || !argv[1][0] ||
	    (argc == 3 && !argv[2][0])) {
		fprintf(stderr, "usage: %s SOCKET [SESSION]\n", argv[0]);
		return EXIT_FAILURE;
	}

	const tmux_options_t options = {.socket_path = argv[1],
					.timeout_ms = 3000,
					.max_response_bytes = 1024 * 1024};
	tmux_client_t *client = tmux_open(&options);
	if (!client) {
		fprintf(stderr, "tmux_open: %s\n",
			tmux_strerror(tmux_last_error()));
		return EXIT_FAILURE;
	}

	tmux_sync_result_t result = {0};

	int status;

	if (argc == 2) {
		const char *args[] = {"list-sessions", "-F",
				      "#{session_id} #{session_name}"};
		status = tmux_exec(client, 3, args, &result);
	} else {
		status = tmux_list_windows(client, argv[2],
					   "#{window_id} #{window_name}",
					   &result);
	}

	int code = EXIT_FAILURE;
	if (status != TMUX_OK) {
		fprintf(stderr, "libtmux: %s\n", tmux_strerror(status));
	} else {
		int out_error = write_bytes(stdout, result.out);
		int err_error = write_bytes(stderr, result.err);
		if (out_error || err_error)
			fputs("cannot write command output\n", stderr);
		else if (!result.has_exit_code || result.exit_code < 0 ||
			 result.exit_code > 255)
			fputs("missing or invalid tmux exit code\n", stderr);
		else
			code = result.exit_code;
	}

	tmux_sync_result_free(&result);

	tmux_close(client);

	return code;
}
