#!/bin/bash
# Builds and runs the PC-side tests. Needs a host build of Mbed TLS 3.6.x:
#   MBEDTLS=/path/to/mbedtls (with library/*.a built) ./tools/run_host_tests.sh
set -e
cd "$(dirname "$0")"
: "${MBEDTLS:?set MBEDTLS to an Mbed TLS 3.6 source tree with built libraries}"
./fetch_fixtures.sh
S=../source
CF="-DFIXTURES=\"$(pwd)/fixtures\" -std=gnu11 -Wall -Wextra -O1 -g -fsanitize=address,undefined -I$S -I$MBEDTLS/include"
NEW="$S/cc.c $S/program.c $S/armasm.c $S/rompatch.c $S/rescue.c $S/download.c armemu.c"
OUT=${OUT:-/tmp/claudeds-tests}; mkdir -p "$OUT"
gcc $CF -o "$OUT/test_unit" test_unit.c host_platform.c mock_net.c $S/claude.c $S/tools.c $S/config.c $S/textutil.c $S/cJSON.c $S/applog.c \
    $S/homebrew.c $S/unzip.c $S/url.c $S/photo.c $NEW $MBEDTLS/library/libmbedcrypto.a
gcc $CF -o "$OUT/test_live" test_live.c host_platform.c $S/net.c $S/url.c $S/cJSON.c \
    $MBEDTLS/library/libmbedtls.a $MBEDTLS/library/libmbedx509.a $MBEDTLS/library/libmbedcrypto.a
(cd "$OUT" && ./test_unit)
python3 -I -c "from PIL import Image; im=Image.open('/tmp/claudeds-test.jpg'); im.load(); print('JPEG decodes:', im.size, im.mode)"
(cd "$OUT" && ./test_live)
# Compiler, assembler and ROM patcher
gcc $CF -o "$OUT/tool_cli" tool_cli.c host_platform.c mock_net.c $S/tools.c $S/homebrew.c $S/config.c $S/unzip.c $S/cJSON.c $S/url.c \
    $S/textutil.c $S/photo.c $NEW $MBEDTLS/library/libmbedcrypto.a
gcc $CF -o "$OUT/asm_check" asm_check.c $S/armasm.c
OUT="$OUT" ./run_cc_tests.sh 60 1
python3 test_asm.py "$OUT/asm_check" "$OUT"
python3 test_rom.py "$OUT/tool_cli" "$OUT"
python3 test_files.py "$OUT/tool_cli" "$OUT"
python3 test_rescue.py "$OUT/tool_cli" "$OUT"
# Swipe typing
gcc $CF -o "$OUT/test_swipe" test_swipe.c $S/swipe.c -lm
"$OUT/test_swipe"
# JPEG decoder and photo picker
gcc $CF -o "$OUT/test_gallery" test_gallery.c host_platform.c $S/gallery.c $S/jpeg.c $S/photo.c
python3 test_gallery.py "$OUT/test_gallery" "$OUT"
# UI screenshots (both screens) for visual checks
gcc $CF -Wno-format-truncation -o "$OUT/ui_preview" ui_preview.c $S/ui.c $S/swipe.c $S/gfx.c $S/png.c $S/textutil.c $S/photo.c
mkdir -p "$OUT/ui"
(cd "$OUT" && ./ui_preview ui > ui.log)
if grep WRONG "$OUT/ui.log"; then exit 1; fi
echo "UI previews in $OUT/ui"
# Voice input against a local server
# Live downloads through the DSi download code (GitHub redirect, Universal-DB, host allowlist)
gcc $CF -o "$OUT/test_voice" test_voice.c host_platform.c $S/voice.c $S/net.c $S/url.c $S/cJSON.c $S/config.c \
    $MBEDTLS/library/libmbedtls.a $MBEDTLS/library/libmbedx509.a $MBEDTLS/library/libmbedcrypto.a -lm
python3 test_voice.py "$OUT/test_voice" "$OUT"
gcc $CF -o "$OUT/test_download" test_download.c host_platform.c $S/net.c $S/url.c $S/homebrew.c $S/unzip.c $S/cJSON.c $S/config.c $S/textutil.c \
    $MBEDTLS/library/libmbedtls.a $MBEDTLS/library/libmbedx509.a $MBEDTLS/library/libmbedcrypto.a
(cd "$OUT" && ./test_download)
# PC chat client (build only; run it by hand with a real config)
gcc $CF -o "$OUT/host_repl" host_repl.c $S/claude.c $S/tools.c $S/config.c $S/textutil.c $S/cJSON.c $S/applog.c \
    $S/homebrew.c $S/unzip.c $S/url.c $S/net.c $S/photo.c $NEW \
    $MBEDTLS/library/libmbedtls.a $MBEDTLS/library/libmbedx509.a $MBEDTLS/library/libmbedcrypto.a
echo "host_repl builds"
