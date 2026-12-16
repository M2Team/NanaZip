/*
 * PROJECT:    NanaZip
 * FILE:       NanaZip.Codecs.Archive.RegistryHive.cpp
 * PURPOSE:    Implementation for Windows Registry Hive readonly support
 *
 * LICENSE:    The MIT License
 *
 * MAINTAINER: MouriNaruto (Kenji.Mouri@outlook.com)
 */

#include "NanaZip.Codecs.h"

#include "NanaZip.Codecs.SevenZipWrapper.h"
#include "NanaZip.Codecs.Specification.RegistryHive.h"

#include <Mile.Mobility.Utilities.FixedInteger.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace
{
    const std::uint32_t g_BufferSize = 1U << 16;
    const std::uint32_t g_MaximumCachedBlocks = 64;
    const std::uint32_t g_MaximumKeyDepth = 512;
    const std::size_t g_MaximumComponentLength = 255;

    struct PropertyItem
    {
        PROPID Property;
        VARTYPE Type;
    };

    const PropertyItem g_ArchivePropertyItems[] =
    {
        { SevenZipArchivePhysicalSize, VT_UI8 },
        { SevenZipArchiveModifiedTime, VT_FILETIME },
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
        { SevenZipArchiveType, VT_BSTR },
    };

    const std::size_t g_PropertyItemsCount =
        sizeof(g_PropertyItems) / sizeof(*g_PropertyItems);

    struct HiveBlock
    {
        std::uint32_t Offset = UINT32_MAX;
        std::uint8_t Data[HIVE_BLOCK_SIZE];
    };

    struct HiveRange
    {
        std::uint32_t Offset = 0;
        std::uint32_t Size = 0;
    };

    struct HiveItem
    {
        std::wstring Name;
        std::uint32_t Parent = UINT32_MAX;
        bool IsDirectory = false;
        FILETIME ModifiedTime = {};
        std::uint32_t Type = REG_NONE;
        std::uint32_t DataSize = 0;
        std::uint64_t Size = 0;
        std::vector<HiveRange> Data;
        bool RenderText = false;
    };

    struct HiveKey
    {
        std::uint32_t Cell = HCELL_NIL;
        std::uint32_t Item = UINT32_MAX;
        std::uint32_t Depth = 1;
        std::uint32_t SubKeyCount = 0;
        std::uint32_t SubKeyList = HCELL_NIL;
        std::uint32_t ValueCount = 0;
        std::uint32_t ValueList = HCELL_NIL;
    };

    std::wstring ValueTypeName(_In_ std::uint32_t Type)
    {
        switch (Type)
        {
        case REG_NONE:
            return L"REG_NONE";
        case REG_SZ:
            return L"REG_SZ";
        case REG_EXPAND_SZ:
            return L"REG_EXPAND_SZ";
        case REG_BINARY:
            return L"REG_BINARY";
        case REG_DWORD:
            return L"REG_DWORD";
        case REG_DWORD_BIG_ENDIAN:
            return L"REG_DWORD_BIG_ENDIAN";
        case REG_LINK:
            return L"REG_LINK";
        case REG_MULTI_SZ:
            return L"REG_MULTI_SZ";
        case REG_RESOURCE_LIST:
            return L"REG_RESOURCE_LIST";
        case REG_FULL_RESOURCE_DESCRIPTOR:
            return L"REG_FULL_RESOURCE_DESCRIPTOR";
        case REG_RESOURCE_REQUIREMENTS_LIST:
            return L"REG_RESOURCE_REQUIREMENTS_LIST";
        case REG_QWORD:
            return L"REG_QWORD";
        default:
            return Mile::FormatWideString(L"REG_0x%08X", Type);
        }
    }

    bool IsDeviceName(std::wstring const& Name)
    {
        std::size_t Length = Name.find(L'.');
        if (Length == std::wstring::npos)
        {
            Length = Name.size();
        }
        while (Length && Name[Length - 1] == L' ')
        {
            --Length;
        }
        const wchar_t* Base = Name.c_str();
        if (Length == 3)
        {
            return !::_wcsnicmp(Base, L"CON", 3) ||
                !::_wcsnicmp(Base, L"PRN", 3) ||
                !::_wcsnicmp(Base, L"AUX", 3) ||
                !::_wcsnicmp(Base, L"NUL", 3);
        }
        if (Length == 4 &&
            (!::_wcsnicmp(Base, L"COM", 3) || !::_wcsnicmp(Base, L"LPT", 3)))
        {
            return std::wcschr(
                L"0123456789\u00B9\u00B2\u00B3",
                Base[3]) != nullptr;
        }
        return (Length == 6 && !::_wcsnicmp(Base, L"CONIN$", 6)) ||
            (Length == 7 && !::_wcsnicmp(Base, L"CONOUT$", 7));
    }

    // A value name is one component, even if it contains a registry path.
    std::wstring EscapeName(std::wstring const& Name)
    {
        if (Name.empty())
        {
            return L"@";
        }
        bool EscapeFirst = Name == L"@" || ::IsDeviceName(Name);
        std::wstring Result;
        for (std::size_t Index = 0; Index < Name.size(); ++Index)
        {
            wchar_t Code = Name[Index];
            if (IS_HIGH_SURROGATE(Code) && Index + 1 < Name.size() &&
                IS_LOW_SURROGATE(Name[Index + 1]))
            {
                Result += Code;
                Result += Name[++Index];
            }
            else if ((!Index && EscapeFirst) ||
                Code < L' ' ||
                IS_HIGH_SURROGATE(Code) ||
                IS_LOW_SURROGATE(Code) ||
                std::wcschr(L"%/\\:*?\"<>|", Code) ||
                (Index + 1 == Name.size() && (Code == L'.' || Code == L' ')))
            {
                Result += Mile::FormatWideString(
                    L"%%%04X",
                    static_cast<unsigned>(Code));
            }
            else
            {
                Result += Code;
            }
            if (Result.size() > g_MaximumComponentLength)
            {
                break;
            }
        }
        return Result;
    }
}

