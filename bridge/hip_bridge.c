#define _GNU_SOURCE
#include <dlfcn.h>
#include <drm/drm.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "../common/hip_bridge_abi.h"

/* ---- Logging & Tracing -------------------------------------------------- */

static int g_log_enabled = -1;
static int g_trace_enabled = -1;

static void bridge_log(const char *fmt, ...) {
    if (g_log_enabled < 0) {
        const char *v = getenv("AMDNR_BRIDGE_LOG");
        g_log_enabled = (v && v[0] && v[0] != '0') ? 1 : 0;
    }
    if (!g_log_enabled) return;
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "[amdnr-hip-bridge pid=%d] ", (int)getpid());
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

static int trace_enabled(void) {
    if (g_trace_enabled < 0) {
        const char *v = getenv("AMDNR_BRIDGE_TRACE");
        g_trace_enabled = (v && v[0] && v[0] != '0') ? 1 : 0;
    }
    return g_trace_enabled;
}

/* ---- Symbol Table ------------------------------------------------------- */

static const char *const kFuncNames[HIP_FN_COUNT] = {
#define AMDNR_NAME(name, argc, ptr_ret, special) #name,
    AMDNR_HIP_FUNCTIONS(AMDNR_NAME)
#undef AMDNR_NAME
};

static void *g_real[HIP_FN_COUNT];
static int32_t (*g_hipLaunchHostFunc)(void *stream, void (*fn)(void *), void *userData);
static int g_loaded = 0; /* 0 = not tried, 1 = loaded, -1 = failed */
static pthread_mutex_t g_load_mutex = PTHREAD_MUTEX_INITIALIZER;

static void load_rocm_hip(void) {
    pthread_mutex_lock(&g_load_mutex);
    if (g_loaded != 0) {
        pthread_mutex_unlock(&g_load_mutex);
        return;
    }

    const char *env_path = getenv("AMDNR_HIP_LIB");
    void *lib = NULL;
    const char *tried = NULL;

    if (env_path && env_path[0]) {
        tried = env_path;
        lib = dlopen(env_path, RTLD_NOW | RTLD_LOCAL);
    }
    if (!lib) {
        tried = "libamdhip64.so.7";
        lib = dlopen("libamdhip64.so.7", RTLD_NOW | RTLD_LOCAL);
    }
    if (!lib) {
        tried = "/opt/rocm/lib/libamdhip64.so.7";
        lib = dlopen("/opt/rocm/lib/libamdhip64.so.7", RTLD_NOW | RTLD_LOCAL);
    }
    if (!lib) {
        tried = "libamdhip64.so";
        lib = dlopen("libamdhip64.so", RTLD_NOW | RTLD_LOCAL);
    }

    if (!lib) {
        bridge_log("failed to dlopen ROCm HIP (last tried %s): %s",
                   tried ? tried : "(none)", dlerror());
        g_loaded = -1;
        pthread_mutex_unlock(&g_load_mutex);
        return;
    }

    int missing = 0;
    for (int i = 0; i < HIP_FN_COUNT; ++i) {
        g_real[i] = dlsym(lib, kFuncNames[i]);
        if (!g_real[i]) {
            bridge_log("symbol missing in ROCm HIP: %s", kFuncNames[i]);
            ++missing;
        }
    }
    g_hipLaunchHostFunc = (int32_t (*)(void *, void (*)(void *), void *))
        dlsym(lib, "hipLaunchHostFunc");
    bridge_log("loaded ROCm HIP (%s); %d/%d symbols resolved (hipLaunchHostFunc=%s)",
               tried, HIP_FN_COUNT - missing, HIP_FN_COUNT,
               g_hipLaunchHostFunc ? "yes" : "no");
    __atomic_store_n(&g_loaded, 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_load_mutex);
}

static inline void *get_real(int id) {
    int st = __atomic_load_n(&g_loaded, __ATOMIC_ACQUIRE);
    if (__builtin_expect(st == 0, 0)) {
        load_rocm_hip();
        st = __atomic_load_n(&g_loaded, __ATOMIC_ACQUIRE);
    }
    return (st > 0 && id >= 0 && id < HIP_FN_COUNT) ? g_real[id] : NULL;
}

/* ---- Wine ntdll / d3dkmt interop helpers -------------------------------- */

typedef int32_t (*wine_handle_to_fd_t)(void *handle, unsigned int access,
                                       int *fd, unsigned int *options);
typedef int32_t (*wine_server_call_t)(void *request);
typedef int32_t (*wine_nt_close_t)(void *handle);

static void *find_loaded_so_by_basename(const char *basename) {
    void *h = dlopen(basename, RTLD_NOW | RTLD_NOLOAD);
    if (h) return h;

    FILE *maps = fopen("/proc/self/maps", "r");
    if (!maps) return NULL;
    char line[1024];
    size_t blen = strlen(basename);
    while (fgets(line, sizeof line, maps)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == ' '))
            line[--len] = '\0';
        char *path = strchr(line, '/');
        char *slash = strrchr(line, '/');
        if (path && slash && strlen(slash + 1) == blen &&
            strcmp(slash + 1, basename) == 0) {
            h = dlopen(path, RTLD_NOW | RTLD_NOLOAD);
            if (h) break;
        }
    }
    fclose(maps);
    return h;
}

