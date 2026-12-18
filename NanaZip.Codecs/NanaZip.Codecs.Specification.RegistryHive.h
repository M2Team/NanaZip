/*
 * PROJECT:    NanaZip
 * FILE:       NanaZip.Codecs.Specification.RegistryHive.h
 * PURPOSE:    Definition for the Windows Registry Hive on-disk structures
 *
 * LICENSE:    The MIT License
 *
 * MAINTAINER: MouriNaruto (Kenji.Mouri@outlook.com)
 */

#ifndef NANAZIP_CODECS_SPECIFICATION_REGISTRY_HIVE
#define NANAZIP_CODECS_SPECIFICATION_REGISTRY_HIVE

#include <Mile.Mobility.Portable.Types.h>

// Multi-byte fields are little endian. Cell indices are byte offsets from
// the first bin, not the file.

#define HBASE_BLOCK_SIGNATURE 0x66676572U // regf
#define HBIN_SIGNATURE 0x6E696268U // hbin
#define HIVE_BLOCK_SIZE 0x1000U
#define HIVE_MAJOR_VERSION 1U
#define HIVE_MINIMUM_MINOR_VERSION 3U
#define HIVE_MAXIMUM_MINOR_VERSION 6U
#define HIVE_BIG_DATA_MINOR_VERSION 4U
#define HIVE_PRIMARY_FILE 0U
#define HIVE_MEMORY_FORMAT 1U
#define HIVE_MAXIMUM_LENGTH 0x7FFFE000U
#define HCELL_ALIGNMENT 8U
#define HCELL_NIL 0xFFFFFFFFU

#pragma pack(push, 4)

// Base block. The checksum covers all DWORDs preceding CheckSum. Transaction
// and recovery fields in later versions occupy previously reserved space.

typedef struct _HBASE_BLOCK
{
    MO_UINT32 Signature;
    MO_UINT32 Sequence1;
    MO_UINT32 Sequence2;
    MO_UINT64 TimeStamp;
    MO_UINT32 Major;
    MO_UINT32 Minor;
    MO_UINT32 Type;
    MO_UINT32 Format;
    MO_UINT32 RootCell;
    MO_UINT32 Length;
    MO_UINT32 Cluster;
    MO_UINT8 FileName[64];
    MO_GUID RmId;
    MO_GUID LogId;
    MO_UINT32 Flags;
    MO_GUID TmId;
    MO_UINT32 GuidSignature;
    MO_UINT64 LastReorganizeTime;
    MO_UINT32 Reserved1[83];
    MO_UINT32 CheckSum;
    MO_UINT32 Reserved2[882];
    MO_GUID ThawTmId;
    MO_GUID ThawRmId;
    MO_GUID ThawLogId;
    MO_UINT32 BootType;
    MO_UINT32 BootRecover;
} HBASE_BLOCK, *PHBASE_BLOCK;
MO_C_STATIC_ASSERT(sizeof(HBASE_BLOCK) == HIVE_BLOCK_SIZE);
MO_C_STATIC_ASSERT(MO_FIELD_OFFSET(HBASE_BLOCK, CheckSum) == 0x1FC);

typedef struct _HBIN
{
    MO_UINT32 Signature;
    MO_UINT32 FileOffset;
    MO_UINT32 Size;
    MO_UINT32 Reserved1[2];
    MO_UINT64 TimeStamp;
    MO_UINT32 Spare;
} HBIN, *PHBIN;
MO_C_STATIC_ASSERT(sizeof(HBIN) == 0x20);

// Negative sizes denote allocated cells. The magnitude includes Size itself.
// The payload starts immediately after the size field.

typedef struct _HCELL
{
    MO_INT32 Size;
    MO_UINT8 UserData[MO_ANYSIZE_ARRAY];
} HCELL, *PHCELL;
MO_C_STATIC_ASSERT(MO_FIELD_OFFSET(HCELL, UserData) == 4);
MO_C_STATIC_ASSERT(sizeof(HCELL) == 8);

// A root index lists leaf indices. A leaf lists key nodes. Fast and hash
// indices store an extra hint or hash after each cell index.

#define CM_KEY_INDEX_ROOT 0x6972U // ri
#define CM_KEY_INDEX_LEAF 0x696CU // li
#define CM_KEY_FAST_LEAF 0x666CU // lf
#define CM_KEY_HASH_LEAF 0x686CU // lh

typedef struct _CM_KEY_INDEX
{
    MO_UINT16 Signature;
    MO_UINT16 Count;
    MO_UINT32 List[MO_ANYSIZE_ARRAY];
} CM_KEY_INDEX, *PCM_KEY_INDEX;
MO_C_STATIC_ASSERT(MO_FIELD_OFFSET(CM_KEY_INDEX, List) == 4);
MO_C_STATIC_ASSERT(sizeof(CM_KEY_INDEX) == 8);