namespace NanaZip::Codecs::Archive
{
    struct RegistryHive : public Mile::ComObject<RegistryHive, IInArchive>
    {
    private:

        IInStream* m_FileStream = nullptr;
        bool m_IsInitialized = false;
        std::uint64_t m_PhysicalSize = 0;
        FILETIME m_ModifiedTime = {};
        std::uint32_t m_MinorVersion = 0;
        std::vector<HiveItem> m_Items;
        std::mutex m_Lock;

        // These are needed only while opening the hive.
        std::vector<bool> m_AllocatedCells;
        std::vector<HiveBlock> m_Cache;

    private:

        std::uint16_t ReadUInt16(_In_ const void* BaseAddress)
        {
            return ::MoMileFixedIntegerReadLittleEndian16(BaseAddress);
        }

        std::uint32_t ReadUInt32(_In_ const void* BaseAddress)
        {
            return ::MoMileFixedIntegerReadLittleEndian32(BaseAddress);
        }

        std::uint64_t ReadUInt64(_In_ const void* BaseAddress)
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

        HRESULT ReadMetadata(
            _In_ std::uint32_t Offset,
            _Out_ PVOID Buffer,
            _In_ std::size_t Size)
        {
            if (Offset > this->m_PhysicalSize ||
                Size > this->m_PhysicalSize - Offset)
            {
                return S_FALSE;
            }
            if (Size > HIVE_BLOCK_SIZE)
            {
                return this->ReadFileStream(Offset, Buffer, Size);
            }

            // A value list and the cells it names often occupy different
            // blocks. Retain both when walking the list in index order.
            PBYTE Output = static_cast<PBYTE>(Buffer);
            while (Size)
            {
                std::uint32_t Position = Offset % HIVE_BLOCK_SIZE;
                std::uint32_t Base = Offset - Position;
                HiveBlock& Block = this->m_Cache[
                    (Base / HIVE_BLOCK_SIZE) % this->m_Cache.size()];
                if (Block.Offset != Base)
                {
                    HRESULT hr = this->ReadFileStream(
                        Base,
                        Block.Data,
                        sizeof(Block.Data));
                    if (S_OK != hr)
                    {
                        return hr;
                    }
                    Block.Offset = Base;
                }
                std::uint32_t Count = (std::min)(
                    static_cast<std::uint32_t>(Size),
                    HIVE_BLOCK_SIZE - Position);
                std::memcpy(Output, Block.Data + Position, Count);
                Output += Count;
                Offset += Count;
                Size -= Count;
            }
            return S_OK;
        }

        HRESULT IndexCells(_In_opt_ IArchiveOpenCallback* OpenCallback)
        {
            std::uint32_t Length = static_cast<std::uint32_t>(
                this->m_PhysicalSize - HIVE_BLOCK_SIZE);
            this->m_Cache.resize((std::min)(
                g_MaximumCachedBlocks,
                Length / HIVE_BLOCK_SIZE));
            this->m_AllocatedCells.resize(Length / HCELL_ALIGNMENT);
            std::uint32_t Reported = 0;
            for (std::uint32_t Index = 0; Index < Length;)
            {
                HBIN Bin = {};
                HRESULT hr = this->ReadMetadata(
                    HIVE_BLOCK_SIZE + Index,
                    &Bin,
                    sizeof(Bin));
                if (S_OK != hr)
                {
                    return hr;
                }
                std::uint32_t Size = this->ReadUInt32(&Bin.Size);
                if (this->ReadUInt32(&Bin.Signature) != HBIN_SIGNATURE ||
                    this->ReadUInt32(&Bin.FileOffset) != Index ||
                    !Size || Size % HIVE_BLOCK_SIZE || Size > Length - Index)
                {
                    return S_FALSE;
                }

                std::uint32_t End = Index + Size;
                Index += sizeof(Bin);
                while (Index < End)
                {
                    HCELL Cell = {};
                    hr = this->ReadMetadata(
                        HIVE_BLOCK_SIZE + Index,
                        &Cell.Size,
                        sizeof(Cell.Size));
                    if (S_OK != hr)
                    {
                        return hr;
                    }
                    std::uint32_t Span = this->ReadUInt32(&Cell.Size);
                    if (Span > INT32_MAX)
                    {
                        this->m_AllocatedCells[Index / HCELL_ALIGNMENT] = true;
                        Span = 0U - Span;
                    }
                    if (!Span || Span % HCELL_ALIGNMENT || Span > End - Index)
                    {
                        return S_FALSE;
                    }
                    Index += Span;
                    if (OpenCallback && Index - Reported >= (1U << 20))
                    {
                        std::uint64_t Position = HIVE_BLOCK_SIZE + Index;
                        hr = OpenCallback->SetCompleted(nullptr, &Position);
                        if (S_OK != hr)
                        {
                            return hr;
                        }
                        Reported = Index;
                    }
                }
            }
            return S_OK;
        }

