/*
 * PROJECT:    NanaZip
 * FILE:       NanaZip.Codecs.Archive.Ne.cpp
 * PURPOSE:    Implementation for New Executable readonly support
 *
 * LICENSE:    The MIT License
 *
 * MAINTAINER: MouriNaruto (Kenji.Mouri@outlook.com)
 */

#include "NanaZip.Codecs.h"

#include "NanaZip.Codecs.SevenZipWrapper.h"

#include <Mile.Mobility.Utilities.FixedInteger.h>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>
#include <winver.h>

namespace
{
    const std::uint32_t g_BufferSize = 1U << 16;
    const BYTE g_Utf16Bom[] = { 0xFF, 0xFE };
    const std::uint16_t g_IntegerId = 0x8000;
    const std::uint16_t g_DataSegment = 1;
    const std::uint16_t g_IteratedSegment = 8;
    const std::uint16_t g_HasRelocations = 0x0100;
    const std::uint32_t g_RelocationSize = 8;
    const std::uint32_t g_FullSegmentSize = 0x10000;

    // Standard Win16 resource type ordinals.
    const LPCWSTR g_ResourceTypes[] =
    {
        nullptr,
        L"CURSOR",
        L"BITMAP",
        L"ICON",
        L"MENU",
        L"DIALOG",
        L"STRING",
        L"FONTDIR",
        L"FONT",
        L"ACCELERATOR",
        L"RCDATA",
        L"MESSAGETABLE",
        L"GROUP_CURSOR",
        nullptr,
        L"GROUP_ICON",
        L"NAMETABLE",
        L"VERSION",
    };

    struct PropertyItem
    {
        PROPID Property;
        VARTYPE Type;
    };

    const PropertyItem g_ArchivePropertyItems[] =
    {
        { SevenZipArchivePhysicalSize, VT_UI8 },
        { SevenZipArchiveCharacteristics, VT_BSTR },
    };

    const std::size_t g_ArchivePropertyItemsCount =
        sizeof(g_ArchivePropertyItems) / sizeof(*g_ArchivePropertyItems);

    const PropertyItem g_PropertyItems[] =
    {
        { SevenZipArchivePath, VT_BSTR },
        { SevenZipArchiveIsDirectory, VT_BOOL },
        { SevenZipArchiveSize, VT_UI8 },
        { SevenZipArchiveOffset, VT_UI8 },
        { SevenZipArchivePackSize, VT_UI8 },
        { SevenZipArchiveVirtualSize, VT_UI8 },
    };

    const std::size_t g_PropertyItemsCount =
        sizeof(g_PropertyItems) / sizeof(*g_PropertyItems);

    struct NeItem
    {
        std::wstring Path;
        NANAZIP_CODECS_ARCHIVE_BLOCK_RANGE Block = {};
        std::uint64_t VirtualSize = 0;
        bool IsVersion = false;
    };
}

namespace NanaZip::Codecs::Archive
{
    struct Ne : public Mile::ComObject<Ne, IInArchive>
    {
    private:

        IInStream* m_FileStream = nullptr;
        bool m_IsInitialized = false;
        std::uint64_t m_PhysicalSize = 0;
        std::wstring m_Version;
        std::vector<NeItem> m_Items;

    private:

        std::uint8_t ReadUInt8(
            _In_ const void* BaseAddress)
        {
            return ::MoMileFixedIntegerRead8(BaseAddress);
        }

        std::uint16_t ReadUInt16(
            _In_ const void* BaseAddress)
        {
            return ::MoMileFixedIntegerReadLittleEndian16(BaseAddress);
        }

        std::uint32_t ReadUInt32(
            _In_ const void* BaseAddress)
        {
            return ::MoMileFixedIntegerReadLittleEndian32(BaseAddress);
        }

