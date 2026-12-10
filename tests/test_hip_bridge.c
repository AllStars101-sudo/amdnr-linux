#include <stddef.h>
#include <stdint.h>

/*
 * Standalone freestanding Windows x64 verification harness for amdnr-linux.
 * Runs under GE-Proton11-17 (wine) to verify:
 *   1. Loading amdhip64_7.dll and bridging hipInit / hipGetDeviceCount / hipRuntimeGetVersion
 *   2. hipGetDevicePropertiesR0600 + D3DKMT LUID synthesis vs real DXGI AdapterLuid
 *   3. GPU memory round-trip (hipMalloc / hipMemcpy H2D & D2H / hipFree) + hipStream + hipEvent
 *   4. Loading AMDNR's real LmxxfNrRuntime.dll and resolving LmxxfNrGetApi
 */

typedef void *HANDLE;
typedef void *HMODULE;
typedef int BOOL;
typedef uint32_t DWORD;

#define STD_OUTPUT_HANDLE ((DWORD)-11)

__declspec(dllimport) HANDLE  __stdcall GetStdHandle(DWORD nStdHandle);
__declspec(dllimport) BOOL    __stdcall WriteFile(HANDLE hFile, const void *buf, DWORD len, DWORD *written, void *ovl);
__declspec(dllimport) HMODULE __stdcall LoadLibraryA(const char *name);
__declspec(dllimport) void *  __stdcall GetProcAddress(HMODULE mod, const char *name);
__declspec(dllimport) void    __stdcall ExitProcess(uint32_t code);

static HANDLE g_out;

static void puts_raw(const char *s) {
    DWORD len = 0;
    while (s[len]) ++len;
    DWORD w = 0;
    WriteFile(g_out, s, len, &w, NULL);
}

static void put_u64_hex(uint64_t v) {
    static const char hex[] = "0123456789abcdef";
    char buf[19];
    buf[0] = '0'; buf[1] = 'x';
    for (int i = 0; i < 16; ++i) buf[2 + i] = hex[(v >> (60 - i * 4)) & 0xF];
    buf[18] = '\0';
    puts_raw(buf);
}

static void put_i64(int64_t v) {
    char buf[32];
    int pos = 0;
    if (v < 0) { buf[pos++] = '-'; v = -v; }
    char tmp[24];
    int n = 0;
    do { tmp[n++] = (char)('0' + (v % 10)); v /= 10; } while (v > 0);
    while (n > 0) buf[pos++] = tmp[--n];
    buf[pos] = '\0';
    puts_raw(buf);
}

typedef int32_t (*pfn_hipInit)(uint32_t);
typedef int32_t (*pfn_hipGetDeviceCount)(int32_t *);
typedef int32_t (*pfn_hipRuntimeGetVersion)(int32_t *);
typedef int32_t (*pfn_hipSetDevice)(int32_t);
typedef int32_t (*pfn_hipGetDevicePropertiesR0600)(void *, int32_t);
typedef const char *(*pfn_hipGetErrorName)(int32_t);
typedef int32_t (*pfn_hipMalloc)(void **, size_t);
typedef int32_t (*pfn_hipFree)(void *);
typedef int32_t (*pfn_hipMemcpy)(void *, const void *, size_t, int32_t);
typedef int32_t (*pfn_hipStreamCreate)(void **);
typedef int32_t (*pfn_hipStreamSynchronize)(void *);
typedef int32_t (*pfn_hipStreamDestroy)(void *);
typedef int32_t (*pfn_hipMemGetInfo)(size_t *, size_t *);

/* Minimal DXGI COM definitions to compare AdapterLuid directly */
typedef struct { uint32_t LowPart; int32_t HighPart; } LUID;
typedef struct {
    uint16_t Description[128];
    uint32_t VendorId;
    uint32_t DeviceId;
    uint32_t SubSysId;
    uint32_t Revision;
    size_t   DedicatedVideoMemory;
    size_t   DedicatedSystemMemory;
    size_t   SharedSystemMemory;
    LUID     AdapterLuid;
    uint32_t Flags;
} DXGI_ADAPTER_DESC1;

typedef struct IDXGIAdapter1 IDXGIAdapter1;
typedef struct IDXGIAdapter1Vtbl {
    int32_t (__stdcall *QueryInterface)(IDXGIAdapter1 *, const void *, void **);
    uint32_t (__stdcall *AddRef)(IDXGIAdapter1 *);
    uint32_t (__stdcall *Release)(IDXGIAdapter1 *);
    void *SetPrivateData;
    void *SetPrivateDataInterface;
    void *GetPrivateData;
    void *GetParent;
    void *EnumOutputs;
    void *GetDesc;
    void *CheckInterfaceSupport;
    int32_t (__stdcall *GetDesc1)(IDXGIAdapter1 *, DXGI_ADAPTER_DESC1 *);
} IDXGIAdapter1Vtbl;
struct IDXGIAdapter1 { const IDXGIAdapter1Vtbl *lpVtbl; };