static void *find_wine_symbol(const char *name) {
    void *sym = dlsym(RTLD_DEFAULT, name);
    if (sym) return sym;
    void *ntdll = find_loaded_so_by_basename("ntdll.so");
    if (ntdll) sym = dlsym(ntdll, name);
    bridge_log("wine symbol %s: %s", name, sym ? "found" : "NOT found");
    return sym;
}

/*
 * Dynamically detect the d3dkmt_object_open wineserver opcode from loaded
 * win32u.so (differs across Proton builds: 0x135 in GE-Proton11, 0x132 in
 * CachyOS Proton, 0x130 in Proton Experimental).
 */
static unsigned int detect_d3dkmt_opcode_from_win32u(void) {
    void *w32u = find_loaded_so_by_basename("win32u.so");
    if (!w32u) return 0;
    const unsigned char *fn = (const unsigned char *)dlsym(w32u, "d3dkmt_object_open");
    if (!fn) return 0;

    /* Scan prologue (first 160 bytes) for movl $imm32, disp(%rbp/%rsp): C7 85/84 ... imm32 */
    for (int i = 0; i < 150; ++i) {
        if (fn[i] == 0xc7 && (fn[i + 1] == 0x85 || fn[i + 1] == 0x45)) {
            int imm_off = (fn[i + 1] == 0x85) ? (i + 6) : (i + 3);
            uint32_t imm = 0;
            memcpy(&imm, fn + imm_off, 4);
            if (imm >= 0x100 && imm <= 0x200) {
                bridge_log("detected d3dkmt_object_open opcode 0x%x from win32u.so", imm);
                return imm;
            }
        }
        if (fn[i] == 0xc7 && fn[i + 1] == 0x84 && fn[i + 2] == 0x24) {
            uint32_t imm = 0;
            memcpy(&imm, fn + i + 7, 4);
            if (imm >= 0x100 && imm <= 0x200) {
                bridge_log("detected d3dkmt_object_open opcode 0x%x from win32u.so (rsp)", imm);
                return imm;
            }
        }
    }
    return 0;
}

static unsigned int get_d3dkmt_open_request(void) {
    static int cached = -1;
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    int v = __atomic_load_n(&cached, __ATOMIC_ACQUIRE);
    if (v >= 0) return (unsigned int)v;

    pthread_mutex_lock(&mu);
    if (cached < 0) {
        const char *env = getenv("AMDNR_D3DKMT_REQUEST");
        if (env && env[0]) {
            cached = (int)strtoul(env, NULL, 0);
        } else {
            unsigned int detected = detect_d3dkmt_opcode_from_win32u();
            cached = detected ? (int)detected : 0x135;
        }
    }
    v = cached;
    pthread_mutex_unlock(&mu);
    return (unsigned int)v;
}

enum {
    K_D3DKMT_SYNC_OBJECT = 5,
    K_D3DKMT_RESOURCE    = 6,
};

static int open_d3dkmt_shared_fd(void *shared_handle, unsigned int obj_type,
                                 const char *expected_prefix) {
    if (!shared_handle) return -1;
    unsigned int req_id = get_d3dkmt_open_request();
    if (req_id == 0) return -1;

    static wine_handle_to_fd_t fn_handle_to_fd = NULL;
    static wine_server_call_t  fn_server_call  = NULL;
    static wine_nt_close_t     fn_nt_close     = NULL;
    static int resolved = 0;
    static pthread_mutex_t sym_mu = PTHREAD_MUTEX_INITIALIZER;
    if (!__atomic_load_n(&resolved, __ATOMIC_ACQUIRE)) {
        pthread_mutex_lock(&sym_mu);
        if (!resolved) {
            fn_handle_to_fd = (wine_handle_to_fd_t)find_wine_symbol("wine_server_handle_to_fd");
            fn_server_call  = (wine_server_call_t)find_wine_symbol("wine_server_call");
            fn_nt_close     = (wine_nt_close_t)find_wine_symbol("NtClose");
            __atomic_store_n(&resolved, 1, __ATOMIC_RELEASE);
        }
        pthread_mutex_unlock(&sym_mu);
    }
    if (!fn_handle_to_fd || !fn_server_call) return -1;

    /* Zeroed 256-byte buffer covers __server_request_info + GE-Proton debug name slot at +0xa0 */
    unsigned char info[256];
    memset(info, 0, sizeof info);
    unsigned int *w = (unsigned int *)info;
    w[0] = req_id;
    w[3] = obj_type;
    w[4] = 0; /* global handle = 0; pass NT shared handle in w[5] */
    w[5] = (unsigned int)(uintptr_t)shared_handle;

    int32_t status = fn_server_call(info);
    if (status != 0) {
        bridge_log("d3dkmt_object_open(req=0x%x, type=%u, handle=%p) failed: 0x%x",
                   req_id, obj_type, shared_handle, (unsigned int)status);
        return -1;
    }

    void *inner = (void *)(uintptr_t)w[3];
    int fd = -1;
    status = fn_handle_to_fd(inner, 0, &fd, NULL);
    if (fn_nt_close && inner) {
        fn_nt_close(inner);
    }
    if (status != 0 || fd < 0) {
        bridge_log("wine_server_handle_to_fd(inner=%p, type=%u) failed: 0x%x",
                   inner, obj_type, (unsigned int)status);
        return -1;
    }

    char link_path[64], target[128];
    snprintf(link_path, sizeof link_path, "/proc/self/fd/%d", fd);
    ssize_t n = readlink(link_path, target, sizeof target - 1);
    target[n > 0 ? n : 0] = '\0';
    bridge_log("d3dkmt_object_open(type=%u, handle=%p) -> fd=%d (%s)",
               obj_type, shared_handle, fd, target);

    if (expected_prefix && strncmp(target, expected_prefix, strlen(expected_prefix)) != 0) {
        bridge_log("fd=%d target '%s' does not match expected '%s'",
                   fd, target, expected_prefix);
        close(fd);
        return -1;
    }
    return fd;
}

