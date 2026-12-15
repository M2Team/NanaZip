/*
 * PROJECT:    NanaZip
 * FILE:       NanaZip.Codecs.Archive.SxS.cpp
 * PURPOSE:    Implementation for Windows Side-by-Side file readonly support
 *
 * LICENSE:    The MIT License
 *
 * MAINTAINER: MouriNaruto (Kenji.Mouri@outlook.com)
 */

#include "NanaZip.Codecs.h"

#include "NanaZip.Codecs.SevenZipWrapper.h"
#include "NanaZip.Codecs.Specification.SxS.h"

#include <Mile.Mobility.Utilities.FixedInteger.h>

#include "SXSEXP/wcp.h"

#include <compressapi.h>
#pragma warning(push)
#include <msdelta.h>
#pragma warning(pop)

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#pragma comment(lib, "cabinet.lib")
#pragma comment(lib, "msdelta.lib")

namespace
{
    const std::uint32_t g_BufferSize = 1U << 16;
    const std::uint32_t g_MaximumLzmsBlockSize = 64U << 20;
    // MSDelta works on whole buffers, unlike the block-based DCS format.
    const std::uint64_t g_MaximumDeltaBufferSize = 1ULL << 30;

    struct PropertyItem
    {
        PROPID Property;
        VARTYPE Type;
    };

    const PropertyItem g_ArchivePropertyItems[] =
    {
        { SevenZipArchivePhysicalSize, VT_UI8 },
        { SevenZipArchiveCharacteristics, VT_BSTR },
        { SevenZipArchiveMethod, VT_BSTR },
        { SevenZipArchiveNumberOfBlocks, VT_UI8 },
        { SevenZipArchiveError, VT_BSTR },
    };

    const std::size_t g_ArchivePropertyItemsCount =
        sizeof(g_ArchivePropertyItems) / sizeof(*g_ArchivePropertyItems);

    const PropertyItem g_PropertyItems[] =
    {
        { SevenZipArchivePath, VT_BSTR },
        { SevenZipArchiveIsDirectory, VT_BOOL },
        { SevenZipArchiveSize, VT_UI8 },
        { SevenZipArchivePackSize, VT_UI8 },
        { SevenZipArchiveModifiedTime, VT_FILETIME },
        { SevenZipArchiveMethod, VT_BSTR },
    };

    const std::size_t g_PropertyItemsCount =
        sizeof(g_PropertyItems) / sizeof(*g_PropertyItems);

    struct SxSBlock
    {
        std::uint64_t Offset;
        std::uint32_t PackSize;
        std::uint32_t Size;
    };
}

namespace NanaZip::Codecs::Archive
{
    struct SxS : public Mile::ComObject<SxS, IInArchive>
    {
    private:

        IInStream* m_FileStream = nullptr;
        IInStream* m_SourceStream = nullptr;
        bool m_IsInitialized = false;
        std::uint64_t m_PhysicalSize = 0;
        std::uint64_t m_Size = 0;
        std::uint64_t m_PackSize = 0;
        std::wstring m_Path;
        LPCWSTR m_Format = nullptr;
        LPCWSTR m_Method = nullptr;
        LPCWSTR m_Error = nullptr;
        std::uint32_t m_Signature = 0;
        FILETIME m_ModifiedTime = {};
        DELTA_OUTPUT m_Target = {};
        DECOMPRESSOR_HANDLE m_Decompressor = nullptr;
        // Keys are exclusive ends in the uncompressed file.
        std::map<std::uint64_t, SxSBlock> m_Blocks;
        std::uint64_t m_CachedEnd = 0;
        std::vector<std::uint8_t> m_BlockData;
        std::mutex m_Lock;

    private:

        std::uint32_t ReadUInt32(
            _In_ const void* BaseAddress)
        {
            return ::MoMileFixedIntegerReadLittleEndian32(BaseAddress);
        }

        HRESULT ReadFileStream(
            _In_ IInStream* Stream,
            _In_ std::uint64_t StreamSize,
            _In_ std::uint64_t Offset,
            _Out_ PVOID Buffer,
            _In_ std::size_t BytesToRead)
        {
            if (Offset > StreamSize || BytesToRead > StreamSize - Offset)
            {
                return S_FALSE;
            }

            HRESULT hr = Stream->Seek(
                static_cast<INT64>(Offset),
                STREAM_SEEK_SET,
                nullptr);
            if (S_OK != hr)
            {
                return hr;
            }

            std::size_t TotalBytesRead = 0;
            hr = ::NanaZipCodecsReadInputStream(
                Stream,
                Buffer,
                BytesToRead,
                &TotalBytesRead);
            if (S_OK != hr)
            {
                return hr;
            }
            return TotalBytesRead == BytesToRead ? S_OK : S_FALSE;
        }

