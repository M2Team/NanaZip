/*
 * PROJECT:    NanaZip
 * FILE:       NanaZip.Codecs.Specification.Pri.h
 * PURPOSE:    Definition for the Package Resource Index on-disk structures
 *
 * LICENSE:    The MIT License
 *
 * MAINTAINER: MouriNaruto (Kenji.Mouri@outlook.com)
 */

// References
// - https://github.com/microsoft/WindowsAppSDK/tree/
//   2e865f49860fd94509691f3526658ae07f28781a/
//   dev/MRTCore/mrt/mrm/include/mrm/common/file
// - https://github.com/microsoft/WindowsAppSDK/blob/
//   2e865f49860fd94509691f3526658ae07f28781a/
//   dev/MRTCore/mrt/mrm/include/mrm/common/Base.h

#ifndef NANAZIP_CODECS_SPECIFICATION_PRI
#define NANAZIP_CODECS_SPECIFICATION_PRI

#include <Mile.Mobility.Portable.Types.h>

#define DEFFILE_VERSION_MAJOR 0
#define DEFFILE_VERSION_MINOR 1
#define DEFFILE_SECTION_INDEX_NONE (-1)
#define DEFFILE_MAX_SECTION_COUNT 0x7FFF
#define DEFFILE_DEFAULT_ALIGN 8U
#define DEFFILE_SECTION_END_MARKER 0xDEF5FADEU
#define DEFFILE_FILE_END_MARKER 0xDEFFFADEU
#define DEFFILE_DATAITEMS_EXTENDED_LARGE_ITEMS 0x1U
#define DEFFILE_ATOMPOOL_DESC_LENGTH 32
#define DEFFILE_SEQUENTIAL_ATOMPOOL_PREFIX_LENGTH 32
#define DEFFILE_HNAMES_FLAGS_NODE_IS_SCOPE 0x10U
#define DEFFILE_HNAMES_FLAGS_NAME_IS_ASCII 0x20U
#define DEFFILE_HNAMES_FLAGS_POOL_SIZE_2MB 0x40U
#define DEFFILE_HNAMES_FLAGS_POOL_SIZE_4MB 0x80U
#define DEFFILE_HNAMES_FLAGS_LARGE 0x0001U
#define MRM_UNIQUE_NAME_LENGTH 256
#define MRMFILE_RESOURCE_MAP_BUILD_LARGE_VALUE 0x1U
#define MRMFILE_MAP_VALUE_LOCATOR_INTERNAL 0x00U
#define MRMFILE_MAP_VALUE_LOCATOR_DATA_ITEM 0x01U
#define MRMFILE_MAP_VALUE_LOCATOR_FILE_ITEM 0x02U

// Base.h

typedef MO_INT32 DEF_ATOM_POOL_INDEX;
typedef MO_INT32 DEF_ATOM_INDEX;
typedef MO_INT32 DEF_ATOM_POOL_COUNT;
typedef MO_INT32 DEF_ATOM_COUNT;
typedef MO_UINT32 DEF_ATOM_HASH;
typedef MO_UINT16 DEF_ATOM_POOL_INDEX_SMALL;
typedef MO_UINT16 DEF_ATOM_INDEX_SMALL;
typedef MO_UINT16 DEF_ATOM_POOL_COUNT_SMALL;
typedef MO_UINT16 DEF_ATOM_COUNT_SMALL;
typedef MO_UINT16 DEF_ATOM_HASH_SMALL;
typedef MO_UINT32 DEF_CHECKSUM;

typedef union _DEF_ATOM
{
    struct
    {
        MO_INT32 poolIndex;
        MO_INT32 index;
    } s;
    MO_UINT64 uVal;
    MO_INT64 val;
} DEF_ATOM;
MO_C_STATIC_ASSERT(sizeof(DEF_ATOM) == 8);