/* ---- Generic Thunks ----------------------------------------------------- */

typedef int32_t (*fn0_t)(void);
typedef int32_t (*fn1_t)(uint64_t);
typedef int32_t (*fn2_t)(uint64_t, uint64_t);
typedef int32_t (*fn3_t)(uint64_t, uint64_t, uint64_t);
typedef int32_t (*fn4_t)(uint64_t, uint64_t, uint64_t, uint64_t);
typedef int32_t (*fn5_t)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
typedef int32_t (*fn11_t)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                          uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
typedef uint64_t (*fn1_ptr_t)(uint64_t);

#define CALL_0(fn, a)  ((fn0_t)(fn))()
#define CALL_1(fn, a)  ((fn1_t)(fn))(a[0])
#define CALL_2(fn, a)  ((fn2_t)(fn))(a[0], a[1])
#define CALL_3(fn, a)  ((fn3_t)(fn))(a[0], a[1], a[2])
#define CALL_4(fn, a)  ((fn4_t)(fn))(a[0], a[1], a[2], a[3])
#define CALL_5(fn, a)  ((fn5_t)(fn))(a[0], a[1], a[2], a[3], a[4])
#define CALL_11(fn, a) ((fn11_t)(fn))(a[0], a[1], a[2], a[3], a[4], \
                                      a[5], a[6], a[7], a[8], a[9], a[10])

