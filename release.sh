#!/usr/bin/env bash
# Writes the source release, the files install.sh needs: ./release.sh <output .tar.gz>
set -euo pipefail
out=${1:?usage: release.sh <output .tar.gz>}
cd "$(dirname "$0")"
version=$(sed -n 's/^version = "\(.*\)"/\1/p' pengvin/mod.toml)
git archive --format=tar.gz --prefix="vi-emotes-pengvin-v$version/" -o "$out" HEAD \
    install.sh README.md LICENSE pengvin poseplug/src scripts/vi_emotes.luau scripts/lib 'scripts/vi_emotes/ui/*.wav'
ls -l "$out"
