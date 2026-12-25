#!/bin/bash
# Usage: install_claudeds.sh <sd root>
# Adds Claude DS to a hiyaCFW SD card. Only adds files: never deletes anything
# and never overwrites an existing file that differs (use update_claudeds.sh).
set -euo pipefail
R="${1:?usage: install_claudeds.sh <sd root>}"; R="${R%/}"
PKG="$(cd "$(dirname "$0")/.." && pwd)/install-package"
[ -f "$PKG/ClaudeDS.dsi" ] || { echo "Build first: make && python3 tools/package.py"; exit 1; }
[ -f "$R/hiya.dsi" ] && [ -d "$R/title/00030004" ] || { echo "Not a hiyaCFW SD card: $R"; exit 1; }
n=0; for g in 00030004 00030005 00030015; do [ -d "$R/title/$g" ] && n=$((n+$(ls "$R/title/$g" | wc -l))); done
if [ ! -d "$R/title/00030004/4b434c45" ] && [ "$n" -ge 39 ]; then
  echo "The DSi Menu already has $n of 39 icons. Remove one first."; exit 1
fi
put() {  # put <src> <dst>
  if [ -e "$2" ]; then
    if cmp -s "$1" "$2"; then echo "same:    $2"; else echo "SKIPPED (exists, differs): $2"; fi
  else cp "$1" "$2"; cmp "$1" "$2"; echo "added:   $2"; fi
}
mkdir -p "$R/title/00030004/4b434c45/content" "$R/_nds/claude"
put "$PKG/title/00030004/4b434c45/content/00000000.app" "$R/title/00030004/4b434c45/content/00000000.app"
put "$PKG/title/00030004/4b434c45/content/title.tmd"    "$R/title/00030004/4b434c45/content/title.tmd"
put "$PKG/ClaudeDS.dsi" "$R/ClaudeDS.dsi"
mkdir -p "$R/_nds/claude/music"
for m in "$PKG"/_nds/claude/music/*.cda; do put "$m" "$R/_nds/claude/music/$(basename "$m")"; done
put "$PKG/_nds/claude/config.ini.example" "$R/_nds/claude/config.ini.example"
[ -f "$R/_nds/claude/config.ini" ] && echo "kept existing config.ini" || echo "Next: copy config.ini.example to config.ini and add your API key."
