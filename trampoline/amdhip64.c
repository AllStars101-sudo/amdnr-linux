#include <stddef.h>
#include <stdint.h>

#include "../common/hip_bridge_abi.h"

/*
 * Freestanding Windows x64 PE trampoline (amdhip64_7.dll / amdhip64_6.dll).
 * Zero CRT dependency; compiled with clang --target=x86_64-pc-windows-msvc + lld-link.
 *
 * Forwards all AMDNR HIP calls to native Linux libamdnr_hip_bridge.so via
 * Wine's ntdll!__wine_unix_call_dispatcher, and synthesizes the matching
 * D3DKMT AdapterLuid in hipGetDevicePropertiesR0600 so OptiScaler and
 * LmxxfNrRuntime match the AMD D3D12 adapter cleanly under Proton.
 */

/* ---- Minimal Win32 declarations (no Windows SDK headers needed) --------- */

typedef void *HANDLE;
typedef void *HMODULE;
typedef int BOOL;
typedef uint32_t DWORD;
typedef int32_t NTSTATUS;
typedef uintptr_t SIZE_T;

#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)
#define GENERIC_READ         0x80000000u
#define FILE_SHARE_READ      0x00000001u
#define FILE_SHARE_WRITE     0x00000002u
#define FILE_SHARE_DELETE    0x00000004u
#define OPEN_EXISTING        3u
#define FILE_ATTRIBUTE_NORMAL 0x80u
#define MEM_COMMIT           0x1000u
#define PAGE_READONLY        0x02u
#define PAGE_READWRITE       0x04u
#define PAGE_EXECUTE_READ    0x20u
#define PAGE_EXECUTE_READWRITE 0x40u

typedef struct {
    DWORD dwLowDateTime;
    DWORD dwHighDateTime;
} FILETIME;

typedef struct {
    DWORD dwFileAttributes;
    FILETIME ftCreationTime;
    FILETIME ftLastAccessTime;
    FILETIME ftLastWriteTime;
    DWORD nFileSizeHigh;
    DWORD nFileSizeLow;
    DWORD dwReserved0;
    DWORD dwReserved1;
    char cFileName[260];
    char cAlternateFileName[14];
} WIN32_FIND_DATAA;

typedef struct {
    void *BaseAddress;
    void *AllocationBase;
    DWORD AllocationProtect;
    uint16_t PartitionId;
    uint16_t _pad0;
    SIZE_T RegionSize;
    DWORD State;
    DWORD Protect;
    DWORD Type;
} MEMORY_BASIC_INFORMATION;

__declspec(dllimport) BOOL   __stdcall CloseHandle(HANDLE hObject);
__declspec(dllimport) HANDLE __stdcall CreateEventA(void *lpEventAttributes, BOOL bManualReset, BOOL bInitialState, const char *lpName);
__declspec(dllimport) BOOL   __stdcall SetEvent(HANDLE hEvent);
__declspec(dllimport) HANDLE __stdcall CreateThread(void *lpThreadAttributes, SIZE_T dwStackSize,
                                                    DWORD (__stdcall *lpStartAddress)(void *),
                                                    void *lpParameter, DWORD dwCreationFlags, DWORD *lpThreadId);
__declspec(dllimport) DWORD  __stdcall WaitForSingleObject(HANDLE hHandle, DWORD dwMilliseconds);
__declspec(dllimport) HANDLE __stdcall GetProcessHeap(void);
__declspec(dllimport) void * __stdcall HeapAlloc(HANDLE hHeap, DWORD dwFlags, SIZE_T dwBytes);
__declspec(dllimport) BOOL   __stdcall HeapFree(HANDLE hHeap, DWORD dwFlags, void *lpMem);
__declspec(dllimport) HMODULE __stdcall GetModuleHandleA(const char *lpModuleName);
__declspec(dllimport) HMODULE __stdcall LoadLibraryA(const char *lpLibFileName);
__declspec(dllimport) void * __stdcall GetProcAddress(HMODULE hModule, const char *lpProcName);
__declspec(dllimport) DWORD  __stdcall GetEnvironmentVariableA(const char *lpName, char *lpBuffer, DWORD nSize);

/* ---- Wine Unix Call Dispatcher ------------------------------------------ */

typedef int32_t (__stdcall *wine_unix_dispatcher_t)(uint64_t handle, unsigned int code, void *args);

static volatile int g_init_state = 0; /* 0 = uninit, 1 = ready, -1 = failed */
static wine_unix_dispatcher_t g_dispatcher = NULL;
static uint64_t g_table = 0;

static void zero_mem(void *dst, size_t n) {
    unsigned char *p = (unsigned char *)dst;
    for (size_t i = 0; i < n; ++i) p[i] = 0;
}

static void copy_mem(void *dst, const void *src, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    for (size_t i = 0; i < n; ++i) d[i] = s[i];
}