typedef union _DEF_ATOM_SMALL
{
    struct
    {
        MO_UINT16 poolIndex;
        MO_UINT16 index;
    } s;
    MO_UINT32 uVal;
    MO_INT32 val;
} DEF_ATOM_SMALL;
MO_C_STATIC_ASSERT(sizeof(DEF_ATOM_SMALL) == 4);

// FileBase.h

typedef MO_INT16 DEFFILE_SECTION_INDEX;
typedef MO_INT16 DEFFILE_SECTION_COUNT;

typedef union _DEFFILE_MAGIC
{
    MO_UINT8 bMagic[sizeof(MO_UINT64) / sizeof(MO_UINT8)];
    MO_UINT64 ullMagic;
} DEFFILE_MAGIC, *PDEFFILE_MAGIC;
MO_C_STATIC_ASSERT(sizeof(DEFFILE_MAGIC) == 8);

typedef union _DEFFILE_SECTION_TYPEID
{
    MO_UINT8 bType[16];
    MO_UINT32 ulType[4];
    MO_UINT64 ullType[2];
} DEFFILE_SECTION_TYPEID, *PDEFFILE_SECTION_TYPEID;
MO_C_STATIC_ASSERT(sizeof(DEFFILE_SECTION_TYPEID) == 16);

typedef struct _DEFFILE_HEADER
{
    DEFFILE_MAGIC magic;
    MO_UINT16 majorVersion;
    MO_UINT16 minorVersion;
    MO_UINT32 cbTotal;
    MO_UINT32 tocOffset;
    MO_UINT32 sectionDataOffset;
    MO_INT16 sizeToc;
    MO_INT16 descriptorIndex;
    MO_UINT32 pad;
} DEFFILE_HEADER, *PDEFFILE_HEADER;
MO_C_STATIC_ASSERT(sizeof(DEFFILE_HEADER) == 32);

typedef struct _DEFFILE_TRAILER
{
    MO_UINT32 marker;
    MO_UINT32 cbTotal;
    DEFFILE_MAGIC magic;
} DEFFILE_TRAILER, *PDEFFILE_TRAILER;
MO_C_STATIC_ASSERT(sizeof(DEFFILE_TRAILER) == 16);

typedef struct _DEFFILE_TOC_ENTRY
{
    DEFFILE_SECTION_TYPEID type;
    MO_UINT16 flags;
    MO_UINT16 sectionFlags;
    MO_UINT32 qualifier;
    MO_UINT32 offset;
    MO_UINT32 cbSectionTotal;
} DEFFILE_TOC_ENTRY, *PDEFFILE_TOC_ENTRY;
MO_C_STATIC_ASSERT(sizeof(DEFFILE_TOC_ENTRY) == 32);

typedef struct _DEFFILE_SECTION_HEADER
{
    DEFFILE_SECTION_TYPEID type;
    MO_UINT32 qualifier;
    MO_UINT16 flags;
    MO_UINT16 sectionFlags;
    MO_UINT32 cbSectionTotal;
    MO_UINT32 pad;
} DEFFILE_SECTION_HEADER, *PDEFFILE_SECTION_HEADER;
MO_C_STATIC_ASSERT(sizeof(DEFFILE_SECTION_HEADER) == 32);

typedef struct _DEFFILE_SECTION_TRAILER
{
    MO_UINT32 marker;
    MO_UINT32 cbSectionTotal;
} DEFFILE_SECTION_TRAILER, *PDEFFILE_SECTION_TRAILER;
MO_C_STATIC_ASSERT(sizeof(DEFFILE_SECTION_TRAILER) == 8);

// FileBaseSections.h

typedef struct _DEFFILE_DATAITEMS_HEADER
{
    MO_UINT32 flags;
    MO_UINT16 numSmallItems;
    MO_UINT16 numLargeItems;
    MO_UINT32 cbData;
} DEFFILE_DATAITEMS_HEADER, *PDEFFILE_DATAITEMS_HEADER;
MO_C_STATIC_ASSERT(sizeof(DEFFILE_DATAITEMS_HEADER) == 12);