#define DEFINE_THUNK_0_0(name, argc) \
    static int32_t thunk_##name(void *p) { \
        amdnr_hip_call_t *c = (amdnr_hip_call_t *)p; \
        void *fn = get_real(HIP_FN_##name); \
        if (!fn) { c->ret = AMDNR_HIP_ERROR_NOT_SUPPORTED; return 0; } \
        int32_t rc = CALL_##argc(fn, c->a); \
        c->ret = (uint64_t)(uint32_t)rc; \
        if (trace_enabled()) bridge_log("call %s -> %d", #name, rc); \
        return 0; \
    }

#define DEFINE_THUNK_1_0(name, argc) \
    static int32_t thunk_##name(void *p) { \
        amdnr_hip_call_t *c = (amdnr_hip_call_t *)p; \
        void *fn = get_real(HIP_FN_##name); \
        if (!fn) { c->ret = (uint64_t)(uintptr_t)"hipErrorNotSupported"; return 0; } \
        c->ret = ((fn1_ptr_t)fn)(c->a[0]); \
        if (trace_enabled()) bridge_log("call %s(%llu) -> %s", #name, \
                                        (unsigned long long)c->a[0], \
                                        (const char *)(uintptr_t)c->ret); \
        return 0; \
    }

/* Special thunks are declared below; stub macro expands nothing for special=1 */
#define DEFINE_THUNK_0_1(name, argc) static int32_t thunk_##name(void *p);
#define DEFINE_THUNK_1_1(name, argc) static int32_t thunk_##name(void *p);

#define DEFINE_THUNK_DISPATCH(name, argc, ptr_ret, special) \
    DEFINE_THUNK_##ptr_ret##_##special(name, argc)

AMDNR_HIP_FUNCTIONS(DEFINE_THUNK_DISPATCH)

/* ---- Special Thunk: hipGetDevicePropertiesR0600 ------------------------- */

static int32_t thunk_hipGetDevicePropertiesR0600(void *p) {
    amdnr_hip_call_t *c = (amdnr_hip_call_t *)p;
    void *fn = get_real(HIP_FN_hipGetDevicePropertiesR0600);
    if (!fn) {
        c->ret = AMDNR_HIP_ERROR_NOT_SUPPORTED;
        return 0;
    }
    int32_t rc = ((fn2_t)fn)(c->a[0], c->a[1]);
    c->ret = (uint64_t)(uint32_t)rc;
    if (rc == 0 && c->a[0]) {
        const char *name = (const char *)(uintptr_t)c->a[0];
        bridge_log("hipGetDevicePropertiesR0600(dev=%d) -> '%s'",
                   (int)c->a[1], name);
    }
    return 0;
}

/* ---- Special Thunk: hipModuleLoad --------------------------------------- */

static void win_path_to_unix(const char *win, char *out, size_t out_sz) {
    if (!win || !out || out_sz == 0) return;

    /* Already a POSIX path */
    if (win[0] == '/') {
        snprintf(out, out_sz, "%s", win);
        return;
    }

    size_t pos = 0;
    const char *src = win;

    /* Z:\path -> /path */
    if ((win[0] == 'Z' || win[0] == 'z') && win[1] == ':') {
        src = win + 2;
    } else if ((win[0] == 'C' || win[0] == 'c') && win[1] == ':') {
        const char *pfx = getenv("WINEPREFIX");
        if (pfx && pfx[0]) {
            int n = snprintf(out, out_sz, "%s/drive_c", pfx);
            if (n > 0 && (size_t)n < out_sz) pos = (size_t)n;
        }
        src = win + 2;
    }

    while (*src && pos + 1 < out_sz) {
        char ch = *src++;
        out[pos++] = (ch == '\\') ? '/' : ch;
    }
    out[pos] = '\0';
}

static int32_t thunk_hipModuleLoad(void *p) {
    amdnr_hip_call_t *c = (amdnr_hip_call_t *)p;
    void *fn = get_real(HIP_FN_hipModuleLoad);
    if (!fn) {
        c->ret = AMDNR_HIP_ERROR_NOT_SUPPORTED;
        return 0;
    }
    const char *in_path = (const char *)(uintptr_t)c->a[1];
    char unix_path[PATH_MAX];
    const char *path_to_use = in_path;
    if (in_path && (strchr(in_path, '\\') || (in_path[0] && in_path[1] == ':'))) {
        win_path_to_unix(in_path, unix_path, sizeof unix_path);
        path_to_use = unix_path;
        bridge_log("hipModuleLoad path: '%s' -> '%s'", in_path, unix_path);
    }
    int32_t rc = ((fn2_t)fn)(c->a[0], (uint64_t)(uintptr_t)path_to_use);
    c->ret = (uint64_t)(uint32_t)rc;
    return 0;
}

/* ---- Special Thunk: hipImportExternalMemory ----------------------------- */

typedef struct {
    unsigned int type;
    union {
        int fd;
        struct {
            void *handle;
            const void *name;
        } win32;
        const void *nv_sci_buf;
    } handle;
    unsigned long long size;
    unsigned int flags;
    unsigned int reserved[16];
} hip_ext_mem_desc_t;

enum {
    EXT_MEM_OPAQUE_FD = 1,
    EXT_MEM_OPAQUE_WIN32 = 2,
    EXT_MEM_OPAQUE_WIN32_KMT = 3,
    EXT_MEM_D3D12_HEAP = 4,
    EXT_MEM_D3D12_RESOURCE = 5,
};

static int32_t thunk_hipImportExternalMemory(void *p) {
    amdnr_hip_call_t *c = (amdnr_hip_call_t *)p;
    void *fn = get_real(HIP_FN_hipImportExternalMemory);
    if (!fn || !c->a[1]) {
        c->ret = AMDNR_HIP_ERROR_NOT_SUPPORTED;
        return 0;
    }

    hip_ext_mem_desc_t desc = *(const hip_ext_mem_desc_t *)(uintptr_t)c->a[1];
    bridge_log("hipImportExternalMemory(type=%u, handle=%p, size=%llu, flags=0x%x)",
               desc.type, desc.handle.win32.handle, desc.size, desc.flags);

    int opened_fd = -1;
    if (desc.type == EXT_MEM_OPAQUE_FD) {
        /* Pass through native Linux opaque FD directly */
    } else if (desc.type == EXT_MEM_OPAQUE_WIN32 ||
               desc.type == EXT_MEM_D3D12_HEAP ||
               desc.type == EXT_MEM_D3D12_RESOURCE) {
        if (!desc.handle.win32.handle) {
            c->ret = AMDNR_HIP_ERROR_INVALID_VALUE;
            return 0;
        }
        opened_fd = open_d3dkmt_shared_fd(desc.handle.win32.handle,
                                          K_D3DKMT_RESOURCE, "/dmabuf:");
        if (opened_fd < 0) {
            c->ret = AMDNR_HIP_ERROR_NOT_SUPPORTED;
            return 0;
        }
        desc.type = EXT_MEM_OPAQUE_FD;
        desc.handle.fd = opened_fd;
    } else {
        bridge_log("hipImportExternalMemory: unsupported handle type %u", desc.type);
        c->ret = AMDNR_HIP_ERROR_NOT_SUPPORTED;
        return 0;
    }

    int32_t rc = ((fn2_t)fn)(c->a[0], (uint64_t)(uintptr_t)&desc);
    if (opened_fd >= 0) {
        /* ROCm imports DMA-BUF by borrowing/duping the fd; close our copy so we don't leak FDs */
        close(opened_fd);
    }
    bridge_log("hipImportExternalMemory -> %d", rc);
    c->ret = (uint64_t)(uint32_t)rc;
    return 0;
}

/* ---- Special Thunks: External Semaphores (DRM Timeline Syncobj) --------- */

typedef struct {
    unsigned int type;
    union {
        int fd;
        struct {
            void *handle;
            const void *name;
        } win32;
        const void *nv_sci_sync;
    } handle;
    unsigned int flags;
    unsigned int reserved[16];
} hip_ext_sem_desc_t;

typedef struct {
    struct {
        struct { unsigned long long value; } fence;
        union { void *fence; unsigned long long reserved; } nv_sci_sync;
        struct { unsigned long long key; } keyed_mutex;
        unsigned int reserved[12];
    } params;
    unsigned int flags;
    unsigned int reserved[16];
} hip_ext_sem_signal_params_t;

typedef struct {
    struct {
        struct { unsigned long long value; } fence;
        union { void *fence; unsigned long long reserved; } nv_sci_sync;
        struct { unsigned long long key; unsigned int timeout_ms; } keyed_mutex;
        unsigned int reserved[10];
    } params;
    unsigned int flags;
    unsigned int reserved[16];
} hip_ext_sem_wait_params_t;

enum {
    EXT_SEM_OPAQUE_FD = 1,
    EXT_SEM_OPAQUE_WIN32 = 2,
    EXT_SEM_OPAQUE_WIN32_KMT = 3,
    EXT_SEM_D3D12_FENCE = 4,
    EXT_SEM_D3D11_FENCE = 5,
    EXT_SEM_TIMELINE_FD = 9,
    EXT_SEM_TIMELINE_WIN32 = 10,
};

#define AMDNR_SYNCOBJ_MAGIC 0x53594E434F424A31ULL /* "SYNCOBJ1" */

typedef struct {
    uint64_t magic;
    int      drm_fd;
    uint32_t handle;
    int      is_timeline;
} amdnr_drm_sem_t;

static int g_drm_render_fd = -1;
static pthread_mutex_t g_drm_mutex = PTHREAD_MUTEX_INITIALIZER;

static int get_drm_render_fd(void) {
    pthread_mutex_lock(&g_drm_mutex);
    if (g_drm_render_fd >= 0) {
        int fd = g_drm_render_fd;
        pthread_mutex_unlock(&g_drm_mutex);
        return fd;
    }
    /* Prefer AMD (0x1002) render node, fallback to first accessible renderD* */
    int fallback_fd = -1;
    for (int i = 128; i < 144; ++i) {
        char path[64], sysfs[96];
        snprintf(path, sizeof path, "/dev/dri/renderD%d", i);
        int fd = open(path, O_RDWR | O_CLOEXEC);
        if (fd < 0) continue;

        snprintf(sysfs, sizeof sysfs, "/sys/class/drm/renderD%d/device/vendor", i);
        FILE *vf = fopen(sysfs, "r");
        int is_amd = 0;
        if (vf) {
            char vbuf[32] = "";
            if (fgets(vbuf, sizeof vbuf, vf) && strstr(vbuf, "1002")) is_amd = 1;
            fclose(vf);
        }
        if (is_amd) {
            if (fallback_fd >= 0) close(fallback_fd);
            g_drm_render_fd = fd;
            bridge_log("opened AMD DRM render node %s (fd=%d)", path, fd);
            pthread_mutex_unlock(&g_drm_mutex);
            return fd;
        }
        if (fallback_fd < 0) fallback_fd = fd;
        else close(fd);
    }
    g_drm_render_fd = fallback_fd;
    pthread_mutex_unlock(&g_drm_mutex);
    return fallback_fd;
}

static int is_drm_sem(const void *ptr) {
    if (!ptr) return 0;
    const amdnr_drm_sem_t *s = (const amdnr_drm_sem_t *)ptr;
    return s->magic == AMDNR_SYNCOBJ_MAGIC;
}

static int32_t thunk_hipImportExternalSemaphore(void *p) {
    amdnr_hip_call_t *c = (amdnr_hip_call_t *)p;
    void **out_sem = (void **)(uintptr_t)c->a[0];
    const hip_ext_sem_desc_t *in_desc = (const hip_ext_sem_desc_t *)(uintptr_t)c->a[1];
    if (!out_sem || !in_desc) {
        c->ret = AMDNR_HIP_ERROR_INVALID_VALUE;
        return 0;
    }

    hip_ext_sem_desc_t desc = *in_desc;
    bridge_log("hipImportExternalSemaphore(type=%u, handle=%p, flags=0x%x)",
               desc.type, desc.handle.win32.handle, desc.flags);

    int fd = -1;
    int is_timeline = 0;
    if (desc.type == EXT_SEM_OPAQUE_FD || desc.type == EXT_SEM_TIMELINE_FD) {
        fd = desc.handle.fd;
        is_timeline = (desc.type == EXT_SEM_TIMELINE_FD);
    } else if (desc.type == EXT_SEM_OPAQUE_WIN32 ||
               desc.type == EXT_SEM_D3D12_FENCE ||
               desc.type == EXT_SEM_D3D11_FENCE ||
               desc.type == EXT_SEM_TIMELINE_WIN32) {
        if (!desc.handle.win32.handle) {
            c->ret = AMDNR_HIP_ERROR_INVALID_VALUE;
            return 0;
        }
        fd = open_d3dkmt_shared_fd(desc.handle.win32.handle, K_D3DKMT_SYNC_OBJECT, NULL);
        is_timeline = (desc.type == EXT_SEM_D3D12_FENCE ||
                       desc.type == EXT_SEM_D3D11_FENCE ||
                       desc.type == EXT_SEM_TIMELINE_WIN32);
    } else {
        bridge_log("hipImportExternalSemaphore: unsupported handle type %u", desc.type);
        c->ret = AMDNR_HIP_ERROR_NOT_SUPPORTED;
        return 0;
    }
    if (fd < 0) {
        c->ret = AMDNR_HIP_ERROR_NOT_SUPPORTED;
        return 0;
    }

    int drm_fd = get_drm_render_fd();
    if (drm_fd < 0) {
        bridge_log("hipImportExternalSemaphore: no DRM render node available");
        if (desc.type != EXT_SEM_OPAQUE_FD && desc.type != EXT_SEM_TIMELINE_FD) close(fd);
        c->ret = AMDNR_HIP_ERROR_NOT_SUPPORTED;
        return 0;
    }

    struct drm_syncobj_handle req;
    memset(&req, 0, sizeof req);
    req.fd = fd;
    int io = ioctl(drm_fd, DRM_IOCTL_SYNCOBJ_FD_TO_HANDLE, &req);
    int saved_errno = errno;
    if (desc.type != EXT_SEM_OPAQUE_FD && desc.type != EXT_SEM_TIMELINE_FD) {
        close(fd);
    }
    if (io != 0) {
        bridge_log("DRM_IOCTL_SYNCOBJ_FD_TO_HANDLE failed: errno=%d (%s)",
                   saved_errno, strerror(saved_errno));
        c->ret = AMDNR_HIP_ERROR_NOT_SUPPORTED;
        return 0;
    }

    amdnr_drm_sem_t *sem = (amdnr_drm_sem_t *)malloc(sizeof *sem);
    if (!sem) {
        struct drm_syncobj_destroy d = { .handle = req.handle, .pad = 0 };
        ioctl(drm_fd, DRM_IOCTL_SYNCOBJ_DESTROY, &d);
        c->ret = AMDNR_HIP_ERROR_NOT_SUPPORTED;
        return 0;
    }
    sem->magic = AMDNR_SYNCOBJ_MAGIC;
    sem->drm_fd = drm_fd;
    sem->handle = req.handle;
    sem->is_timeline = is_timeline;

    *out_sem = sem;
    bridge_log("hipImportExternalSemaphore -> 0 (drm syncobj handle=%u timeline=%d)",
               req.handle, is_timeline);
    c->ret = 0;
    return 0;
}

static int32_t thunk_hipDestroyExternalSemaphore(void *p) {
    amdnr_hip_call_t *c = (amdnr_hip_call_t *)p;
    void *ptr = (void *)(uintptr_t)c->a[0];
    if (is_drm_sem(ptr)) {
        amdnr_drm_sem_t *sem = (amdnr_drm_sem_t *)ptr;
        struct drm_syncobj_destroy d = { .handle = sem->handle, .pad = 0 };
        ioctl(sem->drm_fd, DRM_IOCTL_SYNCOBJ_DESTROY, &d);
        sem->magic = 0;
        free(sem);
        c->ret = 0;
        return 0;
    }
    void *fn = get_real(HIP_FN_hipDestroyExternalSemaphore);
    c->ret = fn ? (uint64_t)(uint32_t)((fn1_t)fn)(c->a[0]) : AMDNR_HIP_ERROR_NOT_SUPPORTED;
    return 0;
}

static int64_t monotonic_ns_plus(int64_t delta_ns) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec + delta_ns;
}