static uint64_t parse_hex_u64(const char *s) {
    uint64_t val = 0;
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') ++s;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
    while (*s) {
        char c = *s++;
        uint64_t d;
        if (c >= '0' && c <= '9') d = (uint64_t)(c - '0');
        else if (c >= 'a' && c <= 'f') d = (uint64_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') d = (uint64_t)(c - 'A' + 10);
        else break;
        val = (val << 4) | d;
    }
    return val;
}

static volatile long g_init_lock = 0;

static int ensure_bridge(void) {
    if (__atomic_load_n(&g_init_state, __ATOMIC_ACQUIRE) > 0) return 1;

    while (__atomic_exchange_n(&g_init_lock, 1, __ATOMIC_ACQUIRE) != 0) {
        __asm__ volatile("pause");
    }

    if (__atomic_load_n(&g_init_state, __ATOMIC_RELAXED) > 0) {
        __atomic_store_n(&g_init_lock, 0, __ATOMIC_RELEASE);
        return 1;
    }

    HMODULE ntdll = GetModuleHandleA("ntdll.dll");
    if (!ntdll) {
        __atomic_store_n(&g_init_lock, 0, __ATOMIC_RELEASE);
        return 0;
    }

    /* Wine exports __wine_unix_call_dispatcher as a pointer variable in ntdll */
    void *sym = GetProcAddress(ntdll, "__wine_unix_call_dispatcher");
    if (!sym) {
        __atomic_store_n(&g_init_lock, 0, __ATOMIC_RELEASE);
        return 0;
    }
    wine_unix_dispatcher_t disp = *(wine_unix_dispatcher_t *)sym;
    if (!disp) {
        __atomic_store_n(&g_init_lock, 0, __ATOMIC_RELEASE);
        return 0;
    }
    g_dispatcher = disp;

    /*
     * Zero-exception per-process discovery: libamdnr_hip_bridge.so's constructor
     * maps a private read-only page at AMDNR_BRIDGE_FIXED_ADDR in every exec'd
     * Linux process before Wine's main() runs.
     */
    const amdnr_bridge_tag_t *tag =
        (const amdnr_bridge_tag_t *)(uintptr_t)AMDNR_BRIDGE_FIXED_ADDR;
    if (tag->magic == AMDNR_BRIDGE_MAGIC &&
        tag->version == AMDNR_BRIDGE_VERSION &&
        tag->count == HIP_FN_COUNT &&
        tag->funcs != NULL) {
        g_table = (uint64_t)(uintptr_t)tag->funcs;
        __atomic_store_n(&g_init_state, 1, __ATOMIC_RELEASE);
        __atomic_store_n(&g_init_lock, 0, __ATOMIC_RELEASE);
        return 1;
    }

    /* Leave g_init_state == 0 so a transient startup miss can retry */
    __atomic_store_n(&g_init_lock, 0, __ATOMIC_RELEASE);
    return 0;
}

static uint64_t bridge_call(unsigned int code, amdnr_hip_call_t *call) {
    if (!ensure_bridge()) {
        call->ret = AMDNR_HIP_ERROR_NOT_SUPPORTED;
        return call->ret;
    }
    g_dispatcher(g_table, code, call);
    return call->ret;
}

/* ---- D3DKMT LUID Synthesis for hipGetDevicePropertiesR0600 -------------- */

typedef struct {
    uint32_t LowPart;
    int32_t  HighPart;
} LUID;

typedef struct {
    uint32_t hAdapter;
    LUID     AdapterLuid;
    uint32_t NumOfSources;
    int32_t  bPresentMoveRegionsPreferred;
} D3DKMT_ADAPTERINFO;

typedef struct {
    uint32_t NumAdapters;
    uint32_t _pad;
    D3DKMT_ADAPTERINFO *pAdapters;
} D3DKMT_ENUMADAPTERS2;

typedef struct {
    uint32_t hAdapter;
    uint32_t Type;
    void    *pPrivateDriverData;
    uint32_t PrivateDriverDataSize;
} D3DKMT_QUERYADAPTERINFO;

typedef struct {
    uint32_t hAdapter;
} D3DKMT_CLOSEADAPTER;

typedef struct {
    uint32_t VendorID;
    uint32_t DeviceID;
    uint32_t SubVendorID;
    uint32_t SubSystemID;
    uint32_t RevisionID;
    uint32_t BusType;
} D3DKMT_DEVICE_IDS;

typedef struct {
    uint32_t PhysicalAdapterIndex;
    D3DKMT_DEVICE_IDS DeviceIds;
} D3DKMT_QUERY_DEVICE_IDS;

typedef struct {
    uint32_t BusNumber;
    uint32_t DeviceNumber;
    uint32_t FunctionNumber;
} D3DKMT_ADAPTERADDRESS;

typedef NTSTATUS (__stdcall *pfn_D3DKMTEnumAdapters2)(D3DKMT_ENUMADAPTERS2 *);
typedef NTSTATUS (__stdcall *pfn_D3DKMTQueryAdapterInfo)(const D3DKMT_QUERYADAPTERINFO *);
typedef NTSTATUS (__stdcall *pfn_D3DKMTCloseAdapter)(const D3DKMT_CLOSEADAPTER *);

/*
 * Offsets inside hipDeviceProp_tR0600 (verified identical on Linux LP64 & Win64):
 *   char name[256]             @ 0
 *   char uuid[16]              @ 256
 *   char luid[8]               @ 272
 *   unsigned int luidNodeMask  @ 280
 *   ...
 *   int pciBusID               @ offset computed at compile time below
 */
typedef struct {
    char name[256];
    char uuid[16];
    char luid[8];
    uint32_t luidDeviceNodeMask;
    uint32_t _pad_after_mask;
    uint64_t totalGlobalMem;
    uint64_t sharedMemPerBlock;
    int32_t  regsPerBlock;
    int32_t  warpSize;
    uint64_t memPitch;
    int32_t  maxThreadsPerBlock;
    int32_t  maxThreadsDim[3];
    int32_t  maxGridSize[3];
    int32_t  clockRate;
    uint64_t totalConstMem;
    int32_t  major;
    int32_t  minor;
    uint64_t textureAlignment;
    uint64_t texturePitchAlignment;
    int32_t  deviceOverlap;
    int32_t  multiProcessorCount;
    int32_t  kernelExecTimeoutEnabled;
    int32_t  integrated;
    int32_t  canMapHostMemory;
    int32_t  computeMode;
    int32_t  maxTexture1D;
    int32_t  maxTexture1DMipmap;
    int32_t  maxTexture1DLinear;
    int32_t  maxTexture2D[2];
    int32_t  maxTexture2DMipmap[2];
    int32_t  maxTexture2DLinear[3];
    int32_t  maxTexture2DGather[2];
    int32_t  maxTexture3D[3];
    int32_t  maxTexture3DAlt[3];
    int32_t  maxTextureCubemap;
    int32_t  maxTexture1DLayered[2];
    int32_t  maxTexture2DLayered[3];
    int32_t  maxTextureCubemapLayered[2];
    int32_t  maxSurface1D;
    int32_t  maxSurface2D[2];
    int32_t  maxSurface3D[3];
    int32_t  maxSurface1DLayered[2];
    int32_t  maxSurface2DLayered[3];
    int32_t  maxSurfaceCubemap;
    int32_t  maxSurfaceCubemapLayered[2];
    uint64_t surfaceAlignment;
    int32_t  concurrentKernels;
    int32_t  ECCEnabled;
    int32_t  pciBusID;
    int32_t  pciDeviceID;
    int32_t  pciDomainID;
} hip_prop_prefix_t;

static int ascii_starts_with_wide(const char *ascii, const uint16_t *wide) {
    if (!ascii || !ascii[0] || !wide || !wide[0]) return 0;
    while (*ascii) {
        if ((uint16_t)(unsigned char)*ascii != *wide) return 0;
        ++ascii;
        ++wide;
    }
    return 1;
}

static int wide_contains_ascii(const uint16_t *wide, const char *needle) {
    if (!wide || !needle || !needle[0]) return 0;
    for (size_t i = 0; wide[i]; ++i) {
        size_t j = 0;
        while (needle[j] && wide[i + j] == (uint16_t)(unsigned char)needle[j]) ++j;
        if (!needle[j]) return 1;
    }
    return 0;
}

static void fill_adapter_luid(hip_prop_prefix_t *prop, int device_id) {
    if (!prop || prop->luidDeviceNodeMask != 0) return;

    /* Optional explicit override: AMDNR_FAKE_LUID=0x123456789abcdef0 */
    char env_buf[32];
    if (GetEnvironmentVariableA("AMDNR_FAKE_LUID", env_buf, sizeof env_buf) > 0) {
        uint64_t v = parse_hex_u64(env_buf);
        copy_mem(prop->luid, &v, 8);
        prop->luidDeviceNodeMask = 1;
        return;
    }

    HMODULE gdi = GetModuleHandleA("gdi32.dll");
    if (!gdi) gdi = LoadLibraryA("gdi32.dll");
    if (!gdi) return;

    pfn_D3DKMTEnumAdapters2 fn_enum =
        (pfn_D3DKMTEnumAdapters2)GetProcAddress(gdi, "D3DKMTEnumAdapters2");
    pfn_D3DKMTQueryAdapterInfo fn_query =
        (pfn_D3DKMTQueryAdapterInfo)GetProcAddress(gdi, "D3DKMTQueryAdapterInfo");
    pfn_D3DKMTCloseAdapter fn_close =
        (pfn_D3DKMTCloseAdapter)GetProcAddress(gdi, "D3DKMTCloseAdapter");
    if (!fn_enum) return;

    D3DKMT_ADAPTERINFO adapters[16];
    D3DKMT_ENUMADAPTERS2 ea;
    ea.NumAdapters = 16;
    ea._pad = 0;
    ea.pAdapters = adapters;
    if (fn_enum(&ea) != 0 || ea.NumAdapters == 0) return;

    LUID matched = {0, 0};
    int found_exact = 0;
    LUID amd_fallback = {0, 0};
    int amd_seen = 0;

    for (uint32_t i = 0; i < ea.NumAdapters && i < 16; ++i) {
        if (fn_query) {
            /*
             * Wine's NtGdiDdDDIQueryAdapterInfo implements KMTQAITYPE_ADAPTERREGISTRYINFO (8),
             * whose first field is WCHAR AdapterString[260] (e.g. "AMD Radeon RX 9070 XT (RADV GFX1201)").
             */
            uint16_t reginfo[260 * 4];
            zero_mem(reginfo, sizeof reginfo);
            D3DKMT_QUERYADAPTERINFO q;
            q.hAdapter = adapters[i].hAdapter;
            q.Type = 8;
            q.pPrivateDriverData = reginfo;
            q.PrivateDriverDataSize = sizeof reginfo;
            if (fn_query(&q) == 0) {
                if (!found_exact && ascii_starts_with_wide(prop->name, reginfo)) {
                    matched = adapters[i].AdapterLuid;
                    found_exact = 1;
                }
                if (wide_contains_ascii(reginfo, "AMD") || wide_contains_ascii(reginfo, "Radeon")) {
                    if (amd_seen == device_id || amd_seen == 0) {
                        amd_fallback = adapters[i].AdapterLuid;
                    }
                    ++amd_seen;
                }
            }
        }
        if (fn_close) {
            D3DKMT_CLOSEADAPTER ca = { adapters[i].hAdapter };
            fn_close(&ca);
        }
    }

    if (found_exact) {
        copy_mem(prop->luid, &matched, 8);
        prop->luidDeviceNodeMask = 1;
    } else if (amd_seen > 0) {
        copy_mem(prop->luid, &amd_fallback, 8);
        prop->luidDeviceNodeMask = 1;
    } else if (ea.NumAdapters == 1) {
        copy_mem(prop->luid, &adapters[0].AdapterLuid, 8);
        prop->luidDeviceNodeMask = 1;
    }
}

/* ---- Exported HIP Trampolines ------------------------------------------- */

#define HIP_EXPORT __declspec(dllexport)

#define WRAP_0(name) \
    HIP_EXPORT int32_t name(void) { \
        amdnr_hip_call_t c; zero_mem(&c, sizeof c); \
        return (int32_t)bridge_call(HIP_FN_##name, &c); \
    }

#define WRAP_1(name) \
    HIP_EXPORT int32_t name(uint64_t a0) { \
        amdnr_hip_call_t c; zero_mem(&c, sizeof c); c.a[0] = a0; \
        return (int32_t)bridge_call(HIP_FN_##name, &c); \
    }

#define WRAP_1_PTR(name) \
    HIP_EXPORT const char *name(uint64_t a0) { \
        amdnr_hip_call_t c; zero_mem(&c, sizeof c); c.a[0] = a0; \
        uint64_t r = bridge_call(HIP_FN_##name, &c); \
        if (r == AMDNR_HIP_ERROR_NOT_SUPPORTED) return "hipErrorNotSupported"; \
        return (const char *)(uintptr_t)r; \
    }

#define WRAP_2(name) \
    HIP_EXPORT int32_t name(uint64_t a0, uint64_t a1) { \
        amdnr_hip_call_t c; zero_mem(&c, sizeof c); c.a[0] = a0; c.a[1] = a1; \
        return (int32_t)bridge_call(HIP_FN_##name, &c); \
    }

#define WRAP_3(name) \
    HIP_EXPORT int32_t name(uint64_t a0, uint64_t a1, uint64_t a2) { \
        amdnr_hip_call_t c; zero_mem(&c, sizeof c); \
        c.a[0] = a0; c.a[1] = a1; c.a[2] = a2; \
        return (int32_t)bridge_call(HIP_FN_##name, &c); \
    }

#define WRAP_4(name) \
    HIP_EXPORT int32_t name(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3) { \
        amdnr_hip_call_t c; zero_mem(&c, sizeof c); \
        c.a[0] = a0; c.a[1] = a1; c.a[2] = a2; c.a[3] = a3; \
        return (int32_t)bridge_call(HIP_FN_##name, &c); \
    }

#define WRAP_5(name) \
    HIP_EXPORT int32_t name(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4) { \
        amdnr_hip_call_t c; zero_mem(&c, sizeof c); \
        c.a[0] = a0; c.a[1] = a1; c.a[2] = a2; c.a[3] = a3; c.a[4] = a4; \
        return (int32_t)bridge_call(HIP_FN_##name, &c); \
    }

#define WRAP_11(name) \
    HIP_EXPORT int32_t name(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, \
                            uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7, \
                            uint64_t a8, uint64_t a9, uint64_t a10) { \
        amdnr_hip_call_t c; zero_mem(&c, sizeof c); \
        c.a[0] = a0; c.a[1] = a1; c.a[2] = a2; c.a[3] = a3; c.a[4] = a4; \
        c.a[5] = a5; c.a[6] = a6; c.a[7] = a7; c.a[8] = a8; c.a[9] = a9; \
        c.a[10] = a10; \
        return (int32_t)bridge_call(HIP_FN_##name, &c); \
    }

WRAP_1(hipInit)
WRAP_1(hipDriverGetVersion)
WRAP_1(hipRuntimeGetVersion)
WRAP_1(hipGetDeviceCount)
WRAP_1(hipGetDevice)
WRAP_1(hipSetDevice)
WRAP_3(hipDeviceGetName)
WRAP_3(hipDeviceGetAttribute)
WRAP_2(hipDeviceGetStreamPriorityRange)
WRAP_0(hipDeviceSynchronize)

HIP_EXPORT int32_t hipGetDevicePropertiesR0600(void *prop, int32_t device_id) {
    amdnr_hip_call_t c;
    zero_mem(&c, sizeof c);
    c.a[0] = (uint64_t)(uintptr_t)prop;
    c.a[1] = (uint64_t)(uint32_t)device_id;
    int32_t rc = (int32_t)bridge_call(HIP_FN_hipGetDevicePropertiesR0600, &c);
    if (rc == 0 && prop) {
        fill_adapter_luid((hip_prop_prefix_t *)prop, device_id);
    }
    return rc;
}

WRAP_1_PTR(hipGetErrorName)
WRAP_1_PTR(hipGetErrorString)
WRAP_0(hipGetLastError)
WRAP_0(hipPeekAtLastError)
WRAP_1(hipCtxGetCurrent)
WRAP_1(hipCtxSetCurrent)
WRAP_2(hipMalloc)
WRAP_1(hipFree)
WRAP_3(hipHostMalloc)
WRAP_1(hipHostFree)
WRAP_2(hipMemGetInfo)
WRAP_4(hipMemcpy)
WRAP_5(hipMemcpyAsync)
WRAP_3(hipMemset)
WRAP_4(hipMemsetAsync)
WRAP_4(hipMemsetD32Async)
WRAP_5(hipMemAddressReserve)
WRAP_2(hipMemAddressFree)
WRAP_4(hipMemCreate)
WRAP_1(hipMemRelease)
WRAP_5(hipMemMap)
WRAP_2(hipMemUnmap)
WRAP_4(hipMemSetAccess)
WRAP_3(hipMemGetAllocationGranularity)
WRAP_1(hipStreamCreate)
WRAP_2(hipStreamCreateWithFlags)
WRAP_3(hipStreamCreateWithPriority)
WRAP_1(hipStreamDestroy)
WRAP_1(hipStreamSynchronize)
WRAP_1(hipStreamQuery)
WRAP_2(hipStreamBeginCapture)
WRAP_2(hipStreamEndCapture)
WRAP_1(hipEventCreate)
WRAP_2(hipEventCreateWithFlags)
WRAP_1(hipEventDestroy)
WRAP_2(hipEventRecord)
WRAP_1(hipEventSynchronize)
WRAP_1(hipEventQuery)
WRAP_3(hipEventElapsedTime)
WRAP_1(hipGraphDestroy)
WRAP_1(hipGraphExecDestroy)
WRAP_5(hipGraphInstantiate)
WRAP_2(hipGraphLaunch)
WRAP_2(hipModuleLoad)
WRAP_2(hipModuleLoadData)
WRAP_1(hipModuleUnload)
WRAP_3(hipModuleGetFunction)
WRAP_11(hipModuleLaunchKernel)
WRAP_2(hipImportExternalMemory)
WRAP_3(hipExternalMemoryGetMappedBuffer)
WRAP_1(hipDestroyExternalMemory)
/* ---- D3D12 Shared Fence Interop for External Semaphores ----------------- */

#define AMDNR_WIN_FENCE_MAGIC 0x4433443132464E43ULL /* "D3D12FNC" */

typedef struct { void *v[44]; } d3d12_vtbl_t;
typedef struct { const d3d12_vtbl_t *lpVtbl; } d3d12_obj_t;

typedef int32_t  (__stdcall *pfn_D3D12CreateDevice)(void *, uint32_t, const void *, void **);
typedef int32_t  (__stdcall *pfn_OpenSharedHandle)(void *dev, HANDLE h, const void *riid, void **ppObj);
typedef uint32_t (__stdcall *pfn_ComAddRef)(void *);
typedef uint32_t (__stdcall *pfn_ComRelease)(void *);
typedef uint64_t (__stdcall *pfn_FenceGetCompletedValue)(void *);
typedef int32_t  (__stdcall *pfn_FenceSetEventOnCompletion)(void *, uint64_t, HANDLE);
typedef int32_t  (__stdcall *pfn_FenceSignal)(void *, uint64_t);

typedef struct {
    uint64_t     magic;
    d3d12_obj_t *fence;
    HANDLE       event;
} amdnr_d3d12_sem_t;

typedef struct {
    uint32_t type;
    union {
        int fd;
        struct { void *handle; const void *name; } win32;
        const void *nv;
    } handle;
    uint32_t flags;
    uint32_t reserved[16];
} win_ext_sem_desc_t;

typedef struct {
    struct {
        struct { uint64_t value; } fence;
        union { void *f; uint64_t r; } nv;
        struct { uint64_t key; } keyed_mutex;
        uint32_t reserved[12];
    } params;
    uint32_t flags;
    uint32_t reserved[16];
} win_ext_sem_signal_params_t;

typedef struct {
    struct {
        struct { uint64_t value; } fence;
        union { void *f; uint64_t r; } nv;
        struct { uint64_t key; uint32_t timeout_ms; } keyed_mutex;
        uint32_t reserved[10];
    } params;
    uint32_t flags;
    uint32_t reserved[16];
} win_ext_sem_wait_params_t;

/* IID_ID3D12Device = {189819f1-1db6-4b57-be54-1821339b85f7} */
static const uint8_t kIID_D3D12Device[16] = {
    0xf1,0x19,0x98,0x18,0xb6,0x1d,0x57,0x4b,0xbe,0x54,0x18,0x21,0x33,0x9b,0x85,0xf7
};
/* IID_ID3D12Fence = {0a753dcf-c4d8-4b91-adf6-be5a60d95a76} */
static const uint8_t kIID_D3D12Fence[16] = {
    0xcf,0x3d,0x75,0x0a,0xd8,0xc4,0x91,0x4b,0xad,0xf6,0xbe,0x5a,0x60,0xd9,0x5a,0x76
};

static d3d12_obj_t *g_d3d12_dev = NULL;
static volatile long g_d3d12_lock = 0;

static d3d12_obj_t *get_d3d12_device_for_fences(void) {
    d3d12_obj_t *dev = __atomic_load_n(&g_d3d12_dev, __ATOMIC_ACQUIRE);
    if (dev) return dev;

    while (__atomic_exchange_n(&g_d3d12_lock, 1, __ATOMIC_ACQUIRE) != 0)
        __asm__ volatile("pause");

    dev = g_d3d12_dev;
    if (!dev) {
        HMODULE d3d12 = GetModuleHandleA("d3d12.dll");
        if (!d3d12) d3d12 = LoadLibraryA("d3d12.dll");
        if (d3d12) {
            pfn_D3D12CreateDevice fn =
                (pfn_D3D12CreateDevice)GetProcAddress(d3d12, "D3D12CreateDevice");
            if (fn) {
                fn(NULL, 0xb000u, kIID_D3D12Device, (void **)&dev);
                if (dev) __atomic_store_n(&g_d3d12_dev, dev, __ATOMIC_RELEASE);
            }
        }
    }
    __atomic_store_n(&g_d3d12_lock, 0, __ATOMIC_RELEASE);
    return dev;
}

static int is_win_d3d12_sem(const void *p) {
    if (!p) return 0;
    return ((const amdnr_d3d12_sem_t *)p)->magic == AMDNR_WIN_FENCE_MAGIC;
}

HIP_EXPORT int32_t hipImportExternalSemaphore(void **ext_sem_out, const win_ext_sem_desc_t *desc) {
    if (!ext_sem_out || !desc) return AMDNR_HIP_ERROR_INVALID_VALUE;

    /* D3D12Fence(4), D3D11Fence(5), OpaqueWin32(2), TimelineSemaphoreWin32(10) */
    if (desc->type == 4 || desc->type == 5 || desc->type == 2 || desc->type == 10) {
        if (!desc->handle.win32.handle) return AMDNR_HIP_ERROR_INVALID_VALUE;
        d3d12_obj_t *dev = get_d3d12_device_for_fences();
        if (!dev) return AMDNR_HIP_ERROR_NOT_SUPPORTED;

        d3d12_obj_t *fence = NULL;
        int32_t hr = ((pfn_OpenSharedHandle)dev->lpVtbl->v[32])(
            dev, desc->handle.win32.handle, kIID_D3D12Fence, (void **)&fence);
        if (hr != 0 || !fence) return AMDNR_HIP_ERROR_NOT_SUPPORTED;

        HANDLE ev = CreateEventA(NULL, 0, 0, NULL);
        if (!ev) {
            ((pfn_ComRelease)fence->lpVtbl->v[2])(fence);
            return AMDNR_HIP_ERROR_NOT_SUPPORTED;
        }
        amdnr_d3d12_sem_t *sem = (amdnr_d3d12_sem_t *)HeapAlloc(GetProcessHeap(), 0, sizeof *sem);
        if (!sem) {
            CloseHandle(ev);
            ((pfn_ComRelease)fence->lpVtbl->v[2])(fence);
            return AMDNR_HIP_ERROR_NOT_SUPPORTED;
        }
        sem->magic = AMDNR_WIN_FENCE_MAGIC;
        sem->fence = fence;
        sem->event = ev;
        *ext_sem_out = sem;
        return 0;
    }

    amdnr_hip_call_t c;
    zero_mem(&c, sizeof c);
    c.a[0] = (uint64_t)(uintptr_t)ext_sem_out;
    c.a[1] = (uint64_t)(uintptr_t)desc;
    return (int32_t)bridge_call(HIP_FN_hipImportExternalSemaphore, &c);
}

HIP_EXPORT int32_t hipWaitExternalSemaphoresAsync(void *const *sems,
                                                  const win_ext_sem_wait_params_t *params,
                                                  uint32_t num, void *stream) {
    if (num == 0) return 0;
    if (!sems) return AMDNR_HIP_ERROR_INVALID_VALUE;

    if (is_win_d3d12_sem(sems[0])) {
        for (uint32_t i = 0; i < num; ++i) {
            if (!is_win_d3d12_sem(sems[i])) return AMDNR_HIP_ERROR_INVALID_VALUE;
            amdnr_d3d12_sem_t *s = (amdnr_d3d12_sem_t *)sems[i];
            uint64_t target = params ? params[i].params.fence.value : 0;
            uint64_t cur = ((pfn_FenceGetCompletedValue)s->fence->lpVtbl->v[8])(s->fence);
            if (cur < target) {
                int32_t hr = ((pfn_FenceSetEventOnCompletion)s->fence->lpVtbl->v[9])(
                    s->fence, target, s->event);
                if (hr != 0) return AMDNR_HIP_ERROR_NOT_SUPPORTED;
                DWORD wr = WaitForSingleObject(s->event, 5000u);
                if (wr != 0) return AMDNR_HIP_ERROR_NOT_SUPPORTED;
            }
        }
        return 0;
    }

    amdnr_hip_call_t c;
    zero_mem(&c, sizeof c);
    c.a[0] = (uint64_t)(uintptr_t)sems;
    c.a[1] = (uint64_t)(uintptr_t)params;
    c.a[2] = (uint64_t)num;
    c.a[3] = (uint64_t)(uintptr_t)stream;
    return (int32_t)bridge_call(HIP_FN_hipWaitExternalSemaphoresAsync, &c);
}

/* ---- Asynchronous D3D12 Fence Signaler Thread --------------------------- */

#define AMDNR_SIG_RING_SIZE 64u

typedef struct {
    void        *hip_event;
    d3d12_obj_t *fence;
    uint64_t     target;
} amdnr_async_sig_t;

static amdnr_async_sig_t g_sig_ring[AMDNR_SIG_RING_SIZE];
static volatile uint32_t g_sig_head = 0;
static volatile uint32_t g_sig_tail = 0;
static volatile long     g_sig_q_lock = 0;
static HANDLE            g_sig_wake = NULL;
static volatile int      g_sig_thread_started = 0;

static DWORD __stdcall async_signal_worker(void *param) {
    (void)param;
    for (;;) {
        uint32_t tail = __atomic_load_n(&g_sig_tail, __ATOMIC_ACQUIRE);
        uint32_t head = __atomic_load_n(&g_sig_head, __ATOMIC_ACQUIRE);
        if (tail == head) {
            WaitForSingleObject(g_sig_wake, 100u);
            continue;
        }

        amdnr_async_sig_t item = g_sig_ring[tail & (AMDNR_SIG_RING_SIZE - 1u)];
        __atomic_store_n(&g_sig_tail, tail + 1u, __ATOMIC_RELEASE);

        if (item.hip_event) {
            amdnr_hip_call_t ec;
            zero_mem(&ec, sizeof ec);
            ec.a[0] = (uint64_t)(uintptr_t)item.hip_event;
            bridge_call(HIP_FN_hipEventSynchronize, &ec);

            zero_mem(&ec, sizeof ec);
            ec.a[0] = (uint64_t)(uintptr_t)item.hip_event;
            bridge_call(HIP_FN_hipEventDestroy, &ec);
        }

        if (item.fence) {
            ((pfn_FenceSignal)item.fence->lpVtbl->v[10])(item.fence, item.target);
            ((pfn_ComRelease)item.fence->lpVtbl->v[2])(item.fence);
        }
    }
    return 0;
}

static int ensure_signal_worker(void) {
    if (__atomic_load_n(&g_sig_thread_started, __ATOMIC_ACQUIRE)) return 1;
    while (__atomic_exchange_n(&g_sig_q_lock, 1, __ATOMIC_ACQUIRE) != 0)
        __asm__ volatile("pause");
    if (!g_sig_thread_started) {
        g_sig_wake = CreateEventA(NULL, 0, 0, NULL);
        if (g_sig_wake) {
            HANDLE th = CreateThread(NULL, 0, async_signal_worker, NULL, 0, NULL);
            if (th) {
                CloseHandle(th);
                __atomic_store_n(&g_sig_thread_started, 1, __ATOMIC_RELEASE);
            }
        }
    }
    __atomic_store_n(&g_sig_q_lock, 0, __ATOMIC_RELEASE);
    return __atomic_load_n(&g_sig_thread_started, __ATOMIC_ACQUIRE);
}

HIP_EXPORT int32_t hipSignalExternalSemaphoresAsync(void *const *sems,
                                                    const win_ext_sem_signal_params_t *params,
                                                    uint32_t num, void *stream) {
    if (num == 0) return 0;
    if (!sems) return AMDNR_HIP_ERROR_INVALID_VALUE;

    if (is_win_d3d12_sem(sems[0])) {
        for (uint32_t i = 0; i < num; ++i) {
            if (!is_win_d3d12_sem(sems[i])) return AMDNR_HIP_ERROR_INVALID_VALUE;
        }

        /* Fast async path: record a HIP event on `stream` and let worker signal D3D12Fence */
        if (ensure_signal_worker()) {
            int all_queued = 1;
            for (uint32_t i = 0; i < num; ++i) {
                amdnr_d3d12_sem_t *s = (amdnr_d3d12_sem_t *)sems[i];
                uint64_t target = params ? params[i].params.fence.value : 0;

                void *ev = NULL;
                amdnr_hip_call_t ec;
                zero_mem(&ec, sizeof ec);
                ec.a[0] = (uint64_t)(uintptr_t)&ev;
                ec.a[1] = 2u; /* hipEventDisableTiming */
                int32_t crc = (int32_t)bridge_call(HIP_FN_hipEventCreateWithFlags, &ec);
                if (crc != 0 || !ev) { all_queued = 0; break; }

                zero_mem(&ec, sizeof ec);
                ec.a[0] = (uint64_t)(uintptr_t)ev;
                ec.a[1] = (uint64_t)(uintptr_t)stream;
                int32_t rrc = (int32_t)bridge_call(HIP_FN_hipEventRecord, &ec);
                if (rrc != 0) {
                    zero_mem(&ec, sizeof ec);
                    ec.a[0] = (uint64_t)(uintptr_t)ev;
                    bridge_call(HIP_FN_hipEventDestroy, &ec);
                    all_queued = 0;
                    break;
                }

                while (__atomic_exchange_n(&g_sig_q_lock, 1, __ATOMIC_ACQUIRE) != 0)
                    __asm__ volatile("pause");
                uint32_t head = __atomic_load_n(&g_sig_head, __ATOMIC_RELAXED);
                uint32_t tail = __atomic_load_n(&g_sig_tail, __ATOMIC_ACQUIRE);
                if (head - tail < AMDNR_SIG_RING_SIZE) {
                    ((pfn_ComAddRef)s->fence->lpVtbl->v[1])(s->fence);
                    g_sig_ring[head & (AMDNR_SIG_RING_SIZE - 1u)].hip_event = ev;
                    g_sig_ring[head & (AMDNR_SIG_RING_SIZE - 1u)].fence = s->fence;
                    g_sig_ring[head & (AMDNR_SIG_RING_SIZE - 1u)].target = target;
                    __atomic_store_n(&g_sig_head, head + 1u, __ATOMIC_RELEASE);
                    __atomic_store_n(&g_sig_q_lock, 0, __ATOMIC_RELEASE);
                    SetEvent(g_sig_wake);
                } else {
                    __atomic_store_n(&g_sig_q_lock, 0, __ATOMIC_RELEASE);
                    zero_mem(&ec, sizeof ec);
                    ec.a[0] = (uint64_t)(uintptr_t)ev;
                    bridge_call(HIP_FN_hipEventSynchronize, &ec);
                    zero_mem(&ec, sizeof ec);
                    ec.a[0] = (uint64_t)(uintptr_t)ev;
                    bridge_call(HIP_FN_hipEventDestroy, &ec);
                    ((pfn_FenceSignal)s->fence->lpVtbl->v[10])(s->fence, target);
                }
            }
            if (all_queued) return 0;
        }

        /* Synchronous fallback */
        amdnr_hip_call_t sc;
        zero_mem(&sc, sizeof sc);
        sc.a[0] = (uint64_t)(uintptr_t)stream;
        int32_t src = (int32_t)bridge_call(HIP_FN_hipStreamSynchronize, &sc);
        if (src != 0) return src;

        for (uint32_t i = 0; i < num; ++i) {
            amdnr_d3d12_sem_t *s = (amdnr_d3d12_sem_t *)sems[i];
            uint64_t target = params ? params[i].params.fence.value : 0;
            int32_t hr = ((pfn_FenceSignal)s->fence->lpVtbl->v[10])(s->fence, target);
            if (hr != 0) return AMDNR_HIP_ERROR_NOT_SUPPORTED;
        }
        return 0;
    }

    amdnr_hip_call_t c;
    zero_mem(&c, sizeof c);
    c.a[0] = (uint64_t)(uintptr_t)sems;
    c.a[1] = (uint64_t)(uintptr_t)params;
    c.a[2] = (uint64_t)num;
    c.a[3] = (uint64_t)(uintptr_t)stream;
    return (int32_t)bridge_call(HIP_FN_hipSignalExternalSemaphoresAsync, &c);
}

HIP_EXPORT int32_t hipDestroyExternalSemaphore(void *ext_sem) {
    if (is_win_d3d12_sem(ext_sem)) {
        amdnr_d3d12_sem_t *s = (amdnr_d3d12_sem_t *)ext_sem;
        s->magic = 0;
        if (s->event) CloseHandle(s->event);
        if (s->fence) ((pfn_ComRelease)s->fence->lpVtbl->v[2])(s->fence);
        HeapFree(GetProcessHeap(), 0, s);
        return 0;
    }
    amdnr_hip_call_t c;
    zero_mem(&c, sizeof c);
    c.a[0] = (uint64_t)(uintptr_t)ext_sem;
    return (int32_t)bridge_call(HIP_FN_hipDestroyExternalSemaphore, &c);
}

BOOL __stdcall _DllMainCRTStartup(HMODULE hinst, DWORD reason, void *reserved) {
    (void)hinst;
    (void)reason;
    (void)reserved;
    return 1;
}
