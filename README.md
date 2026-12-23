# libtmux

libtmux is a Linux C17 library for communicating directly with an existing
tmux server over its Unix socket. It does not start a server or run tmux
commands as child processes. Its protocol target is tmux 3.8a, source revision
[`f07aba2f99e150d262f28844c2ccd6a8a34fb809`](https://github.com/tmux/tmux/tree/f07aba2f99e150d262f28844c2ccd6a8a34fb809).
The integration test binary is tmux 3.8a. Other tmux releases are not
guaranteed compatible.

## Build and install

```sh
make -j
make check
make install PREFIX=/usr/local
```

`CC`, `AR`, `CPPFLAGS`, `CFLAGS`, `LDFLAGS`, and `LDLIBS` may be overridden.
Run `make lsp` with Python 3 available to generate `compile_commands.json`
for clangd. Repeat with the same compiler and flags when your build settings change.
`PREFIX`, `LIBDIR`, `INCLUDEDIR`, `PKGCONFIGDIR`, and `DESTDIR` control
installation. For example, `make install PREFIX=/opt/libtmux
LIBDIR=/opt/libtmux/lib64 DESTDIR=/tmp/stage` stages an installation.
For an installed package, compile a client using:

```sh
cc client.c -o client $(pkg-config --cflags --libs libtmux)
```

For a staged installation, compile and run both event-loop examples against
an existing isolated test server. Set `socket` and `session` to that server's
socket path and session name.

```sh
export PKG_CONFIG_LIBDIR=/tmp/stage/opt/libtmux/lib64/pkgconfig
export PKG_CONFIG_SYSROOT_DIR=/tmp/stage
unset PKG_CONFIG_PATH
cc examples/watch_poll.c -o /tmp/watch_poll $(pkg-config --cflags --libs libtmux)
cc examples/watch_epoll.c -o /tmp/watch_epoll $(pkg-config --cflags --libs libtmux)
LD_LIBRARY_PATH=/tmp/stage/opt/libtmux/lib64 /tmp/watch_poll "$socket" "$session"
LD_LIBRARY_PATH=/tmp/stage/opt/libtmux/lib64 /tmp/watch_epoll "$socket" "$session"
```

The header is `<tmux.h>`. `examples/consumer.c`, `examples/watch_poll.c`,
and `examples/watch_epoll.c` show synchronous, external poll, and nested epoll
usage respectively. `make check` uses an isolated server and requires the
GNU make, a C compiler, pkg-config, tmux 3.8a, strace, coreutils, and binutils.

## Connections and ownership

A synchronous handle resolves the socket at open; each command uses a new
connection. Specify a socket path to avoid depending on the environment.
Socket selection uses the explicit path first, then the path in `TMUX`, then
`$TMUX_TMPDIR/tmux-UID/default`. A nonempty `TMUX_TMPDIR` is resolved
with `realpath`; if it is unset, empty, or cannot be resolved, `/tmp` is used.
An empty `TMUX` is treated as absent. Malformed nonempty `TMUX` and explicit
socket failures do not fall back. The default socket directory must already
exist, be a directory owned by the caller, and have no permissions for other
users. The server peer must have the caller's UID.
Command arguments are passed as argv, without shell evaluation. The caller must
free each `tmux_sync_result_t`, including after errors. A successful exchange
can still have a nonzero tmux exit code. Sync results carry separate stdout
and stderr buffers. Use explicit targets, preferably `$` session, `@` window,
and `%` pane IDs, for operations that require a target.

```c
#include <stdio.h>
#include <tmux.h>

int main(void)
{
    tmux_client_t *client = tmux_open(NULL);
    tmux_sync_result_t result = {0};
    if (!client)
        return 1;
    int status = tmux_list_sessions(client, NULL, &result);
    if (status == TMUX_OK && result.out.size)
        fwrite(result.out.data, 1, result.out.size, stdout);
    int failed = status != TMUX_OK || !result.has_exit_code || result.exit_code != 0;
    tmux_sync_result_free(&result);
    tmux_close(client);
    return failed;
}
```

An asynchronous handle attaches a persistent Control Mode client to an
existing session. This increases the server's attached client count; the
client uses ignore-size and does not determine the size of other clients'
windows. Control Mode uses a binary imsg connection for client management and
separate text channels for command responses and notifications. Control Mode
returns command block data and success/error status; it has no separate stderr
stream or exact command exit code. It is not a
global stream of all server activity. Pane output is binary data and may
contain NUL bytes.

One thread owns each handle. Callbacks run during dispatch; callback arguments
and nested pointers are borrowed until that callback returns. Submit,
unsubscribe and close are allowed from callbacks; recursive dispatch and free
from a callback are not. Continue dispatching after close until CLOSED; the configured close timeout
bounds graceful shutdown. EXIT is delivered at most once, followed by pending
request completions and the final CLOSED callback. Free
outside dispatch releases resources immediately and abandons pending callbacks.
An accepted request completes once unless the handle is forcibly freed.
Cancellation cannot undo a command already sent to the server.

Choose external poll or internal epoll at connection creation. In poll mode,
refresh the descriptor snapshot after each dispatch and recompute timeouts
following EINTR. In epoll mode, register the borrowed descriptor with an outer
level-triggered event loop; do not read or close it. Both modes require the
application to dispatch timers as well as I/O.

Queues, responses, and events have finite limits; oversized incoming data closes
the connection with an explicit limit error rather than silently discarding it. An oversized response or
notification and queue exhaustion are reported as errors; applications should
handle disconnect and explicitly reconnect, then obtain fresh state and
resubscribe. Format subscriptions are checked by tmux approximately once per second, not on
every intermediate change, so values between checks can be missed. Local
filters only match IDs present in the corresponding notification.

## Protocol references

The pinned implementation uses tmux's [protocol definitions](https://github.com/tmux/tmux/blob/f07aba2f99e150d262f28844c2ccd6a8a34fb809/tmux-protocol.h),
[client identification](https://github.com/tmux/tmux/blob/f07aba2f99e150d262f28844c2ccd6a8a34fb809/client.c),
[server client handling](https://github.com/tmux/tmux/blob/f07aba2f99e150d262f28844c2ccd6a8a34fb809/server-client.c),
[imsg transport](https://github.com/tmux/tmux/blob/f07aba2f99e150d262f28844c2ccd6a8a34fb809/proc.c),
[file messages](https://github.com/tmux/tmux/blob/f07aba2f99e150d262f28844c2ccd6a8a34fb809/file.c),
[control stream](https://github.com/tmux/tmux/blob/f07aba2f99e150d262f28844c2ccd6a8a34fb809/control.c),
[notifications](https://github.com/tmux/tmux/blob/f07aba2f99e150d262f28844c2ccd6a8a34fb809/control-notify.c),
[attach](https://github.com/tmux/tmux/blob/f07aba2f99e150d262f28844c2ccd6a8a34fb809/cmd-attach-session.c),
and [format subscriptions](https://github.com/tmux/tmux/blob/f07aba2f99e150d262f28844c2ccd6a8a34fb809/cmd-refresh-client.c).

Additional implementation references cover [argv packing](https://github.com/tmux/tmux/blob/f07aba2f99e150d262f28844c2ccd6a8a34fb809/cmd.c),
[imsg](https://github.com/tmux/tmux/blob/f07aba2f99e150d262f28844c2ccd6a8a34fb809/compat/imsg.c),
[imsg buffers](https://github.com/tmux/tmux/blob/f07aba2f99e150d262f28844c2ccd6a8a34fb809/compat/imsg-buffer.c),
[events](https://github.com/tmux/tmux/blob/f07aba2f99e150d262f28844c2ccd6a8a34fb809/events.c),
[monitoring](https://github.com/tmux/tmux/blob/f07aba2f99e150d262f28844c2ccd6a8a34fb809/monitor.c),
[command parsing](https://github.com/tmux/tmux/blob/f07aba2f99e150d262f28844c2ccd6a8a34fb809/cmd-parse.y),
and the [Control Mode documentation](https://github.com/tmux/tmux/wiki/Control-Mode).
