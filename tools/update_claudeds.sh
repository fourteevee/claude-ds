#!/bin/bash
# Usage: update_claudeds.sh <sd root> <backup dir>
# Replaces only the Claude DS program files, the music and config.ini.example (never
# config.ini); the old versions go to the backup dir.
set -euo pipefail
R="${1%/}"; B="$2"; PKG="$(cd "$(dirname "$0")/.." && pwd)/install-package"
[ -f "$R/hiya.dsi" ] && [ -d "$R/title/00030004/4b434c45" ] || { echo "Claude DS not installed on $R"; exit 1; }
for f in title/00030004/4b434c45/content/00000000.app title/00030004/4b434c45/content/title.tmd ClaudeDS.dsi \
         _nds/claude/config.ini.example $(cd "$PKG" && ls _nds/claude/music/*.cda); do
  mkdir -p "$R/$(dirname "$f")"
  if [ -f "$R/$f" ] && cmp -s "$PKG/$f" "$R/$f"; then echo "same:    $f"; continue; fi
  [ -f "$R/$f" ] && { mkdir -p "$B/$(dirname "$f")"; cp -a "$R/$f" "$B/$f"; }
  cp "$PKG/$f" "$R/$f"; cmp "$PKG/$f" "$R/$f" && echo "updated: $f"
done
