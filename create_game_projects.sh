#!/usr/bin/env bash
# Generates makefiles for a game: <name>_<platform>.mak.  create_game_projects.bat
# for Linux.
#
#   ./create_game_projects.sh <hl2|episodic|lostcoast|hl2mp|portal|...> [linux64|linuxarm64]
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")"

if [[ $# -lt 1 ]]; then
  echo "Please pass game name as first argument." >&2
  exit 1
fi

game="$1"
platform="${2:-linux64}"
case "$platform" in
  linux64 | linuxarm64) ;;
  *)
    echo "Unknown platform '$platform'. Supported linux64 and linuxarm64." >&2
    exit 1
    ;;
esac

[[ -x devtools/bin/vpc ]] || ./build_vpc.sh

# /define:SDL: $SDL is a macro, and VPC does not replace macros in a condition
# which also has $LINUX or $POSIX in it ([$SDL && $LINUXALL]).
devtools/bin/vpc "/$platform" /define:WORKSHOP_IMPORT_DISABLE /define:SIXENSE_DISABLE /define:NO_X360_XDK /define:RAD_TELEMETRY_DISABLED /define:DISABLE_ETW /define:NO_STEAM /define:NO_ATI_COMPRESS /define:NO_NVTC /define:SDL /no_ceg /nofpo "/$game" +game /mksln "${game}_$platform"
