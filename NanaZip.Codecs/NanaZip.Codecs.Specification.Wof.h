/*
 * PROJECT:    NanaZip
 * FILE:       NanaZip.Codecs.Specification.Wof.h
 * PURPOSE:    Windows Overlay Filter file provider and WIM resource layouts
 *
 * LICENSE:    The MIT License
 *
 * MAINTAINER: MouriNaruto (Kenji.Mouri@outlook.com)
 */

#ifndef NANAZIP_CODECS_SPECIFICATION_WOF
#define NANAZIP_CODECS_SPECIFICATION_WOF

#include <Windows.h>
#include <winioctl.h>

#include <Mile.Mobility.Portable.Types.h>

// See WOF_EXTERNAL_INFO and FILE_PROVIDER_EXTERNAL_INFO_V0 in winioctl.h.
// The provider information is not part of the WofCompressedData stream.

#define WOF_XPRESS4K_CHUNK_SIZE 0x1000U
#define WOF_XPRESS8K_CHUNK_SIZE 0x2000U
#define WOF_XPRESS16K_CHUNK_SIZE 0x4000U
#define WOF_LZX_CHUNK_SIZE 0x8000U

// N chunks have N - 1 offsets relative to the end of the offset table.
// Offsets are little-endian, 64 bits for files of at least 4 GiB.

typedef MO_UINT32 WOF_CHUNK_OFFSET32;
typedef MO_UINT64 WOF_CHUNK_OFFSET64;

#define WOF_XPRESS_SYMBOL_COUNT 512U
#define WOF_XPRESS_END_SYMBOL 256U
#define WOF_XPRESS_MAX_CODE_LENGTH 15U
#define WOF_LZX_BLOCK_VERBATIM 1U
#define WOF_LZX_BLOCK_ALIGNED 2U
#define WOF_LZX_PRETREE_SYMBOLS 20U

// WIM 1.10 uses stream IDs instead of SHA-1 to reference file resources.
// The compressed file resource has the same layout as WofCompressedData.

#define WOF_WIM_SIGNATURE "MSWIM\0\0"
#define WOF_WIM_VERSION 0x00010A00U
#define WOF_WIM_FLAG_COMPRESSED 0x00000002U
#define WOF_WIM_FLAG_XPRESS 0x00020000U
#define WOF_WIM_FLAG_LZX 0x00040000U
#define WOF_WIM_RESOURCE_METADATA 0x0200000000000000ULL
#define WOF_WIM_RESOURCE_COMPRESSED 0x0400000000000000ULL
#define WOF_WIM_RESOURCE_SIZE_MASK 0x00FFFFFFFFFFFFFFULL
#define WOF_WIM_NO_SECURITY_ID 0xFFFFFFFFU

#pragma pack(push, 1)

typedef struct _WOF_WIM_RESOURCE
{
    MO_UINT64 PackSizeAndFlags;
    MO_UINT64 Offset;
    MO_UINT64 UnpackSize;
} WOF_WIM_RESOURCE, *PWOF_WIM_RESOURCE;
MO_C_STATIC_ASSERT(sizeof(WOF_WIM_RESOURCE) == 24);

typedef struct _WOF_WIM_HEADER
{
    MO_UINT8 Signature[8];
    MO_UINT32 HeaderSize;
    MO_UINT32 Version;
    MO_UINT32 Flags;
    MO_UINT32 ChunkSize;
    WOF_WIM_RESOURCE OffsetTable;
    WOF_WIM_RESOURCE Xml;
    WOF_WIM_RESOURCE BootMetadata;
} WOF_WIM_HEADER, *PWOF_WIM_HEADER;
MO_C_STATIC_ASSERT(sizeof(WOF_WIM_HEADER) == 96);

typedef struct _WOF_WIM_STREAM
{
    WOF_WIM_RESOURCE Resource;
    MO_UINT32 Id;
    MO_UINT32 ReferenceCount;
    MO_UINT8 Sha1[WIM_PROVIDER_HASH_SIZE];
} WOF_WIM_STREAM, *PWOF_WIM_STREAM;
MO_C_STATIC_ASSERT(sizeof(WOF_WIM_STREAM) == 52);

typedef struct _WOF_WIM_DIRECTORY_ENTRY
{
    MO_UINT64 Length;
    MO_UINT32 Attributes;
    MO_UINT32 SecurityId;
    MO_UINT32 FileId;
    MO_UINT32 Reserved;
    MO_UINT64 CreationTime;
    MO_UINT64 LastAccessTime;
    MO_UINT64 LastWriteTime;
    MO_UINT64 NodeId;
    MO_UINT16 AlternateStreamCount;
    MO_UINT16 ShortNameLength;
    MO_UINT16 FileNameLength;
    // UTF-16LE file name, terminator and padding to an 8-byte boundary.
} WOF_WIM_DIRECTORY_ENTRY, *PWOF_WIM_DIRECTORY_ENTRY;
MO_C_STATIC_ASSERT(sizeof(WOF_WIM_DIRECTORY_ENTRY) == 62);

#pragma pack(pop)

#endif // !NANAZIP_CODECS_SPECIFICATION_WOF
