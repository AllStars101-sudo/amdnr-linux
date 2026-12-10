#!/usr/bin/env bash
# Steam / Proton launch wrapper for AMDNR on Linux (amdnr-linux).
#
# Set as your game's Steam Launch Options:
#   /path/to/amdnr-linux/launcher/amdnr-launch.sh %command%
#
# Optional environment variables:
#   AMDNR_HIP_LIB=/opt/rocm/lib/libamdhip64.so.7
#   AMDNR_BRIDGE_LOG=1        # verbose bridge diagnostics on stderr
#   AMDNR_BRIDGE_TRACE=1      # trace every bridged HIP call
#   AMDNR_PROXY_DLL=dxgi      # proxy DLL name installed beside the game (default: dxgi)
#   AMDNR_D3DKMT_REQUEST=0x135 # override Wine d3dkmt_object_open opcode if needed

set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="$(cd -- "$SCRIPT_DIR/.." && pwd)"
BRIDGE_DIR="${AMDNR_BRIDGE_DIR:-$REPO_DIR/build}"
BRIDGE_SO="$BRIDGE_DIR/libamdnr_hip_bridge.so"

if [[ ! -f "$BRIDGE_SO" ]]; then
    echo "amdnr-launch.sh: missing $BRIDGE_SO (run 'make' in $REPO_DIR first)" >&2
    exit 1
fi

# Locate ROCm libamdhip64.so.7 on the host
if [[ -z "${AMDNR_HIP_LIB:-}" ]]; then
    for dir in /opt/rocm/core/lib /opt/rocm/lib /usr/lib /usr/lib64 /usr/lib/x86_64-linux-gnu; do
        if [[ -e "$dir/libamdhip64.so.7" ]]; then
            AMDNR_HIP_LIB="$dir/libamdhip64.so.7"
            break
        fi
    done
fi
if [[ -n "${AMDNR_HIP_LIB:-}" ]]; then
    export AMDNR_HIP_LIB
fi

# Expose bridge folder + ROCm installation inside Steam Linux Runtime container
MOUNTS="$BRIDGE_DIR"
case "${AMDNR_HIP_LIB:-}" in
    /opt/rocm/*) MOUNTS="$MOUNTS:/opt/rocm" ;;
    "") [[ -d /opt/rocm ]] && MOUNTS="$MOUNTS:/opt/rocm" ;;
    *) MOUNTS="$MOUNTS:$(dirname "$(readlink -f "$AMDNR_HIP_LIB")")" ;;
esac
export STEAM_COMPAT_MOUNTS="${STEAM_COMPAT_MOUNTS:+$STEAM_COMPAT_MOUNTS:}$MOUNTS"

# Use LD_LIBRARY_PATH + bare filename in LD_PRELOAD so spaces in paths never break ld.so
export LD_LIBRARY_PATH="$BRIDGE_DIR${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export LD_PRELOAD="libamdnr_hip_bridge.so${LD_PRELOAD:+:$LD_PRELOAD}"

# Proxy DLL override (default dxgi=n,b; plus d3d12/d3d12core=n when patched vkd3d-proton is installed)
PROXY="${AMDNR_PROXY_DLL:-dxgi}"
OVERRIDES="${PROXY}=n,b;d3d12=n,b;d3d12core=n,b;amdhip64_7=n;amdhip64_6=n"
export WINEDLLOVERRIDES="${OVERRIDES}${WINEDLLOVERRIDES:+;$WINEDLLOVERRIDES}"

exec "$@"
