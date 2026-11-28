#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 R. Luke DuBois
# tests/vocoder_ref.h from the author's gen~ export (not in this repository: Cycling '74's export licence).
#   tools/gen_vocoder_ref.sh [EXPORT_DIR]     (default ../sources/lukevocoder: Vocoder.cpp, Vocoder.h, gen_dsp/)
set -e
cd "$(dirname "$0")/.."
SRC="${1:-../sources/lukevocoder}"
[ -f "$SRC/Vocoder.cpp" ] || { echo "gen_vocoder_ref: no $SRC/Vocoder.cpp"; exit 1; }
mkdir -p build/host
${CXX:-c++} -O1 -w -std=c++11 -DGENLIB_NO_JSON -I"$SRC" -I"$SRC/gen_dsp" -Itests -o build/host/vocoder_ref \
    tools/vocoder_ref.cpp "$SRC/Vocoder.cpp" "$SRC/gen_dsp/genlib.cpp"
build/host/vocoder_ref tests/vocoder_ref.h
echo "gen_vocoder_ref: tests/vocoder_ref.h ($(wc -c < tests/vocoder_ref.h | tr -d ' ') B)"
