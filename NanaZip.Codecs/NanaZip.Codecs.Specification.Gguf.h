/*
 * PROJECT:    NanaZip
 * FILE:       NanaZip.Codecs.Specification.Gguf.h
 * PURPOSE:    Definition for the GGUF on-disk structure
 *
 * LICENSE:    The MIT License
 *
 * MAINTAINER: MouriNaruto (Kenji.Mouri@outlook.com)
 */

// References
// - https://github.com/ggml-org/ggml/blob/
//   d314a447da2df37401c19a97b6fa07d287fcf0ca/docs/gguf.md

#ifndef NANAZIP_CODECS_SPECIFICATION_GGUF
#define NANAZIP_CODECS_SPECIFICATION_GGUF

#include <Mile.Mobility.Portable.Types.h>

#define GGUF_MAGIC "GGUF"
#define GGUF_DEFAULT_ALIGNMENT 32U
#define GGUF_MAX_KEY_LENGTH 65535U
#define GGUF_MAX_TENSOR_NAME_LENGTH 64U
#define GGUF_MAX_DIMENSIONS 4U

// Version 2 and 3 fixed prefix. The variable-length metadata key-value
// pairs immediately follow metadata_kv_count, without any padding.
typedef struct _GGUF_HEADER
{
    MO_UINT32 magic;
    MO_UINT32 version;
    MO_UINT64 tensor_count;
    MO_UINT64 metadata_kv_count;
} gguf_header_t;
MO_C_STATIC_ASSERT(sizeof(gguf_header_t) == 24);

typedef enum _GGUF_METADATA_VALUE_TYPE
{
    GGUF_METADATA_VALUE_TYPE_UINT8 = 0,
    GGUF_METADATA_VALUE_TYPE_INT8 = 1,
    GGUF_METADATA_VALUE_TYPE_UINT16 = 2,
    GGUF_METADATA_VALUE_TYPE_INT16 = 3,
    GGUF_METADATA_VALUE_TYPE_UINT32 = 4,
    GGUF_METADATA_VALUE_TYPE_INT32 = 5,
    GGUF_METADATA_VALUE_TYPE_FLOAT32 = 6,
    GGUF_METADATA_VALUE_TYPE_BOOL = 7,
    GGUF_METADATA_VALUE_TYPE_STRING = 8,
    GGUF_METADATA_VALUE_TYPE_ARRAY = 9,
    GGUF_METADATA_VALUE_TYPE_UINT64 = 10,
    GGUF_METADATA_VALUE_TYPE_INT64 = 11,
    GGUF_METADATA_VALUE_TYPE_FLOAT64 = 12,
} gguf_metadata_value_type;
MO_C_STATIC_ASSERT(sizeof(gguf_metadata_value_type) == 4);

#endif // !NANAZIP_CODECS_SPECIFICATION_GGUF