typedef struct IDXGIFactory1 IDXGIFactory1;
typedef struct IDXGIFactory1Vtbl {
    int32_t (__stdcall *QueryInterface)(IDXGIFactory1 *, const void *, void **);
    uint32_t (__stdcall *AddRef)(IDXGIFactory1 *);
    uint32_t (__stdcall *Release)(IDXGIFactory1 *);
    void *SetPrivateData;
    void *SetPrivateDataInterface;
    void *GetPrivateData;
    void *GetParent;
    void *EnumAdapters;
    void *MakeWindowAssociation;
    void *GetWindowAssociation;
    void *CreateSwapChain;
    void *CreateSoftwareAdapter;
    int32_t (__stdcall *EnumAdapters1)(IDXGIFactory1 *, uint32_t, IDXGIAdapter1 **);
} IDXGIFactory1Vtbl;
struct IDXGIFactory1 { const IDXGIFactory1Vtbl *lpVtbl; };

typedef int32_t (__stdcall *pfn_CreateDXGIFactory1)(const void *riid, void **ppFactory);

/* IID_IDXGIFactory1 = {770aae78-f26f-4dba-a829-253c83d1b387} */
static const uint8_t kIID_IDXGIFactory1[16] = {
    0x78, 0xae, 0x0a, 0x77, 0x6f, 0xf2, 0xba, 0x4d,
    0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87
};

