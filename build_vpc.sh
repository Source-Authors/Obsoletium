#!/usr/bin/env bash
# Builds VPC and installs it to devtools/bin.  build_vpc.bat for Linux.
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")"

cmake -G Ninja -S external/vpc -B external/vpc/out -DCMAKE_BUILD_TYPE=Release
cmake --build external/vpc/out
# Only the binary: install also puts LICENSE, README, ... into devtools.
mkdir -p devtools/bin
cp -f external/vpc/out/vpc devtools/bin/vpc