typedef struct _DEFFILE_DATA_ITEM_SMALL
{
    MO_UINT16 offset;
    MO_UINT16 cbData;
} DEFFILE_DATA_ITEM_SMALL;
MO_C_STATIC_ASSERT(sizeof(DEFFILE_DATA_ITEM_SMALL) == 4);

typedef struct _DEFFILE_DATA_ITEM_LARGE
{
    MO_UINT32 offset;
    MO_UINT32 cbData;
} DEFFILE_DATA_ITEM_LARGE;
MO_C_STATIC_ASSERT(sizeof(DEFFILE_DATA_ITEM_LARGE) == 8);

// FileAtomPool.h

typedef enum
{
    DEFFILE_ATOMPOOL_HASH_DEFAULT = 0x0000,
    DEFFILE_ATOMPOOL_HASH_CASE_INSENSITIVE = 0x0001,
    DEFFILE_ATOMPOOL_HASH_NONE = 0x0002,
    DEFFILE_ATOMPOOL_HASH_UNSORTED = 0x0004,
    DEFFILE_ATOMPOOL_HASH_SMALL = 0x0008
} DefFileAtomPoolHashFlags;

typedef struct _DEFFILE_ATOMPOOL_HEADER
{
    MO_UINT32 flags;
    MO_INT32 poolIndex;
    MO_INT32 nAtoms;
    MO_UINT32 cchPool;
    MO_UINT16 desc[DEFFILE_ATOMPOOL_DESC_LENGTH];
} DEFFILE_ATOMPOOL_HEADER, *PDEFFILE_ATOMPOOL_HEADER;

typedef struct _DEFFILE_ATOMPOOL_HASHINDEX
{
    MO_UINT32 hash;
    MO_INT32 index;
} DEFFILE_ATOMPOOL_HASHINDEX, *PDEFFILE_ATOMPOOL_HASHINDEX;

typedef struct _DEFFILE_ATOMPOOL_HASHINDEX_SMALL
{
    MO_UINT16 hash;
    MO_UINT16 index;
} DEFFILE_ATOMPOOL_HASHINDEX_SMALL, *PDEFFILE_ATOMPOOL_HASHINDEX_SMALL;

typedef struct _DEFFILE_ATOMPOOL_MAPPING
{
    MO_INT32 sourceIndex;
    MO_INT32 destIndex;
    MO_INT32 nPools;
    MO_UINT16 pad;
} DEFFILE_ATOMPOOL_MAPPING, *PDEFFILE_ATOMPOOL_MAPPING;

typedef struct _DEFFILE_SEQUENTIAL_ATOMPOOL
{
    MO_UINT32 flags;
    MO_INT32 poolIndex;
    MO_INT32 nAtoms;
    MO_UINT16 desc[DEFFILE_ATOMPOOL_DESC_LENGTH];
    MO_UINT16 prefix[DEFFILE_SEQUENTIAL_ATOMPOOL_PREFIX_LENGTH];
    MO_UINT32 pad;
} DEFFILE_SEQUENTIAL_ATOMPOOL, *PDEFFILE_SEQUENTIAL_ATOMPOOL;

// FileListBase.h

typedef MO_UINT16 DEFFILE_FILE_INDEX;

typedef struct _DEFFILE_FILELIST_HEADER
{
    MO_UINT16 numRootFolders;
    MO_UINT16 numFolderEntries;
    MO_UINT16 numFileEntries;
    MO_UINT16 cchLongestPath;
    MO_UINT32 cchNamesPool;
} DEFFILE_FILELIST_HEADER, *PDEFFILE_FILELIST_HEADER;

typedef struct _DEFFILE_FILELIST_HEADER_EX
{
    MO_UINT16 numRootFolders;
    MO_UINT16 numFolderEntries;
    MO_UINT16 numFileEntries;
    MO_UINT16 cchLongestPath;
    MO_UINT32 cchUtf16NamesPool;
    MO_UINT32 cchAsciiNamesPool;
} DEFFILE_FILELIST_HEADER_EX, *PDEFFILE_FILELIST_HEADER_EX;

