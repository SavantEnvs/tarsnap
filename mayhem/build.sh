#!/usr/bin/env bash
#
# mayhem/build.sh — tarsnap: two out-of-tree autotools builds from one in-tree `autoreconf`.
#   build/fuzz  ASan+UBSan+SanCov, DWARF 3: tarsnap-keymgmt (legacy target) and tarsnap-mayhem
#               (the real tarsnap CLI with main() renamed, driven by mayhem/tarsnap_mayhem_main.c).
#   build/test  normal flags: the binaries upstream's tests/test_tarsnap.sh runs (mayhem/test.sh).
# Everything lands under the gitignored /build/ (upstream's own .gitignore), so `git clean -ffdX`
# resets it; re-running on a built tree is an incremental make.
set -euo pipefail
[ -n "${SOURCE_DATE_EPOCH:-}" ] || unset SOURCE_DATE_EPOCH

: "${SANITIZER_FLAGS=-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer}"
: "${DEBUG_FLAGS:=-g -gdwarf-3}"
: "${CC:=clang}" ; : "${CXX:=clang++}" ; : "${LIB_FUZZING_ENGINE:=-fsanitize=fuzzer}"
: "${MAYHEM_JOBS:=$(nproc)}"
: "${COVERAGE_FLAGS=}"
export SANITIZER_FLAGS DEBUG_FLAGS CC CXX LIB_FUZZING_ENGINE MAYHEM_JOBS COVERAGE_FLAGS

: "${SRC:=/mayhem}"
cd "$SRC"

# configure, Makefile.in, config.h.in, ... are gitignored upstream; regenerate when missing.
[ -x configure ] && [ -f Makefile.in ] || autoreconf -if

# SanCov on the project itself (no libFuzzer main: these are file-input targets).
# Three UBSan checks are relaxed because they fire on EVERY input in benign idioms, which (halting)
# would make every target unfuzzable: nonnull-attribute (memcpy(dst, NULL, 0) in
# libcperciva/datastruct/elasticarray.c), pointer-overflow (NULL + 0 in libarchive/archive_read.c),
# shift-base (byte << 24 into int in libarchive/archive_endian.h, lib/datastruct/patricia.c).
# ASan and the rest of UBSan stay on and halting.
UBSAN_RELAX="-fno-sanitize=nonnull-attribute,pointer-overflow,shift-base"
FUZZ_CFLAGS="$SANITIZER_FLAGS $UBSAN_RELAX -fsanitize=fuzzer-no-link $DEBUG_FLAGS -O1"

configure_in() {  # <dir> <cflags> [ldflags]
  local dir="$1" cflags="$2" ldflags="${3:-}"
  mkdir -p "$dir"
  if [ ! -f "$dir/Makefile" ]; then
    (cd "$dir" && "$SRC/configure" CC="$CC" CFLAGS="$cflags" LDFLAGS="$ldflags")
  fi
}

# --- 1) sanitized fuzz build --------------------------------------------------------------
configure_in build/fuzz "$FUZZ_CFLAGS" "$SANITIZER_FLAGS $UBSAN_RELAX -fsanitize=fuzzer-no-link"
make -C build/fuzz -j"$MAYHEM_JOBS" all   # `all` also makes BUILT_SOURCES (cpusupport-config.h)

# lsan hook, linked into every target.
$CC $SANITIZER_FLAGS $DEBUG_FLAGS -c mayhem/lsan_off.c -o build/fuzz/mayhem_lsan_off.o

# tarsnap-keymgmt (legacy target): relink with the lsan hook.
km_objs=$(make -s -C build/fuzz -f Makefile -f "$SRC/mayhem/print-var.mk" print-tarsnap_keymgmt_OBJECTS)
km_libs=$(make -s -C build/fuzz -f Makefile -f "$SRC/mayhem/print-var.mk" print-tarsnap_keymgmt_LDADD)
libs=$(make -s -C build/fuzz -f Makefile -f "$SRC/mayhem/print-var.mk" print-LIBS)
(cd build/fuzz && $CC $FUZZ_CFLAGS $SANITIZER_FLAGS -fsanitize=fuzzer-no-link \
   -o tarsnap-keymgmt-mayhem $km_objs mayhem_lsan_off.o $km_libs $libs)

# tarsnap-mayhem: every tarsnap object, bsdtar's main renamed, plus the wrapper main.
objs=$(make -s -C build/fuzz -f Makefile -f "$SRC/mayhem/print-var.mk" print-tarsnap_OBJECTS)
ldadd=$(make -s -C build/fuzz -f Makefile -f "$SRC/mayhem/print-var.mk" print-tarsnap_LDADD)
main_obj=$(printf '%s\n' $objs | grep -E '(^|/)(tarsnap-)?bsdtar\.o$')
[ -n "$main_obj" ] || { echo "build.sh: bsdtar main object not found in: $objs" >&2; exit 1; }
objcopy --redefine-sym main=tarsnap_original_main "build/fuzz/$main_obj" build/fuzz/mayhem_bsdtar_nomain.o
other_objs=$(printf '%s\n' $objs | grep -vxF "$main_obj")
$CC $FUZZ_CFLAGS -DTARSNAP_SRC="\"$SRC\"" -c mayhem/tarsnap_mayhem_main.c -o build/fuzz/mayhem_main.o
(cd build/fuzz && $CC $FUZZ_CFLAGS -o tarsnap-mayhem mayhem_main.o mayhem_bsdtar_nomain.o \
   $other_objs mayhem_lsan_off.o $ldadd $libs)

# --- 2) normal-flag build for upstream's test suite ---------------------------------------
configure_in build/test "-O2 $COVERAGE_FLAGS" "$COVERAGE_FLAGS"
make -C build/test -j"$MAYHEM_JOBS" all

ls -l build/fuzz/tarsnap-mayhem build/fuzz/tarsnap-keymgmt-mayhem build/test/tarsnap
