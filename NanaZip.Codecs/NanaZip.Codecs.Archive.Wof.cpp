/*
 * PROJECT:    NanaZip
 * FILE:       NanaZip.Codecs.Archive.Wof.cpp
 * PURPOSE:    Implementation for Windows Overlay Filter stream readonly support
 *
 * LICENSE:    The MIT License
 *
 * MAINTAINER: MouriNaruto (Kenji.Mouri@outlook.com)
 */

#include "NanaZip.Codecs.h"

#include "NanaZip.Codecs.SevenZipWrapper.h"
#include "NanaZip.Codecs.Specification.Wof.h"

#include <Mile.Mobility.Utilities.FixedInteger.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace
{
    const std::uint32_t g_BufferSize = 1U << 16;
    const wchar_t g_StreamName[] = L"WofCompressedData";
    const wchar_t g_Xml[] = L"\xFEFF<WIM><IMAGE INDEX=\"1\"/></WIM>";

    struct PropertyItem
    {
        PROPID Property;
        VARTYPE Type;
    };

    const PropertyItem g_ArchivePropertyItems[] =
    {
        { SevenZipArchivePhysicalSize, VT_UI8 },
        { SevenZipArchiveUnpackSize, VT_UI8 },
        { SevenZipArchiveMethod, VT_BSTR },
        { SevenZipArchiveNumberOfBlocks, VT_UI8 },
    };

    const std::size_t g_ArchivePropertyItemsCount =
        sizeof(g_ArchivePropertyItems) / sizeof(*g_ArchivePropertyItems);

    const PropertyItem g_PropertyItems[] =
    {
        { SevenZipArchivePath, VT_BSTR },
        { SevenZipArchiveIsDirectory, VT_BOOL },
        { SevenZipArchiveSize, VT_UI8 },
        { SevenZipArchivePackSize, VT_UI8 },
    };

    const std::size_t g_PropertyItemsCount =
        sizeof(g_PropertyItems) / sizeof(*g_PropertyItems);

    struct WofChunkTable
    {
        std::uint64_t Size = 0;
        std::uint64_t End = 0;
        std::uint64_t SmallestOffset = 0;
        std::uint32_t SmallestSize = UINT32_MAX;
        std::uint32_t LargestSize = 0;
    };

    struct WofXpressBits
    {
        const std::uint8_t* Next;
        const std::uint8_t* End;
        std::uint32_t Value;
        std::uint32_t Used;
    };
}

namespace NanaZip::Codecs::Archive
{
    struct Wof : public Mile::ComObject<Wof, IInArchive>
    {
    private:

        IInStream* m_FileStream = nullptr;
        bool m_IsInitialized = false;
        std::uint64_t m_PhysicalSize = 0;
        std::uint64_t m_UnpackSize = 0;
        std::uint64_t m_StreamSize = 0;
        WOF_WIM_HEADER m_Header = {};
        std::vector<std::uint8_t> m_Trailer;
        std::wstring m_Path;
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