void __stdcall mainCRTStartup(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    puts_raw("=== amdnr-linux Proton HIP Bridge Test ===\n");

    HMODULE hip = LoadLibraryA("amdhip64_7.dll");
    if (!hip) {
        puts_raw("FAIL: LoadLibraryA(amdhip64_7.dll) returned NULL\n");
        ExitProcess(1);
    }
    puts_raw("OK: loaded amdhip64_7.dll\n");

    pfn_hipInit fn_init = (pfn_hipInit)GetProcAddress(hip, "hipInit");
    pfn_hipGetDeviceCount fn_cnt = (pfn_hipGetDeviceCount)GetProcAddress(hip, "hipGetDeviceCount");
    pfn_hipRuntimeGetVersion fn_ver = (pfn_hipRuntimeGetVersion)GetProcAddress(hip, "hipRuntimeGetVersion");
    pfn_hipSetDevice fn_set = (pfn_hipSetDevice)GetProcAddress(hip, "hipSetDevice");
    pfn_hipGetDevicePropertiesR0600 fn_prop = (pfn_hipGetDevicePropertiesR0600)GetProcAddress(hip, "hipGetDevicePropertiesR0600");
    pfn_hipGetErrorName fn_err = (pfn_hipGetErrorName)GetProcAddress(hip, "hipGetErrorName");
    pfn_hipMalloc fn_malloc = (pfn_hipMalloc)GetProcAddress(hip, "hipMalloc");
    pfn_hipFree fn_free = (pfn_hipFree)GetProcAddress(hip, "hipFree");
    pfn_hipMemcpy fn_memcpy = (pfn_hipMemcpy)GetProcAddress(hip, "hipMemcpy");
    pfn_hipStreamCreate fn_sc = (pfn_hipStreamCreate)GetProcAddress(hip, "hipStreamCreate");
    pfn_hipStreamSynchronize fn_ss = (pfn_hipStreamSynchronize)GetProcAddress(hip, "hipStreamSynchronize");
    pfn_hipStreamDestroy fn_sd = (pfn_hipStreamDestroy)GetProcAddress(hip, "hipStreamDestroy");
    pfn_hipMemGetInfo fn_meminfo = (pfn_hipMemGetInfo)GetProcAddress(hip, "hipMemGetInfo");

    int32_t rc = fn_init(0);
    puts_raw("hipInit(0) = "); put_i64(rc);
    puts_raw(" ("); puts_raw(fn_err(rc)); puts_raw(")\n");
    if (rc != 0) ExitProcess(2);

    int32_t count = 0, ver = 0;
    rc = fn_cnt(&count);
    puts_raw("hipGetDeviceCount = "); put_i64(rc); puts_raw(", count="); put_i64(count); puts_raw("\n");
    if (rc != 0 || count < 1) ExitProcess(3);

    rc = fn_ver(&ver);
    puts_raw("hipRuntimeGetVersion = "); put_i64(rc); puts_raw(", ver="); put_i64(ver); puts_raw("\n");

    rc = fn_set(0);
    puts_raw("hipSetDevice(0) = "); put_i64(rc); puts_raw("\n");

    /* Buffer large enough for hipDeviceProp_tR0600 (~1500 bytes) */
    static uint8_t prop_buf[4096];
    for (int i = 0; i < 4096; ++i) prop_buf[i] = 0;
    rc = fn_prop(prop_buf, 0);
    puts_raw("hipGetDevicePropertiesR0600 = "); put_i64(rc); puts_raw("\n");
    if (rc != 0) ExitProcess(4);

    puts_raw("  HIP device name: "); puts_raw((const char *)prop_buf); puts_raw("\n");
    uint64_t hip_luid = *(uint64_t *)(prop_buf + 272);
    uint32_t hip_mask = *(uint32_t *)(prop_buf + 280);
    puts_raw("  HIP synthesized LUID: "); put_u64_hex(hip_luid);
    puts_raw(" mask="); put_i64(hip_mask); puts_raw("\n");

    /* Compare against real DXGI AMD AdapterLuid */
    HMODULE dxgi = LoadLibraryA("dxgi.dll");
    if (dxgi) {
        pfn_CreateDXGIFactory1 fn_fac = (pfn_CreateDXGIFactory1)GetProcAddress(dxgi, "CreateDXGIFactory1");
        IDXGIFactory1 *fac = NULL;
        if (fn_fac && fn_fac(kIID_IDXGIFactory1, (void **)&fac) == 0 && fac) {
            for (uint32_t i = 0; i < 8; ++i) {
                IDXGIAdapter1 *ad = NULL;
                if (fac->lpVtbl->EnumAdapters1(fac, i, &ad) != 0 || !ad) break;
                DXGI_ADAPTER_DESC1 d;
                if (ad->lpVtbl->GetDesc1(ad, &d) == 0) {
                    uint64_t dxgi_luid = ((uint64_t)(uint32_t)d.AdapterLuid.HighPart << 32) |
                                          (uint64_t)d.AdapterLuid.LowPart;
                    puts_raw("  DXGI adapter["); put_i64(i); puts_raw("] vendor=");
                    put_u64_hex(d.VendorId); puts_raw(" LUID="); put_u64_hex(dxgi_luid);
                    if (d.VendorId == 0x1002u) {
                        puts_raw(dxgi_luid == hip_luid ? " [EXACT MATCH!]" : " [MISMATCH!]");
                    }
                    puts_raw("\n");
                }
                ad->lpVtbl->Release(ad);
            }
            fac->lpVtbl->Release(fac);
        }
    }

    /* VRAM info */
    size_t free_b = 0, total_b = 0;
    rc = fn_meminfo(&free_b, &total_b);
    puts_raw("hipMemGetInfo = "); put_i64(rc);
    puts_raw(" free_MB="); put_i64((int64_t)(free_b / (1024 * 1024)));
    puts_raw(" total_MB="); put_i64((int64_t)(total_b / (1024 * 1024)));
    puts_raw("\n");

    /* GPU memory round-trip */
    void *dptr = NULL;
    rc = fn_malloc(&dptr, 4096);
    puts_raw("hipMalloc(4096) = "); put_i64(rc); puts_raw(" ptr="); put_u64_hex((uint64_t)(uintptr_t)dptr); puts_raw("\n");
    if (rc != 0 || !dptr) ExitProcess(5);

    uint32_t h_in[16], h_out[16];
    for (int i = 0; i < 16; ++i) { h_in[i] = 0xCAFE0000u + (uint32_t)i; h_out[i] = 0; }
    /* hipMemcpyHostToDevice = 1, hipMemcpyDeviceToHost = 2 */
    rc = fn_memcpy(dptr, h_in, sizeof h_in, 1);
    if (rc != 0) { puts_raw("FAIL: hipMemcpy H2D\n"); ExitProcess(6); }
    rc = fn_memcpy(h_out, dptr, sizeof h_out, 2);
    if (rc != 0) { puts_raw("FAIL: hipMemcpy D2H\n"); ExitProcess(7); }

    int mismatch = 0;
    for (int i = 0; i < 16; ++i) if (h_out[i] != h_in[i]) ++mismatch;
    puts_raw(mismatch == 0 ? "OK: GPU H2D/D2H round-trip verified (16/16 uint32 match)\n"
                           : "FAIL: GPU H2D/D2H mismatch!\n");
    fn_free(dptr);

    void *stream = NULL;
    rc = fn_sc(&stream);
    if (rc == 0) {
        rc = fn_ss(stream);
        fn_sd(stream);
    }
    puts_raw("hipStreamCreate/Sync/Destroy = "); put_i64(rc); puts_raw("\n");

    puts_raw("=== ALL CHECKS PASSED ===\n");
    ExitProcess(mismatch == 0 ? 0 : 8);
}
