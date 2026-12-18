/*
 * PROJECT:    NanaZip
 * FILE:       NanaZip.Codecs.SevenZipWrapper.h
 * PURPOSE:    Definition for 7-Zip Codec Interface Wrapper
 *
 * LICENSE:    The MIT License
 *
 * MAINTAINER: MouriNaruto (Kenji.Mouri@outlook.com)
 */

#ifndef NANAZIP_CODECS_SEVENZIP_WRAPPER
#define NANAZIP_CODECS_SEVENZIP_WRAPPER

#if defined(ZIP7_INC_COMPILER_H) || defined(__7Z_COMPILER_H)
#include <Windows.h>
#else
#include <NanaZip.Specification.SevenZip.h>
#endif

EXTERN_C HRESULT WINAPI NanaZipCodecsReadInputStream(
    _In_ ISequentialInStream* InputStream,
    _Out_ PVOID Buffer,
    _In_ SIZE_T NumberOfBytesToRead,
    _Out_opt_ PSIZE_T NumberOfBytesRead);

/**
 * @brief A range of data in an archive file item.
 */
typedef struct _NANAZIP_CODECS_ARCHIVE_BLOCK_RANGE
{
    /**
     * @brief The byte offset from the beginning of the archive input
     *        stream, or UINT64_MAX for a zero-filled range.
     */
    UINT64 Offset;

    /**
     * @brief The size of the range in bytes.
     */
    UINT64 Size;
} NANAZIP_CODECS_ARCHIVE_BLOCK_RANGE, *PNANAZIP_CODECS_ARCHIVE_BLOCK_RANGE;

/**
 * @brief Extracts or tests one archive file in logical block order.
 * @param InputStream The borrowed archive stream, serialized by the caller.
 * @param Blocks The payload ranges in file order. May be nullptr only if
 *               BlockCount is zero.
 * @param BlockCount The number of ranges in Blocks.
 * @param OutputStream The borrowed destination, or nullptr to test the item.
 * @param Progress Receives cumulative progress in bytes.
 * @param NumberOfBytesAlreadyProcessed Bytes counted before this file.
 *                                      The total including this file must
 *                                      fit in UINT64.
 * @param NumberOfBytesWritten Receives the number of bytes written or tested
 *                             for this file, including any prefix completed
 *                             before an error.
 * @param OperationResult Receives a value from the
 *                        SEVENZIP_EXTRACT_OPERATION_RESULT enum: success or
 *                        unexpected end on S_OK, or unavailable on a seek or
 *                        read error. Otherwise, the value is unchanged.
 * @return S_OK for an item result. Stream and progress errors are returned
 *         unchanged. A prefix of the item may already have been written.
 */
EXTERN_C HRESULT WINAPI NanaZipCodecsExtractArchiveFileItem(
    _In_ IInStream* InputStream,
    _In_opt_ const NANAZIP_CODECS_ARCHIVE_BLOCK_RANGE* Blocks,
    _In_ SIZE_T BlockCount,
    _In_opt_ ISequentialOutStream* OutputStream,
    _In_ IProgress* Progress,
    _In_ UINT64 NumberOfBytesAlreadyProcessed,
    _Out_ PUINT64 NumberOfBytesWritten,
    _Out_ PINT32 OperationResult);

#endif // !NANAZIP_CODECS_SEVENZIP_WRAPPER
