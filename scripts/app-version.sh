#!/bin/bash
# Shared bundle metadata, also used by the standalone app builders.
# The profile owns the app version (data/profiles/<id>.json, app_version); its game manifest owns
# the game version. Without a profile loaded, this loads the default one (scripts/profile.sh).
VERSION_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
if [ -z "${PROFILE_APP_VERSION:-}" ] || [ -z "${PROFILE_GAME_DATA:-}" ]; then
    ROOT="${ROOT:-$VERSION_ROOT}"
    . "$VERSION_ROOT/scripts/profile.sh" || return 1 2>/dev/null || exit 1
fi
VERSION_INFO="$(python3 - "$VERSION_ROOT" <<'PY'
import json
import os
from pathlib import Path
import re
import sys

root = Path(sys.argv[1])
version = os.environ.get("PROFILE_APP_VERSION", "")
if not re.fullmatch(r"(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)", version):
    sys.exit("the profile's app_version must be major.minor.patch")
major, minor, patch = map(int, version.split("."))
if minor >= 100 or patch >= 100:
    sys.exit("the app version's minor and patch must be below 100 for the build number formula")
build = os.environ.get("APP_BUILD") or str(major * 10000 + minor * 100 + patch)
if not re.fullmatch(r"[1-9][0-9]*", build):
    sys.exit("APP_BUILD must be a positive integer")
game_file = os.environ["PROFILE_GAME_DATA"]
game = json.loads((root / game_file).read_text())["version"]
print(version, build, game)
PY
)" || return 1
read -r APP_VERSION APP_BUILD GAME_VERSION <<< "$VERSION_INFO"
export APP_VERSION APP_BUILD GAME_VERSION
