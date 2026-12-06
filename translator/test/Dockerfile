# Copyright The Phorepoc Authors
# SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later
# The translator's test bench: qemu user mode runs the A32 reference and the translated AArch64 code on any host.
FROM debian:bookworm-slim
RUN apt-get update && apt-get install -y --no-install-recommends qemu-user gcc-arm-linux-gnueabi gcc-aarch64-linux-gnu g++-aarch64-linux-gnu \
    g++ make python3 libc6-dev-armel-cross libc6-dev-arm64-cross && rm -rf /var/lib/apt/lists/*
