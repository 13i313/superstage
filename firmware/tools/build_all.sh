#!/bin/bash
# Builds every Superstage firmware image, encodes the WAVs and verifies them
# (bootloader decoder at four gains, CV-amount flash store in emulation).
#   superstage/firmware/tools/build_all.sh
set -e
cd "$(dirname "$0")/../../../eurorack"
TC=$PWD/../toolchain/arm-gnu-toolchain-13.3.rel1-darwin-arm64-arm-none-eabi/
PY=../toolchain/pyenv/bin/python
OUT=../superstage/firmware/build_output
S=$(mktemp -d)
c++ -std=c++11 -O2 -I. -o $S/verify_wav ../superstage/firmware/tools/verify_wav.cc stm_audio_bootloader/qpsk/demodulator.cc stm_audio_bootloader/qpsk/packet_decoder.cc
T=../superstage/firmware/tools/cvstore_test/cvstore_test.py

size_line() {
  "${TC}bin/arm-none-eabi-size" build/stages/stages.elf | tail -1 | awk '{print "flash " $1+$2 " bytes, RAM " $2+$3 " bytes"}'
}


build() {
  rm -rf build/stages
  make -f stages/makefile TOOLCHAIN_PATH=$TC PROJECT_CONFIGURATION="$2" -j8 bin hex >/dev/null 2>$S/e.txt || { grep error: $S/e.txt; exit 1; }
  $PY ../superstage/firmware/tools/qpsk_encoder_py3.py -t stm32f3 -k -s 48000 -b 12000 -c 6000 -p 256 build/stages/stages.bin
  echo "$1: $(size_line)"
  for g in 0.25 0.5 1 2; do
    $S/verify_wav build/stages/stages.wav build/stages/stages.bin $g | tail -1
  done
  $PY $T build/stages/stages.elf 256 | tail -1
  # The full build (stock + Superstage) is too big for a 128 KB chip.
  if [ "$1" != superstage_full ]; then $PY $T build/stages/stages.elf 128 | tail -1; fi
  cp build/stages/stages.bin $OUT/$1.bin
  cp build/stages/stages.wav $OUT/$1.wav
  if [ "$1" = superstage ]; then cp build/stages/stages.hex $OUT/$1.hex; fi
}
build superstage_profile "-DSUPERSTAGE_ONLY -DSUPERSTAGE_PROFILE"
build superstage "-DSUPERSTAGE_ONLY"
# 1.5x DAC rate (-DSUPERSTAGE_DAC_UPSAMPLE) sounded worse on the Steps; not built.
build superstage_full ""
$PY -c "import wave;w=wave.open('$OUT/superstage.wav');print('WAV length %.0f s' % (w.getnframes()/w.getframerate()))"
git diff f4cfa76 -- stages > ../superstage/firmware/superstage.patch
cd ../eurorack-stock
git apply --check ../superstage/firmware/superstage.patch && echo PATCH_OK