        // Only allocated cell starts can be referenced. Consume the bit on
        // first use so a cycle or a second owner cannot expand the tree.
        HRESULT TakeCell(
            _In_ std::uint32_t Index,
            HiveRange& Range)
        {
            std::uint32_t Slot = Index / HCELL_ALIGNMENT;
            if (Index % HCELL_ALIGNMENT ||
                Slot >= this->m_AllocatedCells.size() ||
                !this->m_AllocatedCells[Slot])
            {
                return S_FALSE;
            }
            this->m_AllocatedCells[Slot] = false;
            HCELL Cell = {};
            HRESULT hr = this->ReadMetadata(
                HIVE_BLOCK_SIZE + Index,
                &Cell.Size,
                sizeof(Cell.Size));
            if (S_OK != hr)
            {
                return hr;
            }
            std::uint32_t Span = 0U - this->ReadUInt32(&Cell.Size);
            if (!Span || Span % HCELL_ALIGNMENT ||
                Span > this->m_PhysicalSize - HIVE_BLOCK_SIZE - Index)
            {
                return S_FALSE;
            }
            Range.Offset = HIVE_BLOCK_SIZE + Index + offsetof(HCELL, UserData);
            Range.Size = Span - offsetof(HCELL, UserData);
            return S_OK;
        }

        HRESULT ReadName(
            HiveRange const& Cell,
            _In_ std::uint32_t Offset,
            _In_ std::uint16_t Length,
            _In_ bool Compressed,
            std::wstring& Name)
        {
            if (Offset > Cell.Size || Length > Cell.Size - Offset ||
                (!Compressed && Length % sizeof(wchar_t)))
            {
                return S_FALSE;
            }
            if (!Length)
            {
                return S_OK;
            }
            std::vector<std::uint8_t> Bytes(Length);
            HRESULT hr = this->ReadMetadata(
                Cell.Offset + Offset,
                Bytes.data(),
                Length);
            if (S_OK != hr)
            {
                return hr;
            }
            std::size_t Step = Compressed ? 1 : sizeof(wchar_t);
            Name.reserve(Length / Step);
            for (std::size_t I = 0; I < Length; I += Step)
            {
                Name += static_cast<wchar_t>(Compressed
                    ? Bytes[I]
                    : this->ReadUInt16(&Bytes[I]));
            }
            return S_OK;
        }

        HRESULT ReadKey(
            _In_ std::uint32_t Index,
            _In_ std::uint32_t Parent,
            HiveKey& Key,
            HiveItem& Item)
        {
            HiveRange Cell;
            HRESULT hr = this->TakeCell(Index, Cell);
            if (S_OK != hr)
            {
                return hr;
            }
            const std::uint32_t HeaderSize = offsetof(CM_KEY_NODE, Name);
            if (Cell.Size < HeaderSize)
            {
                return S_FALSE;
            }
            CM_KEY_NODE Node = {};
            hr = this->ReadMetadata(Cell.Offset, &Node, HeaderSize);
            if (S_OK != hr)
            {
                return hr;
            }
            if (this->ReadUInt16(&Node.Signature) != CM_KEY_NODE_SIGNATURE ||
                (Parent != HCELL_NIL &&
                    this->ReadUInt32(&Node.Parent) != Parent))
            {
                return S_FALSE;
            }
            Key.Cell = Index;
            Key.SubKeyCount = this->ReadUInt32(&Node.SubKeyCounts[0]);
            Key.SubKeyList = this->ReadUInt32(&Node.SubKeyLists[0]);
            Key.ValueCount = this->ReadUInt32(&Node.ValueList.Count);
            Key.ValueList = this->ReadUInt32(&Node.ValueList.List);
            Item.IsDirectory = true;
            std::uint64_t Time = this->ReadUInt64(&Node.LastWriteTime);
            Item.ModifiedTime.dwLowDateTime = static_cast<DWORD>(Time);
            Item.ModifiedTime.dwHighDateTime = static_cast<DWORD>(Time >> 32);
            std::uint16_t Length = this->ReadUInt16(&Node.NameLength);
            if (!Length)
            {
                return S_FALSE;
            }
            return this->ReadName(
                Cell,
                HeaderSize,
                Length,
                (this->ReadUInt16(&Node.Flags) & CM_KEY_COMP_NAME) != 0,
                Item.Name);
        }