typedef struct _CM_INDEX
{
    MO_UINT32 Cell;
    union
    {
        MO_UINT8 NameHint[4];
        MO_UINT32 HashKey;
    };
} CM_INDEX, *PCM_INDEX;
MO_C_STATIC_ASSERT(sizeof(CM_INDEX) == 8);

typedef struct _CM_KEY_FAST_INDEX
{
    MO_UINT16 Signature;
    MO_UINT16 Count;
    CM_INDEX List[MO_ANYSIZE_ARRAY];
} CM_KEY_FAST_INDEX, *PCM_KEY_FAST_INDEX;
MO_C_STATIC_ASSERT(MO_FIELD_OFFSET(CM_KEY_FAST_INDEX, List) == 4);
MO_C_STATIC_ASSERT(sizeof(CM_KEY_FAST_INDEX) == 12);

// Key and value names are counted in bytes. Compressed names store the low
// byte of each UTF-16 code unit. Neither form requires a terminating null.

#define CM_KEY_NODE_SIGNATURE 0x6B6EU // nk
#define CM_KEY_VALUE_SIGNATURE 0x6B76U // vk
#define CM_KEY_COMP_NAME 0x0020U
#define CM_VALUE_COMP_NAME 0x0001U
#define CM_KEY_VALUE_SPECIAL_SIZE 0x80000000U

typedef struct _CHILD_LIST
{
    MO_UINT32 Count;
    MO_UINT32 List;
} CHILD_LIST, *PCHILD_LIST;
MO_C_STATIC_ASSERT(sizeof(CHILD_LIST) == 8);

// Stable subkeys use element zero. Only the stable store is in the file.

typedef struct _CM_KEY_NODE
{
    MO_UINT16 Signature;
    MO_UINT16 Flags;
    MO_UINT64 LastWriteTime;
    MO_UINT8 AccessBits;
    MO_UINT8 LayerSemantics : 2;
    MO_UINT8 Spare1 : 5;
    MO_UINT8 InheritClass : 1;
    MO_UINT16 Spare2;
    MO_UINT32 Parent;
    MO_UINT32 SubKeyCounts[2];
    MO_UINT32 SubKeyLists[2];
    CHILD_LIST ValueList;
    MO_UINT32 Security;
    MO_UINT32 Class;
    MO_UINT32 MaxNameLen : 16;
    MO_UINT32 UserFlags : 4;
    MO_UINT32 VirtControlFlags : 4;
    MO_UINT32 Debug : 8;
    MO_UINT32 MaxClassLen;
    MO_UINT32 MaxValueNameLen;
    MO_UINT32 MaxValueDataLen;
    MO_UINT32 WorkVar;
    MO_UINT16 NameLength;
    MO_UINT16 ClassLength;
    MO_WIDE_CHAR Name[MO_ANYSIZE_ARRAY];
} CM_KEY_NODE, *PCM_KEY_NODE;
MO_C_STATIC_ASSERT(MO_FIELD_OFFSET(CM_KEY_NODE, ValueList) == 0x24);
MO_C_STATIC_ASSERT(MO_FIELD_OFFSET(CM_KEY_NODE, Name) == 0x4C);
MO_C_STATIC_ASSERT(sizeof(CM_KEY_NODE) == 0x50);

// When the high bit of DataLength is set, Data contains up to four bytes
// instead of a cell index. A zero NameLength denotes the default value.

typedef struct _CM_KEY_VALUE
{
    MO_UINT16 Signature;
    MO_UINT16 NameLength;
    MO_UINT32 DataLength;
    MO_UINT32 Data;
    MO_UINT32 Type;
    MO_UINT16 Flags;
    MO_UINT16 Spare;
    MO_WIDE_CHAR Name[MO_ANYSIZE_ARRAY];
} CM_KEY_VALUE, *PCM_KEY_VALUE;
MO_C_STATIC_ASSERT(MO_FIELD_OFFSET(CM_KEY_VALUE, Name) == 0x14);
MO_C_STATIC_ASSERT(sizeof(CM_KEY_VALUE) == 0x18);

// Large values reference a cell containing an array of segment indices.

#define CM_BIG_DATA_SIGNATURE 0x6264U // db
#define CM_BIG_DATA_SEGMENT_SIZE 0x3FD8U

typedef struct _CM_BIG_DATA
{
    MO_UINT16 Signature;
    MO_UINT16 Count;
    MO_UINT32 List;
} CM_BIG_DATA, *PCM_BIG_DATA;
MO_C_STATIC_ASSERT(sizeof(CM_BIG_DATA) == 8);

