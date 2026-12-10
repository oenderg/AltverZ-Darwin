#!/bin/bash
# The mod's CDN archive, live from its host (`cdn_url` in the profile's game data file), for the
# copy the apps carry: the game downloads it again at every start, and the carried copy is what it
# has when the host or the network is down.
#
#   PROFILE=altverz scripts/fetch-cdn.sh <out.tar>
#
# Fails, leaving nothing at <out.tar>, when the host does not answer or what it sends is not a
# gzipped tar of the game's .rton files. The build workflow then takes the copy kept in the
# build-inputs draft (docs/RELEASING.md).
set -euo pipefail
out="$1"
. "$(dirname "$0")/profile.sh"
url="$(python3 -c "import json,sys; print(json.load(open(sys.argv[1]))['cdn_url'])" "$PROFILE_GAME_DATA")"
rm -f "$out"
if ! curl -fsSL --retry 3 --max-time 120 -o "$out.part" "$url"; then
    echo "fetch-cdn: $url did not answer" >&2; rm -f "$out.part"; exit 1
fi
if ! tar -tzf "$out.part" 2>/dev/null | grep -qi '\.rton$'; then
    echo "fetch-cdn: $url sent something other than the CDN archive" >&2; rm -f "$out.part"; exit 1
fi
mv "$out.part" "$out"
echo "fetch-cdn: $out from $url ($(wc -c < "$out" | tr -d ' ') bytes)"