        HRESULT ReadSubKeys(
            _In_ std::uint32_t Index,
            _In_ bool AllowRoot,
            _In_ std::uint32_t Expected,
            std::vector<std::uint32_t>& Keys)
        {
            HiveRange Cell;
            HRESULT hr = this->TakeCell(Index, Cell);
            if (S_OK != hr)
            {
                return hr;
            }
            const std::uint32_t HeaderSize = offsetof(CM_KEY_INDEX, List);
            if (Cell.Size < HeaderSize)
            {
                return S_FALSE;
            }
            CM_KEY_INDEX Header = {};
            hr = this->ReadMetadata(Cell.Offset, &Header, HeaderSize);
            if (S_OK != hr)
            {
                return hr;
            }
            std::uint16_t Signature = this->ReadUInt16(&Header.Signature);
            bool Root = Signature == CM_KEY_INDEX_ROOT;
            std::uint32_t Step = sizeof(MO_UINT32);
            if (Signature == CM_KEY_FAST_LEAF || Signature == CM_KEY_HASH_LEAF)
            {
                Step = sizeof(CM_INDEX);
            }
            else if (Signature != CM_KEY_INDEX_LEAF && !(Root && AllowRoot))
            {
                return S_FALSE;
            }
            std::uint32_t Count = this->ReadUInt16(&Header.Count);
            if (!Count || Count > (Cell.Size - HeaderSize) / Step ||
                Count > Expected - Keys.size())
            {
                return S_FALSE;
            }
            std::vector<std::uint8_t> List(Count * Step);
            hr = this->ReadMetadata(
                Cell.Offset + HeaderSize,
                List.data(),
                List.size());
            if (S_OK != hr)
            {
                return hr;
            }
            for (std::uint32_t I = 0; I < Count; ++I)
            {
                std::uint32_t Child = this->ReadUInt32(&List[I * Step]);
                if (Root)
                {
                    hr = this->ReadSubKeys(Child, false, Expected, Keys);
                    if (S_OK != hr)
                    {
                        return hr;
                    }
                }
                else
                {
                    Keys.push_back(Child);
                }
            }
            return S_OK;
        }

        HRESULT ReadDataRanges(
            _In_ std::uint32_t Index,
            HiveItem& Item)
        {
            HiveRange Data;
            HRESULT hr = this->TakeCell(Index, Data);
            if (S_OK != hr)
            {
                return hr;
            }
            if (this->m_MinorVersion < HIVE_BIG_DATA_MINOR_VERSION ||
                Item.DataSize <= CM_BIG_DATA_SEGMENT_SIZE)
            {
                if (Item.DataSize > Data.Size)
                {
                    return S_FALSE;
                }
                Data.Size = Item.DataSize;
                Item.Data.push_back(Data);
                return S_OK;
            }

            CM_BIG_DATA Header = {};
            if (Data.Size < sizeof(Header))
            {
                return S_FALSE;
            }
            hr = this->ReadMetadata(Data.Offset, &Header, sizeof(Header));
            if (S_OK != hr)
            {
                return hr;
            }
            std::uint32_t Count = this->ReadUInt16(&Header.Count);
            if (this->ReadUInt16(&Header.Signature) != CM_BIG_DATA_SIGNATURE ||
                Count != 1 + (Item.DataSize - 1) / CM_BIG_DATA_SEGMENT_SIZE)
            {
                return S_FALSE;
            }
            HiveRange List;
            hr = this->TakeCell(this->ReadUInt32(&Header.List), List);
            if (S_OK != hr)
            {
                return hr;
            }
            if (Count > List.Size / sizeof(MO_UINT32))
            {
                return S_FALSE;
            }
            std::vector<std::uint32_t> Segments(Count);
            hr = this->ReadMetadata(
                List.Offset,
                Segments.data(),
                Count * sizeof(MO_UINT32));
            if (S_OK != hr)
            {
                return hr;
            }
            std::uint32_t Remaining = Item.DataSize;
            for (std::uint32_t const& Segment : Segments)
            {
                hr = this->TakeCell(this->ReadUInt32(&Segment), Data);
                if (S_OK != hr)
                {
                    return hr;
                }
                std::uint32_t Size = (std::min)(
                    Remaining,
                    CM_BIG_DATA_SEGMENT_SIZE);
                if (Data.Size < Size)
                {
                    return S_FALSE;
                }
                Data.Size = Size;
                Item.Data.push_back(Data);
                Remaining -= Size;
            }
            return S_OK;
        }

