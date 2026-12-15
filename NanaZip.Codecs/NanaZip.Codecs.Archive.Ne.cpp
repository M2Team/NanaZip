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

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>
#include <winver.h>

namespace
{
    const std::uint32_t g_BufferSize = 1U << 16;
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
        std::wstring Text;
        std::uint64_t Size = 0;
        std::uint64_t Offset = 0;
        std::uint64_t VirtualSize = 0;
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
        LPCWSTR m_Characteristics = nullptr;
        std::vector<NeItem> m_Items;
        std::mutex m_Lock;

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

            std::lock_guard<std::mutex> Guard(this->m_Lock);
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
                Item.Offset = this->ReadUInt16(Entry);
                std::uint16_t Flags = this->ReadUInt16(Entry + 2);
                if (!Item.Offset)
                {
                    // A segment without a sector has no file data or fixups.
                    if (Flags & g_HasRelocations)
                    {
                        return S_FALSE;
                    }
                    continue;
                }
                Item.Offset <<= Shift;
                Item.Size = this->ReadUInt16(Entry + 1);
                if (!Item.Size)
                {
                    Item.Size = g_FullSegmentSize;
                }
                if (Item.Offset > this->m_PhysicalSize ||
                    Item.Size > this->m_PhysicalSize - Item.Offset)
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
                    std::uint64_t End = Item.Offset + Item.Size;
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
                    Item.Offset = this->ReadUInt16(Current);
                    Item.Offset <<= Shift;
                    Item.Size = this->ReadUInt16(Current + 2);
                    Item.Size <<= Shift;
                    if (Name.empty() ||
                        Item.Offset > this->m_PhysicalSize ||
                        Item.Size > this->m_PhysicalSize - Item.Offset)
                    {
                        return S_FALSE;
                    }
                    Item.Path = L".rsrc\\" + Folder + L"\\" + Name;
                    Item.VirtualSize = Item.Size;
                    // Only the standard RT_VERSION ordinal and ID identify
                    // the file version. Preserve unrecognized resources.
                    if (!VersionSeen &&
                        (g_IntegerId | 16) == Type &&
                        (g_IntegerId | VS_VERSION_INFO) == Id &&
                        Item.Size)
                    {
                        VersionSeen = true;
                        std::size_t Size = static_cast<std::size_t>(
                            (std::min<std::uint64_t>)(Item.Size, UINT16_MAX));
                        std::string Data(Size, '\0');
                        hr = this->ReadFileStream(
                            Item.Offset,
                            Data.data(),
                            Data.size());
                        if (S_OK != hr)
                        {
                            return hr;
                        }
                        Item.Text = Utilities::FormatWin16Version(Data);
                        if (!Item.Text.empty())
                        {
                            Item.Path = L".rsrc\\version.txt";
                            Item.Offset = 0;
                            Item.VirtualSize = 0;
                            Item.Size = Item.Text.size() * sizeof(wchar_t);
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
            this->m_Characteristics = L"NE";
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

        HRESULT ExtractItemData(
            NeItem const& Item,
            _In_opt_ ISequentialOutStream* OutputStream,
            _In_ IArchiveExtractCallback* ExtractCallback,
            std::vector<std::uint8_t>& Buffer,
            _In_ std::uint64_t Completed,
            _Out_ PINT32 OutOperationResult)
        {
            *OutOperationResult = SevenZipExtractOperationResultSuccess;
            std::uint64_t Position = 0;
            while (Position < Item.Size)
            {
                std::uint32_t Size = static_cast<std::uint32_t>(
                    (std::min)(Item.Size - Position, Buffer.size()));
                HRESULT hr = S_OK;
                if (Item.Text.empty())
                {
                    hr = this->ReadFileStream(
                        Item.Offset + Position,
                        Buffer.data(),
                        Size);
                }
                else
                {
                    std::memcpy(
                        Buffer.data(),
                        reinterpret_cast<const BYTE*>(Item.Text.data()) +
                            Position,
                        Size);
                }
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
                if (Position < Item.Size)
                {
                    std::uint64_t Progress = Completed + (std::min)(
                        Position,
                        UINT64_MAX - Completed);
                    hr = ExtractCallback->SetCompleted(&Progress);
                    if (S_OK != hr)
                    {
                        return hr;
                    }
                }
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
            this->m_Characteristics = nullptr;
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
                Value->uhVal.QuadPart = Item.Size;
                Value->vt = VT_UI8;
                break;
            }
            case SevenZipArchiveOffset:
            {
                if (Item.Offset)
                {
                    Value->uhVal.QuadPart = Item.Offset;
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
                NeItem const& Item = this->m_Items[ActualIndex];
                TotalSize += (std::min)(Item.Size, UINT64_MAX - TotalSize);
            }

            HRESULT hr = ExtractCallback->SetTotal(TotalSize);
            if (S_OK != hr)
            {
                return hr;
            }

            const std::int32_t AskMode = TestMode
                ? SevenZipExtractAskModeTest
                : SevenZipExtractAskModeExtract;

            std::vector<std::uint8_t> Buffer(g_BufferSize);
            std::uint64_t Completed = 0;
            for (std::uint32_t Index = 0; Index < NumItems; ++Index)
            {
                std::uint32_t ActualIndex =
                    AllFilesMode ? Index : Indices[Index];
                NeItem const& Item = this->m_Items[ActualIndex];

                hr = ExtractCallback->SetCompleted(&Completed);
                if (S_OK != hr)
                {
                    return hr;
                }

                ISequentialOutStream* OutputStream = nullptr;
                hr = ExtractCallback->GetStream(
                    ActualIndex,
                    &OutputStream,
                    AskMode);
                std::uint64_t Start = Completed;
                Completed += (std::min)(Item.Size, UINT64_MAX - Completed);
                if (S_OK == hr && !OutputStream && !TestMode)
                {
                    continue;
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
                        Item,
                        TestMode ? nullptr : OutputStream,
                        ExtractCallback,
                        Buffer,
                        Start,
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
            }

            return ExtractCallback->SetCompleted(&Completed);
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
                Value->bstrVal = ::SysAllocString(this->m_Characteristics);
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
