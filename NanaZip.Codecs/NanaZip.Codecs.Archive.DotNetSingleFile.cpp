/*
 * PROJECT:    NanaZip
 * FILE:       NanaZip.Codecs.Archive.DotNetSingleFile.cpp
 * PURPOSE:    Implementation for .NET Single File Application readonly support
 *
 * LICENSE:    The MIT License
 *
 * MAINTAINER: MouriNaruto (Kenji.Mouri@outlook.com)
 */

#include "NanaZip.Codecs.h"

#include "NanaZip.Codecs.SevenZipWrapper.h"

#include <Mile.Mobility.Utilities.FixedInteger.h>

#include <cstdint>
#include <cstring>
#include <map>
#include <new>
#include <string>
#include <utility>
#include <vector>

namespace
{
    struct PropertyItem
    {
        PROPID Property;
        VARTYPE Type;
    };

    const PropertyItem g_ArchivePropertyItems[] =
    {
        { SevenZipArchiveUnpackVersion, VT_UI8 },
        { SevenZipArchivePhysicalSize, VT_UI8 },
    };

    const PropertyItem g_PropertyItems[] =
    {
        { SevenZipArchivePath, VT_BSTR },
        { SevenZipArchiveSize, VT_UI8 },
        { SevenZipArchivePackSize, VT_UI8 },
    };

    // References: https://github.com/dotnet/runtime/tree/
    // 7404fc9f2a20f3239c7f69ee2d7073f445f321bb/src/native/corehost/bundle
    // https://github.com/dotnet/runtime/tree/
    // 7404fc9f2a20f3239c7f69ee2d7073f445f321bb/src/installer/managed/
    // Microsoft.NET.HostModel/Bundle

    // The apphost stores the manifest offset immediately before this marker.
    const std::uint8_t g_BundleSignature[] =
    {
        0x8b, 0x12, 0x02, 0xb9, 0x6a, 0x61, 0x20, 0x38,
        0x72, 0x7b, 0x93, 0x02, 0x14, 0xd7, 0xa0, 0x32,
        0x13, 0xf5, 0xb9, 0xe6, 0xef, 0xae, 0x33, 0x18,
        0xee, 0x3b, 0x2d, 0xce, 0x24, 0xb3, 0x6a, 0xae
    };

    const std::size_t g_SignatureSearchBufferSize = 20U << 20;
    const std::uint64_t g_DeflateMethodId = 0x040108;

    struct ManifestBuffer
    {
        std::uint8_t Data[64 * 1024];
        std::size_t Position = 0;
        std::size_t Size = 0;
        std::uint64_t Remaining = 0;
    };

    struct BundleFileEntry
    {
        std::string RelativePath;
        NANAZIP_CODECS_ARCHIVE_BLOCK_RANGE Block = {};
        std::uint64_t Size = 0;
        bool IsCompressed = false;
    };

    // Code can read ahead and flush pending output after a stream error.
    // Both interfaces share the first failure for this member only.
    struct DeflateStream : public Mile::ComObject<
        DeflateStream,
        ISequentialInStream,
        ISequentialOutStream>
    {
        ISequentialInStream* Input = nullptr;
        ISequentialOutStream* Output = nullptr;
        IProgress* Progress = nullptr;
        std::uint64_t PackedRemaining = 0;
        std::uint64_t Remaining = 0;
        std::uint64_t Completed = 0;
        HRESULT Status = S_OK;

        HRESULT STDMETHODCALLTYPE Read(
            _Out_opt_ LPVOID Data,
            _In_ UINT32 Size,
            _Out_opt_ PUINT32 ProcessedSize)
        {
            UINT32 Count = 0;
            if (Size && this->PackedRemaining && S_OK == this->Status)
            {
                UINT32 Requested = static_cast<UINT32>(
                    MO_MIN(Size, this->PackedRemaining));
                this->Status = this->Input->Read(Data, Requested, &Count);
                this->PackedRemaining -= Count;
            }
            if (ProcessedSize)
            {
                *ProcessedSize = Count;
            }
            return Size ? this->Status : S_OK;
        }

        HRESULT STDMETHODCALLTYPE Write(
            _In_opt_ LPCVOID Data,
            _In_ UINT32 Size,
            _Out_opt_ PUINT32 ProcessedSize)
        {
            if (ProcessedSize)
            {
                *ProcessedSize = 0;
            }
            if (!Size || S_OK != this->Status)
            {
                return this->Status;
            }
            if (Size > this->Remaining)
            {
                return S_FALSE;
            }

            UINT32 Count = Size;
            if (this->Output)
            {
                this->Status = this->Output->Write(Data, Size, &Count);
                if (S_OK == this->Status && !Count)
                {
                    this->Status = E_FAIL;
                }
            }
            this->Remaining -= Count;
            this->Completed += Count;
            if (ProcessedSize)
            {
                *ProcessedSize = Count;
            }
            if (S_OK == this->Status)
            {
                this->Status = this->Progress->SetCompleted(&this->Completed);
            }
            return this->Status;
        }
    };
}