        HRESULT ReadValue(
            _In_ std::uint32_t Index,
            HiveItem& Item)
        {
            HiveRange Cell;
            HRESULT hr = this->TakeCell(Index, Cell);
            if (S_OK != hr)
            {
                return hr;
            }
            const std::uint32_t HeaderSize = offsetof(CM_KEY_VALUE, Name);
            if (Cell.Size < HeaderSize)
            {
                return S_FALSE;
            }
            CM_KEY_VALUE Value = {};
            hr = this->ReadMetadata(Cell.Offset, &Value, HeaderSize);
            if (S_OK != hr)
            {
                return hr;
            }
            if (this->ReadUInt16(&Value.Signature) != CM_KEY_VALUE_SIGNATURE)
            {
                return S_FALSE;
            }
            hr = this->ReadName(
                Cell,
                HeaderSize,
                this->ReadUInt16(&Value.NameLength),
                (this->ReadUInt16(&Value.Flags) & CM_VALUE_COMP_NAME) != 0,
                Item.Name);
            if (S_OK != hr)
            {
                return hr;
            }

            Item.Type = this->ReadUInt32(&Value.Type);
            std::uint32_t Length = this->ReadUInt32(&Value.DataLength);
            Item.DataSize = Length & ~CM_KEY_VALUE_SPECIAL_SIZE;
            Item.Size = Item.DataSize;
            if (!Item.DataSize)
            {
                return S_OK;
            }
            if (Length & CM_KEY_VALUE_SPECIAL_SIZE)
            {
                if (Item.DataSize > sizeof(Value.Data))
                {
                    return S_FALSE;
                }
                HiveRange InlineData;
                InlineData.Offset = Cell.Offset + offsetof(CM_KEY_VALUE, Data);
                InlineData.Size = Item.DataSize;
                Item.Data.push_back(InlineData);
            }
            else
            {
                hr = this->ReadDataRanges(this->ReadUInt32(&Value.Data), Item);
                if (S_OK != hr)
                {
                    return hr;
                }
            }
            switch (Item.Type)
            {
            case REG_SZ:
            case REG_EXPAND_SZ:
            case REG_MULTI_SZ:
            case REG_LINK:
                Item.RenderText = !(Item.DataSize % sizeof(wchar_t));
                break;
            case REG_DWORD:
            case REG_DWORD_BIG_ENDIAN:
                Item.RenderText = Item.DataSize == sizeof(MO_UINT32);
                break;
            case REG_QWORD:
                Item.RenderText = Item.DataSize == sizeof(MO_UINT64);
                break;
            default:
                break;
            }
            return S_OK;
        }

        // Both listing and extraction use the same conversion. A string can
        // cross a segment boundary in the middle of a surrogate pair or just
        // after a separator. Do not expose terminating nulls in the text.
        bool FormatBlock(
            _In_ std::uint32_t Type,
            _In_ const std::uint8_t* Data,
            _In_ std::uint32_t Size,
            _In_ bool Last,
            wchar_t& HighSurrogate,
            bool& Separator,
            std::string& Text)
        {
            if (Type == REG_DWORD || Type == REG_DWORD_BIG_ENDIAN)
            {
                std::uint32_t Number = Type == REG_DWORD
                    ? this->ReadUInt32(Data)
                    : ::MoMileFixedIntegerReadBigEndian32(Data);
                Text = Mile::FormatString("0x%08x (%u)", Number, Number);
                return !Text.empty();
            }
            if (Type == REG_QWORD)
            {
                std::uint64_t Number = this->ReadUInt64(Data);
                Text = Mile::FormatString("0x%016llx (%llu)", Number, Number);
                return !Text.empty();
            }

            std::wstring Wide;
            Wide.reserve(Size / sizeof(wchar_t));
            if (HighSurrogate)
            {
                Wide += HighSurrogate;
                HighSurrogate = 0;
            }
            for (std::uint32_t I = 0; I < Size; I += sizeof(wchar_t))
            {
                wchar_t Code = this->ReadUInt16(Data + I);
                if (!Code)
                {
                    Separator = true;
                    continue;
                }
                if (Separator)
                {
                    if (Type != REG_MULTI_SZ)
                    {
                        return false;
                    }
                    Wide += L"\r\n";
                    Separator = false;
                }
                Wide += Code;
            }
            if (!Last && !Wide.empty() && IS_HIGH_SURROGATE(Wide.back()))
            {
                HighSurrogate = Wide.back();
                Wide.pop_back();
            }
            Text.clear();
            if (Wide.empty())
            {
                return true;
            }
            Text.resize(Wide.size() * 3);
            int Length = ::WideCharToMultiByte(
                CP_UTF8,
                WC_ERR_INVALID_CHARS,
                Wide.data(),
                static_cast<int>(Wide.size()),
                &Text[0],
                static_cast<int>(Text.size()),
                nullptr,
                nullptr);
            Text.resize(Length);
            return Length != 0;
        }

