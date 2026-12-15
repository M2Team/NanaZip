/*
 * PROJECT:    NanaZip
 * FILE:       NanaZip.Codecs.Archive.Le.cpp
 * PURPOSE:    Implementation for Linear Executable readonly support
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
    const std::uint32_t g_ReadableObject = 1;
    const std::uint32_t g_WritableObject = 2;
    const std::uint32_t g_ExecutableObject = 4;
    const std::uint32_t g_ResourceObject = 8;
    const std::uint8_t g_ZeroPage = 3;
    const std::uint32_t g_PageEntrySize = 4;

    // W3 and W4 have 16-byte headers at the DOS new-header offset.
    const std::size_t g_LibraryHeaderSize = 16;
    const std::size_t g_DirectoryEntrySize = 16;
    const std::size_t g_NameSize = 8;
    const std::uint32_t g_ChunkSize = 8192;
    const std::uint32_t g_SingleMemberHeaderSize = 0x400;
    const std::uint16_t g_Windows31 = 0x030A;
    const std::uint16_t g_Windows98 = 0x040A;
    const std::uint32_t g_SectorMarker = 4415;

    struct VxDBits
    {
        const std::uint8_t* Data;
        std::uint32_t Position;
        std::uint32_t Size;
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
        { SevenZipArchivePackSize, VT_UI8 },
        { SevenZipArchiveMethod, VT_BSTR },
        { SevenZipArchiveVirtualAddress, VT_UI8 },
    };

    const std::size_t g_PropertyItemsCount =
        sizeof(g_PropertyItems) / sizeof(*g_PropertyItems);

    struct LePage
    {
        std::uint64_t Offset = 0;
        std::uint64_t End = 0;
    };

    struct LeItem
    {
        std::wstring Path;
        std::uint64_t Size = 0;
        std::uint64_t VirtualAddress = 0;
        std::vector<LePage> Pages;
        std::uint64_t Offset = 0;
        std::vector<std::uint8_t> Prefix;
    };
}

namespace NanaZip::Codecs::Archive
{
    struct Le : public Mile::ComObject<Le, IInArchive>
    {
    private:

        IInStream* m_FileStream = nullptr;
        bool m_IsInitialized = false;
        std::uint64_t m_PhysicalSize = 0;
        std::uint64_t m_HeaderOffset = 0;
        bool m_IsLibrary = false;
        std::uint64_t m_LibrarySize = 0;
        std::vector<std::uint32_t> m_Chunks;
        std::uint32_t m_CachedIndex = UINT32_MAX;
        std::uint32_t m_CachedSize = 0;
        std::uint8_t m_Chunk[g_ChunkSize];
        std::vector<LeItem> m_Items;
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

        HRESULT CheckFixups(IMAGE_VXD_HEADER const& Header)
        {
            std::uint64_t Size = this->ReadUInt32(&Header.e32_fixupsize);
            std::uint64_t Table = this->ReadUInt32(&Header.e32_fpagetab);
            std::uint64_t Records = this->ReadUInt32(&Header.e32_frectab);
            if (!Size)
            {
                return Table || Records ? S_FALSE : S_OK;
            }
            // Each page has a starting offset into the variable-length
            // records. The final entry ends them, before any import data.
            std::uint64_t Count = this->ReadUInt32(&Header.e32_mpages) + 1ULL;
            std::uint64_t Bytes = Count * sizeof(std::uint32_t);
            std::uint64_t End = Table + Size;
            std::uint64_t Base = this->m_HeaderOffset;
            std::uint64_t Map = this->ReadUInt32(&Header.e32_objmap);
            if (Table < offsetof(IMAGE_VXD_HEADER, e32_res3) ||
                Table < Map + (Count - 1) * g_PageEntrySize ||
                Table + Bytes > Records ||
                Records > End ||
                Base + End > this->m_PhysicalSize)
            {
                return S_FALSE;
            }
            std::uint64_t Modules = this->ReadUInt32(&Header.e32_impmod);
            std::uint64_t Names = this->ReadUInt32(&Header.e32_impproc);
            std::uint64_t Checksums = this->ReadUInt32(&Header.e32_pagesum);
            if (Modules)
            {
                End = (std::min)(End, Modules);
            }
            if (Names)
            {
                End = (std::min)(End, Names);
            }
            if (Checksums)
            {
                End = (std::min)(End, Checksums);
            }
            std::uint32_t Offsets[1024];
            std::uint32_t Length = 0;
            for (std::uint64_t Index = 0; Index < Count;)
            {
                std::size_t Batch = static_cast<std::size_t>(
                    (std::min<std::uint64_t>)(
                        Count - Index,
                        ARRAYSIZE(Offsets)));
                HRESULT hr = this->ReadFileStream(
                    Base + Table + Index * sizeof(std::uint32_t),
                    Offsets,
                    Batch * sizeof(std::uint32_t));
                if (S_OK != hr)
                {
                    return hr;
                }
                for (std::size_t I = 0; I < Batch; ++I, ++Index)
                {
                    std::uint32_t Offset = this->ReadUInt32(Offsets + I);
                    if ((!Index && Offset) ||
                        Offset < Length ||
                        Records + Offset > End)
                    {
                        return S_FALSE;
                    }
                    Length = Offset;
                }
            }
            return S_OK;
        }

        HRESULT ReadVersion(IMAGE_VXD_HEADER const& Header)
        {
            // Older LE headers end before the Windows resource fields.
            if (this->ReadUInt32(&Header.e32_objtab) < sizeof(Header))
            {
                return S_OK;
            }
            std::uint64_t Offset = this->ReadUInt32(&Header.e32_winresoff);
            std::uint64_t Size = this->ReadUInt32(&Header.e32_winreslen);
            if (!Offset ||
                Offset > this->m_PhysicalSize ||
                Size > this->m_PhysicalSize - Offset)
            {
                return S_OK;
            }
            // A Win16 .RES record with ordinal type and name starts with
            // FF/type, FF/name, flags and a DWORD payload length.
            std::uint8_t Entry[12];
            if (Size < sizeof(Entry))
            {
                return S_OK;
            }
            HRESULT hr = this->ReadFileStream(Offset, Entry, sizeof(Entry));
            if (S_OK != hr)
            {
                return hr;
            }
            std::uint32_t Length = this->ReadUInt32(Entry + 8);
            if (0xFF != this->ReadUInt8(Entry) ||
                16 != this->ReadUInt16(Entry + 1) ||
                0xFF != this->ReadUInt8(Entry + 3) ||
                VS_VERSION_INFO != this->ReadUInt16(Entry + 4) ||
                !Length ||
                Length > Size - sizeof(Entry))
            {
                return S_OK;
            }
            std::string Data((std::min<std::uint32_t>)(Length, UINT16_MAX), 0);
            hr = this->ReadFileStream(
                Offset + sizeof(Entry),
                Data.data(),
                Data.size());
            if (S_OK != hr)
            {
                return hr;
            }
            std::wstring Text = Utilities::FormatWin16Version(Data);
            if (!Text.empty())
            {
                LeItem Item = {};
                Item.Path = L".rsrc\\version.txt";
                Item.Prefix.resize(Text.size() * sizeof(wchar_t));
                Item.Size = Item.Prefix.size();
                std::memcpy(
                    Item.Prefix.data(),
                    Text.data(),
                    Item.Prefix.size());
                this->m_Items.push_back(std::move(Item));
            }
            return S_OK;
        }

        HRESULT OpenObjects(
            _In_ const std::uint8_t* Prefix,
            _In_opt_ IArchiveOpenCallback* OpenCallback)
        {
            std::uint64_t Base = this->m_HeaderOffset;
            IMAGE_VXD_HEADER Header = {};
            std::memcpy(&Header, Prefix, g_LibraryHeaderSize);
            HRESULT hr = this->ReadFileStream(
                Base + g_LibraryHeaderSize,
                reinterpret_cast<PBYTE>(&Header) + g_LibraryHeaderSize,
                sizeof(Header) - g_LibraryHeaderSize);
            if (S_OK != hr)
            {
                return hr;
            }
            if (this->ReadUInt8(&Header.e32_border) ||
                this->ReadUInt8(&Header.e32_worder) ||
                this->ReadUInt32(&Header.e32_level))
            {
                return S_FALSE;
            }
            std::uint32_t Count = this->ReadUInt32(&Header.e32_objcnt);
            std::uint32_t PageCount = this->ReadUInt32(&Header.e32_mpages);
            std::uint64_t Objects = Base + this->ReadUInt32(&Header.e32_objtab);
            std::uint64_t Map = Base + this->ReadUInt32(&Header.e32_objmap);
            std::uint64_t Data = this->ReadUInt32(&Header.e32_datapage);
            std::uint32_t PageSize = this->ReadUInt32(&Header.e32_pagesize);
            std::uint32_t LastSize = this->ReadUInt32(&Header.e32_lastpagesize);
            // An LE object descriptor is six little-endian DWORDs.
            std::uint32_t Object[6];
            if (!Count ||
                Count > UINT16_MAX ||
                Objects < Base + offsetof(IMAGE_VXD_HEADER, e32_res3) ||
                Objects + Count * sizeof(Object) > this->m_PhysicalSize ||
                !PageSize ||
                LastSize > PageSize ||
                !PageCount ||
                !Data ||
                Map < Objects + Count * sizeof(Object) ||
                Map > this->m_PhysicalSize ||
                PageCount > (this->m_PhysicalSize - Map) / g_PageEntrySize)
            {
                return S_FALSE;
            }
            if (!LastSize)
            {
                LastSize = PageSize;
            }
            for (std::uint32_t Index = 0; Index < Count; ++Index)
            {
                hr = this->ReadFileStream(Objects, Object, sizeof(Object));
                if (S_OK != hr)
                {
                    return hr;
                }
                Objects += sizeof(Object);
                LeItem Item = {};
                std::uint32_t Pages = this->ReadUInt32(Object + 4);
                if (!Pages)
                {
                    continue;
                }
                std::uint64_t VirtualSize = this->ReadUInt32(Object);
                Item.VirtualAddress = this->ReadUInt32(Object + 1);
                std::uint32_t Flags = this->ReadUInt32(Object + 2);
                std::uint32_t First = this->ReadUInt32(Object + 3);
                if (!First ||
                    First > PageCount ||
                    Pages > PageCount - (First - 1) ||
                    (Pages - 1ULL) * PageSize >= VirtualSize)
                {
                    return S_FALSE;
                }
                // The page number is a big-endian 24-bit value. The fourth
                // byte is the page kind, not part of the page number.
                std::uint8_t Entries[4096];
                std::uint64_t Position = 0;
                for (std::uint32_t Page = 0; Page < Pages;)
                {
                    std::uint32_t Batch = (std::min<std::uint32_t>)(
                        Pages - Page,
                        sizeof(Entries) / g_PageEntrySize);
                    hr = this->ReadFileStream(
                        Map + (First - 1ULL + Page) * g_PageEntrySize,
                        Entries,
                        Batch * g_PageEntrySize);
                    if (S_OK != hr)
                    {
                        return hr;
                    }
                    for (std::uint32_t I = 0; I < Batch; ++I)
                    {
                        const std::uint8_t* Entry =
                            Entries + I * g_PageEntrySize;
                        std::uint32_t Number =
                            (this->ReadUInt8(Entry) << 16) |
                            (this->ReadUInt8(Entry + 1) << 8) |
                            this->ReadUInt8(Entry + 2);
                        std::uint8_t Kind = this->ReadUInt8(Entry + 3);
                        // Virtual pages advance the object position, but
                        // contribute no bytes to the extracted segment.
                        if (g_ZeroPage == Kind)
                        {
                            Position += PageSize;
                            continue;
                        }
                        if (Kind || !Number || Number > PageCount)
                        {
                            return S_FALSE;
                        }
                        LePage Stored = {};
                        Stored.Offset = Data + (Number - 1ULL) * PageSize;
                        std::uint64_t Bytes = (std::min<std::uint64_t>)(
                            VirtualSize - Position,
                            Number == PageCount ? LastSize : PageSize);
                        if (Stored.Offset > this->m_PhysicalSize ||
                            Bytes > this->m_PhysicalSize - Stored.Offset)
                        {
                            return S_FALSE;
                        }
                        Item.Size += Bytes;
                        Stored.End = Item.Size;
                        Item.Pages.push_back(Stored);
                        Position += PageSize;
                    }
                    Page += Batch;
                }
                if (Item.Pages.empty())
                {
                    continue;
                }
                LPCWSTR Suffix = L"";
                if (!(Flags & g_ResourceObject))
                {
                    if (Flags & g_ExecutableObject)
                    {
                        Suffix = L".text";
                    }
                    else if (Flags & (g_ReadableObject | g_WritableObject))
                    {
                        Suffix = L".data";
                    }
                }
                Item.Path = Mile::FormatWideString(
                    L"Segment%u%s",
                    Index + 1,
                    Suffix);
                this->m_Items.push_back(std::move(Item));
                if (OpenCallback)
                {
                    std::uint64_t Files = this->m_Items.size();
                    hr = OpenCallback->SetCompleted(&Files, nullptr);
                    if (S_OK != hr)
                    {
                        return hr;
                    }
                }
            }
            hr = this->CheckFixups(Header);
            if (S_OK != hr)
            {
                return hr;
            }
            std::size_t ObjectsCount = this->m_Items.size();
            hr = this->ReadVersion(Header);
            if (S_OK != hr || this->m_Items.empty())
            {
                return S_OK == hr ? S_FALSE : hr;
            }
            if (OpenCallback && this->m_Items.size() > ObjectsCount)
            {
                std::uint64_t Files = this->m_Items.size();
                return OpenCallback->SetCompleted(&Files, nullptr);
            }
            return S_OK;
        }

        bool ReadBits(
            VxDBits& Bits,
            _In_ std::uint32_t Count,
            std::uint32_t& Value)
        {
            if (Count > Bits.Size - Bits.Position)
            {
                return false;
            }
            // The input buffer has four bytes of lookahead padding.
            Value = this->ReadUInt32(Bits.Data + Bits.Position / 8);
            Value = (Value >> (Bits.Position % 8)) & ((1U << Count) - 1);
            Bits.Position += Count;
            return true;
        }

        // W4 DoubleSpace chunks use a little-endian stream of literals,
        // back-references, sector markers and an optional final short block.
        bool DecodeChunk(
            _In_ const std::uint8_t* Data,
            _In_ std::uint32_t Size)
        {
            VxDBits Bits = {};
            Bits.Data = Data;
            Bits.Size = Size * 8;
            this->m_CachedSize = 0;
            while (this->m_CachedSize < g_ChunkSize)
            {
                std::uint32_t Tag = 0;
                if (!this->ReadBits(Bits, 2, Tag))
                {
                    return false;
                }
                std::uint32_t Value = 0;
                if (1 == Tag || 2 == Tag)
                {
                    if (!this->ReadBits(Bits, 7, Value))
                    {
                        return false;
                    }
                    this->m_Chunk[this->m_CachedSize++] =
                        static_cast<std::uint8_t>(Value | (1 == Tag ? 128 : 0));
                    continue;
                }
                std::uint32_t Distance = 0;
                if (!Tag)
                {
                    if (!this->ReadBits(Bits, 6, Distance))
                    {
                        return false;
                    }
                    if (!Distance)
                    {
                        return this->m_CachedSize > 0;
                    }
                }
                else
                {
                    if (!this->ReadBits(Bits, 1, Value) ||
                        !this->ReadBits(Bits, Value ? 12 : 8, Distance))
                    {
                        return false;
                    }
                    Distance += Value ? 320 : 64;
                    if (g_SectorMarker == Distance)
                    {
                        continue;
                    }
                }
                if (Distance > this->m_CachedSize)
                {
                    return false;
                }
                std::uint32_t Extra = 0;
                for (;;)
                {
                    if (Extra > 8 || !this->ReadBits(Bits, 1, Value))
                    {
                        return false;
                    }
                    if (Value)
                    {
                        break;
                    }
                    ++Extra;
                }
                if (!this->ReadBits(Bits, Extra, Value))
                {
                    return false;
                }
                std::uint32_t Length = (1U << Extra) + Value + 1;
                if (Length > g_ChunkSize - this->m_CachedSize)
                {
                    return false;
                }
                while (Length--)
                {
                    this->m_Chunk[this->m_CachedSize] =
                        this->m_Chunk[this->m_CachedSize - Distance];
                    ++this->m_CachedSize;
                }
            }
            return true;
        }

        HRESULT LoadChunk(_In_ std::uint32_t Index)
        {
            if (Index == this->m_CachedIndex)
            {
                return S_OK;
            }
            this->m_CachedIndex = UINT32_MAX;
            std::uint32_t Start = this->m_Chunks[Index];
            std::uint32_t Size = this->m_Chunks[Index + 1] - Start;
            if (Size == g_ChunkSize)
            {
                HRESULT hr = this->ReadFileStream(Start, this->m_Chunk, Size);
                if (S_OK != hr)
                {
                    return hr;
                }
                this->m_CachedSize = Size;
            }
            else
            {
                std::vector<std::uint8_t> Data(Size + sizeof(std::uint32_t));
                HRESULT hr = this->ReadFileStream(Start, Data.data(), Size);
                if (S_OK != hr)
                {
                    return hr;
                }
                if (!this->DecodeChunk(Data.data(), Size) ||
                    (this->m_CachedSize != g_ChunkSize &&
                        Index + 2 != this->m_Chunks.size()))
                {
                    return S_FALSE;
                }
            }
            this->m_CachedIndex = Index;
            return S_OK;
        }

        HRESULT ReadLibrary(
            _In_ std::uint64_t Offset,
            _Out_ PBYTE Buffer,
            _In_ std::size_t Size)
        {
            if (this->m_Chunks.empty())
            {
                return this->ReadFileStream(Offset, Buffer, Size);
            }
            if (Offset < this->m_HeaderOffset ||
                Offset > this->m_LibrarySize ||
                Size > this->m_LibrarySize - Offset)
            {
                return S_FALSE;
            }
            Offset -= this->m_HeaderOffset;
            while (Size)
            {
                HRESULT hr = this->LoadChunk(
                    static_cast<std::uint32_t>(Offset / g_ChunkSize));
                if (S_OK != hr)
                {
                    return hr;
                }
                std::size_t Within = Offset % g_ChunkSize;
                if (Within >= this->m_CachedSize)
                {
                    return S_FALSE;
                }
                std::size_t Length = (std::min)(
                    Size,
                    this->m_CachedSize - Within);
                std::memcpy(Buffer, this->m_Chunk + Within, Length);
                Offset += Length;
                Buffer += Length;
                Size -= Length;
            }
            return S_OK;
        }

        HRESULT ReadChunkTable(_In_ const std::uint8_t* Header)
        {
            std::uint32_t Count = this->ReadUInt16(Header + 6);
            if (!Count ||
                g_ChunkSize != this->ReadUInt16(Header + 4) ||
                std::memcmp(Header + 8, "DS", 2) ||
                this->m_PhysicalSize > UINT32_MAX)
            {
                return S_FALSE;
            }
            std::uint64_t Table = this->m_HeaderOffset + g_LibraryHeaderSize;
            std::size_t Size = Count * sizeof(std::uint32_t);
            this->m_Chunks.resize(Count + 1);
            HRESULT hr = this->ReadFileStream(
                Table,
                this->m_Chunks.data(),
                Size);
            if (S_OK != hr)
            {
                return hr;
            }
            this->m_Chunks[Count] = static_cast<std::uint32_t>(
                this->m_PhysicalSize);
            for (std::uint32_t Index = Count; Index; --Index)
            {
                std::uint32_t& Start = this->m_Chunks[Index - 1];
                Start = this->ReadUInt32(&Start);
                if (Start < Table + Size ||
                    Start >= this->m_Chunks[Index] ||
                    this->m_Chunks[Index] - Start > g_ChunkSize)
                {
                    return S_FALSE;
                }
            }
            hr = this->LoadChunk(Count - 1);
            if (S_OK == hr)
            {
                this->m_LibrarySize = this->m_HeaderOffset +
                    (Count - 1ULL) * g_ChunkSize + this->m_CachedSize;
            }
            return hr;
        }

        bool Rebase(
            DWORD& Field,
            _In_ std::uint64_t Start,
            _In_ std::uint64_t End)
        {
            std::uint64_t Offset = this->ReadUInt32(&Field);
            if (!Offset)
            {
                return true;
            }
            if (Offset < Start || Offset > End)
            {
                return false;
            }
            Field = static_cast<DWORD>(
                Offset - Start + sizeof(IMAGE_DOS_HEADER));
            return true;
        }

        HRESULT AddDriver(
            _In_ const std::uint8_t* Entry,
            _In_ std::uint64_t End,
            _In_ std::uint16_t LibraryVersion)
        {
            std::uint64_t Start = this->ReadUInt32(Entry + g_NameSize);
            std::uint32_t HeaderSize = this->ReadUInt32(
                Entry + g_NameSize + sizeof(std::uint32_t));
            if (End <= Start ||
                End > this->m_LibrarySize ||
                HeaderSize > End - Start ||
                HeaderSize < offsetof(IMAGE_VXD_HEADER, e32_res3))
            {
                return S_FALSE;
            }
            IMAGE_VXD_HEADER Header = {};
            std::size_t Bytes = (std::min<std::size_t>)(
                HeaderSize,
                sizeof(Header));
            HRESULT hr = this->ReadLibrary(
                Start,
                reinterpret_cast<PBYTE>(&Header),
                Bytes);
            if (S_OK != hr)
            {
                return hr;
            }
            if (IMAGE_VXD_SIGNATURE != this->ReadUInt16(&Header.e32_magic) ||
                this->ReadUInt8(&Header.e32_border) ||
                this->ReadUInt8(&Header.e32_worder))
            {
                return S_FALSE;
            }

            // Some packed drivers retain offsets from the standalone file.
            // Neither another member nor a data page can contain these names.
            bool HasResourceFields = Bytes == sizeof(Header) &&
                this->ReadUInt32(&Header.e32_objtab) >= sizeof(Header);
            std::uint32_t NameSize = this->ReadUInt32(&Header.e32_cbnrestab);
            if (NameSize &&
                (g_Windows31 == LibraryVersion ||
                    g_Windows98 == LibraryVersion))
            {
                std::uint64_t Names = this->ReadUInt32(&Header.e32_nrestab);
                std::uint64_t Data = this->ReadUInt32(&Header.e32_datapage);
                std::uint32_t Pages = this->ReadUInt32(&Header.e32_mpages);
                std::uint32_t PageSize = this->ReadUInt32(&Header.e32_pagesize);
                std::uint32_t Last = this->ReadUInt32(&Header.e32_lastpagesize);
                if (!Pages ||
                    !PageSize ||
                    Last > PageSize ||
                    Data < Start + HeaderSize ||
                    Data > End)
                {
                    return S_FALSE;
                }
                std::uint64_t Size = (Pages - 1ULL) * PageSize +
                    (Last ? Last : PageSize);
                if (Size > End - Data)
                {
                    return S_FALSE;
                }
                if (Names < Start || (Names >= Data && Names < Data + Size))
                {
                    // The original image began its pages on a sector
                    // boundary. Windows 98 can align the names to a DWORD
                    // and omit the immediately following resources too.
                    if (Names < Size + HeaderSize)
                    {
                        return S_FALSE;
                    }
                    std::uint64_t Padding = (Names - Size) % 512;
                    if (g_Windows98 == LibraryVersion)
                    {
                        if (!HasResourceFields ||
                            (Padding && (Padding > 3 || Names % 4)) ||
                            !this->ReadUInt32(&Header.e32_winreslen) ||
                            this->ReadUInt32(&Header.e32_winresoff) !=
                                Names + NameSize)
                        {
                            return S_FALSE;
                        }
                        Header.e32_winresoff = 0;
                        Header.e32_winreslen = 0;
                    }
                    else if (Padding)
                    {
                        return S_FALSE;
                    }
                    Header.e32_nrestab = 0;
                    Header.e32_cbnrestab = 0;
                    Header.e32_nressum = 0;
                }
            }
            if (!this->Rebase(Header.e32_datapage, Start, End) ||
                !this->Rebase(Header.e32_nrestab, Start, End) ||
                !this->Rebase(Header.e32_debuginfo, Start, End))
            {
                return S_FALSE;
            }
            if (HasResourceFields &&
                !this->Rebase(Header.e32_winresoff, Start, End))
            {
                return S_FALSE;
            }
            LeItem Item = {};
            Item.Path = Mile::ToWideString(
                CP_OEMCP,
                std::string(
                    reinterpret_cast<const char*>(Entry),
                    g_NameSize));
            Item.Path.erase(Item.Path.find_last_not_of(
                L" .\0",
                std::wstring::npos,
                3) + 1);
            if (Item.Path.empty())
            {
                return S_FALSE;
            }
            for (wchar_t& Character : Item.Path)
            {
                if (Character < L' ' || ::wcschr(L"<>:\"/\\|?*", Character))
                {
                    Character = L'_';
                }
            }
            Item.Path += L".vxd";
            Item.Offset = Start;
            // A library member has no original MZ stub. Supply a minimal
            // DOS header and keep all LE-relative fields and payload bytes.
            IMAGE_DOS_HEADER Dos = {};
            Dos.e_magic = IMAGE_DOS_SIGNATURE;
            Dos.e_cblp = sizeof(Dos);
            Dos.e_cp = 1;
            Dos.e_cparhdr = sizeof(Dos) / 16;
            Dos.e_lfarlc = sizeof(Dos);
            Dos.e_lfanew = sizeof(Dos);
            Item.Size = sizeof(Dos) + End - Start;
            Item.Prefix.resize(sizeof(Dos) + Bytes);
            std::memcpy(Item.Prefix.data(), &Dos, sizeof(Dos));
            std::memcpy(Item.Prefix.data() + sizeof(Dos), &Header, Bytes);
            this->m_Items.push_back(std::move(Item));
            return S_OK;
        }

        HRESULT OpenLibrary(
            _In_ const std::uint8_t* Header,
            _In_opt_ IArchiveOpenCallback* OpenCallback)
        {
            std::uint32_t Count = this->ReadUInt16(Header + 4);
            if (std::memcmp(Header, "W3", 2) || !Count)
            {
                return S_FALSE;
            }
            this->m_IsLibrary = true;
            if (this->m_Chunks.empty())
            {
                this->m_LibrarySize = this->m_PhysicalSize;
            }
            std::uint64_t Table = this->m_HeaderOffset + g_LibraryHeaderSize;
            std::vector<std::uint8_t> Entries(Count * g_DirectoryEntrySize);
            HRESULT hr = this->ReadLibrary(
                Table,
                Entries.data(),
                Entries.size());
            if (S_OK != hr)
            {
                return hr;
            }
            if (this->ReadUInt32(Entries.data() + g_NameSize) <
                Table + Entries.size())
            {
                return S_FALSE;
            }
            std::uint16_t LibraryVersion = this->ReadUInt16(Header + 2);
            for (std::uint32_t Index = 0; Index < Count; ++Index)
            {
                const std::uint8_t* Entry =
                    Entries.data() + Index * g_DirectoryEntrySize;
                std::uint64_t End = Index + 1 == Count
                    ? this->m_LibrarySize
                    : this->ReadUInt32(
                        Entry + g_DirectoryEntrySize + g_NameSize);
                hr = this->AddDriver(Entry, End, LibraryVersion);
                if (S_OK != hr)
                {
                    return hr;
                }
                if (OpenCallback)
                {
                    std::uint64_t Files = this->m_Items.size();
                    hr = OpenCallback->SetCompleted(&Files, nullptr);
                    if (S_OK != hr)
                    {
                        return hr;
                    }
                }
            }
            return S_OK;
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
            this->m_HeaderOffset = Base;
            std::uint8_t Header[g_LibraryHeaderSize];
            hr = this->ReadFileStream(Base, Header, sizeof(Header));
            if (S_OK != hr)
            {
                return hr;
            }
            if (IMAGE_VXD_SIGNATURE == this->ReadUInt16(Header))
            {
                // A single-member W3 can point directly at the embedded LE.
                if (Base >= sizeof(Dos) + g_SingleMemberHeaderSize)
                {
                    std::uint64_t Offset = Base - g_SingleMemberHeaderSize;
                    std::uint8_t Library[g_LibraryHeaderSize +
                        g_DirectoryEntrySize];
                    hr = this->ReadFileStream(Offset, Library, sizeof(Library));
                    if (S_OK != hr)
                    {
                        return hr;
                    }
                    const std::uint8_t* Entry = Library + g_LibraryHeaderSize;
                    if (!std::memcmp(Library, "W3", 2) &&
                        1 == this->ReadUInt16(Library + 4) &&
                        Base == this->ReadUInt32(Entry + g_NameSize))
                    {
                        this->m_HeaderOffset = Offset;
                        return this->OpenLibrary(Library, OpenCallback);
                    }
                }
                return this->OpenObjects(Header, OpenCallback);
            }
            if (!std::memcmp(Header, "W4", 2))
            {
                hr = this->ReadChunkTable(Header);
                if (S_OK != hr)
                {
                    return hr;
                }
                hr = this->ReadLibrary(Base, Header, sizeof(Header));
                if (S_OK != hr)
                {
                    return hr;
                }
            }
            return this->OpenLibrary(Header, OpenCallback);
        }

        HRESULT ReadItem(
            LeItem const& Item,
            std::size_t& PageIndex,
            _In_ std::uint64_t Position,
            _Out_ PBYTE Buffer,
            _In_ std::uint32_t Size)
        {
            std::lock_guard<std::mutex> Guard(this->m_Lock);
            std::uint32_t Processed = 0;
            // Generated version text is entirely resident. A rebuilt driver
            // has only its new headers here, followed by library data.
            if (Position < Item.Prefix.size())
            {
                Processed = static_cast<std::uint32_t>(
                    (std::min<std::size_t>)(
                        Size,
                        Item.Prefix.size() - Position));
                std::memcpy(
                    Buffer,
                    Item.Prefix.data() + Position,
                    Processed);
                Position += Processed;
                if (Processed == Size)
                {
                    return S_OK;
                }
            }
            if (this->m_IsLibrary)
            {
                return this->ReadLibrary(
                    Item.Offset + Position - sizeof(IMAGE_DOS_HEADER),
                    Buffer + Processed,
                    Size - Processed);
            }

            // The last physical page may be short and appear anywhere in
            // the map. Use the stored end positions, not virtual page sizes.
            while (Processed < Size)
            {
                if (PageIndex >= Item.Pages.size())
                {
                    return S_FALSE;
                }
                LePage const& Page = Item.Pages[PageIndex];
                std::uint64_t Start = PageIndex
                    ? Item.Pages[PageIndex - 1].End : 0;
                std::uint32_t Length = static_cast<std::uint32_t>(
                    (std::min<std::uint64_t>)(
                        Size - Processed,
                        Page.End - Position));
                HRESULT hr = this->ReadFileStream(
                    Page.Offset + (Position - Start),
                    Buffer + Processed,
                    Length);
                if (S_OK != hr)
                {
                    return hr;
                }
                Processed += Length;
                Position += Length;
                if (Position == Page.End)
                {
                    ++PageIndex;
                }
            }
            return S_OK;
        }

        HRESULT ExtractItemData(
            LeItem const& Item,
            _In_opt_ ISequentialOutStream* OutputStream,
            _In_ IArchiveExtractCallback* ExtractCallback,
            std::vector<std::uint8_t>& Buffer,
            _In_ std::uint64_t Completed,
            _Out_ PINT32 OutOperationResult)
        {
            *OutOperationResult = SevenZipExtractOperationResultSuccess;
            std::size_t PageIndex = 0;
            std::uint64_t Position = 0;
            while (Position < Item.Size)
            {
                std::uint32_t Size = static_cast<std::uint32_t>(
                    (std::min)(Item.Size - Position, Buffer.size()));
                HRESULT hr = this->ReadItem(
                    Item,
                    PageIndex,
                    Position,
                    Buffer.data(),
                    Size);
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

        Le()
        {
        }

        virtual ~Le()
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
            this->m_HeaderOffset = 0;
            this->m_IsLibrary = false;
            this->m_LibrarySize = 0;
            this->m_Chunks.clear();
            this->m_CachedIndex = UINT32_MAX;
            this->m_CachedSize = 0;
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

            LeItem const& Item = this->m_Items[Index];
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
            {
                Value->uhVal.QuadPart = Item.Size;
                Value->vt = VT_UI8;
                break;
            }
            case SevenZipArchivePackSize:
            {
                if (!this->m_IsLibrary)
                {
                    Value->uhVal.QuadPart = Item.Size;
                    Value->vt = VT_UI8;
                }
                break;
            }
            case SevenZipArchiveMethod:
            {
                if (this->m_IsLibrary)
                {
                    Value->bstrVal = ::SysAllocString(
                        this->m_Chunks.empty() ? L"Store" : L"DS");
                    if (!Value->bstrVal)
                    {
                        return E_OUTOFMEMORY;
                    }
                    Value->vt = VT_BSTR;
                }
                break;
            }
            case SevenZipArchiveVirtualAddress:
            {
                if (!Item.Pages.empty())
                {
                    Value->uhVal.QuadPart = Item.VirtualAddress;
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
                LeItem const& Item = this->m_Items[ActualIndex];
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
                LeItem const& Item = this->m_Items[ActualIndex];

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
                LPCWSTR Characteristics = L"LE";
                if (this->m_IsLibrary)
                {
                    Characteristics = this->m_Chunks.empty() ? L"W3" : L"W4";
                }
                Value->bstrVal = ::SysAllocString(Characteristics);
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

    IInArchive* CreateLe()
    {
        return new Le();
    }
}