typedef struct {
    int       drm_fd;
    uint32_t  count;
    uint32_t *handles;
    uint64_t *points;
    uint32_t  inline_handles[16];
    uint64_t  inline_points[16];
} amdnr_signal_job_t;

static int signal_syncobjs_now(amdnr_signal_job_t *job) {
    struct drm_syncobj_timeline_array req;
    memset(&req, 0, sizeof req);
    req.handles = (uintptr_t)job->handles;
    req.points  = (uintptr_t)job->points;
    req.count_handles = job->count;
    req.flags = 0;
    int io = ioctl(job->drm_fd, DRM_IOCTL_SYNCOBJ_TIMELINE_SIGNAL, &req);
    if (io != 0) {
        bridge_log("DRM_IOCTL_SYNCOBJ_TIMELINE_SIGNAL failed: errno=%d", errno);
        return -1;
    }
    return 0;
}

static void free_signal_job(amdnr_signal_job_t *job) {
    if (!job) return;
    if (job->handles != job->inline_handles) free(job->handles);
    if (job->points  != job->inline_points)  free(job->points);
    free(job);
}

static void signal_host_callback(void *user_data) {
    amdnr_signal_job_t *job = (amdnr_signal_job_t *)user_data;
    signal_syncobjs_now(job);
    free_signal_job(job);
}