typedef struct _DEFFILE_FILELIST_FOLDER_ENTRY
{
    MO_UINT16 flags;
    MO_INT16 parentFolderIndex;
    MO_UINT16 numSubfolders;
    MO_INT16 firstSubfolder;
    MO_UINT16 numFiles;
    MO_INT16 firstFile;
    MO_UINT16 cchName;
    MO_UINT16 cchFullPath;
    MO_UINT32 nameOffset;
} DEFFILE_FILELIST_FOLDER_ENTRY, *PDEFFILE_FILELIST_FOLDER_ENTRY;

typedef struct _DEFFILE_FILELIST_FILE_ENTRY
{
    MO_UINT16 flags;
    MO_INT16 parentFolderIndex;
    MO_UINT16 cchFullPath;
    MO_UINT16 cchName;
    MO_UINT32 nameOffset;
} DEFFILE_FILELIST_FILE_ENTRY, *PDEFFILE_FILELIST_FILE_ENTRY;

typedef struct _DEFFILE_FILEINFO_SECTION_HEADER
{
    MO_INT16 nextSectionIndex;
    MO_UINT16 pad;
    MO_UINT32 pad1;
} DEFFILE_FILEINFO_SECTION_HEADER, *PDEFFILE_FILEINFO_SECTION_HEADER;

typedef struct _DEFFILE_FILEINFO_FILE_ENTRY
{
    MO_UINT64 filesize;
    MO_UINT64 lastModifiedTime;
} DEFFILE_FILEINFO_FILE_ENTRY, *PDEFFILE_FILEINFO_FILE_ENTRY;

// HNamesSection.h

typedef struct _DEFFILE_HNAMES_NODE
{
    MO_UINT16 parentNodeIndex;
    MO_UINT16 cchFullPath;
    MO_UINT16 initialChar;
    MO_UINT8 cchName;
    MO_UINT8 flagsAndNameOffsetHigh;
    MO_UINT16 nameOffsetLow;
    MO_UINT16 payload;
} DEFFILE_HNAMES_NODE, *PDEFFILE_HNAMES_NODE;
MO_C_STATIC_ASSERT(sizeof(DEFFILE_HNAMES_NODE) == 12);

typedef struct _DEFFILE_HNAMES_NODE_LARGE
{
    MO_UINT32 parentNodeIndex;
    MO_UINT16 cchFullPath;
    MO_UINT16 initialChar;
    MO_UINT8 cchName;
    MO_UINT8 flagsAndNameOffsetHigh;
    MO_UINT8 nameOffsetMiddle;
    MO_UINT16 nameOffsetLow;
    MO_UINT32 payload;
} DEFFILE_HNAMES_NODE_LARGE, *PDEFFILE_HNAMES_NODE_LARGE;
MO_C_STATIC_ASSERT(sizeof(DEFFILE_HNAMES_NODE_LARGE) == 20);

typedef struct _DEFFILE_HNAMES_SCOPE_INFO
{
    MO_UINT16 nameNodeIndex;
    MO_UINT16 numChildNames;
    MO_UINT16 firstChildNameNode;
    MO_UINT16 flags;
} DEFFILE_HNAMES_SCOPE, *PDEFFILE_HNAMES_SCOPE;
MO_C_STATIC_ASSERT(sizeof(DEFFILE_HNAMES_SCOPE) == 8);

typedef struct _DEFFILE_HNAMES_SCOPE_INFO_LARGE
{
    MO_UINT32 nameNodeIndex;
    MO_UINT32 numChildNames;
    MO_UINT32 firstChildNameNode;
    MO_UINT32 flags;
} DEFFILE_HNAMES_SCOPE_LARGE, *PDEFFILE_HNAMES_SCOPE_LARGE;
MO_C_STATIC_ASSERT(sizeof(DEFFILE_HNAMES_SCOPE_LARGE) == 16);