        HRESULT ReadFileStream(
            _In_ std::uint64_t Offset,
            _Out_ PVOID Buffer,
            _In_ std::size_t BytesToRead)
        {
            if (Offset > this->m_PhysicalSize ||
                BytesToRead > this->m_PhysicalSize - Offset)
            {
                return S_FALSE;
            }

            HRESULT hr = this->m_FileStream->Seek(
                static_cast<INT64>(Offset),
                STREAM_SEEK_SET,
                nullptr);
            if (S_OK != hr)
            {
                return hr;
            }

            std::size_t TotalBytesRead = 0;
            hr = ::NanaZipCodecsReadInputStream(
                this->m_FileStream,
                Buffer,
                BytesToRead,
                &TotalBytesRead);
            if (S_OK != hr)
            {
                return hr;
            }
            return TotalBytesRead == BytesToRead ? S_OK : S_FALSE;
        }

        HRESULT ReadSegments(
            IMAGE_OS2_HEADER const& Header,
            _In_ std::uint64_t Base)
        {
            std::uint32_t Count = this->ReadUInt16(&Header.ne_cseg);
            if (!Count)
            {
                return S_OK;
            }
            std::uint32_t Shift = this->ReadUInt16(&Header.ne_align);
            if (!Shift)
            {
                Shift = 9;
            }
            std::uint32_t Table = this->ReadUInt16(&Header.ne_segtab);
            if (Table < sizeof(Header) || Shift > 31)
            {
                return S_FALSE;
            }
            // Each segment has four words: sector, length, flags and minimum
            // allocation. Zero length denotes a full 64 KiB segment.
            std::vector<std::uint16_t> Words(Count * 4);
            HRESULT hr = this->ReadFileStream(
                Base + Table,
                Words.data(),
                Words.size() * sizeof(Words[0]));
            if (S_OK != hr)
            {
                return hr;
            }
            for (std::uint32_t Index = 0; Index < Count; ++Index)
            {
                const std::uint16_t* Entry = Words.data() + Index * 4;
                NeItem Item = {};
                auto& Block = Item.Block;
                Block.Offset = this->ReadUInt16(Entry);
                std::uint16_t Flags = this->ReadUInt16(Entry + 2);
                if (!Block.Offset)
                {
                    // A segment without a sector has no file data or fixups.
                    if (Flags & g_HasRelocations)
                    {
                        return S_FALSE;
                    }
                    continue;
                }
                Block.Offset <<= Shift;
                Block.Size = this->ReadUInt16(Entry + 1);
                if (!Block.Size)
                {
                    Block.Size = g_FullSegmentSize;
                }
                if (Block.Offset > this->m_PhysicalSize ||
                    Block.Size > this->m_PhysicalSize - Block.Offset)
                {
                    return S_FALSE;
                }
                Item.VirtualSize = this->ReadUInt16(Entry + 3);
                if (!Item.VirtualSize)
                {
                    Item.VirtualSize = g_FullSegmentSize;
                }
                // The relocation table follows the segment, outside its data.
                if (Flags & g_HasRelocations)
                {
                    std::uint64_t End = Block.Offset + Block.Size;
                    std::uint16_t Records = 0;
                    hr = this->ReadFileStream(End, &Records, sizeof(Records));
                    if (S_OK != hr)
                    {
                        return hr;
                    }
                    std::uint64_t Bytes = sizeof(Records) +
                        this->ReadUInt16(&Records) * g_RelocationSize;
                    if (Bytes > this->m_PhysicalSize - End)
                    {
                        return S_FALSE;
                    }
                }
                // Iterated segments are returned in their encoded form.
                LPCWSTR Suffix = L"";
                if (!(Flags & g_IteratedSegment))
                {
                    Suffix = Flags & g_DataSegment ? L".data" : L".text";
                }
                Item.Path = Mile::FormatWideString(
                    L"Segment%u%s",
                    Index + 1,
                    Suffix);
                this->m_Items.push_back(std::move(Item));
            }
            return S_OK;
        }