        std::uint64_t ReadUInt64(
            _In_ const void* BaseAddress)
        {
            return ::MoMileFixedIntegerReadLittleEndian64(BaseAddress);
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

        // XPRESS interleaves length bytes with little-endian bit words.
        bool AdvanceBits(
            WofXpressBits& Bits,
            _In_ std::uint32_t Count)
        {
            Bits.Value <<= Count;
            Bits.Used += Count;
            if (Bits.Used > 16)
            {
                if (Bits.End - Bits.Next < 2)
                {
                    return false;
                }
                Bits.Used -= 16;
                Bits.Value |= static_cast<std::uint32_t>(
                    this->ReadUInt16(Bits.Next)) << Bits.Used;
                Bits.Next += 2;
            }
            return true;
        }

        // The ADS has no end-of-file field. Count literals and match lengths
        // up to the end marker, without building a dictionary or copying data.
        std::uint32_t GetXpressSize(
            _In_ const std::uint8_t* Data,
            _In_ std::uint32_t Size)
        {
            const std::uint32_t HeaderSize = WOF_XPRESS_SYMBOL_COUNT / 2;
            if (Size < HeaderSize ||
                Size >= WOF_XPRESS16K_CHUNK_SIZE ||
                !(this->ReadUInt8(Data + WOF_XPRESS_END_SYMBOL / 2) & 15))
            {
                return Size;
            }

            std::uint32_t Counts[WOF_XPRESS_MAX_CODE_LENGTH + 1] = {};
            std::uint32_t Ends[WOF_XPRESS_MAX_CODE_LENGTH + 1] = {};
            for (std::uint32_t Index = 0; Index < HeaderSize; ++Index)
            {
                std::uint8_t Lengths = this->ReadUInt8(Data + Index);
                ++Counts[Lengths & 15];
                ++Counts[Lengths >> 4];
            }
            std::uint32_t Slots = 1;
            std::uint32_t Total = 0;
            for (std::uint32_t Length = 1;
                Length <= WOF_XPRESS_MAX_CODE_LENGTH;
                ++Length)
            {
                Slots *= 2;
                if (Counts[Length] > Slots)
                {
                    return Size;
                }
                Slots -= Counts[Length];
                Ends[Length] = Total;
                Total += Counts[Length];
            }
            if (Slots)
            {
                return Size;
            }
            if (Size < HeaderSize + sizeof(std::uint32_t))
            {
                return 0;
            }
            // A complete tree guarantees a symbol within 15 bits.
            std::uint16_t Symbols[WOF_XPRESS_SYMBOL_COUNT];
            for (std::uint16_t Index = 0;
                Index < WOF_XPRESS_SYMBOL_COUNT;
                ++Index)
            {
                std::uint8_t Lengths = this->ReadUInt8(Data + Index / 2);
                std::uint32_t Length = (Lengths >> (4 * (Index & 1))) & 15;
                if (Length)
                {
                    Symbols[Ends[Length]++] = Index;
                }
            }

            WofXpressBits Bits = {};
            Bits.Next = Data + HeaderSize;
            Bits.End = Data + Size;
            Bits.Value = static_cast<std::uint32_t>(
                this->ReadUInt16(Bits.Next)) << 16;
            Bits.Value |= this->ReadUInt16(Bits.Next + 2);
            Bits.Next += 4;
            std::uint32_t Output = 0;
            while (Output <= WOF_XPRESS16K_CHUNK_SIZE)
            {
                std::uint32_t Code = Bits.Value >> 31;
                std::uint32_t Length = 1;
                while (Code >= Counts[Length])
                {
                    Code = (Code - Counts[Length]) * 2;
                    ++Length;
                    Code |= (Bits.Value >> (32 - Length)) & 1;
                }
                std::uint32_t Symbol = Symbols[
                    Ends[Length] - Counts[Length] + Code];
                if (!this->AdvanceBits(Bits, Length))
                {
                    return 0;
                }
                if (Symbol < WOF_XPRESS_END_SYMBOL)
                {
                    ++Output;
                    continue;
                }
                if (WOF_XPRESS_END_SYMBOL == Symbol &&
                    !Bits.Value &&
                    Bits.Next == Bits.End)
                {
                    return Output;
                }

                Symbol -= WOF_XPRESS_END_SYMBOL;
                std::uint32_t Match = Symbol & 15;
                if (15 == Match)
                {
                    if (Bits.Next == Bits.End)
                    {
                        return 0;
                    }
                    Match += this->ReadUInt8(Bits.Next++);
                    if (15 + 255 == Match)
                    {
                        if (Bits.End - Bits.Next < 2)
                        {
                            return 0;
                        }
                        Match = this->ReadUInt16(Bits.Next);
                        Bits.Next += 2;
                    }
                }
                std::uint32_t Extra = Symbol >> 4;
                std::uint32_t Distance = 1U << Extra;
                if (Extra)
                {
                    Distance += Bits.Value >> (32 - Extra);
                }
                if (Distance > Output || !this->AdvanceBits(Bits, Extra))
                {
                    return 0;
                }
                Output += Match + 3;
            }
            return 0;
        }

        // In WIM mode the first LZX block carries a 32 KiB flag or a
        // 16-bit length. Check its code-length tree before accepting it.
        std::uint32_t GetLzxSize(
            _In_ const std::uint8_t* Data,
            _In_ std::uint32_t Size)
        {
            // Three sets of 20 four-bit lengths follow the block header.
            if (Size <= 3 * WOF_LZX_PRETREE_SYMBOLS / 2 || (Size & 1))
            {
                return Size;
            }
            std::uint32_t Header = this->ReadUInt16(Data);
            std::uint32_t Type = Header >> 13;
            if (WOF_LZX_BLOCK_VERBATIM != Type &&
                WOF_LZX_BLOCK_ALIGNED != Type)
            {
                return Size;
            }
            std::uint32_t Output = WOF_LZX_CHUNK_SIZE;
            std::uint32_t Position = 1;
            if (!(Header & 0x1000))
            {
                Output = ((Header & 0xFFF) << 4) |
                    (this->ReadUInt16(Data + 2) >> 12);
                Position += 4;
            }
            if (WOF_LZX_BLOCK_ALIGNED == Type)
            {
                Position += 6;
            }
            std::uint32_t Weight = 0;
            for (std::uint32_t Index = 0;
                Index < WOF_LZX_PRETREE_SYMBOLS;
                ++Index, ++Position)
            {
                std::uint32_t Word = this->ReadUInt16(Data + Position / 4 * 2);
                std::uint32_t Length = (Word >> (12 - 4 * (Position % 4))) & 15;
                if (Length)
                {
                    Weight += 0x8000U >> Length;
                }
            }
            return 0x8000U == Weight ? Output : Size;
        }

        HRESULT CheckLayout(
            WofChunkTable const& Table,
            _In_ std::uint32_t Width,
            _In_ std::uint32_t LastSize,
            _Out_ PBYTE Buffer)
        {
            std::uint32_t ChunkSize = 0;
            if (Table.Size)
            {
                // The smallest non-final chunk is compressed unless every
                // preceding chunk was stored verbatim.
                HRESULT hr = this->ReadFileStream(
                    Table.Size + Table.SmallestOffset,
                    Buffer,
                    Table.SmallestSize);
                if (S_OK != hr)
                {
                    return hr;
                }
                ChunkSize = this->GetXpressSize(Buffer, Table.SmallestSize);
                if (ChunkSize == Table.SmallestSize)
                {
                    ChunkSize = this->GetLzxSize(Buffer, Table.SmallestSize);
                    if (ChunkSize != Table.SmallestSize &&
                        ChunkSize != WOF_LZX_CHUNK_SIZE)
                    {
                        return S_FALSE;
                    }
                }
                if (ChunkSize < Table.LargestSize ||
                    ChunkSize < LastSize ||
                    (WOF_XPRESS4K_CHUNK_SIZE != ChunkSize &&
                        WOF_XPRESS8K_CHUNK_SIZE != ChunkSize &&
                        WOF_XPRESS16K_CHUNK_SIZE != ChunkSize &&
                        WOF_LZX_CHUNK_SIZE != ChunkSize))
                {
                    return S_FALSE;
                }
            }

            HRESULT hr = this->ReadFileStream(
                Table.Size + Table.End,
                Buffer,
                LastSize);
            if (S_OK != hr)
            {
                return hr;
            }
            std::uint64_t Tail = LastSize;
            if (LastSize != ChunkSize)
            {
                if (ChunkSize != WOF_LZX_CHUNK_SIZE)
                {
                    Tail = this->GetXpressSize(Buffer, LastSize);
                }
                if (ChunkSize == WOF_LZX_CHUNK_SIZE ||
                    (!ChunkSize && Tail == LastSize))
                {
                    Tail = this->GetLzxSize(Buffer, LastSize);
                    if (!ChunkSize && Tail > LastSize)
                    {
                        ChunkSize = WOF_LZX_CHUNK_SIZE;
                    }
                }
            }
            if (Tail < LastSize ||
                (Tail == LastSize &&
                    (!Table.Size || ChunkSize == Table.SmallestSize)))
            {
                return S_FALSE;
            }
            if (!ChunkSize)
            {
                // A single XPRESS chunk needs no offset table. Its original
                // provider setting is unknown; use the smallest fitting size.
                ChunkSize = WOF_XPRESS4K_CHUNK_SIZE;
                while (ChunkSize < Tail)
                {
                    ChunkSize *= 2;
                }
            }
            std::uint64_t Chunks = Table.Size / Width;
            if (Tail > ChunkSize || Chunks > (INT64_MAX - Tail) / ChunkSize)
            {
                return S_FALSE;
            }
            std::uint64_t Size = Chunks * ChunkSize + Tail;
            if ((Size > UINT32_MAX) != (Width == sizeof(WOF_CHUNK_OFFSET64)))
            {
                return S_FALSE;
            }
            this->m_UnpackSize = Size;
            this->m_Header.ChunkSize = ChunkSize;
            return S_OK;
        }

        HRESULT ReadLayout(_In_opt_ IArchiveOpenCallback* OpenCallback)
        {
            // There is no signature or table length in the alternate stream.
            // Test possible ends of the cumulative offsets, not file names.
            std::vector<std::uint8_t> Buffer(WOF_LZX_CHUNK_SIZE);
            std::vector<std::uint8_t> Page(4096);
            WofChunkTable Table;
            std::uint32_t Width = sizeof(WOF_CHUNK_OFFSET32);
            while (Table.Size < this->m_PhysicalSize)
            {
                std::size_t Size = (std::min)(
                    this->m_PhysicalSize - Table.Size,
                    Page.size());
                HRESULT hr = this->ReadFileStream(
                    Table.Size,
                    Page.data(),
                    Size);
                if (S_OK != hr)
                {
                    return hr;
                }
                // Two chunks have one 32-bit offset. The next four bytes
                // may be zero code lengths, not the high word of an offset.
                if (!Table.Size &&
                    this->m_PhysicalSize >= UINT32_MAX / WOF_LZX_CHUNK_SIZE *
                        sizeof(WOF_CHUNK_OFFSET64) &&
                    !this->ReadUInt32(Page.data() + sizeof(WOF_CHUNK_OFFSET32)))
                {
                    Width = sizeof(WOF_CHUNK_OFFSET64);
                }
                for (std::size_t Index = 0; Index < Size; Index += Width)
                {
                    std::uint64_t Tail =
                        this->m_PhysicalSize - Table.Size - Table.End;
                    if (Tail <= WOF_LZX_CHUNK_SIZE)
                    {
                        hr = this->CheckLayout(
                            Table,
                            Width,
                            static_cast<std::uint32_t>(Tail),
                            Buffer.data());
                        if (S_FALSE != hr)
                        {
                            return hr;
                        }
                    }
                    if (Size - Index < Width || Tail <= Width)
                    {
                        return S_FALSE;
                    }
                    const std::uint8_t* Entry = Page.data() + Index;
                    std::uint64_t Next = Width == sizeof(WOF_CHUNK_OFFSET32)
                        ? this->ReadUInt32(Entry) : this->ReadUInt64(Entry);
                    if (Next <= Table.End ||
                        Next - Table.End > WOF_LZX_CHUNK_SIZE ||
                        Next >= this->m_PhysicalSize - Table.Size - Width)
                    {
                        return S_FALSE;
                    }
                    std::uint32_t Packed = static_cast<std::uint32_t>(
                        Next - Table.End);
                    if (Packed < Table.SmallestSize)
                    {
                        Table.SmallestSize = Packed;
                        Table.SmallestOffset = Table.End;
                    }
                    Table.LargestSize = (std::max)(Table.LargestSize, Packed);
                    Table.Size += Width;
                    Table.End = Next;
                }
                if (OpenCallback)
                {
                    hr = OpenCallback->SetCompleted(nullptr, &Table.Size);
                    if (S_OK != hr)
                    {
                        return hr;
                    }
                }
            }
            return S_FALSE;
        }

        HRESULT BuildImage(_In_opt_ IArchiveOpenCallback* OpenCallback)
        {
            std::wstring Name;
            IArchiveOpenVolumeCallback* Volume = nullptr;
            if (OpenCallback)
            {
                HRESULT hr = OpenCallback->QueryInterface(
                    IID_PPV_ARGS(&Volume));
                if (S_OK != hr && E_NOINTERFACE != hr)
                {
                    return hr;
                }
            }
            if (Volume)
            {
                PROPVARIANT Value = {};
                HRESULT hr = Volume->GetProperty(SevenZipArchiveName, &Value);
                Volume->Release();
                if (S_OK == hr && VT_BSTR == Value.vt && Value.bstrVal)
                {
                    Name = Value.bstrVal;
                }
                ::PropVariantClear(&Value);
                if (E_ABORT == hr)
                {
                    return hr;
                }
            }
            // Keep the host's file or stream name, including its extension.
            Name.erase(0, Name.find_last_of(L"\\/:") + 1);
            if (Name.empty() ||
                Name.size() > 255 ||
                Name.find_first_of(L"<>\"|?*") != std::wstring::npos ||
                Name == L"." ||
                Name == L"..")
            {
                Name = g_StreamName;
            }
            this->m_Path = Name + L".wim";

            // Keep the original offset table and packed chunks between the
            // header and directory. The host WIM handler does all decoding.
            WOF_WIM_HEADER& Header = this->m_Header;
            std::memcpy(
                Header.Signature,
                WOF_WIM_SIGNATURE,
                sizeof(Header.Signature));
            Header.HeaderSize = sizeof(Header);
            Header.Version = WOF_WIM_VERSION;
            Header.Flags = WOF_WIM_FLAG_COMPRESSED |
                (WOF_LZX_CHUNK_SIZE == Header.ChunkSize
                    ? WOF_WIM_FLAG_LZX : WOF_WIM_FLAG_XPRESS);
            WOF_WIM_STREAM Streams[2] = {};
            Header.OffsetTable.PackSizeAndFlags =
                sizeof(Streams) | WOF_WIM_RESOURCE_METADATA;
            Header.OffsetTable.Offset = sizeof(Header) + this->m_PhysicalSize;
            Header.OffsetTable.UnpackSize = sizeof(Streams);

            WOF_WIM_DIRECTORY_ENTRY File = {};
            File.Attributes = FILE_ATTRIBUTE_ARCHIVE;
            File.SecurityId = WOF_WIM_NO_SECURITY_ID;
            File.FileId = 1;
            File.FileNameLength = static_cast<std::uint16_t>(
                Name.size() * sizeof(wchar_t));
            File.Length = (sizeof(File) + File.FileNameLength +
                sizeof(wchar_t) + 7) & ~7ULL;
            // Empty security table and a zero-length directory terminator.
            std::size_t MetadataSize = sizeof(std::uint64_t) * 2 + File.Length;
            Streams[0].Id = 2;
            Streams[0].ReferenceCount = 1;
            Streams[0].Resource.PackSizeAndFlags =
                MetadataSize | WOF_WIM_RESOURCE_METADATA;
            Streams[0].Resource.Offset =
                Header.OffsetTable.Offset + sizeof(Streams);
            Streams[0].Resource.UnpackSize = MetadataSize;
            Streams[1].Id = File.FileId;
            Streams[1].ReferenceCount = 1;
            Streams[1].Resource.PackSizeAndFlags =
                this->m_PhysicalSize | WOF_WIM_RESOURCE_COMPRESSED;
            Streams[1].Resource.Offset = sizeof(Header);
            Streams[1].Resource.UnpackSize = this->m_UnpackSize;

            Header.Xml.PackSizeAndFlags =
                sizeof(g_Xml) | WOF_WIM_RESOURCE_METADATA;
            Header.Xml.Offset = Streams[0].Resource.Offset + MetadataSize;
            Header.Xml.UnpackSize = sizeof(g_Xml);
            this->m_Trailer.resize(
                sizeof(Streams) + MetadataSize + sizeof(g_Xml));
            PBYTE Trailer = this->m_Trailer.data();
            std::memcpy(Trailer, Streams, sizeof(Streams));
            Trailer += sizeof(Streams);
            PBYTE Entry = Trailer + sizeof(std::uint64_t);
            std::memcpy(Entry, &File, sizeof(File));
            std::memcpy(Entry + sizeof(File), Name.data(), File.FileNameLength);
            std::memcpy(Trailer + MetadataSize, g_Xml, sizeof(g_Xml));
            this->m_StreamSize = Header.Xml.Offset + sizeof(g_Xml);
            return S_OK;
        }

        HRESULT ReadImage(
            _In_ std::uint64_t Position,
            _Out_ PBYTE Buffer,
            _In_ std::uint32_t Size)
        {
            if (Position < sizeof(this->m_Header))
            {
                const std::uint8_t* Header =
                    reinterpret_cast<const std::uint8_t*>(&this->m_Header);
                std::size_t Length = (std::min<std::size_t>)(
                    Size,
                    sizeof(this->m_Header) - Position);
                std::memcpy(Buffer, Header + Position, Length);
                Position += Length;
                Buffer += Length;
                Size -= static_cast<std::uint32_t>(Length);
            }
            if (!Size)
            {
                return S_OK;
            }
            Position -= sizeof(this->m_Header);
            if (Position < this->m_PhysicalSize)
            {
                std::uint32_t Length = static_cast<std::uint32_t>(
                    (std::min<std::uint64_t>)(
                        Size,
                        this->m_PhysicalSize - Position));
                HRESULT hr = this->ReadFileStream(Position, Buffer, Length);
                if (S_OK != hr)
                {
                    return hr;
                }
                Position += Length;
                Buffer += Length;
                Size -= Length;
            }
            if (Size)
            {
                std::memcpy(
                    Buffer,
                    this->m_Trailer.data() + (Position - this->m_PhysicalSize),
                    Size);
            }
            return S_OK;
        }

        HRESULT ExtractItemData(
            _In_opt_ ISequentialOutStream* OutputStream,
            _In_ IArchiveExtractCallback* ExtractCallback,
            _Out_ PINT32 OutOperationResult)
        {
            *OutOperationResult = SevenZipExtractOperationResultSuccess;
            std::vector<std::uint8_t> Buffer(g_BufferSize);
            std::uint64_t Position = 0;
            while (Position < this->m_StreamSize)
            {
                std::uint32_t Size = static_cast<std::uint32_t>((std::min)(
                    this->m_StreamSize - Position,
                    Buffer.size()));
                HRESULT hr = this->ReadImage(Position, Buffer.data(), Size);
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
                if (Position < this->m_StreamSize)
                {
                    hr = ExtractCallback->SetCompleted(&Position);
                    if (S_OK != hr)
                    {
                        return hr;
                    }
                }
            }
            return S_OK;
        }

    public:

        Wof()
        {
        }

        virtual ~Wof()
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
            if (!BundleSize || BundleSize > WOF_WIM_RESOURCE_SIZE_MASK)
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
                hr = this->ReadLayout(OpenCallback);
            }
            if (S_OK == hr)
            {
                hr = this->BuildImage(OpenCallback);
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
            this->m_PhysicalSize = 0;
            this->m_UnpackSize = 0;
            this->m_StreamSize = 0;
            this->m_Header = {};
            this->m_Trailer.clear();
            this->m_Path.clear();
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
                Value->uhVal.QuadPart = this->m_StreamSize;
                Value->vt = VT_UI8;
                break;
            }
            case SevenZipArchivePackSize:
            {
                Value->uhVal.QuadPart = this->m_PhysicalSize;
                Value->vt = VT_UI8;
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

            std::uint64_t TotalSize = NumItems ? this->m_StreamSize : 0;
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
            case SevenZipArchiveUnpackSize:
            {
                Value->uhVal.QuadPart = this->m_UnpackSize;
                Value->vt = VT_UI8;
                break;
            }
            case SevenZipArchiveMethod:
            {
                Value->bstrVal = ::SysAllocString(
                    WOF_LZX_CHUNK_SIZE == this->m_Header.ChunkSize
                    ? L"LZX" : L"XPRESS");
                if (!Value->bstrVal)
                {
                    return E_OUTOFMEMORY;
                }
                Value->vt = VT_BSTR;
                break;
            }
            case SevenZipArchiveNumberOfBlocks:
            {
                Value->uhVal.QuadPart = (this->m_UnpackSize - 1) /
                    this->m_Header.ChunkSize + 1;
                Value->vt = VT_UI8;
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

    IInArchive* CreateWof()
    {
        return new Wof();
    }
}
