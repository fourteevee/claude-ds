#!/bin/bash
# Tests the on-device C compiler: its ARM output runs in tools/armemu.c and must
# behave like the same program built with GCC. Usage: MBEDTLS=... run_cc_tests.sh [programs] [seed]
set -e
cd "$(dirname "$0")/.."
: "${MBEDTLS:?set MBEDTLS to an Mbed TLS 3.6 source tree with built libraries}"
OUT=${OUT:-/tmp/claudeds-tests}; mkdir -p "$OUT/cc"; T=$OUT/cc
CF="-std=gnu11 -Wall -Wextra -O1 -g -fsanitize=address,undefined -Isource -I$MBEDTLS/include -DFIXTURES=\"x\""
gcc $CF -o "$T/cc_run" tools/cc_run.c tools/armemu.c tools/host_platform.c tools/mock_net.c \
    source/{cc,program,config,unzip,cJSON,url,textutil,photo}.c "$MBEDTLS/library/libmbedcrypto.a"
for t in tools/cc_tests/*.c; do
  n=$(basename "$t" .c)
  gcc -w -fwrapv -fsigned-char -include tools/cc_tests/shim.h -o "$T/$n" "$t"
  { set +e; "$T/$n"; echo "exit $?"; set -e; } > "$T/$n.want"
  STATS=1 "$T/cc_run" "$t" > "$T/$n.got" || true
  # Not "diff && echo": a failing command in an && chain does not stop a "set -e" script.
  diff "$T/$n.want" "$T/$n.got" || { echo "compiler test $n: differs from GCC"; exit 1; }
  echo "compiler test $n: same as GCC"
done
# Programs that must end with a clear message ("// want: text" in the file), never outside the sandbox.
for t in tools/cc_tests/bad/*.c; do
  MAXSEC=2 "$T/cc_run" "$t" > "$T/bad.got" || true
  want=$(sed -n 's|.*// want: ||p' "$t")
  if [ -z "$want" ] || grep -q ARMEMU "$T/bad.got" || ! grep -qF -- "$want" "$T/bad.got"; then
    echo "compiler test $t: wanted '$want', got:"; cat "$T/bad.got"; exit 1
  fi
done
echo "compiler tests in cc_tests/bad: all stopped with the right message"
python3 tools/cc_tests/fuzz.py "$T/cc_run" tools/cc_tests/shim.h "$T" "${1:-100}" "${2:-1}"
python3 tools/cc_tests/mutate.py "$T/cc_run" "$T" "$(( ${1:-100} * 4 ))" "${2:-1}"
