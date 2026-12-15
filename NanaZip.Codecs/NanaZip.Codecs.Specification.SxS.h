/*
 * PROJECT:    NanaZip
 * FILE:       NanaZip.Codecs.Specification.SxS.h
 * PURPOSE:    Definition for Windows Side-by-Side compressed file layouts
 *
 * LICENSE:    The MIT License
 *
 * MAINTAINER: MouriNaruto (Kenji.Mouri@outlook.com)
 */

// References
// - https://github.com/hfiref0x/SXSEXP/blob/
//   34533a95dca6de0ccd7f21d7bd9ebeb072f9b889/Source/sxsexp/sup.h

#ifndef NANAZIP_CODECS_SPECIFICATION_SXS
#define NANAZIP_CODECS_SPECIFICATION_SXS

#include <Mile.Mobility.Portable.Types.h>

// Little-endian signatures. The fourth byte is the format version.

#define SXS_DCM_SIGNATURE 0x014D4344U
#define SXS_DCN_SIGNATURE 0x014E4344U
#define SXS_DCD_SIGNATURE 0x01444344U
#define SXS_DCS_SIGNATURE 0x01534344U

// The delta follows the fixed header. DCM uses the servicing manifest as
// its source, DCN uses an empty source, and DCD needs a separate file.

typedef struct _DCM_HEADER
{
    MO_UINT32 Signature;
} DCM_HEADER, *PDCM_HEADER;
MO_C_STATIC_ASSERT(sizeof(DCM_HEADER) == 4);

typedef struct _DCN_HEADER
{
    MO_UINT32 Signature;
} DCN_HEADER, *PDCN_HEADER;
MO_C_STATIC_ASSERT(sizeof(DCN_HEADER) == 4);

typedef struct _DCD_HEADER
{
    MO_UINT32 Signature;
    MO_UINT32 Unknown1;
    MO_UINT32 Unknown2;
} DCD_HEADER, *PDCD_HEADER;
MO_C_STATIC_ASSERT(sizeof(DCD_HEADER) == 12);

// DCS contains individually sized raw LZMS blocks. Size includes the
// DecompressedBlockSize field but does not include the Size field itself.

typedef struct _DCS_HEADER
{
    MO_UINT32 Signature;
    MO_UINT32 NumberOfBlocks;
    MO_UINT32 UncompressedFileSize;
} DCS_HEADER, *PDCS_HEADER;
MO_C_STATIC_ASSERT(sizeof(DCS_HEADER) == 12);

typedef struct _DCS_BLOCK
{
    MO_UINT32 Size;
    MO_UINT32 DecompressedBlockSize;
} DCS_BLOCK, *PDCS_BLOCK;
MO_C_STATIC_ASSERT(sizeof(DCS_BLOCK) == 8);

#endif // !NANAZIP_CODECS_SPECIFICATION_SXS