        HRESULT ReadBlocks(
            DCS_HEADER const& Header,
            _In_opt_ IArchiveOpenCallback* OpenCallback)
        {
            std::uint32_t Count = this->ReadUInt32(&Header.NumberOfBlocks);
            this->m_Size = this->ReadUInt32(&Header.UncompressedFileSize);
            std::uint64_t Offset = sizeof(Header);
            std::uint64_t Position = 0;
            if (Count > (this->m_PhysicalSize - Offset) / sizeof(DCS_BLOCK))
            {
                return S_FALSE;
            }
            for (std::uint32_t Index = 0; Index < Count; ++Index)
            {
                DCS_BLOCK Block = {};
                if (this->m_PhysicalSize - Offset < sizeof(Block))
                {
                    return S_FALSE;
                }
                HRESULT hr = this->ReadFileStream(
                    this->m_FileStream,
                    this->m_PhysicalSize,
                    Offset,
                    &Block,
                    sizeof(Block));
                if (S_OK != hr)
                {
                    return hr;
                }
                Offset += sizeof(Block);
                std::uint32_t Size = this->ReadUInt32(
                    &Block.DecompressedBlockSize);
                std::uint32_t Packed = this->ReadUInt32(&Block.Size);
                if (Packed <= sizeof(Block.DecompressedBlockSize) ||
                    !Size ||
                    Size > g_MaximumLzmsBlockSize ||
                    Size > this->m_Size - Position)
                {
                    return S_FALSE;
                }
                Packed -= sizeof(Block.DecompressedBlockSize);
                if (Packed > Size || Packed > this->m_PhysicalSize - Offset)
                {
                    return S_FALSE;
                }
                SxSBlock Item = {};
                Item.Offset = Offset;
                Item.PackSize = Packed;
                Item.Size = Size;
                Position += Size;
                this->m_Blocks.emplace_hint(
                    this->m_Blocks.end(),
                    Position,
                    Item);
                Offset += Packed;
                this->m_PackSize += Packed;
                if (OpenCallback)
                {
                    hr = OpenCallback->SetCompleted(nullptr, &Offset);
                    if (S_OK != hr)
                    {
                        return hr;
                    }
                }
            }
            if (Position != this->m_Size || Offset != this->m_PhysicalSize)
            {
                return S_FALSE;
            }
            if (!::CreateDecompressor(
                COMPRESS_ALGORITHM_LZMS | COMPRESS_RAW,
                nullptr,
                &this->m_Decompressor))
            {
                return HRESULT_FROM_WIN32(::GetLastError());
            }
            return S_OK;
        }

        HRESULT ReadHeader(_In_opt_ IArchiveOpenCallback* OpenCallback)
        {
            // MSDelta only needs the PA header for listing. Read the whole
            // delta when data is requested, not during format detection.
            std::uint8_t Data[512];
            std::size_t Size = (std::min<std::uint64_t>)(
                this->m_PhysicalSize,
                sizeof(Data));
            HRESULT hr = this->ReadFileStream(
                this->m_FileStream,
                this->m_PhysicalSize,
                0,
                Data,
                Size);
            if (S_OK != hr)
            {
                return hr;
            }
            this->m_Signature = this->ReadUInt32(Data);
            std::size_t Offset = 0;
            switch (this->m_Signature)
            {
            case SXS_DCM_SIGNATURE:
                this->m_Format = L"DCM01";
                Offset = sizeof(DCM_HEADER);
                break;
            case SXS_DCN_SIGNATURE:
                this->m_Format = L"DCN01";
                Offset = sizeof(DCN_HEADER);
                break;
            case SXS_DCD_SIGNATURE:
                this->m_Format = L"DCD01";
                Offset = sizeof(DCD_HEADER);
                break;
            case SXS_DCS_SIGNATURE:
            {
                DCS_HEADER Header = {};
                if (Size < sizeof(Header))
                {
                    return S_FALSE;
                }
                std::memcpy(&Header, Data, sizeof(Header));
                this->m_Format = L"DCS01";
                this->m_Method = L"LZMS";
                return this->ReadBlocks(Header, OpenCallback);
            }
            default:
                return S_FALSE;
            }
            if (Size <= Offset)
            {
                return S_FALSE;
            }
            DELTA_INPUT Input = {};
            Input.lpcStart = Data + Offset;
            Input.uSize = Size - Offset;
            DELTA_HEADER_INFO Information = {};
            if (!::GetDeltaInfoB(Input, &Information))
            {
                return S_FALSE;
            }
            this->m_Method = L"MSDelta";
            this->m_Size = Information.TargetSize;
            this->m_PackSize = this->m_PhysicalSize - Offset;
            this->m_ModifiedTime = Information.TargetFileTime;
            if (this->m_Size > g_MaximumDeltaBufferSize ||
                this->m_PackSize > g_MaximumDeltaBufferSize)
            {
                return S_FALSE;
            }
            return S_OK;
        }