        std::wstring ResourceName(
            std::vector<std::uint8_t> const& Table,
            _In_ std::uint16_t Id,
            _In_ bool Type)
        {
            if (Id & g_IntegerId)
            {
                Id &= ~g_IntegerId;
                if (Type &&
                    Id < ARRAYSIZE(g_ResourceTypes) &&
                    g_ResourceTypes[Id])
                {
                    return g_ResourceTypes[Id];
                }
                return Mile::FormatWideString(
                    L"%u",
                    static_cast<std::uint32_t>(Id));
            }
            if (Id >= Table.size())
            {
                return {};
            }
            std::size_t Length = this->ReadUInt8(Table.data() + Id);
            if (!Length || Length > Table.size() - Id - 1)
            {
                return {};
            }
            std::wstring Name = Mile::ToWideString(
                CP_ACP,
                std::string(
                    reinterpret_cast<const char*>(Table.data() + Id + 1),
                    Length));
            for (wchar_t& Character : Name)
            {
                if (Character < L' ' || ::wcschr(L"<>:\"/\\|?*", Character))
                {
                    Character = L'_';
                }
            }
            Name.erase(Name.find_last_not_of(L" .") + 1);
            return Name;
        }

        HRESULT ReadResources(
            IMAGE_OS2_HEADER const& Header,
            _In_ std::uint64_t Base)
        {
            std::uint32_t Start = this->ReadUInt16(&Header.ne_rsrctab);
            std::uint32_t End = this->ReadUInt16(&Header.ne_restab);
            if (!Start || Start == End)
            {
                return S_OK;
            }
            if (Start < sizeof(Header) || End < Start + 4)
            {
                return S_FALSE;
            }
            std::vector<std::uint8_t> Table(End - Start);
            HRESULT hr = this->ReadFileStream(
                Base + Start,
                Table.data(),
                Table.size());
            if (S_OK != hr)
            {
                return hr;
            }
            std::uint16_t Shift = this->ReadUInt16(Table.data());
            if (Shift > 31)
            {
                return S_FALSE;
            }
            bool VersionSeen = false;
            const std::uint8_t* Current = Table.data() + sizeof(Shift);
            const std::uint8_t* Limit = Table.data() + Table.size();
            while (Limit - Current >= 2)
            {
                std::uint16_t Type = this->ReadUInt16(Current);
                if (!Type)
                {
                    return S_OK;
                }
                // TYPEINFO is eight bytes followed by twelve-byte NAMEINFOs.
                if (Limit - Current < 8)
                {
                    return S_FALSE;
                }
                std::wstring Folder = this->ResourceName(Table, Type, true);
                std::uint16_t Count = this->ReadUInt16(Current + 2);
                Current += 8;
                if (Folder.empty() || Count > (Limit - Current) / 12)
                {
                    return S_FALSE;
                }
                for (; Count; --Count, Current += 12)
                {
                    std::uint16_t Id = this->ReadUInt16(Current + 6);
                    std::wstring Name = this->ResourceName(Table, Id, false);
                    NeItem Item = {};
                    auto& Block = Item.Block;
                    Block.Offset = this->ReadUInt16(Current);
                    Block.Offset <<= Shift;
                    Block.Size = this->ReadUInt16(Current + 2);
                    Block.Size <<= Shift;
                    if (Name.empty() ||
                        Block.Offset > this->m_PhysicalSize ||
                        Block.Size > this->m_PhysicalSize - Block.Offset)
                    {
                        return S_FALSE;
                    }
                    Item.Path = L".rsrc\\" + Folder + L"\\" + Name;
                    Item.VirtualSize = Block.Size;
                    // Only the standard RT_VERSION ordinal and ID identify
                    // the file version. Preserve unrecognized resources.
                    if (!VersionSeen &&
                        (g_IntegerId | 16) == Type &&
                        (g_IntegerId | VS_VERSION_INFO) == Id &&
                        Block.Size)
                    {
                        VersionSeen = true;
                        std::size_t Size = static_cast<std::size_t>(
                            MO_MIN(Block.Size, UINT16_MAX));
                        std::vector<std::uint8_t> Data(Size);
                        hr = this->ReadFileStream(
                            Block.Offset,
                            Data.data(),
                            Data.size());
                        if (S_OK != hr)
                        {
                            return hr;
                        }
                        this->m_Version = Utilities::FormatWin16Version(Data);
                        if (!this->m_Version.empty())
                        {
                            Item.IsVersion = true;
                            Item.Path = L".rsrc\\version.txt";
                            Item.VirtualSize = 0;
                            Block.Offset = 0;
                            Block.Size = sizeof(g_Utf16Bom) +
                                this->m_Version.size() * sizeof(wchar_t);
                        }
                    }
                    this->m_Items.push_back(std::move(Item));
                }
            }
            return S_FALSE;
        }