#pragma pack(pop)

// Application data registry type bases. Unpackaged Windows App SDK settings
// use native registry types for UInt32, UInt64, String and StringArray.

#define REG_APPLICATION_DATA_WINRT_BASE 0x05F5E100U
#define REG_APPLICATION_DATA_WASDK_BASE 0x00020000U
#define REG_APPLICATION_DATA_WASDK_ARRAY_BASE \
    (REG_APPLICATION_DATA_WASDK_BASE + 0x400U)

// Scalar type offsets also apply to Windows App SDK arrays.
// Composite is specific to WinRT.

#define APPLICATION_DATA_UINT8 1U
#define APPLICATION_DATA_INT16 2U
#define APPLICATION_DATA_UINT16 3U
#define APPLICATION_DATA_INT32 4U
#define APPLICATION_DATA_UINT32 5U
#define APPLICATION_DATA_INT64 6U
#define APPLICATION_DATA_UINT64 7U
#define APPLICATION_DATA_SINGLE 8U
#define APPLICATION_DATA_DOUBLE 9U
#define APPLICATION_DATA_CHAR16 10U
#define APPLICATION_DATA_BOOLEAN 11U
#define APPLICATION_DATA_STRING 12U
#define APPLICATION_DATA_COMPOSITE 13U
#define APPLICATION_DATA_DATETIME 14U
#define APPLICATION_DATA_TIMESPAN 15U
#define APPLICATION_DATA_GUID 16U
#define APPLICATION_DATA_POINT 17U
#define APPLICATION_DATA_SIZE 18U
#define APPLICATION_DATA_RECT 19U

// WinRT array type offsets relative to REG_APPLICATION_DATA_WINRT_BASE.

#define APPLICATION_DATA_UINT8_ARRAY 20U
#define APPLICATION_DATA_INT16_ARRAY 21U
#define APPLICATION_DATA_UINT16_ARRAY 22U
#define APPLICATION_DATA_INT32_ARRAY 23U
#define APPLICATION_DATA_UINT32_ARRAY 24U
#define APPLICATION_DATA_INT64_ARRAY 25U
#define APPLICATION_DATA_UINT64_ARRAY 26U
#define APPLICATION_DATA_SINGLE_ARRAY 27U
#define APPLICATION_DATA_DOUBLE_ARRAY 28U
#define APPLICATION_DATA_CHAR16_ARRAY 29U
#define APPLICATION_DATA_BOOLEAN_ARRAY 30U
#define APPLICATION_DATA_STRING_ARRAY 31U
#define APPLICATION_DATA_DATETIME_ARRAY 32U
#define APPLICATION_DATA_TIMESPAN_ARRAY 33U
#define APPLICATION_DATA_GUID_ARRAY 34U
#define APPLICATION_DATA_POINT_ARRAY 35U
#define APPLICATION_DATA_SIZE_ARRAY 36U
#define APPLICATION_DATA_RECT_ARRAY 37U

#define APPLICATION_DATA_MAX_VALUE_SIZE 8192U
#define APPLICATION_DATA_MAX_COMPOSITE_SIZE 65536U
#define APPLICATION_DATA_MAX_NAME_LENGTH 255U
#define APPLICATION_DATA_COMPOSITE_ALIGNMENT 8U
#define APPLICATION_DATA_MEMBER_ARRAY_BASE 19U
#define APPLICATION_DATA_MEMBER_COMPOSITE_ARRAY \
    (APPLICATION_DATA_MEMBER_ARRAY_BASE + APPLICATION_DATA_COMPOSITE)
#define APPLICATION_DATA_MEMBER_RECT_ARRAY \
    (APPLICATION_DATA_MEMBER_ARRAY_BASE + APPLICATION_DATA_RECT)

typedef struct _APPLICATION_DATA_COMPOSITE_ENTRY
{
    MO_UINT32 Size;
    MO_UINT32 Type;
    MO_UINT32 NameLength;
    MO_WIDE_CHAR Name[MO_ANYSIZE_ARRAY];
} APPLICATION_DATA_COMPOSITE_ENTRY, *PAPPLICATION_DATA_COMPOSITE_ENTRY;
MO_C_STATIC_ASSERT(
    MO_FIELD_OFFSET(APPLICATION_DATA_COMPOSITE_ENTRY, Name) == 12);
MO_C_STATIC_ASSERT(sizeof(APPLICATION_DATA_COMPOSITE_ENTRY) == 16);

#endif // !NANAZIP_CODECS_SPECIFICATION_REGISTRY_HIVE
