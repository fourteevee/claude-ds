#!/bin/bash
# Downloads the two homebrew files the tests use. They are not in this repository
# because they are other people's work without a stated licence.
set -euo pipefail
cd "$(dirname "$0")"; mkdir -p fixtures; cd fixtures
get() { # get <file> <sha256> <url>
  if [ ! -f "$1" ]; then curl -fsSL -o "$1.part" "$3"; echo "$2  $1.part" | sha256sum -c --quiet; mv "$1.part" "$1"; fi
}
get NitroSwan.zip 858e01adb3f341389877f65124c6c0cd644dfdfd036f16ede98a05d7dfad9d3a \
    https://github.com/FluBBaOfWard/NitroSwan/releases/download/v0.7.8/NitroSwan.zip
get PixelDoodle.nds 0894780e2f70dc54f827a9763c1d60535a589c6895029654cdba15f776b4e24a \
    https://github.com/ArmstrongThomas/PixelDoodle/releases/download/v0.24.0/PixelDoodle.nds