static int32_t thunk_hipWaitExternalSemaphoresAsync(void *p) {
    amdnr_hip_call_t *c = (amdnr_hip_call_t *)p;
    void *const *sems = (void *const *)(uintptr_t)c->a[0];
    const hip_ext_sem_wait_params_t *params =
        (const hip_ext_sem_wait_params_t *)(uintptr_t)c->a[1];
    unsigned int num = (unsigned int)c->a[2];
    if (num == 0) { c->ret = 0; return 0; }
    if (!sems) { c->ret = AMDNR_HIP_ERROR_INVALID_VALUE; return 0; }

    int any_drm = 0, all_drm = 1;
    for (unsigned int i = 0; i < num; ++i) {
        if (is_drm_sem(sems[i])) any_drm = 1;
        else all_drm = 0;
    }
    if (!any_drm) {
        void *fn = get_real(HIP_FN_hipWaitExternalSemaphoresAsync);
        c->ret = fn ? (uint64_t)(uint32_t)((fn4_t)fn)(c->a[0], c->a[1], c->a[2], c->a[3])
                    : AMDNR_HIP_ERROR_NOT_SUPPORTED;
        return 0;
    }
    if (!all_drm) { c->ret = AMDNR_HIP_ERROR_INVALID_VALUE; return 0; }

    uint32_t stack_handles[16];
    uint64_t stack_points[16];
    uint32_t *handles = (num <= 16) ? stack_handles : (uint32_t *)malloc(num * sizeof(uint32_t));
    uint64_t *points  = (num <= 16) ? stack_points  : (uint64_t *)malloc(num * sizeof(uint64_t));
    if (!handles || !points) {
        if (handles != stack_handles) free(handles);
        if (points  != stack_points)  free(points);
        c->ret = AMDNR_HIP_ERROR_NOT_SUPPORTED;
        return 0;
    }

    int drm_fd = ((amdnr_drm_sem_t *)sems[0])->drm_fd;
    for (unsigned int i = 0; i < num; ++i) {
        amdnr_drm_sem_t *s = (amdnr_drm_sem_t *)sems[i];
        handles[i] = s->handle;
        points[i] = params ? params[i].params.fence.value : 0;
    }

    struct drm_syncobj_timeline_wait req;
    memset(&req, 0, sizeof req);
    req.handles = (uintptr_t)handles;
    req.points  = (uintptr_t)points;
    req.timeout_nsec = monotonic_ns_plus(5000000000LL); /* 5s safety timeout */
    req.count_handles = num;
    req.flags = DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL | DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT;

    bridge_log("hipWaitExternalSemaphoresAsync(num=%u, handle[0]=%u, point[0]=%llu, stream=%p)",
               num, handles[0], (unsigned long long)points[0], (void *)(uintptr_t)c->a[3]);

    int io;
    do {
        io = ioctl(drm_fd, DRM_IOCTL_SYNCOBJ_TIMELINE_WAIT, &req);
    } while (io != 0 && errno == EINTR);

    if (handles != stack_handles) free(handles);
    if (points  != stack_points)  free(points);

    if (io != 0) {
        bridge_log("DRM_IOCTL_SYNCOBJ_TIMELINE_WAIT failed: errno=%d", errno);
        c->ret = AMDNR_HIP_ERROR_NOT_SUPPORTED;
        return 0;
    }
    c->ret = 0;
    return 0;
}

