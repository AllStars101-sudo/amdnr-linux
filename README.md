# amdnr-linux

Linux / Steam Proton port & zero-copy Windows-to-ROCm HIP bridge for **[AMDNR (`3zwr1/AMD-NR---OptiScaler`)](https://github.com/3zwr1/AMD-NR---OptiScaler)** on AMD Radeon GPUs (RDNA 2 / RDNA 3 / RDNA 4).

## Architecture

AMDNR's Windows suite (`OptiScaler.dll`, `LmxxfNrRuntime.dll` + `LmxxfNrRuntime.pak`, `MochizukiNrRuntime.dll`) fails on Linux/Proton for three specific reasons, all of which `amdnr-linux` solves with 1-to-1 compatibility and zero-copy GPU interop:

1. **Windows-to-Linux ROCm HIP Bridge (`trampoline/amdhip64.c` + `bridge/hip_bridge.c`)**
   - Freestanding Windows x64 PE DLLs (`amdhip64_7.dll`, `amdhip64_6.dll`) installed into the Proton prefix's `drive_c/windows/system32/` (satisfying OptiScaler's `[HIPOWNER]` check).
   - Forwards all 66 HIP functions used by `OptiScaler.dll` and `LmxxfNrRuntime.dll` directly into native Linux `/opt/rocm/lib/libamdhip64.so.7` via Wine's `ntdll!__wine_unix_call_dispatcher` in the same 64-bit address space.
   - Preloads `libamdhip64.so.7` in `libamdnr_hip_bridge.so`'s constructor **before** Mesa/RADV loads its LLVM, eliminating the ROCm/Mesa dual-LLVM symbol collision.
   - Synthesizes the exact Windows `AdapterLuid` in `hipGetDevicePropertiesR0600` via Wine's `D3DKMTEnumAdapters2` + `KMTQAITYPE_ADAPTERREGISTRYINFO` so multi-GPU systems (e.g. Intel iGPU + AMD RX 9070 XT) match the AMD D3D12 adapter cleanly.

2. **Zero-Copy D3D12 ↔ HIP External Memory & Timeline Semaphore Interop**
   - Auto-detects Wine's `d3dkmt_object_open` wineserver opcode from loaded `win32u.so` (supporting GE-Proton 11, CachyOS Proton, and Proton Experimental without hardcoding).
   - Converts Wine `DxgkSharedResource` NT handles (`type=6`) → Linux DMA-BUF FDs → `hipImportExternalMemory(hipExternalMemoryHandleTypeOpaqueFd)`.
   - Converts Wine `DxgkSharedSyncObject` NT handles (`type=5`) → Linux DRM timeline syncobj FDs (`anon_inode:syncobj_file`) → `DRM_IOCTL_SYNCOBJ_FD_TO_HANDLE` / `DRM_IOCTL_SYNCOBJ_TIMELINE_WAIT` / async `hipLaunchHostFunc` + `DRM_IOCTL_SYNCOBJ_TIMELINE_SIGNAL`.

3. **vkd3d-proton Shared D3D12 Buffer Export (`patches/vkd3d-proton-shared-buffer.patch`)**
   - Upstream `vkd3d-proton` implements `CreateSharedHandle` for `TEXTURE2D` and `ID3D12Fence`, but suballocates `D3D12_RESOURCE_DIMENSION_BUFFER` without `VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT` or `d3d12_resource_open_export_kmt`.
   - Our ~35-line patch adds dedicated exportable DMA-BUF allocation for `D3D12_HEAP_FLAG_SHARED` buffers so `LmxxfNrRuntime.dll` maps D3D12 buffers into ROCm HIP with zero CPU copies.

## Verified Performance (RX 9070 XT, ROCm 7.16, GE-Proton11-17)

Tested on **Cyberpunk 2077 v2.51** built-in benchmark (1920×1080, **Full Path Tracing ON**, XeSS Quality 1280×720 → 1920×1080 hooked by AMDNR v0.3.5.8.30 + `lmxxf 0.4.6.2` full 71-block network, no frame generation):

| Configuration | Avg FPS | Min FPS | Max FPS | NR Frames (`evals/nr`) |
|---|---:|---:|---:|---:|
| Sync `hipSignalExternalSemaphoresAsync` | 21.86 | 19.69 | 24.40 | 1,698 / 1,698 |
| **Async `D3D12Fence` signaler thread** | **43.30** | **38.18** | **48.95** | **3,244 / 3,244 (100%)** |

## Building

Requires `gcc`, ROCm 7+ (`/opt/rocm/lib/libamdhip64.so.7` and `/opt/rocm/lib/llvm/bin/{clang,lld-link}`):

```bash
make
```

Outputs `build/libamdnr_hip_bridge.so`, `build/amdhip64_7.dll`, and `build/amdhip64_6.dll`.

## Installing into a Steam/Proton Game (e.g. Cyberpunk 2077)

```bash
chmod +x launcher/amdnr-install.sh launcher/amdnr-launch.sh
./launcher/amdnr-install.sh install \
  --game-dir "$HOME/.local/share/Steam/steamapps/common/Cyberpunk 2077/bin/x64" \
  --prefix   "$HOME/.local/share/Steam/steamapps/compatdata/1091500/pfx" \
  --amdnr-dir /path/to/amdnr-release-zips \
  --vkd3d-dir /path/to/patched-vkd3d-proton
```

Then set Steam Launch Options to:
```
/path/to/amdnr-linux/launcher/amdnr-launch.sh %command%
```
