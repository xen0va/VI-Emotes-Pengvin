#!/usr/bin/env bash
# Builds VI Emotes for PengVIn and installs it into PengVIn's mods folder:
#   ./install.sh [mods folder]
# The animations, songs and icons come from the original's v1.2 release, which this downloads
# (about 550 MB) unless VI_EMOTES_ZIP names a copy, or ~/Downloads holds one.
set -euo pipefail

TAG=v1.2
SHA256=f136b309967cb37b3b211f53b458a9f1582f092223cffb7d103cce17457e4661
URL="https://github.com/skicarver522/VI-Emotes/releases/download/$TAG/VI-Emotes-$TAG.zip"
ID=vi-emotes

cd "$(dirname "$0")"
here=$PWD
for tool in cargo c++ python3 curl sha256sum; do
    command -v "$tool" >/dev/null || { echo "install.sh needs $tool" >&2; exit 1; }
done

# The mods folder: the argument, PengVIn's setting, or its default.
mods=${1:-}
config=${XDG_CONFIG_HOME:-$HOME/.config}/PengVIn/config.toml
if [[ -z $mods && -f $config ]]; then
    mods=$(sed -n 's/^[[:space:]]*mods[[:space:]]*=[[:space:]]*"\(.*\)"[[:space:]]*$/\1/p' "$config" | head -n1)
fi
mods=${mods:-${XDG_DATA_HOME:-$HOME/.local/share}/PengVIn/mods}
if pgrep -f game_scarlett_master >/dev/null; then
    echo "Close the game first: it loads mods when it starts." >&2
    exit 1
fi
echo "Mods folder: $mods"
mkdir -p "$mods"

echo "Building..."
(cd pengvin && cargo build --release --locked --target-dir target)

# The release archive: a given copy, one in ~/Downloads, one kept from before, or a download.
cache=${XDG_CACHE_HOME:-$HOME/.cache}/vi-emotes-pengvin
zip=${VI_EMOTES_ZIP:-}
if [[ -z $zip && -f $HOME/Downloads/VI-Emotes-$TAG.zip ]]; then
    zip=$HOME/Downloads/VI-Emotes-$TAG.zip
fi
if [[ -z $zip ]]; then
    zip=$cache/VI-Emotes-$TAG.zip
    if [[ ! -f $zip ]] || ! echo "$SHA256  $zip" | sha256sum -c --status; then
        mkdir -p "$cache"
        echo "Downloading $URL"
        curl -fL -# --proto '=https' -o "$zip.part" "$URL"
        mv "$zip.part" "$zip"
    fi
fi
[[ -f $zip ]] || { echo "$zip does not exist" >&2; exit 1; }
echo "$SHA256  $zip" | sha256sum -c --status || { echo "$zip is not VI-Emotes $TAG (checksum differs)" >&2; exit 1; }

# Laid out beside the old copy under a name PengVIn skips, then swapped in.
new=$mods/.$ID-new
rm -rf "$new"
trap 'rm -rf "$new"' EXIT
mkdir -p "$new/scripts/lib" "$new/scripts/vi_emotes/ui"
echo "Unpacking the animations, songs and icons..."
python3 -I - "$zip" "$new/scripts" <<'PY'
import os, shutil, sys, zipfile
src, dest = sys.argv[1], sys.argv[2]
n = 0
with zipfile.ZipFile(src) as z:
    for info in z.infolist():
        parts = info.filename.split("/")
        if info.is_dir() or parts[:2] != ["scripts", "vi_emotes"] or len(parts) < 4:
            continue
        if ".." in parts or "\\" in info.filename or parts[2] not in ("poses", "rdr"):
            continue
        name = parts[-1]
        if not name.endswith((".png", ".wav", ".vian")) or name.endswith("_rdr.png"):
            continue
        # Office Chariot needs a chair this port cannot spawn yet.
        if "officechariot" in parts[3]:
            continue
        out = os.path.join(dest, *parts[1:])
        os.makedirs(os.path.dirname(out), exist_ok=True)
        with z.open(info) as f, open(out, "wb") as o:
            shutil.copyfileobj(f, o)
        n += 1
print(f"{n} files")
PY
cp pengvin/target/release/libvi_emotes.so pengvin/mod.toml README.md "$new/"
cp LICENSE "$new/LICENSE"
cp pengvin/vendor/pengvin-mod/LICENSE "$new/LICENSE.GPL-3.0"
cp scripts/vi_emotes.luau "$new/scripts/"
cp scripts/lib/*.luau "$new/scripts/lib/"
cp scripts/vi_emotes/ui/*.wav "$new/scripts/vi_emotes/ui/"

old=$mods/.$ID-old
rm -rf "$old"
[[ -e $mods/$ID ]] && mv "$mods/$ID" "$old"
mv "$new" "$mods/$ID"
rm -rf "$old"
trap - EXIT
echo "Installed to $mods/$ID"
echo "Switch it on in the PengVIn launcher's Mods page (it keeps its switch when reinstalled)."
