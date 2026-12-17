/*
 * PROJECT:    NanaZip
 * FILE:       NanaZip.Codecs.SevenZipWrapper.cpp
 * PURPOSE:    Implementation for 7-Zip Codec Interface Wrapper
 *
 * LICENSE:    The MIT License
 *
 * MAINTAINER: MouriNaruto (Kenji.Mouri@outlook.com)
 */

#include "NanaZip.Codecs.SevenZipWrapper.h"

#include <cstdint>
#include <cstring>

namespace
{
    const UINT32 BlockSize = static_cast<UINT32>(1) << 31;
}

EXTERN_C HRESULT WINAPI NanaZipCodecsReadInputStream(
    _In_ ISequentialInStream* InputStream,
    _Out_ PVOID Buffer,
    _In_ SIZE_T NumberOfBytesToRead,
    _Out_opt_ PSIZE_T NumberOfBytesRead)
{
    SIZE_T ProcessedBytes = 0;
    while (0 != NumberOfBytesToRead)
    {
        UINT32 CurrentSize =
            NumberOfBytesToRead < BlockSize
            ? static_cast<UINT32>(NumberOfBytesToRead)
            : BlockSize;
        UINT32 CurrentProcessedBytes = 0;
        HRESULT hr = InputStream->Read(
            Buffer,
            CurrentSize,
            &CurrentProcessedBytes);
        ProcessedBytes += CurrentProcessedBytes;
        Buffer = static_cast<PVOID>(
            static_cast<PBYTE>(Buffer) + CurrentProcessedBytes);
        NumberOfBytesToRead -= CurrentProcessedBytes;
        if (S_OK != hr)
        {
            return hr;
        }
        if (0 == CurrentProcessedBytes)
        {
            break;
        }
    }
    if (NumberOfBytesRead)
    {
        *NumberOfBytesRead = ProcessedBytes;
    }
    return S_OK;
}

EXTERN_C HRESULT WINAPI NanaZipCodecsExtractArchiveFileItem(
    _In_ IInStream* InputStream,
    _In_opt_ const NANAZIP_CODECS_ARCHIVE_BLOCK_RANGE* Blocks,
    _In_ SIZE_T BlockCount,
    _In_opt_ ISequentialOutStream* OutputStream,
    _In_ IProgress* Progress,
    _In_ UINT64 NumberOfBytesAlreadyProcessed,
    _Out_ PUINT64 NumberOfBytesWritten,
    _Out_ PINT32 OperationResult)
{
    *NumberOfBytesWritten = 0;

    BYTE Buffer[64 * 1024];
    UINT64 ProcessedSize = 0;
    for (SIZE_T i = 0; i < BlockCount; ++i)
    {
        UINT64 Offset = Blocks[i].Offset;
        UINT64 Remaining = Blocks[i].Size;
        if (UINT64_MAX != Offset &&
            (Offset > MAXLONGLONG || Remaining > MAXLONGLONG - Offset))
        {
            return E_INVALIDARG;
        }
        if (!Remaining)
        {
            continue;
        }

        HRESULT hr = S_OK;
        if (UINT64_MAX == Offset)
        {
            if (OutputStream)
            {
                std::memset(
                    Buffer,
                    0,
                    Remaining < sizeof(Buffer) ? Remaining : sizeof(Buffer));
            }
        }
        else
        {
            hr = InputStream->Seek(
                static_cast<INT64>(Offset),
                STREAM_SEEK_SET,
                nullptr);
            if (S_OK != hr)
            {
                *OperationResult = SevenZipExtractOperationResultUnavailable;
                return hr;
            }
        }

        while (Remaining)
        {
            UINT32 ChunkSize = static_cast<UINT32>(
                Remaining < sizeof(Buffer) ? Remaining : sizeof(Buffer));
            SIZE_T BytesRead = ChunkSize;
            if (UINT64_MAX != Offset)
            {
                hr = ::NanaZipCodecsReadInputStream(
                    InputStream,
                    Buffer,
                    ChunkSize,
                    &BytesRead);
                if (S_OK != hr)
                {
                    *OperationResult =
                        SevenZipExtractOperationResultUnavailable;
                    return hr;
                }
            }

            if (OutputStream)
            {
                UINT32 Written = 0;
                while (Written < BytesRead)
                {
                    UINT32 BytesWritten = 0;
                    hr = OutputStream->Write(
                        Buffer + Written,
                        static_cast<UINT32>(BytesRead) - Written,
                        &BytesWritten);
                    Written += BytesWritten;
                    if (S_OK != hr || !BytesWritten)
                    {
                        *NumberOfBytesWritten = ProcessedSize + Written;
                        return S_OK == hr ? E_FAIL : hr;
                    }
                }
            }

            if (BytesRead)
            {
                ProcessedSize += BytesRead;
                *NumberOfBytesWritten = ProcessedSize;
                UINT64 TotalCompleted =
                    NumberOfBytesAlreadyProcessed + ProcessedSize;
                hr = Progress->SetCompleted(&TotalCompleted);
                if (S_OK != hr)
                {
                    return hr;
                }
            }
            if (BytesRead != ChunkSize)
            {
                *OperationResult = SevenZipExtractOperationResultUnexpectedEnd;
                return S_OK;
            }
            Remaining -= BytesRead;
        }
    }
    *OperationResult = SevenZipExtractOperationResultSuccess;
    return S_OK;
}
