# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 R. Luke DuBois
# The host tests' Linux side on macOS (tests/run_tests_mac.sh): an ELF compiler with ASan / UBSan, Python with Pillow (tests/shot.py: the PNGs) (the web tests run on the Mac: its Node is newer).
# The host's own architecture (arm64 on Apple silicon): the host tests are plain C, no JieLi tools in here.
FROM debian:bookworm-slim
RUN apt-get update -qq \
 && apt-get install -y -qq --no-install-recommends gcc libc6-dev python3 python3-pil \
 && rm -rf /var/lib/apt/lists/*
WORKDIR /work