namespace NanaZip::Codecs::Archive
{
    struct DotNetSingleFile : public Mile::ComObject<
        DotNetSingleFile,
        IInArchive,
        ISetCompressCodecsInfo>
    {
    private:

        ICompressCoder* m_DeflateDecoder = nullptr;
        IInStream* m_FileStream = nullptr;
        std::uint64_t m_FullSize = 0;
        std::uint32_t m_MajorVersion = 0;
        std::vector<BundleFileEntry> m_Items;
        bool m_IsInitialized = false;

        HRESULT ReadBytes(
            _Out_ PVOID Buffer,
            _In_ std::size_t Size)
        {
            SIZE_T Read = 0;
            HRESULT hr = ::NanaZipCodecsReadInputStream(
                this->m_FileStream,
                Buffer,
                Size,
                &Read);
            if (S_OK != hr)
            {
                return hr;
            }
            return Read == Size ? S_OK : S_FALSE;
        }

        HRESULT FindBundleHeader(
            _In_ std::uint64_t BundleSize,
            std::uint64_t& HeaderOffset)
        {
            const std::size_t MinimumOffset = 2 + sizeof(std::int64_t);
            if (BundleSize < MinimumOffset + sizeof(g_BundleSignature))
            {
                return S_FALSE;
            }
            HRESULT hr = this->m_FileStream->Seek(0, STREAM_SEEK_SET, nullptr);
            if (S_OK != hr)
            {
                return hr;
            }
            std::size_t Size = static_cast<std::size_t>(
                MO_MIN(BundleSize, g_SignatureSearchBufferSize));
            std::vector<std::uint8_t> Buffer(Size);
            hr = this->ReadBytes(Buffer.data(), Size);
            if (S_OK != hr)
            {
                return hr;
            }
            if ('M' != Buffer[0] || 'Z' != Buffer[1])
            {
                return S_FALSE;
            }
            for (std::size_t I = MinimumOffset;
                I <= Size - sizeof(g_BundleSignature);
                ++I)
            {
                if (Buffer[I] != g_BundleSignature[0] ||
                    std::memcmp(
                        Buffer.data() + I,
                        g_BundleSignature,
                        sizeof(g_BundleSignature)))
                {
                    continue;
                }
                auto Offset = ::MoMileFixedIntegerReadLittleEndian64(
                    Buffer.data() + I - sizeof(std::int64_t));
                if (Offset >= I + sizeof(g_BundleSignature) &&
                    Offset < BundleSize &&
                    Offset <= INT64_MAX)
                {
                    HeaderOffset = Offset;
                }
            }
            return HeaderOffset ? S_OK : S_FALSE;
        }

        HRESULT ReadManifestData(
            ManifestBuffer& Buffer,
            _Out_ PVOID Data,
            _In_ std::size_t Size)
        {
            auto Output = static_cast<PBYTE>(Data);
            while (Size)
            {
                if (Buffer.Position == Buffer.Size)
                {
                    if (!Buffer.Remaining)
                    {
                        return S_FALSE;
                    }
                    Buffer.Size = static_cast<std::size_t>(
                        MO_MIN(Buffer.Remaining, sizeof(Buffer.Data)));
                    HRESULT hr = this->ReadBytes(Buffer.Data, Buffer.Size);
                    if (S_OK != hr)
                    {
                        return hr;
                    }
                    Buffer.Position = 0;
                    Buffer.Remaining -= Buffer.Size;
                }
                std::size_t Count = MO_MIN(Size, Buffer.Size - Buffer.Position);
                std::memcpy(Output, Buffer.Data + Buffer.Position, Count);
                Output += Count;
                Buffer.Position += Count;
                Size -= Count;
            }
            return S_OK;
        }

        // Bundle IDs and relative paths share the same 7-bit byte count.
        HRESULT ReadBundleString(
            ManifestBuffer& Buffer,
            std::string& Value)
        {
            std::uint8_t First = 0;
            HRESULT hr = this->ReadManifestData(Buffer, &First, sizeof(First));
            if (S_OK != hr)
            {
                return hr;
            }
            std::size_t Length = First & 0x7FU;
            if (First & 0x80U)
            {
                std::uint8_t Second = 0;
                hr = this->ReadManifestData(Buffer, &Second, sizeof(Second));
                if (S_OK != hr)
                {
                    return hr;
                }
                if (Second & 0x80U)
                {
                    return S_FALSE;
                }
                Length |= static_cast<std::size_t>(Second) << 7;
            }
            if (!Length)
            {
                return S_FALSE;
            }
            Value.resize(Length);
            return this->ReadManifestData(Buffer, Value.data(), Length);
        }

        HRESULT ReadManifest(
            _In_ std::uint64_t HeaderOffset,
            _In_ std::uint64_t BundleSize)
        {
            HRESULT hr = this->m_FileStream->Seek(
                static_cast<INT64>(HeaderOffset),
                STREAM_SEEK_SET,
                nullptr);
            if (S_OK != hr)
            {
                return hr;
            }

            ManifestBuffer Buffer;
            Buffer.Remaining = BundleSize - HeaderOffset;
            std::uint32_t Header[3];
            hr = this->ReadManifestData(Buffer, Header, sizeof(Header));
            if (S_OK != hr)
            {
                return hr;
            }
            // Use the version to select fields, not to enforce host policy.
            auto Major = ::MoMileFixedIntegerReadLittleEndian32(&Header[0]);
            auto Count = ::MoMileFixedIntegerReadLittleEndian32(&Header[2]);
            if (!Major || !Count || Count > INT32_MAX)
            {
                return S_FALSE;
            }
            this->m_MajorVersion = Major;
            std::string BundleId;
            hr = this->ReadBundleString(Buffer, BundleId);
            if (S_OK != hr)
            {
                return hr;
            }
            if (Major >= 2)
            {
                // The two cached JSON locations are not additional entries.
                std::uint64_t LocationsAndFlags[5];
                hr = this->ReadManifestData(
                    Buffer,
                    LocationsAndFlags,
                    sizeof(LocationsAndFlags));
                if (S_OK != hr)
                {
                    return hr;
                }
            }

            std::map<std::string, BundleFileEntry> Files;
            // The final FileType byte describes runtime use, not compression.
            // Consume it without filtering out new kinds of files.
            std::uint8_t Fixed[3 * sizeof(std::int64_t) + sizeof(std::uint8_t)];
            const std::size_t FixedSize = Major >= 6
                ? sizeof(Fixed) : sizeof(Fixed) - sizeof(std::int64_t);
            for (std::uint32_t I = 0; I < Count; ++I)
            {
                hr = this->ReadManifestData(Buffer, Fixed, FixedSize);
                if (S_OK != hr)
                {
                    return hr;
                }
                auto Offset = ::MoMileFixedIntegerReadLittleEndian64(Fixed);
                auto Size = ::MoMileFixedIntegerReadLittleEndian64(
                    Fixed + sizeof(std::int64_t));
                std::uint64_t CompressedSize = Major >= 6
                    ? ::MoMileFixedIntegerReadLittleEndian64(
                        Fixed + 2 * sizeof(std::int64_t))
                    : 0;
                if (!Offset || Offset > HeaderOffset || Size > INT64_MAX)
                {
                    return S_FALSE;
                }
                BundleFileEntry Entry;
                Entry.Block.Offset = Offset;
                Entry.Block.Size = CompressedSize ? CompressedSize : Size;
                Entry.Size = Size;
                Entry.IsCompressed = 0 != CompressedSize;
                if (Entry.Block.Size > HeaderOffset - Offset)
                {
                    return S_FALSE;
                }
                hr = this->ReadBundleString(Buffer, Entry.RelativePath);
                if (S_OK != hr)
                {
                    return hr;
                }
                Files.emplace(Entry.RelativePath, Entry);
            }

            // Exclude any bytes read ahead past the last manifest entry.
            this->m_FullSize = BundleSize - Buffer.Remaining -
                (Buffer.Size - Buffer.Position);
            this->m_Items.reserve(Files.size());
            for (auto& File : Files)
            {
                this->m_Items.push_back(std::move(File.second));
            }
            return S_OK;
        }

        HRESULT DecodeDeflate(
            BundleFileEntry const& Entry,
            _In_opt_ ISequentialOutStream* Output,
            _In_ IProgress* Progress,
            _In_ UINT64 TotalCompleted,
            _Out_ PUINT64 NumberOfBytesWritten,
            _Out_ PINT32 Result)
        {
            *NumberOfBytesWritten = 0;
            *Result = SevenZipExtractOperationResultUnsupportedMethod;
            if (!this->m_DeflateDecoder)
            {
                return S_OK;
            }
            ICompressGetInStreamProcessedSize* Processed = nullptr;
            HRESULT hr = this->m_DeflateDecoder->QueryInterface(&Processed);
            if (S_OK != hr)
            {
                return E_NOINTERFACE == hr || E_NOTIMPL == hr ? S_OK : hr;
            }
            hr = this->m_FileStream->Seek(
                static_cast<INT64>(Entry.Block.Offset),
                STREAM_SEEK_SET,
                nullptr);
            if (S_OK != hr)
            {
                Processed->Release();
                return hr;
            }

            DeflateStream* Stream = new (std::nothrow) DeflateStream();
            if (!Stream)
            {
                Processed->Release();
                return E_OUTOFMEMORY;
            }
            UINT64 PackedSize = Entry.Block.Size;
            Stream->Input = this->m_FileStream;
            Stream->Output = Output;
            Stream->Progress = Progress;
            Stream->Completed = TotalCompleted;
            Stream->PackedRemaining = PackedSize;
            Stream->Remaining = Entry.Size;

            // Let the decoder reach the end marker even for an empty file.
            // The output stream limits the size, not the decoder's stop point.
            hr = this->m_DeflateDecoder->Code(
                Stream,
                Stream,
                &PackedSize,
                nullptr,
                nullptr);
            UINT64 Consumed = 0;
            if (S_OK == hr && S_OK == Stream->Status)
            {
                hr = Processed->GetInStreamProcessedSize(&Consumed);
            }
            Processed->Release();
            *NumberOfBytesWritten = Entry.Size - Stream->Remaining;
            HRESULT Status = Stream->Status;
            bool Complete = !Stream->Remaining &&
                !Stream->PackedRemaining &&
                Consumed == PackedSize;
            Stream->Release();
            if (S_OK != Status)
            {
                return Status;
            }
            if (E_NOTIMPL == hr || E_NOINTERFACE == hr)
            {
                return S_OK;
            }
            *Result = S_OK == hr && Complete
                ? SevenZipExtractOperationResultSuccess
                : SevenZipExtractOperationResultDataError;
            return S_FALSE == hr ? S_OK : hr;
        }

    public:

        virtual ~DotNetSingleFile()
        {
            this->Close();
            this->SetCompressCodecsInfo(nullptr);
        }

        HRESULT STDMETHODCALLTYPE SetCompressCodecsInfo(
            _In_opt_ ICompressCodecsInfo* CodecsInfo)
        {
            if (this->m_DeflateDecoder)
            {
                this->m_DeflateDecoder->Release();
                this->m_DeflateDecoder = nullptr;
            }
            if (!CodecsInfo)
            {
                return S_OK;
            }

            UINT32 Count = 0;
            HRESULT hr = CodecsInfo->GetNumMethods(&Count);
            for (UINT32 Index = 0; S_OK == hr && Index < Count; ++Index)
            {
                PROPVARIANT Value = {};
                hr = CodecsInfo->GetProperty(Index, SevenZipMethodId, &Value);
                bool IsDeflate = VT_UI8 == Value.vt &&
                    Value.uhVal.QuadPart == g_DeflateMethodId;
                ::PropVariantClear(&Value);
                if (S_OK == hr && IsDeflate)
                {
                    hr = CodecsInfo->CreateDecoder(
                        Index,
                        IID_PPV_ARGS(&this->m_DeflateDecoder));
                    if (this->m_DeflateDecoder)
                    {
                        if (S_OK == hr)
                        {
                            return S_OK;
                        }
                        this->m_DeflateDecoder->Release();
                        this->m_DeflateDecoder = nullptr;
                    }
                    if (E_NOINTERFACE == hr ||
                        E_NOTIMPL == hr ||
                        CLASS_E_CLASSNOTAVAILABLE == hr)
                    {
                        hr = S_OK;
                    }
                }
            }
            return hr;
        }

        HRESULT STDMETHODCALLTYPE Open(
            _In_ IInStream* Stream,
            _In_opt_ const PUINT64 MaxCheckStartPosition,
            _In_opt_ IArchiveOpenCallback* OpenCallback)
        {
            UNREFERENCED_PARAMETER(MaxCheckStartPosition);

            if (!Stream)
            {
                return E_INVALIDARG;
            }
            this->Close();
            UINT64 BundleSize = 0;
            HRESULT hr = Stream->Seek(0, STREAM_SEEK_END, &BundleSize);
            if (S_OK != hr)
            {
                return hr;
            }
            this->m_FileStream = Stream;
            Stream->AddRef();
            std::uint64_t HeaderOffset = 0;
            hr = this->FindBundleHeader(BundleSize, HeaderOffset);
            if (S_OK == hr)
            {
                hr = this->ReadManifest(HeaderOffset, BundleSize);
            }
            if (S_OK == hr && OpenCallback)
            {
                UINT64 Files = this->m_Items.size();
                UINT64 Bytes = this->m_FullSize;
                hr = OpenCallback->SetTotal(&Files, &Bytes);
                if (S_OK == hr)
                {
                    hr = OpenCallback->SetCompleted(&Files, &Bytes);
                }
            }
            if (S_OK != hr)
            {
                this->Close();
                return hr;
            }
            this->m_IsInitialized = true;
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE Close()
        {
            this->m_IsInitialized = false;
            this->m_Items.clear();
            this->m_MajorVersion = 0;
            this->m_FullSize = 0;
            if (this->m_FileStream)
            {
                this->m_FileStream->Release();
                this->m_FileStream = nullptr;
            }
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE GetNumberOfItems(
            _Out_ PUINT32 NumItems)
        {
            if (!this->m_IsInitialized)
            {
                return S_FALSE;
            }
            if (!NumItems)
            {
                return E_INVALIDARG;
            }
            *NumItems = static_cast<UINT32>(this->m_Items.size());
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE GetProperty(
            _In_ UINT32 Index,
            _In_ PROPID PropId,
            _Inout_ LPPROPVARIANT Value)
        {
            if (!this->m_IsInitialized)
            {
                return S_FALSE;
            }
            if (!Value || Index >= this->m_Items.size())
            {
                return E_INVALIDARG;
            }
            ::PropVariantClear(Value);
            auto const& Item = this->m_Items[Index];
            switch (PropId)
            {
            case SevenZipArchivePath:
            {
                std::wstring Path = Mile::ToWideString(
                    CP_UTF8,
                    Item.RelativePath);
                Value->bstrVal = ::SysAllocStringLen(
                    Path.data(),
                    static_cast<UINT>(Path.size()));
                if (!Value->bstrVal)
                {
                    return E_OUTOFMEMORY;
                }
                Value->vt = VT_BSTR;
                break;
            }
            case SevenZipArchiveSize:
                Value->uhVal.QuadPart = Item.Size;
                Value->vt = VT_UI8;
                break;
            case SevenZipArchivePackSize:
                Value->uhVal.QuadPart = Item.Block.Size;
                Value->vt = VT_UI8;
                break;
            default:
                break;
            }
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE Extract(
            _In_opt_ const PUINT32 Indices,
            _In_ UINT32 NumItems,
            _In_ BOOL TestMode,
            _In_ IArchiveExtractCallback* ExtractCallback)
        {
            if (!this->m_IsInitialized)
            {
                return S_FALSE;
            }
            if (!ExtractCallback)
            {
                return E_INVALIDARG;
            }
            bool AllFilesMode = UINT32_MAX == NumItems;
            if (AllFilesMode)
            {
                NumItems = static_cast<UINT32>(this->m_Items.size());
            }
            else if (NumItems && !Indices)
            {
                return E_INVALIDARG;
            }

            UINT64 TotalSize = 0;
            for (UINT32 I = 0; I < NumItems; ++I)
            {
                UINT32 Index = AllFilesMode ? I : Indices[I];
                if (Index >= this->m_Items.size())
                {
                    return E_INVALIDARG;
                }
                TotalSize += MO_MIN(
                    this->m_Items[Index].Size,
                    UINT64_MAX - TotalSize);
            }
            HRESULT hr = ExtractCallback->SetTotal(TotalSize);
            if (S_OK != hr)
            {
                return hr;
            }

            INT32 AskMode = TestMode
                ? SevenZipExtractAskModeTest
                : SevenZipExtractAskModeExtract;
            UINT64 TotalCompleted = 0;
            for (UINT32 I = 0; I < NumItems; ++I)
            {
                UINT32 Index = AllFilesMode ? I : Indices[I];
                auto const& Item = this->m_Items[Index];
                hr = ExtractCallback->SetCompleted(&TotalCompleted);
                if (S_OK != hr)
                {
                    return hr;
                }
                ISequentialOutStream* OutputStream = nullptr;
                hr = ExtractCallback->GetStream(Index, &OutputStream, AskMode);
                if (S_OK == hr)
                {
                    if (!OutputStream && !TestMode)
                    {
                        TotalCompleted += MO_MIN(
                            Item.Size,
                            UINT64_MAX - TotalCompleted);
                        continue;
                    }
                    hr = Item.Size > UINT64_MAX - TotalCompleted
                        ? E_INVALIDARG
                        : ExtractCallback->PrepareOperation(AskMode);
                }

                INT32 Result = SevenZipExtractOperationResultSuccess;
                if (S_OK == hr)
                {
                    UINT64 NumberOfBytesWritten = 0;
                    if (Item.IsCompressed)
                    {
                        hr = this->DecodeDeflate(
                            Item,
                            TestMode ? nullptr : OutputStream,
                            ExtractCallback,
                            TotalCompleted,
                            &NumberOfBytesWritten,
                            &Result);
                    }
                    else
                    {
                        hr = ::NanaZipCodecsExtractArchiveFileItem(
                            this->m_FileStream,
                            &Item.Block,
                            1,
                            TestMode ? nullptr : OutputStream,
                            ExtractCallback,
                            TotalCompleted,
                            &NumberOfBytesWritten,
                            &Result);
                    }
                    TotalCompleted += NumberOfBytesWritten;
                }
                if (OutputStream)
                {
                    OutputStream->Release();
                }
                if (S_OK != hr)
                {
                    return hr;
                }
                hr = ExtractCallback->SetOperationResult(Result);
                if (S_OK != hr)
                {
                    return hr;
                }
            }
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE GetArchiveProperty(
            _In_ PROPID PropId,
            _Inout_ LPPROPVARIANT Value)
        {
            if (!Value)
            {
                return E_INVALIDARG;
            }
            ::PropVariantClear(Value);
            if (!this->m_IsInitialized)
            {
                return S_OK;
            }
            switch (PropId)
            {
            case SevenZipArchivePhysicalSize:
                Value->uhVal.QuadPart = this->m_FullSize;
                Value->vt = VT_UI8;
                break;
            case SevenZipArchiveUnpackVersion:
                Value->uhVal.QuadPart = this->m_MajorVersion;
                Value->vt = VT_UI8;
                break;
            default:
                break;
            }
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE GetNumberOfProperties(
            _Out_ PUINT32 NumProps)
        {
            if (!NumProps)
            {
                return E_INVALIDARG;
            }
            *NumProps = ARRAYSIZE(g_PropertyItems);
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE GetPropertyInfo(
            _In_ UINT32 Index,
            _Out_ BSTR* Name,
            _Out_ PROPID* PropId,
            _Out_ VARTYPE* VarType)
        {
            if (Index >= ARRAYSIZE(g_PropertyItems) ||
                !Name ||
                !PropId ||
                !VarType)
            {
                return E_INVALIDARG;
            }
            *Name = nullptr;
            *PropId = g_PropertyItems[Index].Property;
            *VarType = g_PropertyItems[Index].Type;
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE GetNumberOfArchiveProperties(
            _Out_ PUINT32 NumProps)
        {
            if (!NumProps)
            {
                return E_INVALIDARG;
            }
            *NumProps = ARRAYSIZE(g_ArchivePropertyItems);
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE GetArchivePropertyInfo(
            _In_ UINT32 Index,
            _Out_ BSTR* Name,
            _Out_ PROPID* PropId,
            _Out_ VARTYPE* VarType)
        {
            if (Index >= ARRAYSIZE(g_ArchivePropertyItems) ||
                !Name ||
                !PropId ||
                !VarType)
            {
                return E_INVALIDARG;
            }
            *Name = nullptr;
            *PropId = g_ArchivePropertyItems[Index].Property;
            *VarType = g_ArchivePropertyItems[Index].Type;
            return S_OK;
        }
    };

    IInArchive* CreateDotNetSingleFile()
    {
        return new DotNetSingleFile();
    }
}
