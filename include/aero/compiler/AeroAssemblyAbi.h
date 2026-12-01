#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32)
#  if defined(AERO_ASSEMBLY_DLL_BUILD) || defined(AERO_STDLIB_DLL_BUILD)
#    define AERO_ASSEMBLY_API __declspec(dllexport)
#  elif defined(AERO_ASSEMBLY_DLL_IMPORT)
#    define AERO_ASSEMBLY_API __declspec(dllimport)
#  else
#    define AERO_ASSEMBLY_API
#  endif
#elif defined(__GNUC__) || defined(__clang__)
#  define AERO_ASSEMBLY_API __attribute__((visibility("default")))
#else
#  define AERO_ASSEMBLY_API
#endif

/* Dedicated 64-byte-aligned read-only PE / ELF / Mach-O section (".aerors") for embedded ARPK packs. */
#if defined(_MSC_VER)
#  pragma section(".aerors", read)
#  define AERO_RODATA_RES_SECTION __declspec(allocate(".aerors")) alignas(64)
#elif defined(__APPLE__)
#  define AERO_RODATA_RES_SECTION __attribute__((section("__DATA_CONST,__aerors"), aligned(64), used))
#elif defined(__GNUC__) || defined(__clang__)
#  define AERO_RODATA_RES_SECTION __attribute__((section(".aerors"), aligned(64), used))
#else
#  define AERO_RODATA_RES_SECTION alignas(64)
#endif

#define AERO_ASSEMBLY_DLL_MAGIC 0x4D534141u /* "AASM" little-endian */
#define AERO_ASSEMBLY_DLL_ABI_VERSION 1u

/* Platform-neutral 64-byte-aligned single-file control package (.aeropkg) */
#define AERO_PACKAGE_FILE_MAGIC 0x474B5041u /* "APKG" little-endian */
#define AERO_PACKAGE_FILE_VERSION 1u

#define AERO_ASM_FLAG_OPTIMIZED_O2      (1u << 0)
#define AERO_ASM_FLAG_REACTIVE_MACROS   (1u << 1)
#define AERO_ASM_FLAG_HAS_FRONTEND_PACK (1u << 2)
#define AERO_ASM_FLAG_HAS_LAZY_BYTECODE (1u << 3) /* RSLB v4 bundle (e.g. Aero.Stdlib) */
#define AERO_ASM_FLAG_HAS_ARBC_MODULES  (1u << 4) /* Compact ARBC extension module bundle */
#define AERO_ASM_FLAG_HAS_RESOURCE_PACK (1u << 5) /* .aerors 64B-aligned ARPK v1 image */
#define AERO_ASM_FLAG_HAS_GENERIC_THEME (1u << 6) /* Contains Themes/Generic.xaml */

typedef struct AeroAssemblyDllHeader {
    uint32_t magic;
    uint32_t abiVersion;
    uint32_t structSize;
    uint32_t flags;
    uint32_t realscriptSdkCompatVersion;
    uint32_t assemblyVersionMajor;
    uint32_t assemblyVersionMinor;
    uint32_t assemblyVersionPatch;
    uint64_t hostFfiSignatureHash64;
    const char* assemblyName;
    const char* dependencyAssembliesCsv;
    const char* moduleListCsv;
    const char* xamlXmlnsMapCsv;
    /* 1. Precompiled frontend pack (.rodata, optional; used by aero-compiler --ref-dll) */
    const uint8_t* frontendPackBytes;
    uint64_t frontendPackSize;
    uint64_t frontendPackChecksum;
    /* 2. Runtime bytecode payload (.rodata, optional; RSLB v4 or ARBC extension modules) */
    const uint8_t* bytecodeBytes;
    uint64_t bytecodeSize;
    uint64_t bytecodeChecksum;
    /* 3. Dedicated .aerors 64-byte-aligned ARPK v1 resource pack (.rodata, optional) */
    const uint8_t* resourcePackBytes;
    uint64_t resourcePackSize;
    uint64_t resourcePackChecksum;
} AeroAssemblyDllHeader;

typedef const AeroAssemblyDllHeader* (*AeroAssemblyGetHeaderFn)(void);

AERO_ASSEMBLY_API const AeroAssemblyDllHeader* aero_assembly_get_header(void);

/* 192-byte (3x64B) header for mmap zero-copy .aeropkg control packages.
 * Payload offsets (frontendPackOffset, bytecodeOffset, resourcePackOffset) are 64-byte aligned
 * relative to file offset 0 so .aerors ARPK streams execute in-place with 0 B heap copy.
 */
typedef struct AeroPackageFileHeader {
    uint32_t magic;
    uint32_t abiVersion;
    uint32_t headerSize;
    uint32_t flags;
    uint32_t realscriptSdkCompatVersion;
    uint32_t assemblyVersionMajor;
    uint32_t assemblyVersionMinor;
    uint32_t assemblyVersionPatch;
    uint64_t hostFfiSignatureHash64;
    uint32_t assemblyNameOffset;
    uint32_t assemblyNameLen;
    uint32_t dependencyCsvOffset;
    uint32_t dependencyCsvLen;
    uint32_t moduleListCsvOffset;
    uint32_t moduleListCsvLen;
    uint32_t xmlnsMapCsvOffset;
    uint32_t xmlnsMapCsvLen;
    uint64_t frontendPackOffset;
    uint64_t frontendPackSize;
    uint64_t frontendPackChecksum;
    uint64_t bytecodeOffset;
    uint64_t bytecodeSize;
    uint64_t bytecodeChecksum;
    uint64_t resourcePackOffset;
    uint64_t resourcePackSize;
    uint64_t resourcePackChecksum;
    uint64_t headerChecksum64;
    uint64_t reserved[5];
} AeroPackageFileHeader;

#ifdef __cplusplus
static_assert(sizeof(AeroPackageFileHeader) == 192u, "AeroPackageFileHeader must be 192 bytes (3x64B)");
}
#endif
