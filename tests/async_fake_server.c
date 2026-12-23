#define _POSIX_C_SOURCE 200809L
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#define CHECK(x)                                                               \
	do {                                                                   \
		if (!(x)) {                                                    \
			perror(#x);                                            \
			exit(1);                                               \
		}                                                              \
	} while (0)
static int conn;

static void receive_exact(void *out, size_t n, int *fd)
{
	unsigned char *p = out;
	while (n) {
		char control[CMSG_SPACE(sizeof(int))];
		struct iovec iov = {p, n};

		struct msghdr m = {0};

		m.msg_iov = &iov;
		m.msg_iovlen = 1;
		m.msg_control = control;
		m.msg_controllen = sizeof control;

		ssize_t got = recvmsg(conn, &m, 0);
		CHECK(got > 0);
		for (struct cmsghdr *h = CMSG_FIRSTHDR(&m); h;
		     h = CMSG_NXTHDR(&m, h)) {
			CHECK(h->cmsg_level == SOL_SOCKET &&
			      h->cmsg_type == SCM_RIGHTS &&
			      h->cmsg_len == CMSG_LEN(sizeof(int)) &&
			      *fd == -1);
			memcpy(fd, CMSG_DATA(h), sizeof *fd);
		}
		p += got;
		n -= (size_t)got;
	}
}

int main(int argc, char **argv)
{
	CHECK((argc == 2 || argc == 3) &&
	      strlen(argv[1]) < sizeof(((struct sockaddr_un *)0)->sun_path));
	alarm(10);
	int srv = socket(AF_UNIX, SOCK_STREAM, 0);
	CHECK(srv >= 0);
	struct sockaddr_un addr = {.sun_family = AF_UNIX};
	strcpy(addr.sun_path, argv[1]);
	CHECK(bind(srv, (struct sockaddr *)&addr, sizeof addr) == 0 &&
	      listen(srv, 1) == 0);
	puts("ready");
	fflush(stdout);
	conn = accept(srv, NULL, NULL);
	CHECK(conn >= 0);
	int in = -1, out = -1;
	for (;;) {
		uint32_t h[4];

		int fd = -1;
		receive_exact(h, sizeof h, &fd);
		uint32_t len = h[1] & UINT32_C(0x7fffffff);
		CHECK(len >= 16 && len <= 16384);
		unsigned char payload[16368];

		receive_exact(payload, len - 16, &fd);
		CHECK(((h[1] & UINT32_C(0x80000000)) != 0) == (fd >= 0));
		if (fd >= 0) {
			if (h[0] == 104) {
				CHECK(in < 0);
				in = fd;
			} else {
				CHECK(h[0] == 110 && out < 0);
				out = fd;
			}
		}
		if (h[0] == 200) {
			int argc_wire;
			CHECK(len >= 20);
			memcpy(&argc_wire, payload, sizeof argc_wire);
			CHECK(argc_wire > 0 && argc_wire < 32);
			int attach = 0, target = 0, environment = 0, ignore = 0;

			size_t pos = sizeof argc_wire, size = len - 16;
			for (int i = 0; i < argc_wire; i++) {
				CHECK(pos < size);
				size_t remain = size - pos,
				       n = strnlen((char *)payload + pos,
						   remain);
				CHECK(n < remain);
				const char *arg = (char *)payload + pos;
				if (!strcmp(arg, "attach-session"))
					attach = 1;
				if (!strcmp(arg, "probe"))
					target = 1;
				if (strchr(arg, 'E') && arg[0] == '-')
					environment = 1;
				if (strstr(arg, "ignore-size"))
					ignore = 1;

				pos += n + 1;
			}
			CHECK(pos == size && attach && target && environment &&
			      ignore);
			break;
		}
	}
	CHECK(in >= 0 && out >= 0);
	int flags = fcntl(in, F_GETFL);
	CHECK(flags >= 0 && fcntl(in, F_SETFL, flags & ~O_NONBLOCK) == 0);
	flags = fcntl(out, F_GETFL);
	CHECK(flags >= 0 && fcntl(out, F_SETFL, flags & ~O_NONBLOCK) == 0);
	const char ready[] = "%begin 1 1 0\n%end 1 1 0\n";
	for (size_t i = 0; i < sizeof ready - 1; i++)
		CHECK(write(out, ready + i, 1) == 1);
	if (argc == 3 && !strcmp(argv[2], "overflow")) {
		char oversized[2048];

		memset(oversized, 'x', sizeof oversized);
		memcpy(oversized, "%future-event ", 14);

		oversized[sizeof oversized - 1] = '\n';
		CHECK(write(out, oversized, sizeof oversized) ==
		      sizeof oversized);
		char buf[64];
		while (read(conn, buf, sizeof buf) > 0) {
		}

		close(in);

		close(out);

		close(conn);

		close(srv);

		return 0;
	}
	if (argc == 3 && !strcmp(argv[2], "terminal")) {
		char burst[30000];

		size_t used = 0;
		for (int i = 0; i < 2000; i++) {
			int n = snprintf(burst + used, sizeof burst - used,
					 "%%future %d\n", i);
			CHECK(n > 0 && (size_t)n < sizeof burst - used);
			used += (size_t)n;
		}
		size_t pos = 0;
		while (pos < used) {
			ssize_t n = write(out, burst + pos, used - pos);
			CHECK(n > 0);
			pos += (size_t)n;
		}
		close(in);

		close(out);

		close(conn);

		close(srv);

		return 0;
	}
	char ch;
	if (argc == 3 && !strcmp(argv[2], "backpressure")) {
		CHECK(poll(NULL, 0, 300) == 0);
		size_t count = 0;

		char chunk[8192];

		int done = 0;
		while (!done) {
			ssize_t n = read(in, chunk, sizeof chunk);
			CHECK(n > 0);
			count += (size_t)n;
			done = memchr(chunk, '\n', (size_t)n) != NULL;
		}
		CHECK(count > 524288);
		const char response[] = "%begin 2 2 1\nok\n%end 2 2 1\n";
		CHECK(write(out, response, sizeof response - 1) ==
		      sizeof response - 1);
		char buf[64];
		while (read(conn, buf, sizeof buf) > 0) {
		}

		close(in);

		close(out);

		close(conn);

		close(srv);

		return 0;
	}
	do {
		CHECK(read(in, &ch, 1) == 1);
	} while (ch != '\n');
	if (argc == 3 &&
	    (!strcmp(argv[2], "timeout") || !strcmp(argv[2], "busy"))) {
		signal(SIGPIPE, SIG_IGN);
		if (!strcmp(argv[2], "busy")) {
			const char event[] = "%future-event\n";
			for (int i = 0; i < 1000; i++) {
				if (write(out, event, sizeof event - 1) < 0)
					break;
				CHECK(poll(NULL, 0, 2) == 0);
			}
		} else {
			char buf[64];
			while (read(conn, buf, sizeof buf) > 0) {
			}
		}
		close(in);

		close(out);

		close(conn);

		close(srv);

		return 0;
	}
	if (argc == 3 && !strcmp(argv[2], "death")) {
		close(in);

		close(out);

		close(conn);

		close(srv);

		return 0;
	}

	char burst[8192];

	size_t used = 0;

	const char window_events[] = "%window-add @8\n%window-add @8\n";
	memcpy(burst, window_events, sizeof window_events - 1);

	used = sizeof window_events - 1;
	for (int i = 0; i < 200; i++) {
		int n = snprintf(burst + used, sizeof burst - used,
				 "%%future-event %d\n", i);
		CHECK(n > 0 && (size_t)n < sizeof burst - used);
		used += (size_t)n;
	}
	const char tail[] =
		"%output %1 A\\000B\\134C\n%begin 2 2 1\n%window-add @99\nvalue\n%end 2 2 1\n";
	CHECK(used + sizeof tail - 1 <= sizeof burst);
	memcpy(burst + used, tail, sizeof tail - 1);
	used += sizeof tail - 1;
	CHECK(write(out, burst, used) == (ssize_t)used);
	do {
		CHECK(read(in, &ch, 1) == 1);
	} while (ch != '\n');
	/* Hold the active response long enough for a queued deadline to expire. */
	CHECK(poll(NULL, 0, 350) == 0);
	const char second[] = "%begin 3 3 1\nsecond\n%end 3 3 1\n";
	CHECK(write(out, second, sizeof second - 1) == sizeof second - 1);
	do {
		CHECK(read(in, &ch, 1) == 1);
	} while (ch != '\n');
	const char cancel_signal[] = "%cancel-now\n";
	CHECK(write(out, cancel_signal, sizeof cancel_signal - 1) ==
	      sizeof cancel_signal - 1);
	CHECK(poll(NULL, 0, 200) == 0);
	const char late[] = "%begin 4 4 1\nlate\n%end 4 4 1\n";
	CHECK(write(out, late, sizeof late - 1) == sizeof late - 1);
	do {
		CHECK(read(in, &ch, 1) == 1);
	} while (ch != '\n');
	const char final[] = "%begin 5 5 1\nfinal\n%end 5 5 1\n";
	CHECK(write(out, final, sizeof final - 1) == sizeof final - 1);
	char buf[1024];
	while (read(conn, buf, sizeof buf) > 0) {
	}

	close(in);

	close(out);

	close(conn);

	close(srv);

	return 0;
}