        HRESULT OpenSource(_In_opt_ IArchiveOpenVolumeCallback* Volume)
        {
            if (Volume)
            {
                PROPVARIANT Name = {};
                HRESULT hr = Volume->GetProperty(SevenZipArchiveName, &Name);
                if (S_OK == hr && VT_BSTR == Name.vt && Name.bstrVal)
                {
                    this->m_Path = Name.bstrVal;
                }
                ::PropVariantClear(&Name);
                if (E_ABORT == hr)
                {
                    return hr;
                }
            }
            std::wstring& Path = this->m_Path;
            Path.erase(0, Path.find_last_of(L"\\/") + 1);
            if (Path.find_first_of(L"<>:\"/\\|?*") != std::wstring::npos)
            {
                Path.clear();
            }
            if (SXS_DCD_SIGNATURE == this->m_Signature)
            {
                // DCD does not encode a base path. Only ask the host for
                // a sibling explicitly named <archive>.src.
                if (Volume && !Path.empty())
                {
                    std::wstring Source = Path + L".src";
                    HRESULT hr = Volume->GetStream(
                        Source.c_str(),
                        &this->m_SourceStream);
                    if (S_FALSE == hr && this->m_SourceStream)
                    {
                        this->m_SourceStream->Release();
                        this->m_SourceStream = nullptr;
                    }
                    if (S_OK != hr && S_FALSE != hr)
                    {
                        return hr;
                    }
                }
                if (!this->m_SourceStream)
                {
                    this->m_Error = L"Missing source file (<archive>.src)";
                }
            }
            std::size_t Dot = Path.find_last_of(L'.');
            if (Dot != std::wstring::npos)
            {
                LPCWSTR Extension = Path.c_str() + Dot + 1;
                if (!::_wcsicmp(Extension, L"sxs") ||
                    (3 == ::wcslen(Extension) &&
                        !::_wcsnicmp(Extension, this->m_Format, 3)))
                {
                    Path.resize(Dot);
                }
            }
            if (Path.empty() || Path == L"." || Path == L"..")
            {
                Path = SXS_DCM_SIGNATURE == this->m_Signature
                    ? L"data.manifest" : L"data";
            }
            return S_OK;
        }

        HRESULT DecodeDelta()
        {
            if (this->m_Target.lpStart)
            {
                return S_OK;
            }
            std::uint64_t BaseSize = 0;
            if (this->m_SourceStream)
            {
                HRESULT hr = this->m_SourceStream->Seek(
                    0,
                    STREAM_SEEK_END,
                    &BaseSize);
                if (S_OK != hr)
                {
                    return hr;
                }
                if (BaseSize > g_MaximumDeltaBufferSize)
                {
                    return E_OUTOFMEMORY;
                }
            }
            PBYTE Data = static_cast<PBYTE>(::HeapAlloc(
                ::GetProcessHeap(),
                0,
                this->m_PackSize + BaseSize));
            if (!Data)
            {
                return E_OUTOFMEMORY;
            }
            HRESULT hr = this->ReadFileStream(
                this->m_FileStream,
                this->m_PhysicalSize,
                this->m_PhysicalSize - this->m_PackSize,
                Data,
                this->m_PackSize);
            DELTA_INPUT Source = {};
            if (SXS_DCM_SIGNATURE == this->m_Signature)
            {
                Source.lpcStart = WCP_SrcManifest;
                Source.uSize = sizeof(WCP_SrcManifest);
            }
            else if (S_OK == hr && BaseSize)
            {
                Source.lpStart = Data + this->m_PackSize;
                Source.uSize = BaseSize;
                hr = this->ReadFileStream(
                    this->m_SourceStream,
                    BaseSize,
                    0,
                    Source.lpStart,
                    Source.uSize);
            }
            DELTA_INPUT Delta = {};
            Delta.lpcStart = Data;
            Delta.uSize = this->m_PackSize;
            DELTA_OUTPUT Target = {};
            if (S_OK == hr &&
                !::ApplyDeltaB(DELTA_FLAG_NONE, Source, Delta, &Target))
            {
                hr = ERROR_NOT_ENOUGH_MEMORY == ::GetLastError()
                    ? E_OUTOFMEMORY : S_FALSE;
            }
            ::HeapFree(::GetProcessHeap(), 0, Data);
            if (S_OK != hr)
            {
                return hr;
            }
            if (Target.uSize != this->m_Size)
            {
                ::DeltaFree(Target.lpStart);
                return S_FALSE;
            }
            this->m_Target = Target;
            return S_OK;
        }

