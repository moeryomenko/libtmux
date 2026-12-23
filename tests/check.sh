#!/bin/sh
# Run from the project root: sh tests/check.sh STAGE PKGCONFIGDIR LIBDIR
set -eu
set -f
umask 077
export LC_ALL=C
unset TMUX TMUX_PANE TMUX_TMPDIR PKG_CONFIG_PATH LD_PRELOAD LD_LIBRARY_PATH
unset CPATH C_INCLUDE_PATH LIBRARY_PATH
fail() { echo "check: $*" >&2; exit 1; }
[ "$#" = 3 ] || fail "expected STAGE PKGCONFIGDIR LIBDIR"
stage=$1 pc=$2 lib=$3
for dir in "$stage" "$pc" "$lib"; do
    case "$dir" in /*) ;; *) fail "absolute paths required" ;; esac
done
root=$PWD
tmp=$(mktemp -d /tmp/libtmux.XXXXXXXX)
sock=$tmp/socket
syncsock=$tmp/sync-socket
sync_started=no
watch=
fake=
started=no
cleanup() {
    rc=$?
    trap - EXIT INT TERM HUP
    set +e
    if [ -n "$fake" ]; then
        kill -KILL "$fake" 2>/dev/null
        wait "$fake" 2>/dev/null
    fi
    if [ -n "$watch" ]; then
        kill -KILL "$watch" 2>/dev/null
        wait "$watch" 2>/dev/null
    fi
    if [ "$sync_started" = yes ]; then
        timeout -k 1 3 "$server" -S "$syncsock" kill-server >/dev/null 2>&1
    fi
    if [ "$started" = yes ]; then
        timeout -k 1 3 "$server" -S "$sock" kill-server >/dev/null 2>&1
    fi
    if [ "$rc" != 0 ] && [ -f "$tmp/watch.log" ]; then
        tail -40 "$tmp/watch.log" >&2
    fi
    rm -rf "$tmp"
    exit "$rc"
}
trap cleanup EXIT
trap 'exit 130' INT TERM HUP
cd "$tmp"
export PKG_CONFIG_LIBDIR="$stage$pc" PKG_CONFIG_SYSROOT_DIR="$stage"
pkg-config --validate libtmux
version=$(pkg-config --modversion libtmux)
soname=libtmux.so.${version%%.*}
cmp "$root/build/libtmux.pc" "$stage$pc/libtmux.pc"
if grep -Fq "$stage" "$stage$pc/libtmux.pc"; then fail "DESTDIR leaked into .pc"; fi
[ "$(readlink "$stage$lib/libtmux.so")" = "$soname" ] || fail "bad linker symlink"
[ "$(readlink "$stage$lib/$soname")" = "libtmux.so.$version" ] || fail "bad SONAME symlink"
readelf -d "$stage$lib/$soname" | grep SONAME | grep -Fq "[$soname]" || fail "bad SONAME"
inc=$(pkg-config --variable=includedir libtmux)
case "$inc" in "$stage"/*) ;; *) fail "header outside stage" ;; esac
cmp "$root/include/tmux.h" "$inc/tmux.h"
cflags=$(pkg-config --cflags libtmux)
libs=$(pkg-config --libs libtmux)
case " $libs " in *" -L$stage$lib "*) ;; *) fail "wrong library directory" ;; esac
case " $cflags " in *" -I$inc "*) ;; *) fail "wrong include directory" ;; esac
# Intentional word splitting for compiler and pkg-config flags.
for name in consumer watch_poll watch_epoll; do
    cp "$root/examples/$name.c" .
    ${CC:-cc} ${CFLAGS:-} -std=c17 $cflags "$name.c" ${LDFLAGS:-} $libs -o "$name"
    readelf -d "$name" | grep NEEDED | grep -Fq "[$soname]" || fail "$name: wrong dependency"
done
static=$tmp/static
mkdir -p "$static$pc" "$static$lib" "$static${inc#"$stage"}"
cp "$stage$pc/libtmux.pc" "$static$pc/"
cp "$stage$lib/libtmux.a" "$static$lib/"
cp "$inc/tmux.h" "$static${inc#"$stage"}/"
(
    export PKG_CONFIG_LIBDIR="$static$pc" PKG_CONFIG_SYSROOT_DIR="$static"
    flags=$(pkg-config --static --cflags --libs libtmux)
    ${CC:-cc} ${CFLAGS:-} -std=c17 consumer.c ${LDFLAGS:-} $flags -o consumer_static
    readelf -d consumer_static > dynamic.txt
    if grep -Fq libtmux.so dynamic.txt; then fail "unexpected shared libtmux"; fi
)
# Require every declaration in the public header in the shared-library ABI.
awk '
    /^[[:space:]]*TMUX_API[[:space:]]/ { in_api = 1 }
    in_api {
        declaration = declaration " " $0
        if (match(declaration, /tmux_[a-z0-9_]+[[:space:]]*[(]/)) {
            name = substr(declaration, RSTART, RLENGTH)
            sub(/[[:space:]]*[(]$/, "", name)
            print name
            declaration = ""
            in_api = 0
        }
    }
' "$inc/tmux.h" | sort > public-api
nm -D --extern-only --defined-only "$stage$lib/$soname" | awk '{print $3}' | sort > exported-api
cmp public-api exported-api || fail "public ABI differs from header declarations"
for test in async_contract async_fake async_timeout async_backpressure async_death async_callbacks async_terminal transport_sync; do
    ${CC:-cc} ${CFLAGS:-} -std=c17 $cflags "$root/tests/$test.c" ${LDFLAGS:-} $libs -o "$test"
done
for test in control_event epoll_loop transport_path transport_fake; do
    ${CC:-cc} ${CFLAGS:-} -std=c17 $cflags -I"$root/src" "$root/tests/$test.c" "$stage$lib/libtmux.a" ${LDFLAGS:-} -o "$test"
done
${CC:-cc} ${CFLAGS:-} -std=c17 "$root/tests/async_fake_server.c" ${LDFLAGS:-} -o async_fake_server
echo "PASS: staged pkg-config, SONAME, public ABI and external consumers ($version)"
server=$(command -v tmux) || fail "tmux required for integration tests"
command -v strace >/dev/null || fail "strace required"
for test in control_event epoll_loop transport_path transport_fake; do
    timeout -k 1 20 "$tmp/$test"
done
echo 'PASS: internal protocol, event, path and epoll tests'
mkdir home
export HOME=$tmp/home XDG_CONFIG_HOME=$tmp/home SHELL=/bin/sh TERM=xterm
ctl() { timeout -k 1 5 "$server" -S "$sock" -f /dev/null "$@"; }
client() { exe=$1; shift; timeout -k 1 8 env PATH= LD_LIBRARY_PATH="$stage$lib" "$tmp/$exe" "$@"; }
# No server creation by the library, even for an explicit missing path.
if client consumer "$sock" >out 2>err; then fail "missing socket accepted"; else rc=$?; fi
[ "$rc" = 1 ] && [ ! -e "$sock" ] || fail "unexpected missing-server behavior"
sync_started=yes
timeout -k 1 5 "$server" -S "$syncsock" -f /dev/null new-session -d -s sync -n test 'exec /bin/cat'
client transport_sync "$syncsock"
timeout -k 1 5 "$server" -S "$syncsock" kill-server
sync_started=no
started=yes
ctl new-session -d -s probe -n base 'exec sleep 180'
ctl set-option -g status off
ctl list-sessions -F '#{session_id} #{session_name}' >expected
for name in consumer consumer_static; do
    client "$name" "$sock" >out
    cmp expected out
done
ctl list-windows -t probe -F '#{window_id} #{window_name}' >expected
client consumer "$sock" probe >out
cmp expected out
if client consumer "$sock" nonexistent >out 2>err; then fail "invalid target accepted"; else rc=$?; fi
[ "$rc" = 1 ] && [ -s err ] || fail "missing target diagnostic"
timeout -k 1 10 env ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 strace -f -e trace=process -o trace -E PATH= -E LD_LIBRARY_PATH="$stage$lib" "$tmp/consumer" "$sock" >out
[ "$(grep -Ec 'execve(at)?[(]' trace)" = 1 ] || fail "unexpected exec count"
if grep -Eq '(clone3?|vfork|fork)[(]' trace; then fail "process or thread created"; fi
echo 'PASS: synchronous commands and process isolation'
for case in normal overflow death normal timeout busy backpressure terminal; do
for mode in 0 1; do
    rm -f fake.sock fake.log
    "$tmp/async_fake_server" "$tmp/fake.sock" ${case#normal} >fake.log 2>&1 &
    fake=$!
    n=0
    until grep -Fxq ready fake.log; do
        kill -0 "$fake" 2>/dev/null || { cat fake.log >&2; fail "fake server exited"; }
        n=$((n+1))
        [ "$n" -lt 100 ] || fail "fake server startup timeout"
        sleep 0.05
    done
    case "$case" in
        terminal) client async_terminal "$tmp/fake.sock" "$mode" ;;
        backpressure) client async_backpressure "$tmp/fake.sock" "$mode" ;;
        timeout|busy) client async_timeout "$tmp/fake.sock" "$mode" "$case" ;;
        *) client async_fake "$tmp/fake.sock" "$mode" ${case#normal} ;;
    esac
    wait "$fake" || { cat fake.log >&2; fail "fake server failed"; }
    fake=
done
done
echo 'PASS: fragmented control stream and buffered event burst in both loops'
timeout -k 1 25 env PATH= LD_LIBRARY_PATH="$stage$lib" "$tmp/async_contract" "$sock" probe
client async_callbacks "$sock"
ctl has-session -t probe

await_line() {
    n=0
    until grep -Fxq "$1" watch.log; do
        kill -0 "$watch" 2>/dev/null || fail "watcher exited before $1"
        n=$((n+1))
        [ "$n" -lt 200 ] || fail "timeout waiting for $1"
        sleep 0.05
    done
}
for mode in 0 1; do
    sync_started=yes
    timeout -k 1 5 "$server" -S "$syncsock" -f /dev/null new-session -d -s death 'exec sleep 180'
    : >watch.log
    timeout -k 1 8 env PATH= LD_LIBRARY_PATH="$stage$lib" "$tmp/async_death" "$syncsock" "$mode" >watch.log 2>&1 &
    watch=$!
    await_line queued
    timeout -k 1 5 "$server" -S "$syncsock" kill-server
    sync_started=no
    wait "$watch" || fail "async server death case failed"
    watch=
    grep -Fxq 'PASS: server death completes queued requests' watch.log || fail "missing server death verdict"
done
echo 'PASS: server death completes queued requests in both loops'
for name in watch_poll watch_epoll; do
    : >watch.log
    env ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 strace -D -f -e trace=process,connect -o "$tmp/$name.trace" -E PATH= -E LD_LIBRARY_PATH="$stage$lib" "$tmp/$name" "$sock" probe >watch.log 2>&1 &
    watch=$!
    await_line 'format subscription confirmed'
    await_line "$(cat expected)"
    ctl list-clients -F '#{client_pid}' >before
    grep -Fxq "$watch" before || fail "unexpected client PID"
    id=$(ctl new-window -d -P -F '#{window_id}' -t probe: -n test 'exec sleep 180')
    await_line "added $id"
    ctl rename-window -t "$id" renamed
    await_line "renamed $id renamed"
    ctl kill-window -t "$id"
    await_line "closed $id"
    ctl rename-window -t probe: "active_$name"
    await_line "active window: active_$name"
    ctl list-clients -F '#{client_pid}' >after
    cmp before after
    kill -TERM "$watch"
    await_line 'format removal confirmed'
    await_line disconnected
    timeout 5 tail --pid="$watch" -s 0.05 -f /dev/null || fail "watcher did not exit"
    wait "$watch" || fail "watcher failed"
    watch=
    [ "$(grep -Ec 'execve(at)?[(]' "$tmp/$name.trace")" = 1 ] || fail "$name: unexpected exec count"
    if grep -Eq '(clone3?|vfork|fork)[(]' "$tmp/$name.trace"; then fail "$name: process or thread created"; fi
    [ "$(grep -Ec 'connect[(]' "$tmp/$name.trace")" = 1 ] || fail "$name: expected exactly one connect"
    ctl has-session -t probe
    ctl rename-window -t probe: base
    echo "PASS: $name notifications and graceful close"
done