typedef struct _DEFFILE_HNAMES_HEADER
{
    MO_UINT16 cchLongestPath;
    MO_UINT16 flags;
    MO_UINT32 numNodes;
    MO_UINT32 numScopes;
    MO_UINT32 numItems;
    MO_UINT32 cchNames;
    MO_UINT32 cbTotal;
} DEFFILE_HNAMES_HEADER, *PDEFFILE_HNAMES_HEADER;
MO_C_STATIC_ASSERT(sizeof(DEFFILE_HNAMES_HEADER) == 24);

typedef struct _DEFFILE_HNAMES_HEADER_EX
{
    MO_UINT16 cchLongestPath;
    MO_UINT16 flags;
    MO_UINT32 numNodes;
    MO_UINT32 numScopes;
    MO_UINT32 numItems;
    MO_UINT32 cchUtf16NamesPool;
    MO_UINT32 cbTotal;
    MO_UINT32 cchAsciiNamesPool;
} DEFFILE_HNAMES_HEADER_EX, *PDEFFILE_HNAMES_HEADER_EX;
MO_C_STATIC_ASSERT(sizeof(DEFFILE_HNAMES_HEADER_EX) == 28);

// MrmFiles.h

typedef MO_UINT16 MRM_ATTR_WEIGHT;
typedef MO_UINT16 MRM_QUALIFIER_PRIORITY;
typedef MO_UINT8 MRMFILE_MAP_VALUE_LOCATOR;

typedef struct _MRMFILE_ENVIRONMENT_VERSION_INFO
{
    MO_UINT16 major;
    MO_UINT16 minor;
    MO_UINT32 checksum;
    MO_UINT16 numQualifierTypes;
    MO_UINT16 numQualifiers;
    MO_UINT16 numItemTypes;
    MO_UINT16 numResourceValueTypes;
    MO_UINT16 numResourceValueLocators;
    MO_UINT16 numConditionOperators;
} MRMFILE_ENVIRONMENT_VERSION_INFO, *PMRMFILE_ENVIRONMENT_VERSION_INFO;

typedef struct _MRMFILE_ENVIRONMENT_REF
{
    MO_UINT16 uniqueName[MRM_UNIQUE_NAME_LENGTH];
    MRMFILE_ENVIRONMENT_VERSION_INFO version;
    MO_INT32 qualifierTypesPoolIndex;
    MO_INT32 qualifiersPoolIndex;
    MO_INT32 itemTypesPoolIndex;
    MO_INT32 resourceValueTypesPoolIndex;
    MO_INT32 resourceValueLocatorsPoolIndex;
    MO_INT32 conditionOperatorsPoolIndex;
} MRMFILE_ENVIRONMENT_REF;

typedef struct _MRMFILE_ATTR_DESC
{
    DEF_ATOM_SMALL type;
    MO_UINT16 weight;
} MRMFILE_ATTR_DESC, *PMRMFILE_ATTR_DESC;

typedef struct _MRMFILE_ENVIRONMENT_MAPPING_HEADER
{
    MO_UINT32 baseEnvironmentChecksum;
    MO_UINT32 currentEnvironmentChecksum;
    MO_UINT16 currentMinorVersion;
    MO_UINT16 numNewQualifiers;
    MO_UINT16 namesPoolSizeInChars;
    MO_UINT16 pad;
} MRMFILE_ENVIRONMENT_MAPPING_HEADER;

typedef struct _MRMFILE_ENVIRONMENT_CORE_MAPPING_HEADER
{
    MRMFILE_ENVIRONMENT_VERSION_INFO version;
    MO_UINT16 cchUniqueName;
    MO_UINT16 cchNamesPool;
} MRMFILE_ENVIRONMENT_CORE_MAPPING_HEADER;