        HRESULT ReadBlock(SxSBlock const& Block)
        {
            std::vector<std::uint8_t> Packed(Block.PackSize);
            HRESULT hr = this->ReadFileStream(
                this->m_FileStream,
                this->m_PhysicalSize,
                Block.Offset,
                Packed.data(),
                Packed.size());
            if (S_OK != hr)
            {
                return hr;
            }
            this->m_BlockData.resize(Block.Size);
            std::size_t Processed = 0;
            if (!::Decompress(
                this->m_Decompressor,
                Packed.data(),
                Packed.size(),
                this->m_BlockData.data(),
                Block.Size,
                &Processed))
            {
                return ERROR_NOT_ENOUGH_MEMORY == ::GetLastError()
                    ? E_OUTOFMEMORY : S_FALSE;
            }
            return Processed == Block.Size ? S_OK : S_FALSE;
        }

        HRESULT ReadData(
            _In_ std::uint64_t Position,
            _Out_ PBYTE Buffer,
            _In_ std::uint32_t Size)
        {
            std::lock_guard<std::mutex> Guard(this->m_Lock);
            if (!this->m_Decompressor)
            {
                HRESULT hr = this->DecodeDelta();
                if (S_OK == hr && Size)
                {
                    std::memcpy(
                        Buffer,
                        static_cast<PBYTE>(this->m_Target.lpStart) + Position,
                        Size);
                }
                return hr;
            }
            while (Size)
            {
                auto Entry = this->m_Blocks.upper_bound(Position);
                SxSBlock const& Block = Entry->second;
                if (this->m_CachedEnd != Entry->first)
                {
                    this->m_CachedEnd = 0;
                    HRESULT hr = this->ReadBlock(Block);
                    if (S_OK != hr)
                    {
                        return hr;
                    }
                    this->m_CachedEnd = Entry->first;
                }
                std::uint32_t Remaining = static_cast<std::uint32_t>(
                    Entry->first - Position);
                std::uint32_t Length = (std::min)(Size, Remaining);
                std::memcpy(
                    Buffer,
                    this->m_BlockData.data() + (Block.Size - Remaining),
                    Length);
                Size -= Length;
                Position += Length;
                Buffer += Length;
            }
            return S_OK;
        }

        HRESULT ExtractItemData(
            _In_opt_ ISequentialOutStream* OutputStream,
            _In_ IArchiveExtractCallback* ExtractCallback,
            _Out_ PINT32 OutOperationResult)
        {
            if (this->m_Error)
            {
                *OutOperationResult =
                    SevenZipExtractOperationResultUnavailable;
                return S_OK;
            }

            *OutOperationResult = SevenZipExtractOperationResultSuccess;
            std::vector<std::uint8_t> Buffer(g_BufferSize);
            std::uint64_t Position = 0;
            // A delta with an empty target still needs to be decoded.
            do
            {
                std::uint32_t Size = static_cast<std::uint32_t>((std::min)(
                    this->m_Size - Position,
                    Buffer.size()));
                HRESULT hr = this->ReadData(Position, Buffer.data(), Size);
                if (FAILED(hr))
                {
                    return hr;
                }
                if (S_OK != hr)
                {
                    *OutOperationResult =
                        SevenZipExtractOperationResultDataError;
                    return S_OK;
                }
                if (OutputStream)
                {
                    std::uint32_t Written = 0;
                    while (Written < Size)
                    {
                        std::uint32_t Processed = 0;
                        hr = OutputStream->Write(
                            Buffer.data() + Written,
                            Size - Written,
                            &Processed);
                        if (S_OK != hr)
                        {
                            return hr;
                        }
                        if (!Processed || Processed > Size - Written)
                        {
                            return E_FAIL;
                        }
                        Written += Processed;
                    }
                }
                Position += Size;
                if (Position < this->m_Size)
                {
                    hr = ExtractCallback->SetCompleted(&Position);
                    if (S_OK != hr)
                    {
                        return hr;
                    }
                }
            } while (Position < this->m_Size);
            return S_OK;
        }

