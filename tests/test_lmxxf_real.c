#include <stddef.h>
#include <stdint.h>

/*
 * End-to-end test of AMDNR's REAL LmxxfNrRuntime.dll + LmxxfNrRuntime.pak
 * running under GE-Proton11-17 via amdnr-linux's HIP bridge!
 */

typedef void *HANDLE;
typedef void *HMODULE;
typedef int BOOL;
typedef uint32_t DWORD;
typedef int32_t HRESULT;

#define STD_OUTPUT_HANDLE ((DWORD)-11)

__declspec(dllimport) HANDLE  __stdcall GetStdHandle(DWORD nStdHandle);
__declspec(dllimport) BOOL    __stdcall WriteFile(HANDLE hFile, const void *buf, DWORD len, DWORD *written, void *ovl);
__declspec(dllimport) HMODULE __stdcall LoadLibraryA(const char *name);
__declspec(dllimport) void *  __stdcall GetProcAddress(HMODULE mod, const char *name);
__declspec(dllimport) void    __stdcall ExitProcess(uint32_t code);

static HANDLE g_out;
int _fltused = 0;

static void puts_raw(const char *s) {
    if (!s) s = "(null)";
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

static void zero_mem(void *dst, size_t n) {
    unsigned char *p = (unsigned char *)dst;
    for (size_t i = 0; i < n; ++i) p[i] = 0;
}

typedef struct { uint32_t LowPart; int32_t HighPart; } LUID;
typedef struct {
    uint16_t Description[128];
    uint32_t VendorId, DeviceId, SubSysId, Revision;
    size_t DedicatedVideoMemory, DedicatedSystemMemory, SharedSystemMemory;
    LUID AdapterLuid;
    uint32_t Flags;
} DXGI_ADAPTER_DESC1;

typedef struct IDXGIAdapter1 IDXGIAdapter1;
typedef struct {
    void *pad[10];
    HRESULT (__stdcall *GetDesc1)(IDXGIAdapter1 *, DXGI_ADAPTER_DESC1 *);
} IDXGIAdapter1Vtbl;
struct IDXGIAdapter1 { const IDXGIAdapter1Vtbl *lpVtbl; };

typedef struct IDXGIFactory1 IDXGIFactory1;
typedef struct {
    void *pad[12];
    HRESULT (__stdcall *EnumAdapters1)(IDXGIFactory1 *, uint32_t, IDXGIAdapter1 **);
} IDXGIFactory1Vtbl;
struct IDXGIFactory1 { const IDXGIFactory1Vtbl *lpVtbl; };

typedef struct {
    int32_t Type;
    int32_t Priority;
    int32_t Flags;
    uint32_t NodeMask;
} D3D12_COMMAND_QUEUE_DESC;

typedef struct {
    int32_t Type;
    int32_t CPUPageProperty;
    int32_t MemoryPoolPreference;
    uint32_t CreationNodeMask;
    uint32_t VisibleNodeMask;
} D3D12_HEAP_PROPERTIES;

typedef struct {
    int32_t Dimension;
    uint64_t Alignment;
    uint64_t Width;
    uint32_t Height;
    uint16_t DepthOrArraySize;
    uint16_t MipLevels;
    int32_t Format;
    uint32_t SampleCount;
    uint32_t SampleQuality;
    int32_t Layout;
    int32_t Flags;
} D3D12_RESOURCE_DESC;

typedef struct ID3D12Device ID3D12Device;
typedef struct { void *v[44]; } ID3D12DeviceVtbl;
struct ID3D12Device { const ID3D12DeviceVtbl *lpVtbl; };

typedef HRESULT (__stdcall *pfn_CreateDXGIFactory1)(const void *, void **);
typedef HRESULT (__stdcall *pfn_D3D12CreateDevice)(void *, uint32_t, const void *, void **);
typedef HRESULT (__stdcall *pfn_CreateCommandQueue)(ID3D12Device *, const D3D12_COMMAND_QUEUE_DESC *, const void *, void **);
typedef HRESULT (__stdcall *pfn_CreateCommandAllocator)(ID3D12Device *, int32_t type, const void *riid, void **ppAlloc);
typedef HRESULT (__stdcall *pfn_CreateCommandList)(ID3D12Device *, uint32_t nodeMask, int32_t type, void *pAlloc, void *pInitState, const void *riid, void **ppList);
typedef HRESULT (__stdcall *pfn_CreateCommittedResource)(
    ID3D12Device *, const D3D12_HEAP_PROPERTIES *, uint32_t,
    const D3D12_RESOURCE_DESC *, uint32_t, const void *, const void *, void **);
typedef HRESULT (__stdcall *pfn_CmdListClose)(void *);
typedef HRESULT (__stdcall *pfn_CmdListReset)(void *, void *pAlloc, void *pInitState);
typedef HRESULT (__stdcall *pfn_CmdAllocReset)(void *);
typedef void    (__stdcall *pfn_ExecuteCommandLists)(void *queue, uint32_t num, void *const *lists);

static const uint8_t kIID_IDXGIFactory1[16] = {
    0x78,0xae,0x0a,0x77,0x6f,0xf2,0xba,0x4d,0xa8,0x29,0x25,0x3c,0x83,0xd1,0xb3,0x87
};
static const uint8_t kIID_ID3D12Device[16] = {
    0xf1,0x19,0x98,0x18,0xb6,0x1d,0x57,0x4b,0xbe,0x54,0x18,0x21,0x33,0x9b,0x85,0xf7
};
/* IID_ID3D12CommandQueue = {0ec870a6-5d7e-4c22-8cfc-5baae07616ed} */
static const uint8_t kIID_ID3D12CommandQueue[16] = {
    0xa6,0x70,0xc8,0x0e,0x7e,0x5d,0x22,0x4c,0x8c,0xfc,0x5b,0xaa,0xe0,0x76,0x16,0xed
};
static const uint8_t kIID_ID3D12Resource[16] = {
    0xbe,0x42,0x64,0x69,0x2e,0xa7,0x59,0x40,0xbc,0x79,0x5b,0x5c,0x98,0x04,0x0f,0xad
};
/* IID_ID3D12CommandAllocator = {6102dee4-af59-4b09-b999-b44d73f09b24} */
static const uint8_t kIID_ID3D12CommandAllocator[16] = {
    0xe4,0xde,0x02,0x61,0x59,0xaf,0x09,0x4b,0xb9,0x99,0xb4,0x4d,0x73,0xf0,0x9b,0x24
};
/* IID_ID3D12GraphicsCommandList = {5b160d0f-ac1b-4185-8ba8-b3ae42a5a455} */
static const uint8_t kIID_ID3D12GraphicsCommandList[16] = {
    0x0f,0x0d,0x16,0x5b,0x1b,0xac,0x85,0x41,0x8b,0xa8,0xb3,0xae,0x42,0xa5,0xa4,0x55
};

/* LmxxfNrApi structs from LmxxfNrApi.h */
typedef struct {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t max_input_width;
    uint32_t max_input_height;
    uint32_t history_supported;
    uint32_t overlap_supported;
    uint32_t graph_supported;
    uint32_t hip_ready;
    uint32_t gfx1201_target;
} LmxxfNrCapabilities;

typedef struct {
    uint32_t struct_size;
    void *device;
    void *queue;
    const uint16_t *assets_directory;
    uint32_t flags;
} LmxxfNrCreateInfo;

typedef struct {
    uint32_t struct_size;
    uint64_t session_id;
    uint64_t frame_id;
    uint64_t list_generation;
    void *command_list;
    uint32_t color_width;
    uint32_t color_height;
    void *color;
    uint32_t color_state;
    uint32_t flags;
    float transfer_strength;
    float color_strength;
    uint32_t debug_view;
    float model_scale;
} LmxxfNrFrameInfo64;

typedef struct {
    uint32_t struct_size;
    void *handle;
    void *private_output;
} LmxxfNrJob;

typedef struct {
    uint32_t struct_size;
    uint32_t abi_version;
    int32_t (*QueryCapabilities)(LmxxfNrCapabilities *out);
    int32_t (*Create)(const LmxxfNrCreateInfo *info, void **context);
    int32_t (*Destroy)(void *context);
    int32_t (*PrepareSession)(void *context);
    int32_t (*PrepareFrame)(void *context, const void *info, LmxxfNrJob *job);
    int32_t (*RecordInputs)(void *context, void *job, void *command_list);
    int32_t (*EnqueueHip)(void *context, void *job, void *command_queue);
    int32_t (*RecordOutputs)(void *context, void *job, void *command_list);
    int32_t (*ExecuteAfterProducer)(void *context, void *job, void *command_queue);
    int32_t (*CancelUnsubmitted)(void *context, void *job);
    int32_t (*Poll)(void *context, void *job, uint32_t *state);
    int32_t (*Retire)(void *context, void *job);
    int32_t (*ResetHistory)(void *context);
    int32_t (*Drain)(void *context);
    int32_t (*GetStatus)(void *context, char *buf, uint32_t buf_chars);
    int32_t (*GetLastError)(char *buf, uint32_t buf_chars);
    int32_t (*EnqueueHipAsync)(void *context, void *job, void *command_queue);
    int32_t (*AbandonJob)(void *context, void *job);
    int32_t (*OutputReady)(void *context, void *job, uint32_t *ready);
} LmxxfNrApi;

typedef int32_t (*pfn_LmxxfNrGetApi)(uint32_t abi_version, LmxxfNrApi *out);

void __stdcall mainCRTStartup(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    puts_raw("=== amdnr-linux REAL LmxxfNrRuntime.dll Test ===\n");

    HMODULE dxgi = LoadLibraryA("dxgi.dll");
    HMODULE d3d12 = LoadLibraryA("d3d12.dll");
    pfn_CreateDXGIFactory1 fn_fac = (pfn_CreateDXGIFactory1)GetProcAddress(dxgi, "CreateDXGIFactory1");
    pfn_D3D12CreateDevice fn_dev = (pfn_D3D12CreateDevice)GetProcAddress(d3d12, "D3D12CreateDevice");

    IDXGIFactory1 *fac = NULL;
    IDXGIAdapter1 *amd_ad = NULL;
    fn_fac(kIID_IDXGIFactory1, (void **)&fac);
    for (uint32_t i = 0; i < 8; ++i) {
        IDXGIAdapter1 *ad = NULL;
        if (fac->lpVtbl->EnumAdapters1(fac, i, &ad) != 0 || !ad) break;
        DXGI_ADAPTER_DESC1 d;
        if (ad->lpVtbl->GetDesc1(ad, &d) == 0 && d.VendorId == 0x1002u) {
            amd_ad = ad;
            break;
        }
    }

    ID3D12Device *dev = NULL;
    HRESULT hr = fn_dev(amd_ad, 0xb000u, kIID_ID3D12Device, (void **)&dev);
    puts_raw("D3D12CreateDevice hr="); put_u64_hex((uint32_t)hr); puts_raw("\n");
    if (hr != 0 || !dev) ExitProcess(1);

    D3D12_COMMAND_QUEUE_DESC qd = { 0 /* DIRECT */, 0, 0, 0 };
    void *queue = NULL;
    hr = ((pfn_CreateCommandQueue)dev->lpVtbl->v[8])(dev, &qd, kIID_ID3D12CommandQueue, &queue);
    puts_raw("CreateCommandQueue hr="); put_u64_hex((uint32_t)hr); puts_raw("\n");
    if (hr != 0 || !queue) ExitProcess(2);

    HMODULE rt = LoadLibraryA("LmxxfNrRuntime.dll");
    if (!rt) { puts_raw("FAIL: LoadLibraryA(LmxxfNrRuntime.dll)\n"); ExitProcess(3); }
    pfn_LmxxfNrGetApi fn_api = (pfn_LmxxfNrGetApi)GetProcAddress(rt, "LmxxfNrGetApi");
    if (!fn_api) { puts_raw("FAIL: GetProcAddress(LmxxfNrGetApi)\n"); ExitProcess(4); }

    LmxxfNrApi api;
    zero_mem(&api, sizeof api);
    api.struct_size = sizeof api;
    int32_t rc = fn_api(1, &api);
    puts_raw("LmxxfNrGetApi(1) = "); put_i64(rc); puts_raw("\n");
    if (rc != 0) ExitProcess(5);

    LmxxfNrCapabilities caps;
    zero_mem(&caps, sizeof caps);
    caps.struct_size = sizeof caps;
    rc = api.QueryCapabilities(&caps);
    puts_raw("QueryCapabilities = "); put_i64(rc);
    puts_raw(" max="); put_i64(caps.max_input_width); puts_raw("x"); put_i64(caps.max_input_height);
    puts_raw(" hip_ready="); put_i64(caps.hip_ready);
    puts_raw(" gfx1201="); put_i64(caps.gfx1201_target);
    puts_raw("\n");

    static const uint16_t kPak[] = u"Z:\\home\\chris\\.t3\\scratch\\2026-12-10-does-amd-nr-have-a-51efa8c2\\amdnr-inspect\\LmxxfNrRuntime.pak";
    LmxxfNrCreateInfo ci;
    zero_mem(&ci, sizeof ci);
    ci.struct_size = sizeof ci;
    ci.device = dev;
    ci.queue = queue;
    ci.assets_directory = kPak;
    ci.flags = 0;

    void *ctx = NULL;
    rc = api.Create(&ci, &ctx);
    char err[512];
    zero_mem(err, sizeof err);
    if (api.GetLastError) api.GetLastError(err, sizeof err);
    puts_raw("Create = "); put_i64(rc); puts_raw(" ctx="); put_u64_hex((uint64_t)(uintptr_t)ctx);
    puts_raw(" err='"); puts_raw(err); puts_raw("'\n");
    if (rc != 0 || !ctx) ExitProcess(6);

    rc = api.PrepareSession(ctx);
    zero_mem(err, sizeof err);
    if (api.GetLastError) api.GetLastError(err, sizeof err);
    puts_raw("PrepareSession = "); put_i64(rc);
    puts_raw(" err='"); puts_raw(err); puts_raw("'\n");

    char status[512];
    zero_mem(status, sizeof status);
    if (api.GetStatus) api.GetStatus(ctx, status, sizeof status);
    puts_raw("Status: "); puts_raw(status); puts_raw("\n");

    /* Try PrepareFrame with a 1280x720 R16G16B16A16_FLOAT input texture! */
    D3D12_HEAP_PROPERTIES hp = { 1, 0, 0, 1, 1 };
    D3D12_RESOURCE_DESC td;
    zero_mem(&td, sizeof td);
    td.Dimension = 3; td.Width = 1280; td.Height = 720;
    td.DepthOrArraySize = 1; td.MipLevels = 1;
    td.Format = 10; /* R16G16B16A16_FLOAT */
    td.SampleCount = 1; td.Flags = 4; /* ALLOW_UNORDERED_ACCESS */
    void *color = NULL;
    hr = ((pfn_CreateCommittedResource)dev->lpVtbl->v[27])(dev, &hp, 0, &td, 0, NULL, kIID_ID3D12Resource, &color);
    puts_raw("CreateCommittedResource(color) hr="); put_u64_hex((uint32_t)hr); puts_raw("\n");

    if (hr == 0 && color) {
        void *alloc = NULL;
        void *cmdlist = NULL;
        hr = ((pfn_CreateCommandAllocator)dev->lpVtbl->v[9])(dev, 0, kIID_ID3D12CommandAllocator, &alloc);
        if (hr == 0 && alloc) {
            hr = ((pfn_CreateCommandList)dev->lpVtbl->v[12])(dev, 0, 0, alloc, NULL, kIID_ID3D12GraphicsCommandList, &cmdlist);
        }
        puts_raw("CreateCommandList hr="); put_u64_hex((uint32_t)hr); puts_raw("\n");

        /* Run 5 full neural inference frames (1280x720) end-to-end on RX 9070 XT! */
        for (uint64_t f = 1; f <= 5 && hr == 0 && cmdlist; ++f) {
            if (f > 1) {
                ((pfn_CmdAllocReset)((*(void ***)alloc)[8]))(alloc);
                ((pfn_CmdListReset)((*(void ***)cmdlist)[10]))(cmdlist, alloc, NULL);
            }
            LmxxfNrFrameInfo64 fi;
            zero_mem(&fi, sizeof fi);
            fi.struct_size = 64;
            fi.session_id = 1;
            fi.frame_id = f;
            fi.list_generation = f;
            fi.command_list = cmdlist;
            fi.color_width = 1280;
            fi.color_height = 720;
            fi.color = color;

            LmxxfNrJob job;
            zero_mem(&job, sizeof job);
            job.struct_size = sizeof job;

            rc = api.PrepareFrame(ctx, &fi, &job);
            if (rc != 0) {
                zero_mem(err, sizeof err);
                if (api.GetLastError) api.GetLastError(err, sizeof err);
                puts_raw("FAIL PrepareFrame frame="); put_i64((int64_t)f);
                puts_raw(" rc="); put_i64(rc); puts_raw(" err='"); puts_raw(err); puts_raw("'\n");
                break;
            }
            rc = api.RecordInputs(ctx, job.handle, cmdlist);
            if (rc != 0) { puts_raw("FAIL RecordInputs rc="); put_i64(rc); puts_raw("\n"); break; }

            /* Close & Execute producer list */
            ((pfn_CmdListClose)((*(void ***)cmdlist)[9]))(cmdlist);
            void *lists[1] = { cmdlist };
            ((pfn_ExecuteCommandLists)((*(void ***)queue)[10]))(queue, 1, lists);

            /* Enqueue real 71-block HIP neural inference on RX 9070 XT! */
            rc = api.EnqueueHip(ctx, job.handle, queue);
            if (rc != 0) {
                zero_mem(err, sizeof err);
                if (api.GetLastError) api.GetLastError(err, sizeof err);
                puts_raw("FAIL EnqueueHip rc="); put_i64(rc); puts_raw(" err='"); puts_raw(err); puts_raw("'\n");
                break;
            }

            /* Record & execute consumer output */
            puts_raw("  after EnqueueHip, running RecordOutputs...\n");
            ((pfn_CmdListReset)((*(void ***)cmdlist)[10]))(cmdlist, alloc, NULL);
            rc = api.RecordOutputs(ctx, job.handle, cmdlist);
            puts_raw("  RecordOutputs rc="); put_i64(rc); puts_raw("\n");
            ((pfn_CmdListClose)((*(void ***)cmdlist)[9]))(cmdlist);
            ((pfn_ExecuteCommandLists)((*(void ***)queue)[10]))(queue, 1, lists);
            puts_raw("  calling Retire...\n");
            api.Retire(ctx, job.handle);
            puts_raw("  calling Drain...\n");
            api.Drain(ctx);
            puts_raw("  Drain returned!\n");

            zero_mem(status, sizeof status);
            if (api.GetStatus) api.GetStatus(ctx, status, sizeof status);
            puts_raw("Frame "); put_i64((int64_t)f); puts_raw(" OK -> "); puts_raw(status); puts_raw("\n");
        }
    }

    api.Destroy(ctx);
    puts_raw("=== LMXXF REAL TEST DONE ===\n");
    ExitProcess(0);
}