        // During Open, measure formatted values without retaining their data.
        // Binary values only need their cell extents until Extract is called.
        HRESULT ProcessValue(
            HiveItem const& Item,
            std::vector<std::uint8_t>& Buffer,
            _In_opt_ ISequentialOutStream* OutputStream,
            _In_opt_ IArchiveExtractCallback* ExtractCallback,
            _In_ std::uint64_t Completed,
            std::uint64_t& Processed,
            _Out_ std::int32_t* OperationResult)
        {
            *OperationResult = SevenZipExtractOperationResultSuccess;
            Processed = 0;
            std::string Text;
            wchar_t HighSurrogate = 0;
            bool Separator = false;
            std::uint32_t Remaining = Item.DataSize;
            for (HiveRange const& Part : Item.Data)
            {
                std::uint32_t Offset = 0;
                while (Offset < Part.Size)
                {
                    std::uint32_t Size = (std::min)(
                        Part.Size - Offset,
                        g_BufferSize);
                    HRESULT hr = ExtractCallback
                        ? this->ReadFileStream(
                            Part.Offset + Offset,
                            Buffer.data(),
                            Size)
                        : this->ReadMetadata(
                            Part.Offset + Offset,
                            Buffer.data(),
                            Size);
                    if (S_FALSE == hr && ExtractCallback)
                    {
                        *OperationResult =
                            SevenZipExtractOperationResultDataError;
                        return S_OK;
                    }
                    if (S_OK != hr)
                    {
                        return hr;
                    }
                    Offset += Size;
                    Remaining -= Size;
                    const void* Data = Buffer.data();
                    if (Item.RenderText)
                    {
                        if (!this->FormatBlock(
                            Item.Type,
                            Buffer.data(),
                            Size,
                            !Remaining,
                            HighSurrogate,
                            Separator,
                            Text))
                        {
                            *OperationResult =
                                SevenZipExtractOperationResultDataError;
                            return S_OK;
                        }
                        Data = Text.data();
                        Size = static_cast<std::uint32_t>(Text.size());
                    }
                    if (ExtractCallback && Size > Item.Size - Processed)
                    {
                        *OperationResult =
                            SevenZipExtractOperationResultDataError;
                        return S_OK;
                    }
                    if (OutputStream)
                    {
                        std::uint32_t Written = 0;
                        while (Written < Size)
                        {
                            std::uint32_t Done = 0;
                            hr = OutputStream->Write(
                                static_cast<const BYTE*>(Data) + Written,
                                Size - Written,
                                &Done);
                            if (S_OK != hr)
                            {
                                return hr;
                            }
                            if (!Done || Done > Size - Written)
                            {
                                return E_FAIL;
                            }
                            Written += Done;
                        }
                    }
                    Processed += Size;
                    if (ExtractCallback && Remaining)
                    {
                        std::uint64_t Progress = Completed + (std::min)(
                            Processed,
                            UINT64_MAX - Completed);
                        hr = ExtractCallback->SetCompleted(&Progress);
                        if (S_OK != hr)
                        {
                            return hr;
                        }
                    }
                }
            }
            if (ExtractCallback && Processed != Item.Size)
            {
                *OperationResult = SevenZipExtractOperationResultDataError;
            }
            return S_OK;
        }

