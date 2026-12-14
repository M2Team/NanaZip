/*
 * PROJECT:    NanaZip
 * FILE:       NanaZip.Codecs.Specification.StorageSpaces.h
 * PURPOSE:    Definition for the Windows Storage Spaces on-disk structure
 *
 * LICENSE:    The MIT License
 *
 * MAINTAINER: MouriNaruto (Kenji.Mouri@outlook.com)
 */

#ifndef NANAZIP_CODECS_SPECIFICATION_STORAGE_SPACES
#define NANAZIP_CODECS_SPECIFICATION_STORAGE_SPACES

#include <Mile.Mobility.Portable.Types.h>

// Member and configuration header signatures and layout constants.

#define SC_DRIVE_SIGNATURE "SPACEDB "
#define SDB_CONFIG_SIGNATURE "SDBC    "
#define SDB_BLOCK_SIGNATURE "SDBB"
#define SC_HEADER_SIZE 512U
#define SC_DRIVE_HEADER_MAX_VERSION 3U
#define SC_DRIVE_HEADER_FLAG_CONFIG 0x0001U
#define SDB_CONFIG_HEADER_VERSION 1U
#define SDB_CONFIG_OFFSET 0x1000U
#define SDB_DATA_OFFSET_BASE 0x2000U
#define SDB_BLOCK_SIZE 64U
#define SDB_MAX_RECORD_SIZE 0x4000U
#define SDB_CONFIG_SLOT_SIZE 0x400000ULL
#define SDB_MAX_CONFIG_SLOTS 0xFFFFFFE0U
#define SDB_INVALID_SLOT 0xFFFFFFFFU

// ConfigVersionInfo in build 29716. The pool compatibility version and the
// version in each record header are separate fields.

#define SC_MAX_COMPATIBLE_VERSION 31U
#define SDB_POOL_MAX_VERSION 16U
#define SDB_DRIVE_MAX_VERSION 9U
#define SDB_SPACE_MAX_VERSION 18U
#define SDB_EXTENT_MAX_VERSION 6U
#define SDB_METADATA_VERSION 1U

// First record versions with the respective fields or units.

#define SDB_POOL_ALLOCATION_UNIT_VERSION 14U
#define SDB_DRIVE_BYTE_CAPACITY_VERSION 7U
#define SDB_DRIVE_DATA_OFFSET_VERSION 8U
#define SDB_DRIVE_REGIONS_VERSION 9U
#define SDB_SPACE_MIN_FD_TYPE_VERSION 7U
#define SDB_SPACE_READ_CACHE_VERSION 8U
#define SDB_SPACE_MEDIA_TYPE_VERSION 9U
#define SDB_SPACE_BYTE_CAPACITY_VERSION 11U
#define SDB_SPACE_SLOT_RANGES_VERSION 18U

// Record header flags are mutually exclusive. They do not describe the
// flags in the body of a pool, drive or space record.

#define SDB_RECORD_FLAG_SKIP_ON_COMMIT 0x0001U
#define SDB_RECORD_FLAG_SKIP_ON_CLEAN 0x0002U

#define SDB_POOL_FLAG_MASK_V1 0x0003U
#define SDB_POOL_FLAG_MASK_V8 0x0007U
#define SDB_POOL_FLAG_MASK_V11 0x001FU

#define SDB_DRIVE_FLAG_MASK_V1 0x0001U
#define SDB_DRIVE_FLAG_CONFIG 0x0002U

#define SDB_SPACE_FLAG_UNFINALIZED 0x0001U
#define SDB_SPACE_FLAG_SYSTEM 0x0002U
#define SDB_SPACE_FLAG_CRITICAL 0x0004U

// Sector sizes and interleave are encoded as base-2 exponents.

#define SC_MIN_LOGICAL_SECTOR_SHIFT 9U
#define SC_MAX_LOGICAL_SECTOR_SHIFT 12U
#define SC_MIN_PHYSICAL_SECTOR_SHIFT 12U
#define SDB_MIN_INTERLEAVE_SHIFT 14U
#define SDB_MAX_INTERLEAVE_SHIFT 24U

// Allocation units, member records and extent copies.

#define SDB_DEFAULT_ALLOCATION_UNIT 0x10000000ULL
#define SDB_MIN_ALLOCATION_UNIT 0x1000U
#define SDB_MAX_DRIVE_REGIONS 2U
#define SDB_DRIVE_EXTRA_STRING_COUNT 4U
#define SDB_DRIVE_DEFAULT_OFFSET 0xFFFFFFFFFFFFFFFFULL
#define SDB_INVALID_COPY_ID 0xFFFFFFFFU

// Values of the big-endian 16-bit ConfigStatus field.

typedef enum _SDB_CONFIG_STATUS
{
    SdbConfigStatusUnknown = 0,
    SdbConfigStatusClean = 1,
    SdbConfigStatusChange = 2,
    SdbConfigStatusCommit = 3,
    SdbConfigStatusAbort = 4,
    SdbConfigStatusStale = 5,
} SDB_CONFIG_STATUS, *PSDB_CONFIG_STATUS;

// Values of the 8-bit Type field in the first fragment of a record.

