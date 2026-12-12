#!/bin/sh
set -eu
build=$(mktemp -d)
trap 'rm -rf "$build"' EXIT
pionc build --release --locked -p chat_demo -o "$build/chat_demo"
pionc build --release --locked -p tuitest -o "$build/tuitest"
python3 scripts/test-pty.py "$build/chat_demo" "$build/tuitest"
