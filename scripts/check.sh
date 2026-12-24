#!/bin/sh
set -eu
# The native suite is independent of dependency resolution and the Pion cache.
(sh scripts/test-posix.sh) &
native=$!
(python3 scripts/check-public.py) &
public=$!
pionc fmt --check
pionc check --include-tests --locked
pionc test --release --locked
wait "$native"
wait "$public"
sh scripts/test-pty.sh

# Type-check the documented client outside this workspace, substituting
# local package paths for the release tag under test.
consumer=$(mktemp -d)
trap 'rm -rf "$consumer"' EXIT
mkdir "$consumer/src"
python3 - "$consumer" <<'PY'
from pathlib import Path
import re
import sys

root = Path.cwd()
project = Path(sys.argv[1])
docs = Path("README.md").read_text()
deps = docs.split("```toml\n")[1].split("```")[0]
deps = re.sub(r'{ git = "https://github.com/AFK-surf/pion-tui\.git", tag = "[^"]+", subdir = "([^"]+)" }',
              lambda m: '{ path = "' + (root / m[1]).as_posix() + '" }', deps)
(project / "pion.toml").write_text('[package]\nname = "consumer"\nversion = "0.1.0"\n\n' + deps)
(project / "src/main.pion").write_text(docs.split("```pion\n")[1].split("```")[0])
PY
(cd "$consumer" && pionc check --include-tests)
echo "External consumer passed"