typedef enum _SDB_RECORD_TYPE
{
    SdbRecordTypeUnknown = 0,
    SdbRecordTypePool = 1,
    SdbRecordTypeDrive = 2,
    SdbRecordTypeSpace = 3,
    SdbRecordTypeExtent = 4,
    SdbRecordTypeColumn = 5,
    SdbRecordTypeTier = 6,
    SdbRecordTypeMetadata = 7,
    SdbRecordTypeMax = 8,
} SDB_RECORD_TYPE, *PSDB_RECORD_TYPE;

// Common prefix of both 512-byte headers. Multi-byte integers and the
// first three fields of each GUID are big-endian. CheckSum covers all
// 512 bytes with the four bytes of CheckSum treated as zero.

typedef struct _SC_HEADER
{
    MO_UINT64 Signature;
    MO_UINT16 Version;
    MO_UINT16 Size;
    MO_UINT32 CheckSum;
} SC_HEADER, *PSC_HEADER;
MO_C_STATIC_ASSERT(sizeof(SC_HEADER) == 16);

// Fixed configuration fields immediately following SC_HEADER. Newer stores
// skip NumberOfRecords. BlockWatermark includes the header blocks.

typedef struct _SDB_CONFIG_HEADER
{
    MO_GUID Id;
    MO_UINT32 BlocksCount;
    MO_UINT32 BlockSize;
    MO_UINT32 BlockWatermark;
    MO_UINT32 NumberOfRecords;
    MO_UINT16 ConfigStatus;
    MO_UINT8 Reserved[6];
    MO_UINT64 ActiveSequence;
    MO_UINT64 PendingSequence;
    MO_UINT64 UpdateTime;
} SDB_CONFIG_HEADER, *PSDB_CONFIG_HEADER;
MO_C_STATIC_ASSERT(sizeof(SDB_CONFIG_HEADER) == 64);

// Prefix of each 64-byte block. OffsetInRecord is a fragment index.

typedef struct _SDB_BLOCK_HEADER
{
    MO_UINT32 Signature;
    MO_UINT32 BlockNumber;
    MO_UINT32 FirstBlockNumber;
    MO_UINT16 OffsetInRecord;
    MO_UINT16 BlocksInRecord;
} SDB_BLOCK_HEADER, *PSDB_BLOCK_HEADER;
MO_C_STATIC_ASSERT(sizeof(SDB_BLOCK_HEADER) == 16);

// Present immediately after SDB_BLOCK_HEADER in the first fragment only.
// Size excludes this header. Newer stores skip Extensions.

typedef struct _SDB_RECORD_HEADER
{
    MO_UINT8 Type;
    MO_UINT8 Version;
    MO_UINT16 Extensions;
    MO_UINT16 Flags;
    MO_UINT16 Size;
} SDB_RECORD_HEADER, *PSDB_RECORD_HEADER;
MO_C_STATIC_ASSERT(sizeof(SDB_RECORD_HEADER) == 8);

// Values of single-byte fields in variable-length configuration records.

typedef enum _SC_SPACE_USAGE
{
    ScSpaceUsageUnknown = 0,
    ScSpaceUsageConfig = 1,
    ScSpaceUsageData = 2,
    ScSpaceUsageJournal = 3,
    ScSpaceUsageReadCache = 4,
    ScSpaceUsageWriteCache = 5,
    ScSpaceUsageDrt = 6,
    ScSpaceUsageMax = 7,
} SC_SPACE_USAGE, *PSC_SPACE_USAGE;

typedef enum _SP_DRIVE_USAGE
{
    SpDriveUsageUnknown = 0,
    SpDriveUsageAutoAllocation = 1,
    SpDriveUsageManualAllocation = 2,
    SpDriveUsageSpare = 3,
    SpDriveUsageJournal = 4,
    SpDriveUsageRetired = 5,
    SpDriveUsageMax = 6,
} SP_DRIVE_USAGE, *PSP_DRIVE_USAGE;

typedef enum _SP_PROVISIONING_TYPE
{
    SpProvisioningTypeUnknown = 0,
    SpProvisioningTypeThin = 1,
    SpProvisioningTypeFixed = 2,
    SpProvisioningTypeMax = 3,
} SP_PROVISIONING_TYPE, *PSP_PROVISIONING_TYPE;

typedef enum _SP_RESILIENCY_TYPE
{
    SpResiliencyTypeUnknown = 0,
    SpResiliencyTypeSimple = 1,
    SpResiliencyTypeMirror = 2,
    SpResiliencyTypeParity = 3,
    SpResiliencyTypeMax = 4,
} SP_RESILIENCY_TYPE, *PSP_RESILIENCY_TYPE;

typedef enum _SC_FD_TYPE
{
    ScFdTypeUnknown = 0,
    ScFdTypeDrive = 1,
    ScFdTypeEnclosure = 2,
    ScFdTypeNode = 3,
    ScFdTypeChassis = 4,
    ScFdTypeRack = 5,
    ScFdTypeMax = 6,
} SC_FD_TYPE, *PSC_FD_TYPE;

typedef enum _SC_MEDIA_TYPE
{
    ScMediaTypeUnknown = 0,
    ScMediaTypeDisk = 1,
    ScMediaTypeSsd = 2,
    ScMediaTypeJournal = 3,
    ScMediaTypeScm = 4,
    ScMediaTypeMax = 5,
} SC_MEDIA_TYPE, *PSC_MEDIA_TYPE;

#endif // !NANAZIP_CODECS_SPECIFICATION_STORAGE_SPACES