    public:

        SxS()
        {
        }

        virtual ~SxS()
        {
            this->Close();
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

            std::uint64_t BundleSize = 0;
            HRESULT hr = Stream->Seek(0, STREAM_SEEK_END, &BundleSize);
            if (S_OK != hr)
            {
                return hr;
            }
            if (BundleSize < sizeof(std::uint32_t) || BundleSize > INT64_MAX)
            {
                return S_FALSE;
            }

            this->m_FileStream = Stream;
            this->m_FileStream->AddRef();
            this->m_PhysicalSize = BundleSize;
            if (OpenCallback)
            {
                hr = OpenCallback->SetTotal(nullptr, &BundleSize);
            }
            if (S_OK == hr)
            {
                hr = this->ReadHeader(OpenCallback);
            }
            if (S_OK == hr)
            {
                IArchiveOpenVolumeCallback* Volume = nullptr;
                if (OpenCallback)
                {
                    hr = OpenCallback->QueryInterface(IID_PPV_ARGS(&Volume));
                    if (E_NOINTERFACE == hr)
                    {
                        hr = S_OK;
                    }
                }
                if (S_OK == hr)
                {
                    hr = this->OpenSource(Volume);
                }
                if (Volume)
                {
                    Volume->Release();
                }
            }
            if (S_OK == hr && OpenCallback)
            {
                std::uint64_t Files = 1;
                hr = OpenCallback->SetCompleted(&Files, nullptr);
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
            if (this->m_Target.lpStart)
            {
                ::DeltaFree(this->m_Target.lpStart);
                this->m_Target = {};
            }
            if (this->m_Decompressor)
            {
                ::CloseDecompressor(this->m_Decompressor);
                this->m_Decompressor = nullptr;
            }
            this->m_PhysicalSize = 0;
            this->m_Size = 0;
            this->m_PackSize = 0;
            this->m_Path.clear();
            this->m_Format = nullptr;
            this->m_Method = nullptr;
            this->m_Error = nullptr;
            this->m_Signature = 0;
            this->m_ModifiedTime = {};
            this->m_Blocks.clear();
            this->m_CachedEnd = 0;
            this->m_BlockData.clear();
            if (this->m_SourceStream)
            {
                this->m_SourceStream->Release();
                this->m_SourceStream = nullptr;
            }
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

            *NumItems = 1;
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
            if (!Value)
            {
                return E_INVALIDARG;
            }

            ::PropVariantClear(Value);
            if (Index)
            {
                return E_INVALIDARG;
            }

            switch (PropId)
            {
            case SevenZipArchivePath:
            {
                Value->bstrVal = ::SysAllocStringLen(
                    this->m_Path.data(),
                    static_cast<UINT>(this->m_Path.size()));
                if (!Value->bstrVal)
                {
                    return E_OUTOFMEMORY;
                }
                Value->vt = VT_BSTR;
                break;
            }
            case SevenZipArchiveIsDirectory:
            {
                Value->boolVal = VARIANT_FALSE;
                Value->vt = VT_BOOL;
                break;
            }
            case SevenZipArchiveSize:
            {
                Value->uhVal.QuadPart = this->m_Size;
                Value->vt = VT_UI8;
                break;
            }
            case SevenZipArchivePackSize:
            {
                Value->uhVal.QuadPart = this->m_PackSize;
                Value->vt = VT_UI8;
                break;
            }
            case SevenZipArchiveModifiedTime:
            {
                if (this->m_ModifiedTime.dwLowDateTime ||
                    this->m_ModifiedTime.dwHighDateTime)
                {
                    Value->filetime = this->m_ModifiedTime;
                    Value->vt = VT_FILETIME;
                }
                break;
            }
            case SevenZipArchiveMethod:
            {
                Value->bstrVal = ::SysAllocString(this->m_Method);
                if (!Value->bstrVal)
                {
                    return E_OUTOFMEMORY;
                }
                Value->vt = VT_BSTR;
                break;
            }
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

            const bool AllFilesMode = (static_cast<UINT32>(-1) == NumItems);
            if (!AllFilesMode &&
                NumItems &&
                (1 != NumItems ||
                    !Indices ||
                    *Indices))
            {
                return E_INVALIDARG;
            }

            std::uint64_t TotalSize = NumItems ? this->m_Size : 0;
            HRESULT hr = ExtractCallback->SetTotal(TotalSize);
            if (S_OK != hr)
            {
                return hr;
            }

            std::uint64_t Completed = 0;
            hr = ExtractCallback->SetCompleted(&Completed);
            if (S_OK != hr || !NumItems)
            {
                return hr;
            }

            const std::int32_t AskMode = TestMode
                ? SevenZipExtractAskModeTest
                : SevenZipExtractAskModeExtract;
            ISequentialOutStream* OutputStream = nullptr;
            hr = ExtractCallback->GetStream(0, &OutputStream, AskMode);
            if (S_OK == hr && !OutputStream && !TestMode)
            {
                return ExtractCallback->SetCompleted(&TotalSize);
            }

            std::int32_t OperationResult =
                SevenZipExtractOperationResultSuccess;
            if (S_OK == hr)
            {
                hr = ExtractCallback->PrepareOperation(AskMode);
            }
            if (S_OK == hr)
            {
                hr = this->ExtractItemData(
                    TestMode ? nullptr : OutputStream,
                    ExtractCallback,
                    &OperationResult);
            }
            if (OutputStream)
            {
                OutputStream->Release();
            }
            if (S_OK != hr)
            {
                return hr;
            }

            hr = ExtractCallback->SetOperationResult(OperationResult);
            if (S_OK != hr)
            {
                return hr;
            }

            return ExtractCallback->SetCompleted(&TotalSize);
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
            {
                Value->uhVal.QuadPart = this->m_PhysicalSize;
                Value->vt = VT_UI8;
                break;
            }
            case SevenZipArchiveNumberOfBlocks:
            {
                if (this->m_Decompressor)
                {
                    Value->uhVal.QuadPart = this->m_Blocks.size();
                    Value->vt = VT_UI8;
                }
                break;
            }
            case SevenZipArchiveMethod:
            case SevenZipArchiveCharacteristics:
            case SevenZipArchiveError:
            {
                LPCWSTR Text = this->m_Method;
                if (SevenZipArchiveCharacteristics == PropId)
                {
                    Text = this->m_Format;
                }
                else if (SevenZipArchiveError == PropId)
                {
                    Text = this->m_Error;
                }
                if (Text)
                {
                    Value->bstrVal = ::SysAllocString(Text);
                    if (!Value->bstrVal)
                    {
                        return E_OUTOFMEMORY;
                    }
                    Value->vt = VT_BSTR;
                }
                break;
            }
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

            *NumProps = static_cast<UINT32>(g_PropertyItemsCount);
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE GetPropertyInfo(
            _In_ UINT32 Index,
            _Out_ BSTR* Name,
            _Out_ PROPID* PropId,
            _Out_ VARTYPE* VarType)
        {
            if (!(Index < g_PropertyItemsCount))
            {
                return E_INVALIDARG;
            }
            if (!Name || !PropId || !VarType)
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

            *NumProps = static_cast<UINT32>(g_ArchivePropertyItemsCount);
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE GetArchivePropertyInfo(
            _In_ UINT32 Index,
            _Out_ BSTR* Name,
            _Out_ PROPID* PropId,
            _Out_ VARTYPE* VarType)
        {
            if (!(Index < g_ArchivePropertyItemsCount))
            {
                return E_INVALIDARG;
            }
            if (!Name || !PropId || !VarType)
            {
                return E_INVALIDARG;
            }

            *Name = nullptr;
            *PropId = g_ArchivePropertyItems[Index].Property;
            *VarType = g_ArchivePropertyItems[Index].Type;
            return S_OK;
        }
    };

    IInArchive* CreateSxS()
    {
        return new SxS();
    }
}