typedef struct _MRMFILE_HSCHEMA_VERSION_INFO
{
    MO_UINT16 major;
    MO_UINT16 minor;
    MO_UINT32 csType;
    MO_UINT32 checksum;
    MO_UINT32 numScopes;
    MO_UINT32 numItems;
} MRMFILE_HSCHEMA_VERSION_INFO, *PMRMFILE_HSCHEMA_VERSION_INFO;
MO_C_STATIC_ASSERT(sizeof(MRMFILE_HSCHEMA_VERSION_INFO) == 20);

typedef struct _MRMFILE_HSCHEMA_REF
{
    MRMFILE_HSCHEMA_VERSION_INFO version;
    MO_UINT16 cchUniqueId;
    MO_UINT16 flags;
    MO_INT32 scopesPoolIndex;
    MO_INT32 itemsPoolIndex;
} MRMFILE_HSCHEMA_REF, *PMRMFILE_HSCHEMA_REF;

typedef struct _MRMFILE_HSCHEMA_HEADER
{
    MO_UINT16 numVersions;
    MO_UINT16 cchUniqueId;
    MO_UINT16 cchSimpleId;
    MO_UINT16 pad;
} MRMFILE_HSCHEMA_HEADER, *PMRMFILE_HSCHEMA_HEADER;
MO_C_STATIC_ASSERT(sizeof(MRMFILE_HSCHEMA_HEADER) == 8);

typedef struct _MRMFILE_HSCHEMA_HEADER_EX
{
    MO_UINT16 numVersions;
    MO_UINT16 cchUniqueId;
    MO_UINT16 cchSimpleId;
    MO_UINT16 pad;
    DEFFILE_SECTION_TYPEID hnamesTypeId;
} MRMFILE_HSCHEMA_HEADER_EX, *PMRMFILE_HSCHEMA_HEADER_EX;
MO_C_STATIC_ASSERT(sizeof(MRMFILE_HSCHEMA_HEADER_EX) == 24);

typedef struct _MRMFILE_MAP_DIR_ENTRY
{
    MO_UINT16 itemIndex;
    MO_UINT16 rangeOrItemOffset;
} MRMFILE_MAP_DIR_ENTRY, *PMRMFILE_MAP_DIR_ENTRY;

typedef struct _MRMFILE_MAP_RANGE
{
    MO_UINT16 numItems;
    MO_UINT16 firstItemOffset;
} MRMFILE_MAP_RANGE, *PMRMFILE_MAP_RANGE;

typedef struct _MRMFILE_MAP_ITEM
{
    MO_UINT16 decisionIndex;
    MO_UINT16 firstCandidateValueOffset;
} MRMFILE_MAP_ITEM, *PMRMFILE_MAP_ITEM;

typedef struct _MRMFILE_MAP_VALUE
{
    MO_UINT8 valueLocatorType;
    MO_UINT8 resourceValueTypeOffset;
    MO_UINT16 detail;
    union
    {
        MO_UINT32 ui32;
        MO_UINT16 ui16[2];
        MO_UINT8 b[4];
    } data;
} MRMFILE_MAP_VALUE, *PMRMFILE_MAP_VALUE;
MO_C_STATIC_ASSERT(sizeof(MRMFILE_MAP_VALUE) == 8);

typedef struct _MRMFILE_MAP_VALUE_LARGE
{
    MO_UINT8 valueLocatorType;
    MO_UINT8 resourceValueTypeOffset;
    MO_UINT16 detail;
    MO_UINT16 data1;
    MO_UINT16 data2;
    MO_UINT16 data3;
} MRMFILE_MAP_VALUE_LARGE, *PMRMFILE_MAP_VALUE_LARGE;
MO_C_STATIC_ASSERT(sizeof(MRMFILE_MAP_VALUE_LARGE) == 10);

