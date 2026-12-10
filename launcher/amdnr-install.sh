#!/usr/bin/env bash
# Installer / Uninstaller for AMDNR on Linux (Proton + ROCm).
#
# Usage:
#   ./launcher/amdnr-install.sh install \
#       --game-dir "/path/to/game/bin/x64" \
#       --prefix   "/path/to/compatdata/<appid>/pfx" \
#       --amdnr-dir "/path/to/extracted/amdnr-zips" \
#       [--proxy dxgi] [--vkd3d-dir /path/to/patched-vkd3d]
#
#   ./launcher/amdnr-install.sh uninstall \
#       --game-dir "/path/to/game/bin/x64" \
#       --prefix   "/path/to/compatdata/<appid>/pfx"

set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="$(cd -- "$SCRIPT_DIR/.." && pwd)"

ACTION="${1:-}"
shift || true

GAME_DIR=""
PREFIX=""
AMDNR_DIR=""
VKD3D_DIR=""
PROXY="dxgi"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --game-dir)  GAME_DIR="$2"; shift 2 ;;
        --prefix)    PREFIX="$2"; shift 2 ;;
        --amdnr-dir) AMDNR_DIR="$2"; shift 2 ;;
        --vkd3d-dir) VKD3D_DIR="$2"; shift 2 ;;
        --proxy)     PROXY="$2"; shift 2 ;;
        *) echo "Unknown arg: $1" >&2; exit 2 ;;
    esac
done

[[ -n "$ACTION" && -n "$GAME_DIR" && -n "$PREFIX" ]] || {
    echo "Usage: $0 <install|uninstall> --game-dir <dir> --prefix <pfx> [--amdnr-dir <dir>] [--vkd3d-dir <dir>] [--proxy dxgi]" >&2
    exit 2
}

SYS32="$PREFIX/drive_c/windows/system32"
BACKUP="$GAME_DIR/AMDNR_linux_backup"

if [[ "$ACTION" == "uninstall" ]]; then
    echo "Removing amdnr-linux from $GAME_DIR and $SYS32..."
    rm -f "$SYS32/amdhip64_7.dll" "$SYS32/amdhip64_6.dll"
    rm -f "$GAME_DIR/${PROXY}.dll" "$GAME_DIR/OptiScaler.ini" \
          "$GAME_DIR/LmxxfNrRuntime.dll" "$GAME_DIR/LmxxfNrRuntime.pak" \
          "$GAME_DIR/MochizukiNrRuntime.dll" "$GAME_DIR/d3d12core.dll"
    rm -rf "$GAME_DIR/OptiScaler" "$GAME_DIR/dlssnr-amd"
    if [[ -d "$BACKUP" ]]; then
        cp -a "$BACKUP/." "$GAME_DIR/"
        rm -rf "$BACKUP"
        echo "Restored backed-up files from $BACKUP."
    fi
    echo "Uninstall complete."
    exit 0
fi

[[ "$ACTION" == "install" ]] || { echo "Unknown action: $ACTION" >&2; exit 2; }
[[ -d "$GAME_DIR" ]] || { echo "Game dir not found: $GAME_DIR" >&2; exit 1; }
[[ -d "$SYS32" ]]    || { echo "Proton prefix system32 not found: $SYS32" >&2; exit 1; }
[[ -f "$REPO_DIR/build/amdhip64_7.dll" && -f "$REPO_DIR/build/libamdnr_hip_bridge.so" ]] || {
    echo "Bridge not built yet. Running 'make' in $REPO_DIR..."
    make -C "$REPO_DIR"
}

mkdir -p "$BACKUP"
backup_if_exists() {
    local f="$1"
    if [[ -e "$GAME_DIR/$f" && ! -e "$BACKUP/$f" ]]; then
        mv "$GAME_DIR/$f" "$BACKUP/$f"
    fi
}

# 1. Install Windows-to-Linux HIP trampoline DLLs into Proton prefix System32
#    (OptiScaler's [HIPOWNER] check expects amdhip64_7.dll in System32, not beside the game)
cp -f "$REPO_DIR/build/amdhip64_7.dll" "$SYS32/amdhip64_7.dll"
cp -f "$REPO_DIR/build/amdhip64_6.dll" "$SYS32/amdhip64_6.dll"
echo "Installed amdhip64_7.dll + amdhip64_6.dll -> $SYS32"

# 2. Install patched vkd3d-proton d3d12.dll + d3d12core.dll (enables D3D12_HEAP_FLAG_SHARED buffer export)
if [[ -n "$VKD3D_DIR" && -f "$VKD3D_DIR/d3d12core.dll" ]]; then
    if [[ -f "$VKD3D_DIR/d3d12.dll" && "$PROXY" != "d3d12" ]]; then
        backup_if_exists "d3d12.dll"
        cp -f "$VKD3D_DIR/d3d12.dll" "$GAME_DIR/d3d12.dll"
    fi
    backup_if_exists "d3d12core.dll"
    cp -f "$VKD3D_DIR/d3d12core.dll" "$GAME_DIR/d3d12core.dll"
    echo "Installed patched vkd3d-proton (d3d12.dll + d3d12core.dll) -> $GAME_DIR"
fi

# 3. Install AMDNR release files (if --amdnr-dir provided)
if [[ -n "$AMDNR_DIR" ]]; then
    if [[ -f "$AMDNR_DIR/AMDNR-v0.3.5.8.30.zip" ]]; then
        TMP="$(mktemp -d)"
        trap 'rm -rf "$TMP"' EXIT
        unzip -qo "$AMDNR_DIR/AMDNR-v0.3.5.8.30.zip" -d "$TMP"
        backup_if_exists "${PROXY}.dll"
        cp -f "$TMP/OptiScaler.dll" "$GAME_DIR/${PROXY}.dll"
        if [[ ! -f "$GAME_DIR/OptiScaler.ini" ]]; then
            cp -f "$TMP/OptiScaler.ini" "$GAME_DIR/OptiScaler.ini"
        fi
        if [[ -d "$TMP/OptiScaler" ]]; then
            mkdir -p "$GAME_DIR/OptiScaler"
            cp -rf "$TMP/OptiScaler/." "$GAME_DIR/OptiScaler/"
        fi
        echo "Installed AMDNR OptiScaler.dll as ${PROXY}.dll -> $GAME_DIR"
    fi

    if [[ -f "$AMDNR_DIR/AMDNR-lmxxf-0.4.6.2.zip" ]]; then
        unzip -qo "$AMDNR_DIR/AMDNR-lmxxf-0.4.6.2.zip" LmxxfNrRuntime.dll LmxxfNrRuntime.pak -d "$GAME_DIR"
        echo "Installed lmxxf 0.4.6.2 (LmxxfNrRuntime.dll + LmxxfNrRuntime.pak) -> $GAME_DIR"
    fi

    if [[ -f "$AMDNR_DIR/AMDNR-Mochi-0.1.1-component.zip" ]]; then
        unzip -qo "$AMDNR_DIR/AMDNR-Mochi-0.1.1-component.zip" -d "$GAME_DIR"
        echo "Installed Mochi 0.1.1 (MochizukiNrRuntime.dll + shaders) -> $GAME_DIR"
    fi
fi

echo ""
echo "=== Install Complete ==="
echo "Set your Steam Launch Options for this game to:"
echo "  AMDNR_PROXY_DLL=${PROXY} \"$REPO_DIR/launcher/amdnr-launch.sh\" %command%"
echo ""
echo "In game: press Insert to open the AMDNR menu, enable Neural Rendering (lmxxf or Mochi)."
