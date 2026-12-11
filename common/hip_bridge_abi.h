#ifndef AMDNR_HIP_BRIDGE_ABI_H
#define AMDNR_HIP_BRIDGE_ABI_H

#include <stdint.h>

/*
 * Shared ABI between the Windows PE trampoline (amdhip64_7.dll / amdhip64_6.dll)
 * and the native Linux bridge (libamdnr_hip_bridge.so) over Wine's
 * ntdll!__wine_unix_call_dispatcher.
 *
 * Both sides execute in the same 64-bit process and address space.
 * Every bridged HIP function passes up to 12 64-bit integer/pointer arguments
 * and returns a 64-bit result (hipError_t zero-extended, or const char* pointer).
 */

#define AMDNR_BRIDGE_MAGIC 0x414D444E52484950ULL /* "AMDNRHIP" */
#define AMDNR_BRIDGE_VERSION 1u
/* Per-process private page published via MAP_FIXED_NOREPLACE in ld.so constructor */
#define AMDNR_BRIDGE_FIXED_ADDR 0x0000500000000000ULL

#define AMDNR_HIP_ERROR_NOT_SUPPORTED 801
#define AMDNR_HIP_ERROR_NO_DEVICE     100
#define AMDNR_HIP_ERROR_INVALID_VALUE 1

typedef struct amdnr_hip_call {
    uint64_t ret;
    uint64_t a[12];
} amdnr_hip_call_t;

typedef int32_t (*amdnr_unix_entry_t)(void *args);

typedef struct amdnr_bridge_tag {
    uint64_t magic;
    uint32_t version;
    uint32_t count;
    const amdnr_unix_entry_t *funcs;
} amdnr_bridge_tag_t;

/*
 * Complete list of bridged HIP functions.
 * X(name, argc, is_ptr_ret, is_special)
 */
#define AMDNR_HIP_FUNCTIONS(X) \
    X(hipInit,                          1, 0, 0) \
    X(hipDriverGetVersion,              1, 0, 0) \
    X(hipRuntimeGetVersion,             1, 0, 0) \
    X(hipGetDeviceCount,                1, 0, 0) \
    X(hipGetDevice,                     1, 0, 0) \
    X(hipSetDevice,                     1, 0, 0) \
    X(hipDeviceGetName,                 3, 0, 0) \
    X(hipDeviceGetAttribute,            3, 0, 0) \
    X(hipDeviceGetStreamPriorityRange,  2, 0, 0) \
    X(hipDeviceSynchronize,             0, 0, 0) \
    X(hipGetDevicePropertiesR0600,      2, 0, 1) \
    X(hipGetErrorName,                  1, 1, 0) \
    X(hipGetErrorString,                1, 1, 0) \
    X(hipGetLastError,                  0, 0, 0) \
    X(hipPeekAtLastError,               0, 0, 0) \
    X(hipCtxGetCurrent,                 1, 0, 0) \
    X(hipCtxSetCurrent,                 1, 0, 0) \
    X(hipMalloc,                        2, 0, 0) \
    X(hipFree,                          1, 0, 0) \
    X(hipHostMalloc,                    3, 0, 0) \
    X(hipHostFree,                      1, 0, 0) \
    X(hipMemGetInfo,                    2, 0, 0) \
    X(hipMemcpy,                        4, 0, 0) \
    X(hipMemcpyAsync,                   5, 0, 0) \
    X(hipMemset,                        3, 0, 0) \
    X(hipMemsetAsync,                   4, 0, 0) \
    X(hipMemsetD32Async,                4, 0, 0) \
    X(hipMemAddressReserve,             5, 0, 0) \
    X(hipMemAddressFree,                2, 0, 0) \
    X(hipMemCreate,                     4, 0, 0) \
    X(hipMemRelease,                    1, 0, 0) \
    X(hipMemMap,                        5, 0, 0) \
    X(hipMemUnmap,                      2, 0, 0) \
    X(hipMemSetAccess,                  4, 0, 0) \
    X(hipMemGetAllocationGranularity,   3, 0, 0) \
    X(hipStreamCreate,                  1, 0, 0) \
    X(hipStreamCreateWithFlags,         2, 0, 0) \
    X(hipStreamCreateWithPriority,      3, 0, 0) \
    X(hipStreamDestroy,                 1, 0, 0) \
    X(hipStreamSynchronize,             1, 0, 0) \
    X(hipStreamQuery,                   1, 0, 0) \
    X(hipStreamBeginCapture,            2, 0, 0) \
    X(hipStreamEndCapture,              2, 0, 0) \
    X(hipEventCreate,                   1, 0, 0) \
    X(hipEventCreateWithFlags,          2, 0, 0) \
    X(hipEventDestroy,                  1, 0, 0) \
    X(hipEventRecord,                   2, 0, 0) \
    X(hipEventSynchronize,              1, 0, 0) \
    X(hipEventQuery,                    1, 0, 0) \
    X(hipEventElapsedTime,              3, 0, 0) \
    X(hipGraphDestroy,                  1, 0, 0) \
    X(hipGraphExecDestroy,              1, 0, 0) \
    X(hipGraphInstantiate,              5, 0, 0) \
    X(hipGraphLaunch,                   2, 0, 0) \
    X(hipModuleLoad,                    2, 0, 1) \
    X(hipModuleLoadData,                2, 0, 0) \
    X(hipModuleUnload,                  1, 0, 0) \
    X(hipModuleGetFunction,             3, 0, 0) \
    X(hipModuleLaunchKernel,           11, 0, 0) \
    X(hipImportExternalMemory,          2, 0, 1) \
    X(hipExternalMemoryGetMappedBuffer, 3, 0, 0) \
    X(hipDestroyExternalMemory,         1, 0, 0) \
    X(hipImportExternalSemaphore,       2, 0, 1) \
    X(hipSignalExternalSemaphoresAsync, 4, 0, 1) \
    X(hipWaitExternalSemaphoresAsync,   4, 0, 1) \
    X(hipDestroyExternalSemaphore,      1, 0, 1)

enum amdnr_hip_func_id {
#define AMDNR_ENUM(name, argc, ptr_ret, special) HIP_FN_##name,
    AMDNR_HIP_FUNCTIONS(AMDNR_ENUM)
#undef AMDNR_ENUM
    HIP_FN_COUNT
};

#endif /* AMDNR_HIP_BRIDGE_ABI_H */
