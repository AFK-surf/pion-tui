#!/bin/sh
set -eu
native=packages/tty/native
build=$(mktemp -d)
trap 'rm -rf "$build"' EXIT
set --
if [ "$(uname -s)" = Linux ]; then
  set -- -fno-pie -no-pie -lutil
fi
cc -std=c11 -pthread -Wall -Wextra -Werror -g -fsanitize=address,undefined -fno-sanitize-recover=all \
  -DTUI_TEST "$native/tty_posix.c" "$native/tty_posix_test.c" "$@" -o "$build/tty-test"
ASAN_OPTIONS=handle_segv=0 "$build/tty-test"