typedef struct _MRMFILE_RESOURCE_MAP_HEADER
{
    MO_UINT16 cbEnvironmentRefs;
    MO_UINT16 numEnvironmentRefs;
    MO_INT16 schemaSectionIndex;
    MO_UINT16 cbSchemaRef;
    MO_INT16 decisionInfoSectionIndex;
    MO_UINT16 numResourceValueTypes;
    MO_UINT16 numDirEntries;
    MO_UINT16 numRanges;
    MO_UINT16 numItems;
    MO_UINT16 flags;
    MO_UINT32 numValues;
    MO_UINT32 cbInternalValueData;
    MO_UINT32 cbLargeItemData;
} MRMFILE_RESOURCE_MAP_HEADER, *PRMRFILE_RESOURCE_MAP_HEADER;
MO_C_STATIC_ASSERT(sizeof(MRMFILE_RESOURCE_MAP_HEADER) == 32);

typedef struct _MRMFILE_MAP_DIR_ENTRY_LARGE
{
    MO_UINT32 itemIndex;
    MO_UINT32 rangeOrItemOffset;
} MRMFILE_MAP_DIR_ENTRY_LARGE, *PMRMFILE_MAP_DIR_ENTRY_LARGE;

typedef struct _MRMFILE_MAP_RANGE_LARGE
{
    MO_UINT32 numItems;
    MO_UINT32 firstItemOffset;
} MRMFILE_MAP_RANGE_LARGE, *PMRMFILE_MAP_RANGE_LARGE;

typedef struct _MRMFILE_MAP_ITEM_LARGE
{
    MO_UINT16 decisionIndex;
    MO_UINT16 pad;
    MO_UINT32 firstCandidateValueOffset;
} MRMFILE_MAP_ITEM_LARGE, *PMRMFILE_MAP_ITEM_LARGE;

typedef struct _MRMFILE_RESOURCE_MAP_HEADER_LARGE
{
    MO_UINT32 numDirEntries;
    MO_UINT32 numRanges;
    MO_UINT32 numItems;
} MRMFILE_RESOURCE_MAP_HEADER_LARGE;
MO_C_STATIC_ASSERT(sizeof(MRMFILE_RESOURCE_MAP_HEADER_LARGE) == 12);

typedef struct _MRMFILE_INDEX_INSTANCE
{
    MO_UINT16 conditionSetIndex;
    MO_UINT8 instanceTypeOffset;
    MO_UINT8 instanceLocatorTypeOffset;
    MO_UINT16 detail;
    MO_UINT16 data1;
    MO_UINT16 data2;
    MO_UINT16 data3;
} MRMFILE_INDEX_INSTANCE, *PMRMFILE_INDEX_INSTANCE;

typedef struct _MRMFILE_LINK_SCHEMA_MAP
{
    MO_UINT16 offsetOrSectionIndex;
    MO_UINT16 dataSizeInBytes;
} MRMFILE_LINK_SCHEMA_MAP, *PMRMFILE_LINK_SCHEMA_MAP;

typedef struct _MRMFILE_FULL_LINK
{
    MO_UINT16 schemaIndex;
    MO_UINT16 resourceIndex;
} MRMFILE_FULL_LINK, *PMRMFILE_FULL_LINK;

typedef struct _MRMFILE_LARGE_FULL_LINK
{
    MO_UINT16 schemaIndex;
    MO_UINT16 pad;
    MO_UINT32 resourceIndex;
} MRMFILE_LARGE_FULL_LINK, *PMRMFILE_LARGE_FULL_LINK;

typedef struct _MRMFILE_LINK_BY_ID
{
    MO_UINT16 myResourceIndex;
    MO_UINT16 linkIndexInTable;
} MRMFILE_LINK_BY_ID, *PMRMFILE_LINK_BY_ID;

typedef struct _MRMFILE_LARGE_LINK_BY_ID
{
    MO_UINT32 myResourceIndex;
    MO_UINT16 pad;
    MO_UINT16 linkIndexInTable;
} MRMFILE_LARGE_LINK_BY_ID, PMRMFILE_LARGE_LINK_BY_ID;