        HRESULT OpenImage(_In_opt_ IArchiveOpenCallback* OpenCallback)
        {
            IMAGE_DOS_HEADER Dos = {};
            HRESULT hr = this->ReadFileStream(0, &Dos, sizeof(Dos));
            if (S_OK != hr)
            {
                return hr;
            }
            std::uint64_t Base = this->ReadUInt32(&Dos.e_lfanew);
            if (IMAGE_DOS_SIGNATURE != this->ReadUInt16(&Dos.e_magic) ||
                Base < sizeof(Dos))
            {
                return S_FALSE;
            }
            IMAGE_OS2_HEADER Header = {};
            hr = this->ReadFileStream(Base, &Header, sizeof(Header));
            if (S_OK != hr)
            {
                return hr;
            }
            if (IMAGE_OS2_SIGNATURE != this->ReadUInt16(&Header.ne_magic))
            {
                return S_FALSE;
            }
            // OS/2 has a different resource table. Do not read it as Win16.
            if (1 == this->ReadUInt8(&Header.ne_exetyp))
            {
                return S_FALSE;
            }
            hr = this->ReadSegments(Header, Base);
            if (S_OK == hr)
            {
                hr = this->ReadResources(Header, Base);
            }
            if (S_OK != hr || this->m_Items.empty())
            {
                return S_OK == hr ? S_FALSE : hr;
            }
            if (OpenCallback)
            {
                std::uint64_t Files = this->m_Items.size();
                return OpenCallback->SetCompleted(&Files, nullptr);
            }
            return S_OK;
        }

    public:

        Ne()
        {
        }

        virtual ~Ne()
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
            if (!BundleSize || BundleSize > INT64_MAX)
            {
                return S_FALSE;
            }

            this->m_FileStream = Stream;
            this->m_FileStream->AddRef();
            this->m_PhysicalSize = BundleSize;
            hr = this->OpenImage(OpenCallback);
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
            this->m_PhysicalSize = 0;
            this->m_Version.clear();
            this->m_Items.clear();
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
            if (!Value)
            {
                return E_INVALIDARG;
            }

            ::PropVariantClear(Value);
            if (!(Index < this->m_Items.size()))
            {
                return E_INVALIDARG;
            }

