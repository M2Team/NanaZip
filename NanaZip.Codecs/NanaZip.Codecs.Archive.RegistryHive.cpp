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

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace
{
    const std::uint32_t g_MaximumCachedBlocks = 64;
    const std::uint32_t g_MaximumKeyDepth = 512;
    const std::size_t g_MaximumComponentLength = 255;
    const BYTE g_Utf16Bom[] = { 0xFF, 0xFE };

    const LPCWSTR g_SettingTypeNames[] =
    {
        L"UInt8",
        L"Int16",
        L"UInt16",
        L"Int32",
        L"UInt32",
        L"Int64",
        L"UInt64",
        L"Single",
        L"Double",
        L"Char16",
        L"Boolean",
        L"String",
        L"Composite",
        L"DateTime",
        L"TimeSpan",
        L"Guid",
        L"Point",
        L"Size",
        L"Rect",
    };

    // Fixed widths in scalar type order. Strings are counted in bytes;
    // composite entries are decoded separately.
    const std::uint8_t g_SettingTypeWidths[] =
    {
        1, 2, 2, 4,
        4, 8, 8, 4,
        8, 2, 1, 0,
        0, 8, 8, 16,
        8, 8, 16,
    };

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

    enum class HiveValueFormat : std::uint8_t
    {
        Raw,
        Utf16,
        Ascii,
    };

    struct HiveItem
    {
        std::wstring Name;
        std::uint32_t Parent = UINT32_MAX;
        bool IsDirectory = false;
        bool IsArray = false;
        HiveValueFormat Format = HiveValueFormat::Raw;
        FILETIME ModifiedTime = {};
        std::uint32_t Type = REG_NONE;
        std::uint32_t Element = 0;
        std::uint32_t DataSize = 0;
        std::uint64_t Size = 0;
        std::vector<NANAZIP_CODECS_ARCHIVE_BLOCK_RANGE> Blocks;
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

    void DecodeSettingType(HiveItem& Item)
    {
        if (Item.Type > REG_APPLICATION_DATA_WINRT_BASE &&
            Item.Type <= REG_APPLICATION_DATA_WINRT_BASE +
                APPLICATION_DATA_RECT_ARRAY)
        {
            std::uint32_t Offset = Item.Type - REG_APPLICATION_DATA_WINRT_BASE;
            Item.IsArray = Offset >= APPLICATION_DATA_UINT8_ARRAY;
            if (Offset >= APPLICATION_DATA_DATETIME_ARRAY)
            {
                Offset -= APPLICATION_DATA_DATETIME_ARRAY -
                    APPLICATION_DATA_DATETIME;
            }
            else if (Item.IsArray)
            {
                Offset -= APPLICATION_DATA_UINT8_ARRAY - APPLICATION_DATA_UINT8;
            }
            Item.Element = Offset;
            return;
        }

        bool Array = Item.Type >= REG_APPLICATION_DATA_WASDK_ARRAY_BASE;
        std::uint32_t Base = Array
            ? REG_APPLICATION_DATA_WASDK_ARRAY_BASE
            : REG_APPLICATION_DATA_WASDK_BASE;
        if (Item.Type <= Base || Item.Type > Base + APPLICATION_DATA_RECT)
        {
            return;
        }
        std::uint32_t Offset = Item.Type - Base;
        if (Offset == APPLICATION_DATA_STRING ||
            Offset == APPLICATION_DATA_COMPOSITE ||
            (!Array && (Offset == APPLICATION_DATA_UINT32 ||
                Offset == APPLICATION_DATA_UINT64)))
        {
            return;
        }
        Item.Element = Offset;
        Item.IsArray = Array;
    }

    // The source is the complete value, either contiguous or in db segments.
    void SliceValue(
        HiveItem const& Value,
        _In_ std::uint32_t Offset,
        _In_ std::uint32_t Length,
        HiveItem& Item)
    {
        std::size_t Index = 0;
        if (Value.Blocks.size() > 1)
        {
            Index = Offset / CM_BIG_DATA_SEGMENT_SIZE;
            Offset %= CM_BIG_DATA_SEGMENT_SIZE;
        }
        while (Length)
        {
            auto Block = Value.Blocks[Index++];
            Block.Offset += Offset;
            Block.Size = MO_MIN(Block.Size - Offset, Length);
            Item.Blocks.push_back(Block);
            Length -= static_cast<std::uint32_t>(Block.Size);
            Offset = 0;
        }
    }

    HiveItem MakeStringItem(
        HiveItem const& Value,
        _In_ std::uint32_t Parent,
        _In_ std::uint32_t Index,
        _In_ std::uint32_t Offset,
        _In_ std::uint32_t Length)
    {
        HiveItem Part;
        Part.Parent = Parent;
        Part.Name = Mile::FormatWideString(L"%u.txt", Index);
        Part.Element = APPLICATION_DATA_STRING;
        Part.Format = HiveValueFormat::Utf16;
        Part.DataSize = Length;
        Part.Size = Length + sizeof(g_Utf16Bom);
        ::SliceValue(Value, Offset, Length, Part);
        return Part;
    }

    bool SetNumberSize(
        HiveItem& Item,
        _In_ std::uint32_t Size)
    {
        std::uint32_t Width =
            g_SettingTypeWidths[Item.Element - APPLICATION_DATA_UINT8];
        if (!Width || Size % Width || (!Item.IsArray && Size != Width))
        {
            return false;
        }

        // Each component is 0x followed by two digits per byte.
        std::uint64_t Length = 2 + 2 * Width;
        switch (Item.Element)
        {
        case APPLICATION_DATA_GUID:
            Length = sizeof("{00000000-0000-0000-0000-000000000000}") - 1;
            break;
        case APPLICATION_DATA_POINT:
        case APPLICATION_DATA_SIZE:
        case APPLICATION_DATA_RECT:
            Length = (Width / sizeof(float)) * (sizeof("0x00000000, ") - 1);
            break;
        }
        // The brackets and separators in "[ x, y ]" also cover empty "[]".
        Item.Size = Item.IsArray ? 2 + (Size / Width) * (Length + 2) : Length;
        Item.Format = HiveValueFormat::Ascii;
        return true;
    }

    std::wstring ValueTypeName(HiveItem const& Item)
    {
        std::uint32_t Type = Item.Type;
        if (Item.Element)
        {
            return Mile::FormatWideString(
                L"%s%s",
                g_SettingTypeNames[Item.Element - APPLICATION_DATA_UINT8],
                Item.IsArray ? L"Array" : L"");
        }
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
            return Mile::FormatWideString(L"[%08X]", Type);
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

    bool CompareNames(
        std::wstring const& Left,
        std::wstring const& Right)
    {
        return CSTR_LESS_THAN == ::CompareStringOrdinal(
            Left.c_str(),
            -1,
            Right.c_str(),
            -1,
            TRUE);
    }

    using HiveNames = std::set<std::wstring, decltype(&::CompareNames)>;

    void SetItemName(
        HiveItem& Item,
        _In_ std::uint32_t Index,
        HiveNames& Names)
    {
        std::wstring Base = ::EscapeName(Item.Name);
        std::wstring Extension;
        if (Item.IsDirectory && (Item.Element || Item.Type == REG_MULTI_SZ))
        {
            Base.insert(0, 1, L'[');
            Extension = L"." + ::ValueTypeName(Item) + L"]";
        }
        else if (!Item.IsDirectory)
        {
            Extension = L"." + ::ValueTypeName(Item);
        }

        // Use the cell index or member offset to distinguish collisions.
        // A literal percent sign is escaped, so the suffix cannot be forged.
        Item.Name = Base + Extension;
        if (Item.Name.size() > g_MaximumComponentLength ||
            !Names.insert(Item.Name).second)
        {
            std::wstring Suffix = Mile::FormatWideString(L"%%~%08X", Index);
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

        // These are needed only while opening the hive.
        std::vector<bool> m_AllocatedCells;
        std::vector<HiveBlock> m_Cache;

    private:

        std::uint8_t ReadUInt8(_In_ const void* BaseAddress)
        {
            return ::MoMileFixedIntegerRead8(BaseAddress);
        }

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
                std::uint32_t Count = MO_MIN(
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
            this->m_Cache.resize(MO_MIN(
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
                NANAZIP_CODECS_ARCHIVE_BLOCK_RANGE Block = {};
                Block.Offset = Data.Offset;
                Block.Size = Item.DataSize;
                Item.Blocks.push_back(Block);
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
            Item.Blocks.reserve(Count);
            std::uint32_t Remaining = Item.DataSize;
            for (std::uint32_t const& Segment : Segments)
            {
                hr = this->TakeCell(this->ReadUInt32(&Segment), Data);
                if (S_OK != hr)
                {
                    return hr;
                }
                std::uint32_t Size = MO_MIN(
                    Remaining,
                    CM_BIG_DATA_SEGMENT_SIZE);
                if (Data.Size < Size)
                {
                    return S_FALSE;
                }
                NANAZIP_CODECS_ARCHIVE_BLOCK_RANGE Block = {};
                Block.Offset = Data.Offset;
                Block.Size = Size;
                Item.Blocks.push_back(Block);
                Remaining -= Size;
            }
            return S_OK;
        }

        HRESULT ReadValue(
            _In_ std::uint32_t Index,
            HiveItem& Item,
            std::vector<HiveItem>& Members)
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
            ::DecodeSettingType(Item);
            if (Item.DataSize && (Length & CM_KEY_VALUE_SPECIAL_SIZE))
            {
                if (Item.DataSize > sizeof(Value.Data))
                {
                    return S_FALSE;
                }
                NANAZIP_CODECS_ARCHIVE_BLOCK_RANGE Block = {};
                Block.Offset = Cell.Offset + offsetof(CM_KEY_VALUE, Data);
                Block.Size = Item.DataSize;
                Item.Blocks.push_back(Block);
            }
            else if (Item.DataSize)
            {
                hr = this->ReadDataRanges(this->ReadUInt32(&Value.Data), Item);
                if (S_OK != hr)
                {
                    return hr;
                }
            }
            if (Item.Type == REG_SZ ||
                Item.Type == REG_EXPAND_SZ ||
                Item.Type == REG_LINK ||
                Item.Type == REG_MULTI_SZ)
            {
                if (!(Item.DataSize % sizeof(wchar_t)))
                {
                    Item.IsDirectory = Item.Type == REG_MULTI_SZ;
                    Item.Format = HiveValueFormat::Utf16;
                }
                return S_OK;
            }
            bool Dword = Item.Type == REG_DWORD ||
                Item.Type == REG_DWORD_BIG_ENDIAN;
            if ((Dword && Item.DataSize == sizeof(MO_UINT32)) ||
                (Item.Type == REG_QWORD && Item.DataSize == sizeof(MO_UINT64)))
            {
                BYTE Data[sizeof(MO_UINT64)];
                hr = this->ReadMetadata(
                    static_cast<std::uint32_t>(Item.Blocks.front().Offset),
                    Data,
                    Item.DataSize);
                if (S_OK != hr)
                {
                    return hr;
                }
                std::string Text = this->FormatInteger(Item.Type, Data);
                if (!Text.empty())
                {
                    Item.Size = Text.size();
                    Item.Format = HiveValueFormat::Ascii;
                }
                return S_OK;
            }
            if (!Item.Element)
            {
                return S_OK;
            }

            std::uint32_t Size = Item.DataSize;
            bool WinRT = Item.Type >= REG_APPLICATION_DATA_WINRT_BASE;
            if (WinRT)
            {
                bool Composite = Item.Element == APPLICATION_DATA_COMPOSITE;
                std::uint32_t Limit = Composite
                    ? APPLICATION_DATA_MAX_COMPOSITE_SIZE
                    : APPLICATION_DATA_MAX_VALUE_SIZE;
                if (Size < sizeof(FILETIME) ||
                    Size > Limit + sizeof(FILETIME) ||
                    (!Composite && Size == sizeof(FILETIME)))
                {
                    Item.Element = 0;
                    return S_OK;
                }
                Size -= sizeof(FILETIME);
                if (Composite ||
                    (Item.Element == APPLICATION_DATA_STRING && Item.IsArray))
                {
                    return this->ReadContainer(Item, Size, Members);
                }

                // Other WinRT values fit in one cell. Only a string needs
                // its terminator checked along with the trailing timestamp.
                bool String = Item.Element == APPLICATION_DATA_STRING;
                if (String && Size % sizeof(wchar_t))
                {
                    Item.Element = 0;
                    return S_OK;
                }
                auto& Block = Item.Blocks.front();
                std::uint32_t End = String ? Size - sizeof(wchar_t) : Size;
                BYTE Tail[sizeof(wchar_t) + sizeof(FILETIME)];
                hr = this->ReadMetadata(
                    static_cast<std::uint32_t>(Block.Offset) + End,
                    Tail,
                    Item.DataSize - End);
                if (S_OK != hr)
                {
                    return hr;
                }
                if (String && this->ReadUInt16(Tail))
                {
                    Item.Element = 0;
                    return S_OK;
                }
                const BYTE* Time = Tail + (Size - End);
                Item.ModifiedTime.dwLowDateTime = this->ReadUInt32(Time);
                Item.ModifiedTime.dwHighDateTime = this->ReadUInt32(Time + 4);
                if (String)
                {
                    Block.Size = End;
                    Item.Size = End + sizeof(g_Utf16Bom);
                    Item.Format = HiveValueFormat::Utf16;
                    return S_OK;
                }
            }
            if (!::SetNumberSize(Item, Size))
            {
                Item.Element = 0;
                return S_OK;
            }
            if (Item.Element == APPLICATION_DATA_BOOLEAN)
            {
                BYTE Data[HIVE_BLOCK_SIZE];
                for (auto Block : Item.Blocks)
                {
                    Block.Size = MO_MIN(Block.Size, Size);
                    while (Block.Size)
                    {
                        std::uint32_t Count = static_cast<std::uint32_t>(
                            MO_MIN(Block.Size, sizeof(Data)));
                        hr = this->ReadMetadata(
                            static_cast<std::uint32_t>(Block.Offset),
                            Data,
                            Count);
                        if (S_OK != hr)
                        {
                            return hr;
                        }
                        if (!this->CheckBooleans(Data, Count))
                        {
                            Item.Element = 0;
                            Item.Size = Item.DataSize;
                            Item.Format = HiveValueFormat::Raw;
                            return S_OK;
                        }
                        Block.Offset += Count;
                        Block.Size -= Count;
                    }
                }
            }
            if (WinRT)
            {
                Item.Blocks.front().Size = Size;
            }
            return S_OK;
        }

        bool CheckBooleans(
            _In_ const std::uint8_t* Data,
            _In_ std::uint32_t Size)
        {
            for (std::uint32_t I = 0; I < Size; ++I)
            {
                if (this->ReadUInt8(Data + I) > 1)
                {
                    return false;
                }
            }
            return true;
        }

        HRESULT AddRegistryStrings(
            HiveItem& Value,
            _In_opt_ IArchiveOpenCallback* OpenCallback)
        {
            std::uint32_t Parent = static_cast<std::uint32_t>(
                this->m_Items.size());
            if (Value.IsDirectory)
            {
                HiveItem Directory;
                Directory.IsDirectory = true;
                Directory.Name = std::move(Value.Name);
                Directory.Parent = Value.Parent;
                Directory.Type = REG_MULTI_SZ;
                HRESULT hr = this->AddItem(Directory, OpenCallback);
                if (S_OK != hr)
                {
                    return hr;
                }
            }

            BYTE Buffer[64 * 1024];
            std::uint32_t Position = 0;
            std::uint32_t Start = 0;
            std::uint32_t End = 0;
            std::uint32_t Index = 0;
            for (auto Block : Value.Blocks)
            {
                while (Block.Size)
                {
                    std::uint32_t Count = static_cast<std::uint32_t>(
                        MO_MIN(Block.Size, sizeof(Buffer)));
                    HRESULT hr = this->ReadMetadata(
                        static_cast<std::uint32_t>(Block.Offset),
                        Buffer,
                        Count);
                    if (S_OK != hr)
                    {
                        return hr;
                    }
                    for (std::uint32_t I = 0; I < Count; I += sizeof(wchar_t))
                    {
                        Position += sizeof(wchar_t);
                        if (this->ReadUInt16(Buffer + I))
                        {
                            if (!Value.IsDirectory && End < Start)
                            {
                                // Preserve the whole value for embedded nulls.
                                Value.Format = HiveValueFormat::Raw;
                                return this->AddItem(Value, OpenCallback);
                            }
                            End = Position;
                            if (Position < Value.DataSize)
                            {
                                continue;
                            }
                        }
                        if (Value.IsDirectory && Start < End)
                        {
                            HiveItem Part = ::MakeStringItem(
                                Value,
                                Parent,
                                Index++,
                                Start,
                                End - Start);
                            hr = this->AddItem(Part, OpenCallback);
                            if (S_OK != hr)
                            {
                                return hr;
                            }
                        }
                        Start = Position;
                    }
                    Block.Offset += Count;
                    Block.Size -= Count;
                }
            }
            if (Value.IsDirectory)
            {
                return S_OK;
            }
            std::uint64_t Tail = Value.DataSize - End;
            while (Tail && Tail >= Value.Blocks.back().Size)
            {
                Tail -= Value.Blocks.back().Size;
                Value.Blocks.pop_back();
            }
            if (Tail)
            {
                Value.Blocks.back().Size -= Tail;
            }
            Value.Size = End + sizeof(g_Utf16Bom);
            return this->AddItem(Value, OpenCallback);
        }

        HRESULT ReadContainer(
            HiveItem& Item,
            _In_ std::uint32_t Size,
            std::vector<HiveItem>& Members)
        {
            std::vector<std::uint8_t> Data(Item.DataSize);
            std::uint32_t Position = 0;
            for (auto const& Block : Item.Blocks)
            {
                HRESULT hr = this->ReadMetadata(
                    static_cast<std::uint32_t>(Block.Offset),
                    Data.data() + Position,
                    static_cast<std::size_t>(Block.Size));
                if (S_OK != hr)
                {
                    return hr;
                }
                Position += static_cast<std::uint32_t>(Block.Size);
            }
            bool Valid = Item.Element == APPLICATION_DATA_COMPOSITE
                ? this->ParseComposite(Item, Data.data(), Size, Members)
                : this->ParseStringArray(Item, Data.data(), 0, Size, Members);
            if (!Valid)
            {
                // Do not publish a partial directory for an invalid value.
                Members.clear();
                Item.Element = 0;
                return S_OK;
            }
            const BYTE* Time = Data.data() + Size;
            Item.ModifiedTime.dwLowDateTime = this->ReadUInt32(Time);
            Item.ModifiedTime.dwHighDateTime = this->ReadUInt32(Time + 4);
            Item.IsDirectory = true;
            Item.Size = 0;
            Item.Blocks.clear();
            return S_OK;
        }

        bool ParseStringArray(
            HiveItem const& Value,
            _In_ const std::uint8_t* Data,
            _In_ std::uint32_t Offset,
            _In_ std::uint32_t Size,
            std::vector<HiveItem>& Members)
        {
            // The array is either the next value or the last queued member.
            std::uint32_t Parent = static_cast<std::uint32_t>(
                this->m_Items.size() + Members.size());
            std::uint32_t Index = 0;
            for (std::uint32_t I = 0; I < Size;)
            {
                if (Size - I < sizeof(std::uint32_t))
                {
                    return false;
                }
                std::uint32_t Length = this->ReadUInt32(Data + I);
                I += sizeof(std::uint32_t);
                if (Length < sizeof(wchar_t) ||
                    Length > Size - I ||
                    Length % sizeof(wchar_t) ||
                    this->ReadUInt16(Data + I + Length - sizeof(wchar_t)))
                {
                    return false;
                }
                Members.push_back(::MakeStringItem(
                    Value,
                    Parent,
                    Index++,
                    Offset + I,
                    Length - sizeof(wchar_t)));
                I += Length;
            }
            return true;
        }

        bool ParseComposite(
            HiveItem const& Item,
            _In_ const std::uint8_t* Data,
            _In_ std::uint32_t Size,
            std::vector<HiveItem>& Members)
        {
            const std::uint32_t HeaderSize =
                offsetof(APPLICATION_DATA_COMPOSITE_ENTRY, Name);
            const std::uint32_t Mask = APPLICATION_DATA_COMPOSITE_ALIGNMENT - 1;
            std::set<std::wstring> Keys;
            HiveNames Names(::CompareNames);
            for (std::uint32_t Offset = 0; Offset < Size;)
            {
                if (Size - Offset < HeaderSize)
                {
                    return false;
                }
                APPLICATION_DATA_COMPOSITE_ENTRY Entry = {};
                std::memcpy(&Entry, Data + Offset, HeaderSize);
                std::uint32_t Length = this->ReadUInt32(&Entry.Size);
                std::uint32_t Count = this->ReadUInt32(&Entry.NameLength);
                std::uint32_t Kind = this->ReadUInt32(&Entry.Type);
                if (!Count ||
                    Count > APPLICATION_DATA_MAX_NAME_LENGTH ||
                    !Kind ||
                    Kind == APPLICATION_DATA_COMPOSITE ||
                    Kind == APPLICATION_DATA_MEMBER_COMPOSITE_ARRAY ||
                    Kind > APPLICATION_DATA_MEMBER_RECT_ARRAY ||
                    Length > Size - Offset)
                {
                    return false;
                }
                std::uint32_t NameSize = (Count + 1) * sizeof(wchar_t);
                std::uint32_t Start = HeaderSize + NameSize;
                std::uint32_t Aligned = (Length + Mask) & ~Mask;
                if (Start >= Length ||
                    Aligned > Size - Offset ||
                    Length - Start > APPLICATION_DATA_MAX_VALUE_SIZE ||
                    this->ReadUInt16(Data + Offset + Start - sizeof(wchar_t)))
                {
                    return false;
                }
                HiveItem Member;
                const std::uint8_t* Name = Data + Offset + HeaderSize;
                for (std::uint32_t I = 0; I < Count; ++I)
                {
                    Member.Name += this->ReadUInt16(Name + I * sizeof(wchar_t));
                }
                if (Member.Name.find(L'\0') != std::wstring::npos ||
                    !Keys.insert(Member.Name).second)
                {
                    return false;
                }
                // Member arrays reserve a slot for the composite type.
                Member.IsArray = Kind > APPLICATION_DATA_MEMBER_ARRAY_BASE;
                Member.Element = Member.IsArray
                    ? Kind - APPLICATION_DATA_MEMBER_ARRAY_BASE
                    : Kind;
                Member.Parent = static_cast<std::uint32_t>(
                    this->m_Items.size());
                Member.DataSize = Length - Start;
                Member.IsDirectory = Member.IsArray &&
                    Member.Element == APPLICATION_DATA_STRING;
                ::SetItemName(Member, Offset, Names);
                std::uint32_t Bytes = Member.DataSize;
                const std::uint8_t* Payload = Data + Offset + Start;
                if (Member.IsDirectory)
                {
                    Members.push_back(std::move(Member));
                    if (!this->ParseStringArray(
                        Item,
                        Payload,
                        Offset + Start,
                        Bytes,
                        Members))
                    {
                        return false;
                    }
                }
                else
                {
                    if (Member.Element == APPLICATION_DATA_STRING)
                    {
                        if (Bytes % sizeof(wchar_t) ||
                            this->ReadUInt16(Payload + Bytes - sizeof(wchar_t)))
                        {
                            return false;
                        }
                        Bytes -= sizeof(wchar_t);
                        Member.Format = HiveValueFormat::Utf16;
                        Member.Size = Bytes + sizeof(g_Utf16Bom);
                    }
                    else if (!::SetNumberSize(Member, Bytes) ||
                        (Member.Element == APPLICATION_DATA_BOOLEAN &&
                            !this->CheckBooleans(Payload, Bytes)))
                    {
                        return false;
                    }
                    ::SliceValue(Item, Offset + Start, Bytes, Member);
                    Members.push_back(std::move(Member));
                }
                Offset += Aligned;
            }
            return true;
        }

        std::string FormatInteger(
            _In_ std::uint32_t Type,
            _In_ const std::uint8_t* Data)
        {
            if (Type == REG_QWORD)
            {
                std::uint64_t Number = this->ReadUInt64(Data);
                return Mile::FormatString("0x%016llx (%llu)", Number, Number);
            }
            std::uint32_t Number = Type == REG_DWORD
                ? this->ReadUInt32(Data)
                : ::MoMileFixedIntegerReadBigEndian32(Data);
            return Mile::FormatString("0x%08x (%u)", Number, Number);
        }

        std::string FormatElement(
            _In_ std::uint32_t Element,
            _In_ const std::uint8_t* Data)
        {
            switch (Element)
            {
            case APPLICATION_DATA_GUID:
            {
                GUID Id = {};
                Id.Data1 = this->ReadUInt32(Data);
                Id.Data2 = this->ReadUInt16(Data + 4);
                Id.Data3 = this->ReadUInt16(Data + 6);
                std::memcpy(Id.Data4, Data + 8, sizeof(Id.Data4));
                wchar_t String[39];
                if (!::StringFromGUID2(Id, String, ARRAYSIZE(String)))
                {
                    return std::string();
                }
                return Mile::ToString(CP_UTF8, String);
            }
            case APPLICATION_DATA_POINT:
            case APPLICATION_DATA_SIZE:
                return Mile::FormatString(
                    "(0x%08X, 0x%08X)",
                    this->ReadUInt32(Data),
                    this->ReadUInt32(Data + 4));
            case APPLICATION_DATA_RECT:
                return Mile::FormatString(
                    "(0x%08X, 0x%08X, 0x%08X, 0x%08X)",
                    this->ReadUInt32(Data),
                    this->ReadUInt32(Data + 4),
                    this->ReadUInt32(Data + 8),
                    this->ReadUInt32(Data + 12));
            }
            switch (g_SettingTypeWidths[Element - APPLICATION_DATA_UINT8])
            {
            case 1:
                return Mile::FormatString(
                    "0x%02X",
                    static_cast<unsigned>(this->ReadUInt8(Data)));
            case 2:
                return Mile::FormatString(
                    "0x%04X",
                    static_cast<unsigned>(this->ReadUInt16(Data)));
            case 4:
                return Mile::FormatString("0x%08X", this->ReadUInt32(Data));
            case 8:
                return Mile::FormatString("0x%016llX", this->ReadUInt64(Data));
            default:
                return std::string();
            }
        }

        HRESULT ExtractNumbers(
            HiveItem const& Item,
            _In_opt_ ISequentialOutStream* OutputStream,
            _In_ IProgress* Progress,
            _In_ UINT64 Previous,
            _Out_ PUINT64 Processed,
            _Out_ PINT32 OperationResult)
        {
            *Processed = 0;
            *OperationResult = SevenZipExtractOperationResultDataError;
            // All element widths divide the buffer size, not the cell size.
            BYTE Buffer[64 * 1024];
            std::size_t Index = 0;
            std::uint32_t Offset = 0;
            std::string Text;
            do
            {
                std::uint32_t Size = 0;
                while (Index < Item.Blocks.size() && Size < sizeof(Buffer))
                {
                    auto const& Block = Item.Blocks[Index];
                    std::uint32_t Count = static_cast<std::uint32_t>(MO_MIN(
                        Block.Size - Offset,
                        sizeof(Buffer) - Size));
                    HRESULT hr = this->ReadFileStream(
                        Block.Offset + Offset,
                        Buffer + Size,
                        Count);
                    if (S_FALSE == hr)
                    {
                        return S_OK;
                    }
                    if (S_OK != hr)
                    {
                        return hr;
                    }
                    Size += Count;
                    Offset += Count;
                    if (Offset == Block.Size)
                    {
                        ++Index;
                        Offset = 0;
                    }
                }
                if (!Item.Element)
                {
                    Text = this->FormatInteger(Item.Type, Buffer);
                }
                else
                {
                    if (Item.Element == APPLICATION_DATA_BOOLEAN &&
                        !this->CheckBooleans(Buffer, Size))
                    {
                        return S_OK;
                    }
                    Text.clear();
                    std::uint32_t Width = g_SettingTypeWidths[
                        Item.Element - APPLICATION_DATA_UINT8];
                    if (Item.IsArray && !*Processed)
                    {
                        Text = Size ? "[ " : "[";
                    }
                    for (std::uint32_t I = 0; I < Size; I += Width)
                    {
                        if (*Processed || I)
                        {
                            Text += ", ";
                        }
                        std::string Part = this->FormatElement(
                            Item.Element,
                            Buffer + I);
                        if (Part.empty())
                        {
                            return S_OK;
                        }
                        Text += Part;
                    }
                    if (Item.IsArray && Index == Item.Blocks.size())
                    {
                        Text += Size ? " ]" : "]";
                    }
                }
                if (Text.size() > Item.Size - *Processed)
                {
                    return S_OK;
                }
                if (OutputStream)
                {
                    UINT32 Written = 0;
                    while (Written < Text.size())
                    {
                        UINT32 Done = 0;
                        HRESULT hr = OutputStream->Write(
                            Text.data() + Written,
                            static_cast<UINT32>(Text.size()) - Written,
                            &Done);
                        Written += Done;
                        if (S_OK != hr || !Done)
                        {
                            *Processed += Written;
                            return S_OK == hr ? E_FAIL : hr;
                        }
                    }
                }
                *Processed += Text.size();
                UINT64 Completed = Previous + *Processed;
                HRESULT hr = Progress->SetCompleted(&Completed);
                if (S_OK != hr)
                {
                    return hr;
                }
            } while (Index < Item.Blocks.size());
            if (*Processed == Item.Size)
            {
                *OperationResult = SevenZipExtractOperationResultSuccess;
            }
            return S_OK;
        }

        HRESULT ReadChildren(
            HiveKey const& Key,
            std::vector<HiveKey>& Pending,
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

            HiveNames Names(::CompareNames);
            for (std::uint32_t I = 0; I < Key.SubKeyCount + Key.ValueCount; ++I)
            {
                HiveItem Item;
                Item.Parent = Key.Item;
                std::uint32_t Index = 0;
                std::vector<HiveItem> Members;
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
                    hr = this->ReadValue(Index, Item, Members);
                    if (S_OK != hr)
                    {
                        return hr;
                    }
                }

                ::SetItemName(Item, Index, Names);
                if (Item.Format == HiveValueFormat::Utf16 && !Item.Element)
                {
                    HRESULT hr = this->AddRegistryStrings(Item, OpenCallback);
                    if (S_OK != hr)
                    {
                        return hr;
                    }
                    continue;
                }
                HRESULT hr = this->AddItem(Item, OpenCallback);
                if (S_OK != hr)
                {
                    return hr;
                }
                for (HiveItem& Member : Members)
                {
                    hr = this->AddItem(Member, OpenCallback);
                    if (S_OK != hr)
                    {
                        return hr;
                    }
                }
            }
            return S_OK;
        }

        HRESULT AddItem(
            HiveItem& Item,
            _In_opt_ IArchiveOpenCallback* OpenCallback)
        {
            this->m_Items.push_back(std::move(Item));
            if (OpenCallback && !(this->m_Items.size() % 1024))
            {
                std::uint64_t Files = this->m_Items.size();
                return OpenCallback->SetCompleted(&Files, nullptr);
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
            std::vector<HiveKey> Pending;
            Pending.push_back(Root);
            while (!Pending.empty())
            {
                HiveKey Key = Pending.back();
                Pending.pop_back();
                hr = this->ReadChildren(Key, Pending, OpenCallback);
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
                bool Key = Item.IsDirectory && !Item.Element &&
                    Item.Type == REG_NONE;
                bool WinRT = Item.Element &&
                    Item.Type >= REG_APPLICATION_DATA_WINRT_BASE;
                if (Key || WinRT)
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
                        ::ValueTypeName(Item).c_str());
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
                if (Item.Size > UINT64_MAX - TotalSize)
                {
                    return E_INVALIDARG;
                }
                TotalSize += Item.Size;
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
                HiveItem const& Item = this->m_Items[ActualIndex];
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
                    if (!OutputStream && !TestMode && !Item.IsDirectory)
                    {
                        TotalCompleted += Item.Size;
                        continue;
                    }
                    hr = ExtractCallback->PrepareOperation(AskMode);
                }

                if (S_OK == hr && Item.Format == HiveValueFormat::Utf16)
                {
                    UINT32 Written = 0;
                    while (!TestMode && Written < sizeof(g_Utf16Bom))
                    {
                        UINT32 Done = 0;
                        hr = OutputStream->Write(
                            g_Utf16Bom + Written,
                            static_cast<UINT32>(sizeof(g_Utf16Bom)) - Written,
                            &Done);
                        if (S_OK != hr || !Done)
                        {
                            hr = S_OK == hr ? E_FAIL : hr;
                            break;
                        }
                        Written += Done;
                    }
                    if (S_OK == hr)
                    {
                        TotalCompleted += sizeof(g_Utf16Bom);
                        hr = ExtractCallback->SetCompleted(&TotalCompleted);
                    }
                }
                INT32 Result = SevenZipExtractOperationResultSuccess;
                UINT64 NumberOfBytesWritten = 0;
                if (S_OK == hr && Item.Format == HiveValueFormat::Ascii)
                {
                    hr = this->ExtractNumbers(
                        Item,
                        TestMode ? nullptr : OutputStream,
                        ExtractCallback,
                        TotalCompleted,
                        &NumberOfBytesWritten,
                        &Result);
                }
                else if (S_OK == hr && !Item.IsDirectory)
                {
                    hr = ::NanaZipCodecsExtractArchiveFileItem(
                        this->m_FileStream,
                        Item.Blocks.data(),
                        Item.Blocks.size(),
                        TestMode ? nullptr : OutputStream,
                        ExtractCallback,
                        TotalCompleted,
                        &NumberOfBytesWritten,
                        &Result);
                    if (S_FALSE == hr &&
                        SevenZipExtractOperationResultUnavailable == Result)
                    {
                        Result = SevenZipExtractOperationResultDataError;
                        hr = S_OK;
                    }
                }
                TotalCompleted += NumberOfBytesWritten;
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