        HRESULT ReadChildren(
            HiveKey const& Key,
            std::vector<HiveKey>& Pending,
            std::vector<std::uint8_t>& Buffer,
            _In_opt_ IArchiveOpenCallback* OpenCallback)
        {
            std::vector<std::uint32_t> Children;
            if (Key.SubKeyCount)
            {
                if (Key.Depth >= g_MaximumKeyDepth ||
                    Key.SubKeyCount >
                        this->m_PhysicalSize / offsetof(CM_KEY_NODE, Name))
                {
                    return S_FALSE;
                }
                HRESULT hr = this->ReadSubKeys(
                    Key.SubKeyList,
                    true,
                    Key.SubKeyCount,
                    Children);
                if (S_OK != hr)
                {
                    return hr;
                }
                if (Children.size() != Key.SubKeyCount)
                {
                    return S_FALSE;
                }
            }
            HiveRange Values;
            if (Key.ValueCount)
            {
                HRESULT hr = this->TakeCell(Key.ValueList, Values);
                if (S_OK != hr)
                {
                    return hr;
                }
                if (Key.ValueCount > Values.Size / sizeof(MO_UINT32) ||
                    Key.ValueCount > this->m_PhysicalSize /
                        offsetof(CM_KEY_VALUE, Name))
                {
                    return S_FALSE;
                }
            }

            auto Compare = [](
                std::wstring const& Left,
                std::wstring const& Right)
            {
                return CSTR_LESS_THAN == ::CompareStringOrdinal(
                    Left.c_str(),
                    -1,
                    Right.c_str(),
                    -1,
                    TRUE);
            };
            std::set<std::wstring, decltype(Compare)> Names(Compare);
            for (std::uint32_t I = 0; I < Key.SubKeyCount + Key.ValueCount; ++I)
            {
                HiveItem Item;
                Item.Parent = Key.Item;
                std::uint32_t Index = 0;
                std::wstring Extension;
                if (I < Key.SubKeyCount)
                {
                    Index = Children[I];
                    HiveKey Child;
                    HRESULT hr = this->ReadKey(Index, Key.Cell, Child, Item);
                    if (S_OK != hr)
                    {
                        return hr;
                    }
                    if (Child.SubKeyCount || Child.ValueCount)
                    {
                        Child.Depth = Key.Depth + 1;
                        Child.Item = static_cast<std::uint32_t>(
                            this->m_Items.size());
                        Pending.push_back(Child);
                    }
                }
                else
                {
                    std::uint32_t RawIndex = 0;
                    HRESULT hr = this->ReadMetadata(
                        Values.Offset +
                            (I - Key.SubKeyCount) * sizeof(RawIndex),
                        &RawIndex,
                        sizeof(RawIndex));
                    if (S_OK != hr)
                    {
                        return hr;
                    }
                    Index = this->ReadUInt32(&RawIndex);
                    hr = this->ReadValue(Index, Item);
                    if (S_OK != hr)
                    {
                        return hr;
                    }
                    Extension = L"." + ::ValueTypeName(Item.Type);
                    if (Item.RenderText)
                    {
                        std::uint64_t Size = 0;
                        std::int32_t Result = 0;
                        hr = this->ProcessValue(
                            Item,
                            Buffer,
                            nullptr,
                            nullptr,
                            0,
                            Size,
                            &Result);
                        if (S_OK != hr)
                        {
                            return hr;
                        }
                        if (Result == SevenZipExtractOperationResultSuccess)
                        {
                            Item.Size = Size;
                        }
                        else
                        {
                            // Keep malformed strings available as raw bytes.
                            Item.RenderText = false;
                        }
                    }
                }

                // A key and a value can map to the same file name. A literal
                // percent sign is escaped, so the suffix cannot be forged.
                std::wstring Base = ::EscapeName(Item.Name);
                Item.Name = Base + Extension;
                if (Item.Name.size() > g_MaximumComponentLength ||
                    !Names.insert(Item.Name).second)
                {
                    std::wstring Suffix = Mile::FormatWideString(
                        L"%%~%08X",
                        Index);
                    std::size_t Limit = g_MaximumComponentLength -
                        Suffix.size() - Extension.size();
                    if (Base.size() > Limit)
                    {
                        std::size_t Escape = Base.rfind(L'%', Limit);
                        if (Escape != std::wstring::npos && Limit - Escape < 5)
                        {
                            Limit = Escape;
                        }
                        Base.resize(Limit);
                        if (IS_HIGH_SURROGATE(Base.back()))
                        {
                            Base.pop_back();
                        }
                    }
                    Item.Name = Base + Suffix + Extension;
                }
                this->m_Items.push_back(std::move(Item));
                if (OpenCallback && !(this->m_Items.size() % 1024))
                {
                    std::uint64_t Files = this->m_Items.size();
                    HRESULT hr = OpenCallback->SetCompleted(&Files, nullptr);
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
            HBASE_BLOCK Header = {};
            HRESULT hr = this->ReadFileStream(0, &Header, sizeof(Header));
            if (S_OK != hr)
            {
                return hr;
            }
            std::uint32_t Length = this->ReadUInt32(&Header.Length);
            this->m_MinorVersion = this->ReadUInt32(&Header.Minor);
            if (this->ReadUInt32(&Header.Signature) != HBASE_BLOCK_SIGNATURE ||
                this->ReadUInt32(&Header.Major) != HIVE_MAJOR_VERSION ||
                this->m_MinorVersion < HIVE_MINIMUM_MINOR_VERSION ||
                this->m_MinorVersion > HIVE_MAXIMUM_MINOR_VERSION ||
                this->ReadUInt32(&Header.Type) != HIVE_PRIMARY_FILE ||
                this->ReadUInt32(&Header.Format) != HIVE_MEMORY_FORMAT ||
                this->ReadUInt32(&Header.Sequence1) !=
                    this->ReadUInt32(&Header.Sequence2) ||
                !Length || Length % HIVE_BLOCK_SIZE ||
                Length > HIVE_MAXIMUM_LENGTH ||
                Length > this->m_PhysicalSize - sizeof(Header))
            {
                return S_FALSE;
            }
            std::uint32_t CheckSum = 0;
            const BYTE* Bytes = reinterpret_cast<const BYTE*>(&Header);
            for (std::size_t I = 0; I < offsetof(HBASE_BLOCK, CheckSum);
                I += sizeof(MO_UINT32))
            {
                CheckSum ^= this->ReadUInt32(Bytes + I);
            }
            if (!CheckSum)
            {
                CheckSum = 1;
            }
            else if (CheckSum == UINT32_MAX)
            {
                --CheckSum;
            }
            if (CheckSum != this->ReadUInt32(&Header.CheckSum))
            {
                return S_FALSE;
            }
            this->m_PhysicalSize = sizeof(Header) + Length;
            std::uint64_t Time = this->ReadUInt64(&Header.TimeStamp);
            this->m_ModifiedTime.dwLowDateTime = static_cast<DWORD>(Time);
            this->m_ModifiedTime.dwHighDateTime =
                static_cast<DWORD>(Time >> 32);
            if (OpenCallback)
            {
                std::uint64_t Total = this->m_PhysicalSize;
                hr = OpenCallback->SetTotal(nullptr, &Total);
                if (S_OK != hr)
                {
                    return hr;
                }
            }
            hr = this->IndexCells(OpenCallback);
            if (S_OK != hr)
            {
                return hr;
            }
            HiveKey Root;
            HiveItem RootItem;
            hr = this->ReadKey(
                this->ReadUInt32(&Header.RootCell),
                HCELL_NIL,
                Root,
                RootItem);
            if (S_OK != hr)
            {
                return hr;
            }

            // The archive root represents the hive's root node. Traverse
            // iteratively and keep only one copy of each path component.
            std::vector<std::uint8_t> Buffer(g_BufferSize);
            std::vector<HiveKey> Pending;
            Pending.push_back(Root);
            while (!Pending.empty())
            {
                HiveKey Key = Pending.back();
                Pending.pop_back();
                hr = this->ReadChildren(Key, Pending, Buffer, OpenCallback);
                if (S_OK != hr)
                {
                    return hr;
                }
            }
            if (OpenCallback)
            {
                std::uint64_t Files = this->m_Items.size();
                std::uint64_t BytesRead = this->m_PhysicalSize;
                return OpenCallback->SetCompleted(&Files, &BytesRead);
            }
            return S_OK;
        }

    public:

        RegistryHive()
        {
        }

        virtual ~RegistryHive()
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

            std::uint64_t Size = 0;
            HRESULT hr = Stream->Seek(0, STREAM_SEEK_END, &Size);
            if (S_OK != hr)
            {
                return hr;
            }
            if (Size < sizeof(HBASE_BLOCK) + HIVE_BLOCK_SIZE ||
                Size > INT64_MAX)
            {
                return S_FALSE;
            }

            this->m_PhysicalSize = Size;
            this->m_FileStream = Stream;
            this->m_FileStream->AddRef();
            hr = this->OpenImage(OpenCallback);
            std::vector<bool>().swap(this->m_AllocatedCells);
            std::vector<HiveBlock>().swap(this->m_Cache);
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
            this->m_MinorVersion = 0;
            this->m_ModifiedTime = {};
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

            HiveItem const& Item = this->m_Items[Index];
            switch (PropId)
            {
            case SevenZipArchivePath:
            {
                std::size_t Length = Item.Name.size();
                std::uint32_t Parent = Item.Parent;
                while (Parent != UINT32_MAX)
                {
                    Length += this->m_Items[Parent].Name.size() + 1;
                    Parent = this->m_Items[Parent].Parent;
                }
                Value->bstrVal = ::SysAllocStringLen(
                    nullptr,
                    static_cast<UINT>(Length));
                if (!Value->bstrVal)
                {
                    return E_OUTOFMEMORY;
                }
                std::uint32_t Current = Index;
                while (Current != UINT32_MAX)
                {
                    HiveItem const& Part = this->m_Items[Current];
                    Length -= Part.Name.size();
                    Part.Name.copy(Value->bstrVal + Length, Part.Name.size());
                    Current = Part.Parent;
                    if (Current != UINT32_MAX)
                    {
                        Value->bstrVal[--Length] = L'\\';
                    }
                }
                Value->vt = VT_BSTR;
                break;
            }
            case SevenZipArchiveIsDirectory:
            {
                Value->boolVal =
                    Item.IsDirectory ? VARIANT_TRUE : VARIANT_FALSE;
                Value->vt = VT_BOOL;
                break;
            }
            case SevenZipArchiveSize:
            case SevenZipArchivePackSize:
            {
                if (!Item.IsDirectory)
                {
                    Value->uhVal.QuadPart = PropId == SevenZipArchiveSize
                        ? Item.Size
                        : Item.DataSize;
                    Value->vt = VT_UI8;
                }
                break;
            }
            case SevenZipArchiveModifiedTime:
            {
                if (Item.IsDirectory)
                {
                    Value->filetime = Item.ModifiedTime;
                    Value->vt = VT_FILETIME;
                }
                break;
            }
            case SevenZipArchiveType:
            {
                if (!Item.IsDirectory)
                {
                    Value->bstrVal = ::SysAllocString(
                        ::ValueTypeName(Item.Type).c_str());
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
                HiveItem const& Item = this->m_Items[ActualIndex];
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
                HiveItem const& Item = this->m_Items[ActualIndex];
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
                if (S_OK == hr)
                {
                    hr = ExtractCallback->PrepareOperation(AskMode);
                }
                std::int32_t OperationResult =
                    SevenZipExtractOperationResultSuccess;
                if (S_OK == hr && !Item.IsDirectory)
                {
                    std::uint64_t Processed = 0;
                    hr = this->ProcessValue(
                        Item,
                        Buffer,
                        TestMode ? nullptr : OutputStream,
                        ExtractCallback,
                        Start,
                        Processed,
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
            case SevenZipArchiveModifiedTime:
            {
                Value->filetime = this->m_ModifiedTime;
                Value->vt = VT_FILETIME;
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

    IInArchive* CreateRegistryHive()
    {
        return new RegistryHive();
    }
}
