#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 R. Luke DuBois
# The host tests on macOS. Run from the repo root after ./build.sh:
#   tests/run_tests_mac.sh
# Apple's compiler makes Mach-O, which refuses the platform's ELF sections (section(".pool"), ".noinit"), so
# tests/run_tests.sh runs unchanged in a Linux container (tests/docker/Dockerfile: gcc, Python; Docker Desktop must
# be running). The container has no Node and no Emscripten, so the web part (the installer, the browser emulator)
# runs here, natively, with the same commands as in run_tests.sh. The last line is ALL HOST TESTS PASSED or HOST TESTS FAILED, as there.
cd "$(dirname "$0")/.."
[ -f build/firmware.fwsc ] || { echo "run ./build.sh first"; exit 1; }
docker info >/dev/null 2>&1 || { echo "run_tests_mac.sh: Docker is not running (open -a Docker)"; exit 1; }
IMG=fm1-host-tests:bookworm-c2
docker image inspect "$IMG" >/dev/null 2>&1 || docker build -q -t "$IMG" tests/docker >/dev/null || exit 1

fail=0
echo "======== Linux container: tests/run_tests.sh"
docker run --rm -v "$PWD:/work" -w /work "$IMG" sh tests/run_tests.sh || fail=1

echo "======== macOS: the web tests"
[ -z "${EMSDK:-}" ] && [ -f "$HOME/emsdk/emsdk_env.sh" ] && . "$HOME/emsdk/emsdk_env.sh" >/dev/null 2>&1
if ! command -v emcc >/dev/null 2>&1 || ! command -v node >/dev/null 2>&1; then
    echo "== browser emulator: no emcc or node here, web tests not run (. ~/emsdk/emsdk_env.sh)"; fail=1
else
    echo "== installer: package format, update protocol, the page"
    node web/test_web.mjs || fail=1
    echo "== browser emulator: the app to WebAssembly (build/emu)"
    sh web/emu/build.sh || fail=1
    echo "== browser emulator: boot, screen, keys, buttons, knobs, MIDI, speed"
    node web/emu/emu_test.mjs build/emu/emu.wasm || fail=1
fi

[ $fail -eq 0 ] && echo "ALL HOST TESTS PASSED" || { echo "HOST TESTS FAILED"; exit 1; }
