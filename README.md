# libtmux

libtmux is a Linux C17 library for sending commands to an existing tmux server
over its Unix socket. It supports synchronous commands and asynchronous Control
Mode with `poll` or nested `epoll`. All commands use the socket directly.

The protocol and integration tests target tmux 3.8a. Compatibility with other
releases is unverified.
[Pinned tmux source](https://github.com/tmux/tmux/tree/f07aba2f99e150d262f28844c2ccd6a8a34fb809)

## Build and install

```sh
make -j
make check
make install PREFIX=/usr/local
```

`make check` uses an isolated server and requires tmux 3.8a, pkg-config, strace,
GNU coreutils, and binutils. Run `make lsp` with Python 3 to generate a clangd
compilation database. On Arch Linux, use `makepkg -si` with the [PKGBUILD](PKGBUILD).

To stage an installation with a custom library directory, run
`make install PREFIX=/opt/libtmux LIBDIR=/opt/libtmux/lib64 DESTDIR=/tmp/stage`.

## Use the library

Include `<tmux.h>` and use pkg-config to get the compiler and linker flags.

```sh
cc examples/consumer.c -o consumer $(pkg-config --cflags --libs libtmux)
./consumer "$socket" "$session"
```

Set `socket` and `session` to an existing server's socket path and session name.
Use the same build command with [watch_poll.c](examples/watch_poll.c) for
external polling or [watch_epoll.c](examples/watch_epoll.c) for nested epoll.
For a staged install, set `PKG_CONFIG_SYSROOT_DIR=/tmp/stage` and
`PKG_CONFIG_LIBDIR=/tmp/stage/opt/libtmux/lib64/pkgconfig`, clear
`PKG_CONFIG_PATH`, and run the client with
`LD_LIBRARY_PATH=/tmp/stage/opt/libtmux/lib64`.

Socket selection uses an explicit path, then a nonempty `TMUX`, then
`$TMUX_TMPDIR/tmux-UID/default`. The library uses `/tmp` when `TMUX_TMPDIR`
cannot be resolved. An invalid explicit path or malformed `TMUX` value produces
an error.
The server must have the caller's UID.

- **Synchronous commands** open a connection per call. Arguments are passed
  as argv. Results include separate stdout and stderr buffers and the tmux
  exit code. Free results with `tmux_sync_result_free`.
- **Asynchronous commands** share an attachment to one session. Control Mode
  replies and notifications share the text stream, and pane output can
  contain NUL bytes. An attachment counts as a client and uses
  `ignore-size`. Format subscriptions are checked about once per second.

One thread owns each handle. Callback payloads are valid until the callback
returns. Dispatch until `TMUX_CLOSED` when closing an asynchronous handle.
After a disconnect, reconnect explicitly, fetch fresh state, and resubscribe.
The [public header](include/tmux.h) describes the API, timeouts, and limits.

## Protocol references

[Message definitions](https://github.com/tmux/tmux/blob/f07aba2f99e150d262f28844c2ccd6a8a34fb809/tmux-protocol.h),
[client transport](https://github.com/tmux/tmux/blob/f07aba2f99e150d262f28844c2ccd6a8a34fb809/client.c),
[Control Mode](https://github.com/tmux/tmux/blob/f07aba2f99e150d262f28844c2ccd6a8a34fb809/control.c),
and [notifications](https://github.com/tmux/tmux/blob/f07aba2f99e150d262f28844c2ccd6a8a34fb809/control-notify.c).

## License

libtmux is licensed under the Apache License, Version 2.0.
[License text](LICENSE)