static int32_t thunk_hipSignalExternalSemaphoresAsync(void *p) {
    amdnr_hip_call_t *c = (amdnr_hip_call_t *)p;
    void *const *sems = (void *const *)(uintptr_t)c->a[0];
    const hip_ext_sem_signal_params_t *params =
        (const hip_ext_sem_signal_params_t *)(uintptr_t)c->a[1];
    unsigned int num = (unsigned int)c->a[2];
    void *stream = (void *)(uintptr_t)c->a[3];
    if (num == 0) { c->ret = 0; return 0; }
    if (!sems) { c->ret = AMDNR_HIP_ERROR_INVALID_VALUE; return 0; }

    int any_drm = 0, all_drm = 1;
    for (unsigned int i = 0; i < num; ++i) {
        if (is_drm_sem(sems[i])) any_drm = 1;
        else all_drm = 0;
    }
    if (!any_drm) {
        void *fn = get_real(HIP_FN_hipSignalExternalSemaphoresAsync);
        c->ret = fn ? (uint64_t)(uint32_t)((fn4_t)fn)(c->a[0], c->a[1], c->a[2], c->a[3])
                    : AMDNR_HIP_ERROR_NOT_SUPPORTED;
        return 0;
    }
    if (!all_drm) { c->ret = AMDNR_HIP_ERROR_INVALID_VALUE; return 0; }

    amdnr_signal_job_t *job = (amdnr_signal_job_t *)calloc(1, sizeof *job);
    if (!job) { c->ret = AMDNR_HIP_ERROR_NOT_SUPPORTED; return 0; }
    job->drm_fd = ((amdnr_drm_sem_t *)sems[0])->drm_fd;
    job->count = num;
    job->handles = (num <= 16) ? job->inline_handles : (uint32_t *)malloc(num * sizeof(uint32_t));
    job->points  = (num <= 16) ? job->inline_points  : (uint64_t *)malloc(num * sizeof(uint64_t));
    if (!job->handles || !job->points) {
        free_signal_job(job);
        c->ret = AMDNR_HIP_ERROR_NOT_SUPPORTED;
        return 0;
    }
    for (unsigned int i = 0; i < num; ++i) {
        amdnr_drm_sem_t *s = (amdnr_drm_sem_t *)sems[i];
        job->handles[i] = s->handle;
        job->points[i] = params ? params[i].params.fence.value : 0;
    }

    bridge_log("hipSignalExternalSemaphoresAsync(num=%u, handle[0]=%u, point[0]=%llu, stream=%p)",
               num, job->handles[0], (unsigned long long)job->points[0], stream);

    if (g_hipLaunchHostFunc) {
        int32_t rc = g_hipLaunchHostFunc(stream, signal_host_callback, job);
        if (rc == 0) {
            c->ret = 0;
            return 0;
        }
    }

    /* Fallback: synchronize stream then signal immediately */
    void *sync_fn = get_real(HIP_FN_hipStreamSynchronize);
    if (sync_fn) {
        int32_t src = ((fn1_t)sync_fn)((uint64_t)(uintptr_t)stream);
        if (src != 0) {
            free_signal_job(job);
            c->ret = (uint64_t)(uint32_t)src;
            return 0;
        }
    }
    int sig_ok = signal_syncobjs_now(job);
    free_signal_job(job);
    c->ret = (sig_ok == 0) ? 0 : AMDNR_HIP_ERROR_NOT_SUPPORTED;
    return 0;
}

