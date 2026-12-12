"""Check tracked paths and contents without printing sensitive matches."""
import hashlib
import re
import subprocess
from pathlib import Path

# Fingerprints of reserved substrings, grouped by byte length. Keep private
# identifiers out of this repository, including the checker itself.
RESERVED = {
    5: {
        "cac729832e48d8a3b24ab15754bea5d21de9c0970f7ce1b9b7859c8aaca9e163",
    },
    6: {
        "eff3af6963c58a7a8ad2462bd41486d0a146d8850bd497234da6d419041f4c58",
    },
    8: {
        "f613a45f80660aad5550b199859b7051efbcd0b1f49ed706fd5c8acc6f8f82b6",
    },
    9: {
        "360eb3cc71023b9f6c9d9f1143f1dbefa049ebcde3f0fdbec0b6e7fb75dc249f",
        "180da4fa44f91281f0271bf8f70c5a21c14b3e610c14aaf6b1dd3492f55cae11",
        "6ad4de35d796a909d5874f266a1d1d3ff33606f0aacfd40c2cda351a1a62a8bc",
    },
    10: {
        "4583719be81647a26e59ee509b36cec9704e70ccda06fd413b401c8642a57f1d",
        "49d97046ea68d8bad18643c15f9ead967a3447256922ef300275b59adede8c84",
    },
    11: {
        "ba6d8e59ef074e3013ff73e55e2c2832ebd404de5f4e08cae584ff7888c8115f",
        "d14bbbc8fc88aaa5025047591a69a3fa537d8055310a3993461677a0c9ae1f5f",
    },
}

PRIVATE = re.compile(
    rb"[/](?:home|Users|data)/|[.]agents/"
    rb"|[a-z0-9._%+-]+@(?!example[.]com\b)[a-z0-9.-]+[.][a-z]{2,}"
    rb"|(?:gh[pousr]_|github_pat_|sk-)[a-z0-9_-]{20,}|-----BEGIN [A-Z ]*PRIVATE KEY",
    re.I,
)


def check(path):
    data = path + b"\n" + Path(path.decode()).read_bytes()
    if PRIVATE.search(data):
        raise SystemExit(f"Private path, address or credential in {path!r}")
    data = data.lower()
    for length, fingerprints in RESERVED.items():
        for start in range(len(data) - length + 1):
            if hashlib.sha256(data[start:start+length]).hexdigest() in fingerprints:
                raise SystemExit(f"Reserved identifier in {path!r}")


for name in subprocess.check_output(["git", "ls-files", "-z"]).split(b"\0"):
    if name:
        check(name)
print("Public tree checks passed")