            NeItem const& Item = this->m_Items[Index];
            switch (PropId)
            {
            case SevenZipArchivePath:
            {
                Value->bstrVal = ::SysAllocStringLen(
                    Item.Path.data(),
                    static_cast<UINT>(Item.Path.size()));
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
            case SevenZipArchivePackSize:
            {
                Value->uhVal.QuadPart = Item.Block.Size;
                Value->vt = VT_UI8;
                break;
            }
            case SevenZipArchiveOffset:
            {
                if (Item.Block.Offset)
                {
                    Value->uhVal.QuadPart = Item.Block.Offset;
                    Value->vt = VT_UI8;
                }
                break;
            }
            case SevenZipArchiveVirtualSize:
            {
                if (Item.VirtualSize)
                {
                    Value->uhVal.QuadPart = Item.VirtualSize;
                    Value->vt = VT_UI8;
                }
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
            if (AllFilesMode)
            {
                NumItems = static_cast<UINT32>(this->m_Items.size());
            }
            else if (NumItems && !Indices)
            {
                return E_INVALIDARG;
            }

            std::uint64_t TotalSize = 0;
            for (std::uint32_t Index = 0; Index < NumItems; ++Index)
            {
                std::uint32_t ActualIndex =
                    AllFilesMode ? Index : Indices[Index];
                if (!(ActualIndex < this->m_Items.size()))
                {
                    return E_INVALIDARG;
                }
                auto const& Block = this->m_Items[ActualIndex].Block;
                TotalSize += MO_MIN(Block.Size, UINT64_MAX - TotalSize);
            }

            HRESULT hr = ExtractCallback->SetTotal(TotalSize);
            if (S_OK != hr)
            {
                return hr;
            }

            const std::int32_t AskMode = TestMode
                ? SevenZipExtractAskModeTest
                : SevenZipExtractAskModeExtract;

            UINT64 TotalCompleted = 0;
            for (std::uint32_t Index = 0; Index < NumItems; ++Index)
            {
                std::uint32_t ActualIndex =
                    AllFilesMode ? Index : Indices[Index];
                NeItem const& Item = this->m_Items[ActualIndex];
                auto const& Block = Item.Block;

                hr = ExtractCallback->SetCompleted(&TotalCompleted);
                if (S_OK != hr)
                {
                    return hr;
                }

                ISequentialOutStream* OutputStream = nullptr;
                hr = ExtractCallback->GetStream(
                    ActualIndex,
                    &OutputStream,
                    AskMode);
                if (S_OK == hr)
                {
                    if (!OutputStream && !TestMode)
                    {
                        TotalCompleted += MO_MIN(
                            Block.Size,
                            UINT64_MAX - TotalCompleted);
                        continue;
                    }
                    hr = Block.Size > UINT64_MAX - TotalCompleted
                        ? E_INVALIDARG
                        : ExtractCallback->PrepareOperation(AskMode);
                }

                INT32 Result = SevenZipExtractOperationResultSuccess;
                if (S_OK == hr && !Item.IsVersion)
                {
                    UINT64 NumberOfBytesWritten = 0;
                    hr = ::NanaZipCodecsExtractArchiveFileItem(
                        this->m_FileStream,
                        &Block,
                        1,
                        TestMode ? nullptr : OutputStream,
                        ExtractCallback,
                        TotalCompleted,
                        &NumberOfBytesWritten,
                        &Result);
                    TotalCompleted += NumberOfBytesWritten;
                    if (S_FALSE == hr &&
                        SevenZipExtractOperationResultUnavailable == Result)
                    {
                        Result = SevenZipExtractOperationResultDataError;
                        hr = S_OK;
                    }
                }
                else if (S_OK == hr)
                {
                    const BYTE* Data = g_Utf16Bom;
                    std::size_t Available = sizeof(g_Utf16Bom);
                    std::uint64_t Remaining = Block.Size;
                    while (S_OK == hr && Remaining)
                    {
                        if (!Available)
                        {
                            Data = reinterpret_cast<const BYTE*>(
                                this->m_Version.data());
                            Available =
                                this->m_Version.size() * sizeof(wchar_t);
                        }
                        UINT32 Size = static_cast<UINT32>(
                            MO_MIN(Available, g_BufferSize));
                        UINT32 Processed = Size;
                        if (!TestMode)
                        {
                            hr = OutputStream->Write(Data, Size, &Processed);
                            if (S_OK != hr || !Processed)
                            {
                                hr = S_OK == hr ? E_FAIL : hr;
                                break;
                            }
                        }
                        Data += Processed;
                        Available -= Processed;
                        Remaining -= Processed;
                        TotalCompleted += Processed;
                        hr = ExtractCallback->SetCompleted(&TotalCompleted);
                    }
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
            {
                Value->uhVal.QuadPart = this->m_PhysicalSize;
                Value->vt = VT_UI8;
                break;
            }
            case SevenZipArchiveCharacteristics:
            {
                Value->bstrVal = ::SysAllocString(L"NE");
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

    IInArchive* CreateNe()
    {
        return new Ne();
    }
}