typedef struct _MRMFILE_RESOURCE_LINK_HEADER
{
    MO_UINT16 numSchemas;
    MO_UINT16 schemaDataSizeInBytes;
    MO_UINT16 numInternalLinks;
    MO_UINT16 firstLargeInternalLink;
    MO_UINT16 numFullLinks;
    MO_UINT16 firstLargeFullLink;
    MO_UINT16 numLinksById;
    MO_UINT16 firstLargeLinkById;
} MRMFILE_RESOURCE_LINK_HEADER, *PRMRFILE_RESOURCE_LINK_HEADER;

typedef struct _MRMFILE_BASE_QUALIFIER
{
    DEF_ATOM_SMALL attribute;
    DEF_ATOM_SMALL op;
    MO_UINT32 valueOffset;
} MRMFILE_BASE_QUALIFIER, *PMRMFILE_BASE_QUALIFIER;

typedef struct _MRMFILE_QUALIFIER
{
    MO_UINT16 baseQualifierIndex;
    MO_UINT16 priority;
    MO_UINT16 fallbackScore;
    MO_UINT16 pad;
} MRMFILE_QUALIFIER, *PMRMFILE_QUALIFIER;

typedef struct _MRMFILE_QUALIFIER_SET
{
    MO_UINT16 firstQualifierRef;
    MO_UINT16 numQualifierRefs;
} MRMFILE_QUALIFIER_SET, *PMRMFILE_QUALIFIER_SET;

typedef struct _MRMFILE_DECISION
{
    MO_UINT16 firstQualifierSetRef;
    MO_UINT16 numQualifierSetRefs;
} MRMFILE_DECISION, *PMRMFILE_DECISION;

typedef struct _MRMFILE_DECISION_INFO_HEADER
{
    MO_UINT16 numBaseQualifiers;
    MO_UINT16 numQualifiers;
    MO_UINT16 numQualifierSets;
    MO_UINT16 numDecisions;
    MO_UINT16 numReferences;
    MO_UINT16 cchLiterals;
} MRMFILE_DECISION_INFO_HEADER, *PMRMFILE_DECISION_INFO_HEADER;
MO_C_STATIC_ASSERT(sizeof(MRMFILE_DECISION_INFO_HEADER) == 12);

typedef struct _MRMFILE_PRI_DESCRIPTOR
{
    MO_UINT32 flags;
    MO_UINT16 numEnvironments;
    MO_UINT16 numSchemas;
    MO_UINT16 numConditionInfos;
    MO_UINT16 numIndexes;
    MO_UINT16 defaultResourceIndex;
    MO_UINT16 pad;
} MRMFILE_PRI_DESCRIPTOR, *PMRMFILE_PRI_DESCRIPTOR;

typedef struct _MRMFILE_PRI_DESCRIPTOR_EX
{
    MO_UINT16 flags;
    MO_INT16 includedFilesSectionIndex;
    MO_UINT16 numEnvironments;
    MO_UINT16 numSchemas;
    MO_UINT16 numDecisionInfos;
    MO_UINT16 numResourceMaps;
    MO_INT16 primaryResourceMap;
    MO_UINT16 numReferencedFileSections;
    MO_UINT16 numDataItemSections;
    MO_UINT16 pad;
} MRMFILE_PRI_DESCRIPTOR_EX, *PMRMFILE_PRI_DESCRIPTOR_EX;
MO_C_STATIC_ASSERT(sizeof(MRMFILE_PRI_DESCRIPTOR_EX) == 20);

typedef struct _MRMFILE_REVERSEFILEMAP_HEADER
{
    MO_UINT32 numFiles;
    MO_UINT32 cbTotal;
} MRMFILE_REVERSEFILEMAP_HEADER;

typedef struct _MRMFILE_REVERSEFILEMAP_ENTRY
{
    MO_UINT16 namedResourceIndex;
    MO_UINT16 qualifierSetIndex;
} MRMFILE_REVERSEFILEMAP_ENTRY;

#endif // !NANAZIP_CODECS_SPECIFICATION_PRI