/* ---- Dispatch Table & Process Handshake --------------------------------- */

static const amdnr_unix_entry_t g_dispatch[HIP_FN_COUNT] = {
#define AMDNR_ENTRY(name, argc, ptr_ret, special) thunk_##name,
    AMDNR_HIP_FUNCTIONS(AMDNR_ENTRY)
#undef AMDNR_ENTRY
};

static const amdnr_bridge_tag_t g_tag = {
    AMDNR_BRIDGE_MAGIC,
    AMDNR_BRIDGE_VERSION,
    HIP_FN_COUNT,
    g_dispatch,
};

static char g_handle_path[128];

__attribute__((constructor)) static void amdnr_bridge_init(void) {
    /*
     * Load libamdhip64.so.7 BEFORE Mesa/RADV loads its own LLVM so ROCm comgr
     * and Mesa LLVM do not collide on global symbols.
     */
    load_rocm_hip();

    /*
     * Publish g_tag into a per-process private page at AMDNR_BRIDGE_FIXED_ADDR.
     * Because this is a private mapping in each exec'd process, child Wine
     * processes never inherit a stale parent pointer, no /tmp files are created,
     * and no IsBadReadPtr probing (which triggers OptiScaler's VEH) is needed.
     */
    void *slot = mmap((void *)(uintptr_t)AMDNR_BRIDGE_FIXED_ADDR, 4096,
                      PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (slot == (void *)(uintptr_t)AMDNR_BRIDGE_FIXED_ADDR) {
        memcpy(slot, &g_tag, sizeof g_tag);
        mprotect(slot, 4096, PROT_READ);
        bridge_log("published bridge tag at fixed page %p", slot);
    } else {
        bridge_log("mmap(AMDNR_BRIDGE_FIXED_ADDR) failed: errno=%d", errno);
    }
}

__attribute__((destructor)) static void amdnr_bridge_fini(void) {
    (void)g_handle_path;
}
