/*
 * PROJECT:    NanaZip
 * FILE:       NanaZip.Codecs.Archive.Pri.cpp
 * PURPOSE:    Implementation for Package Resource Index readonly support
 *
 * LICENSE:    The MIT License
 *
 * MAINTAINER: MouriNaruto (Kenji.Mouri@outlook.com)
 */

#include "NanaZip.Codecs.h"

#include "NanaZip.Codecs.SevenZipWrapper.h"
#include "NanaZip.Codecs.Specification.Pri.h"

#include <Mile.Mobility.Utilities.FixedInteger.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace
{
    const std::uint32_t g_BufferSize = 1U << 16;
    const BYTE g_Utf8Bom[] = { 0xEF, 0xBB, 0xBF };
    const BYTE g_Utf16Bom[] = { 0xFF, 0xFE };
    // Limit temporary table storage and the expanded path list separately.
    const std::size_t g_MaximumTableSize = 128U << 20;
    const std::size_t g_MaximumNameLength = 64U << 20;
    const std::size_t g_MaximumItems = 1U << 20;

    const char* const g_Magic[] =
    {
        "mrm_pri0",
        "mrm_pri1",
        "mrm_prif",
        "mrm_pri2",
        "mrm_pri3",
        "mrm_vnxt",
        "mrm_test",
    };

    enum PriValueType : std::uint32_t
    {
        PriUtf16String = 0,
        PriUtf16Path = 1,
        PriEmbeddedData = 2,
        PriAsciiString = 3,
        PriUtf8String = 4,
        PriAsciiPath = 5,
        PriUtf8Path = 6
    };

    // QualifierIndex order. A language tag needs no prefix.
    const LPCWSTR g_QualifierPrefixes[] =
    {
        L"",
        L"contrast-",
        L"scale-",
        L"region-",
        L"targetsize-",
        L"layoutdir-",
        L"theme-",
        L"altform-",
        L"dxfl-",
        L"config-",
        L"devicefamily-",
        L"custom-",
    };

    struct PriBuffer
    {
        const std::uint8_t* Data;
        std::size_t Size;
    };

    struct PriSection
    {
        std::uint64_t Offset = 0;
        std::uint32_t Size = 0;
        std::vector<NANAZIP_CODECS_ARCHIVE_BLOCK_RANGE> Values;
        std::wstring MapName;
        std::vector<std::wstring> Names;
        std::vector<std::wstring> QualifierSets;
        std::vector<MRMFILE_DECISION> Decisions;
        std::vector<std::uint16_t> References;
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
    };

    const std::size_t g_PropertyItemsCount =
        sizeof(g_PropertyItems) / sizeof(*g_PropertyItems);

    struct PriItem
    {
        std::wstring Path;
        NANAZIP_CODECS_ARCHIVE_BLOCK_RANGE Block = {};
        std::uint32_t Type = PriEmbeddedData;
        std::uint32_t PackSize = 0;
    };

    PriBuffer GetItemBom(PriItem const& Item)
    {
        PriBuffer Bom = {};
        if (Item.Type == PriUtf16String)
        {
            Bom.Data = g_Utf16Bom;
            Bom.Size = sizeof(g_Utf16Bom);
        }
        else if (Item.Type == PriUtf8String)
        {
            Bom.Data = g_Utf8Bom;
            Bom.Size = sizeof(g_Utf8Bom);
        }
        return Bom;
    }

    std::uint64_t GetItemSize(PriItem const& Item)
    {
        return Item.Block.Size + ::GetItemBom(Item).Size;
    }
}

namespace NanaZip::Codecs::Archive
{
    struct Pri : public Mile::ComObject<Pri, IInArchive>
    {
    private:

        IInStream* m_FileStream = nullptr;
        bool m_IsInitialized = false;
        std::uint64_t m_PhysicalSize = 0;
        std::size_t m_NameLength = 0;
        std::vector<PriItem> m_Items;
        std::string m_FileList;
        std::uint32_t m_FileListIndex = UINT32_MAX;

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

        std::int16_t ReadInt16(
            _In_ const void* BaseAddress)
        {
            return static_cast<std::int16_t>(this->ReadUInt16(BaseAddress));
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

        // A variable-length prefix may leave the next array unaligned.
        const std::uint8_t* ReadArray(
            PriBuffer& Buffer,
            _In_ std::size_t Count,
            _In_ std::size_t ElementSize = 1)
        {
            if (Count > Buffer.Size / ElementSize)
            {
                return nullptr;
            }
            const std::uint8_t* Data = Buffer.Data;
            Buffer.Data += Count * ElementSize;
            Buffer.Size -= Count * ElementSize;
            return Data;
        }

        std::wstring SectionType(DEFFILE_SECTION_TYPEID const& Type)
        {
            std::wstring Name;
            for (std::uint8_t Byte : Type.bType)
            {
                if (!Byte)
                {
                    break;
                }
                Name += Byte;
            }
            Name.erase(Name.find_last_not_of(L' ') + 1);
            return Name;
        }

        HRESULT ReadDataItems(PriSection& Section)
        {
            DEFFILE_DATAITEMS_HEADER Header = {};
            if (Section.Size < sizeof(Header))
            {
                return S_FALSE;
            }
            HRESULT hr = this->ReadFileStream(
                Section.Offset,
                &Header,
                sizeof(Header));
            if (S_OK != hr)
            {
                return hr;
            }
            std::uint32_t Flags = this->ReadUInt32(&Header.flags);
            std::uint32_t Small = this->ReadUInt16(&Header.numSmallItems);
            std::uint32_t Large = this->ReadUInt16(&Header.numLargeItems);
            std::uint32_t DataSize = this->ReadUInt32(&Header.cbData);
            if (Flags & DEFFILE_DATAITEMS_EXTENDED_LARGE_ITEMS)
            {
                Large |= Flags & 0x00FF0000U;
            }
            std::size_t Size = Small * sizeof(DEFFILE_DATA_ITEM_SMALL) +
                Large * sizeof(DEFFILE_DATA_ITEM_LARGE);
            if (Small + Large > g_MaximumItems ||
                Size > Section.Size - sizeof(Header) ||
                DataSize > Section.Size - sizeof(Header) - Size)
            {
                return S_FALSE;
            }
            if (!Size)
            {
                return S_OK;
            }
            std::vector<std::uint8_t> Table(Size);
            hr = this->ReadFileStream(
                Section.Offset + sizeof(Header),
                Table.data(),
                Size);
            if (S_OK != hr)
            {
                return hr;
            }
            Section.Values.reserve(Small + Large);
            const std::uint8_t* Entry = Table.data();
            for (std::uint32_t Index = 0; Index < Small + Large; ++Index)
            {
                NANAZIP_CODECS_ARCHIVE_BLOCK_RANGE Range = {};
                if (Index < Small)
                {
                    Range.Offset = this->ReadUInt16(Entry);
                    Range.Size = this->ReadUInt16(
                        Entry + offsetof(DEFFILE_DATA_ITEM_SMALL, cbData));
                    Entry += sizeof(DEFFILE_DATA_ITEM_SMALL);
                }
                else
                {
                    Range.Offset = this->ReadUInt32(Entry);
                    Range.Size = this->ReadUInt32(
                        Entry + offsetof(DEFFILE_DATA_ITEM_LARGE, cbData));
                    Entry += sizeof(DEFFILE_DATA_ITEM_LARGE);
                }
                if (Range.Offset + Range.Size > DataSize)
                {
                    return S_FALSE;
                }
                Range.Offset += Section.Offset + sizeof(Header) + Size;
                Section.Values.push_back(Range);
            }
            return S_OK;
        }

        bool ReadDecisions(
            PriBuffer& Buffer,
            PriSection& Section)
        {
            MRMFILE_DECISION_INFO_HEADER Header = {};
            const std::uint8_t* Data = this->ReadArray(Buffer, sizeof(Header));
            if (!Data)
            {
                return false;
            }
            std::memcpy(&Header, Data, sizeof(Header));
            std::uint32_t Count = this->ReadUInt16(&Header.numDecisions);
            std::uint32_t SetCount = this->ReadUInt16(&Header.numQualifierSets);
            std::uint32_t QualifierCount = this->ReadUInt16(
                &Header.numQualifiers);
            std::uint32_t BaseCount = this->ReadUInt16(
                &Header.numBaseQualifiers);
            std::uint32_t References = this->ReadUInt16(&Header.numReferences);
            std::uint32_t Characters = this->ReadUInt16(&Header.cchLiterals);
            const std::uint8_t* Decisions = this->ReadArray(
                Buffer,
                Count,
                sizeof(MRMFILE_DECISION));
            const std::uint8_t* Sets = this->ReadArray(
                Buffer,
                SetCount,
                sizeof(MRMFILE_QUALIFIER_SET));
            const std::uint8_t* Qualifiers = this->ReadArray(
                Buffer,
                QualifierCount,
                sizeof(MRMFILE_QUALIFIER));
            const std::uint8_t* Bases = this->ReadArray(
                Buffer,
                BaseCount,
                sizeof(MRMFILE_BASE_QUALIFIER));
            const std::uint8_t* Refs = this->ReadArray(
                Buffer,
                References,
                sizeof(std::uint16_t));
            const std::uint8_t* Literals = this->ReadArray(
                Buffer,
                Characters,
                sizeof(wchar_t));
            if (!Decisions ||
                !Sets ||
                !Qualifiers ||
                !Bases ||
                !Refs ||
                !Literals)
            {
                return false;
            }
            Section.References.resize(References);
            for (std::uint16_t& Reference : Section.References)
            {
                Reference = this->ReadUInt16(Refs);
                Refs += sizeof(Reference);
            }

            Section.QualifierSets.resize(SetCount);
            for (std::wstring& Name : Section.QualifierSets)
            {
                std::uint32_t First = this->ReadUInt16(Sets);
                std::uint32_t End = First + this->ReadUInt16(
                    Sets + offsetof(MRMFILE_QUALIFIER_SET, numQualifierRefs));
                Sets += sizeof(MRMFILE_QUALIFIER_SET);
                if (End > References)
                {
                    return false;
                }
                for (std::uint32_t I = First; I < End; ++I)
                {
                    std::uint32_t Index = Section.References[I];
                    if (Index >= QualifierCount)
                    {
                        return false;
                    }
                    std::uint32_t Base = this->ReadUInt16(
                        Qualifiers + Index * sizeof(MRMFILE_QUALIFIER));
                    if (Base >= BaseCount)
                    {
                        return false;
                    }
                    MRMFILE_BASE_QUALIFIER Entry = {};
                    std::memcpy(
                        &Entry,
                        Bases + Base * sizeof(Entry),
                        sizeof(Entry));
                    std::uint32_t Kind = this->ReadUInt16(
                        &Entry.attribute.s.index);
                    std::uint32_t Position = this->ReadUInt32(
                        &Entry.valueOffset);
                    if (!Name.empty())
                    {
                        Name += L'_';
                    }
                    Name += Kind < ARRAYSIZE(g_QualifierPrefixes)
                        ? g_QualifierPrefixes[Kind]
                        : Mile::FormatWideString(L"#%u-", Kind);
                    bool Language = !Kind;
                    while (Position < Characters)
                    {
                        wchar_t Ch = this->ReadUInt16(
                            Literals + Position * sizeof(wchar_t));
                        if (!Ch)
                        {
                            break;
                        }
                        if (Ch == L'-')
                        {
                            Language = false;
                        }
                        if (Language && Ch >= L'A' && Ch <= L'Z')
                        {
                            Ch += L'a' - L'A';
                        }
                        if (Ch < L' ' || ::wcschr(L"<>:\"/\\|?*", Ch))
                        {
                            Ch = L'_';
                        }
                        Name += Ch;
                        ++Position;
                    }
                    if (Position >= Characters ||
                        Name.size() > g_MaximumNameLength - this->m_NameLength)
                    {
                        return false;
                    }
                }
                if (!Name.empty() &&
                    (Name.back() == L'.' || Name.back() == L' '))
                {
                    Name.back() = L'_';
                }
                this->m_NameLength += Name.size();
            }
            Section.Decisions.resize(Count);
            for (MRMFILE_DECISION& Decision : Section.Decisions)
            {
                Decision.firstQualifierSetRef = this->ReadUInt16(Decisions);
                Decision.numQualifierSetRefs = this->ReadUInt16(
                    Decisions +
                    offsetof(MRMFILE_DECISION, numQualifierSetRefs));
                Decisions += sizeof(Decision);
                std::uint32_t End = Decision.firstQualifierSetRef +
                    Decision.numQualifierSetRefs;
                if (End > References)
                {
                    return false;
                }
                for (std::uint32_t Index = Decision.firstQualifierSetRef;
                    Index < End;
                    ++Index)
                {
                    if (Section.References[Index] >= SetCount)
                    {
                        return false;
                    }
                }
            }
            return true;
        }

        bool ReadSchema(
            PriBuffer& Buffer,
            PriSection& Section,
            _In_ bool Extended)
        {
            MRMFILE_HSCHEMA_HEADER_EX Schema = {};
            std::size_t Size = Extended ? sizeof(Schema) :
                sizeof(MRMFILE_HSCHEMA_HEADER);
            if (Buffer.Size < Size)
            {
                return false;
            }
            std::memcpy(&Schema, Buffer.Data, Size);
            Size += this->ReadUInt16(&Schema.numVersions) *
                sizeof(MRMFILE_HSCHEMA_VERSION_INFO);
            Size += this->ReadUInt16(&Schema.cchUniqueId) * sizeof(wchar_t);
            std::uint32_t MapLength = this->ReadUInt16(&Schema.cchSimpleId);
            if (Size + MapLength * sizeof(wchar_t) > Buffer.Size)
            {
                return false;
            }
            for (std::uint32_t I = 0; I < MapLength; ++I)
            {
                wchar_t Ch = this->ReadUInt16(Buffer.Data + Size);
                Size += sizeof(wchar_t);
                if (Ch)
                {
                    if (Ch < L' ' || ::wcschr(L"<>:\"/\\|?*", Ch))
                    {
                        Ch = L'_';
                    }
                    Section.MapName += Ch;
                }
            }
            Section.MapName.erase(Section.MapName.find_last_not_of(L" .") + 1);
            Size = (Size + 3) & ~3ULL;
            if (!this->ReadArray(Buffer, Size))
            {
                return false;
            }
            Extended = Extended &&
                this->SectionType(Schema.hnamesTypeId) == L"[def_hnamesx]";
            DEFFILE_HNAMES_HEADER_EX Names = {};
            Size = Extended ? sizeof(Names) : sizeof(DEFFILE_HNAMES_HEADER);
            if (Size > Buffer.Size)
            {
                return false;
            }
            std::memcpy(&Names, Buffer.Data, Size);
            std::size_t Total = this->ReadUInt32(&Names.cbTotal);
            std::uint32_t ItemCount = this->ReadUInt32(&Names.numItems);
            std::uint32_t NodeCount = this->ReadUInt32(&Names.numNodes);
            std::uint32_t WideCount = this->ReadUInt32(
                &Names.cchUtf16NamesPool);
            std::uint32_t AsciiCount = this->ReadUInt32(
                &Names.cchAsciiNamesPool);
            if (Total < Size ||
                Total > Buffer.Size ||
                ItemCount > g_MaximumItems)
            {
                return false;
            }
            Buffer.Size = Total - Size;
            Buffer.Data += Size;
            const bool Large = this->ReadUInt16(&Names.flags) &
                DEFFILE_HNAMES_FLAGS_LARGE;
            std::size_t NodeSize = Large ? sizeof(DEFFILE_HNAMES_NODE_LARGE) :
                sizeof(DEFFILE_HNAMES_NODE);
            std::size_t ScopeSize = Large ? sizeof(DEFFILE_HNAMES_SCOPE_LARGE) :
                sizeof(DEFFILE_HNAMES_SCOPE);
            std::size_t Width = Large ? sizeof(std::uint32_t) :
                sizeof(std::uint16_t);
            const std::uint8_t* Nodes = this->ReadArray(
                Buffer,
                NodeCount,
                NodeSize);
            if (!Nodes ||
                !this->ReadArray(
                    Buffer,
                    this->ReadUInt32(&Names.numScopes),
                    ScopeSize))
            {
                return false;
            }
            const std::uint8_t* Indices = this->ReadArray(
                Buffer,
                ItemCount,
                Width);
            const std::uint8_t* Wide = this->ReadArray(
                Buffer,
                WideCount,
                sizeof(std::uint16_t));
            const std::uint8_t* Ascii = this->ReadArray(Buffer, AsciiCount);
            if (!Indices || !Wide || !Ascii)
            {
                return false;
            }
            for (std::uint32_t I = 0; I < ItemCount; ++I)
            {
                std::uint32_t Node = Large ? this->ReadUInt32(Indices) :
                    this->ReadUInt16(Indices);
                Indices += Width;
                std::wstring Path;
                std::size_t Remaining = 0;
                // Fill the path backwards. Each parent must consume part of
                // the declared length, which also bounds malformed cycles.
                while (Node)
                {
                    if (Node >= NodeCount)
                    {
                        return false;
                    }
                    const std::uint8_t* Data = Nodes + Node * NodeSize;
                    std::uint32_t FullLength = 0;
                    std::uint32_t Length = 0;
                    std::uint32_t Flags = 0;
                    std::uint32_t Low = 0;
                    std::uint32_t Middle = 0;
                    if (Large)
                    {
                        DEFFILE_HNAMES_NODE_LARGE Entry = {};
                        std::memcpy(&Entry, Data, sizeof(Entry));
                        Node = this->ReadUInt32(&Entry.parentNodeIndex);
                        FullLength = this->ReadUInt16(&Entry.cchFullPath);
                        Length = this->ReadUInt8(&Entry.cchName);
                        Flags = this->ReadUInt8(&Entry.flagsAndNameOffsetHigh);
                        Low = this->ReadUInt16(&Entry.nameOffsetLow);
                        Middle = this->ReadUInt8(&Entry.nameOffsetMiddle);
                    }
                    else
                    {
                        DEFFILE_HNAMES_NODE Entry = {};
                        std::memcpy(&Entry, Data, sizeof(Entry));
                        Node = this->ReadUInt16(&Entry.parentNodeIndex);
                        FullLength = this->ReadUInt16(&Entry.cchFullPath);
                        Length = this->ReadUInt8(&Entry.cchName);
                        Flags = this->ReadUInt8(&Entry.flagsAndNameOffsetHigh);
                        Low = this->ReadUInt16(&Entry.nameOffsetLow);
                    }
                    if (Path.empty())
                    {
                        if (FullLength >
                            g_MaximumNameLength - this->m_NameLength)
                        {
                            return false;
                        }
                        Path.resize(FullLength);
                        Remaining = Path.size();
                        this->m_NameLength += Remaining;
                    }
                    if (!Length || Length > Remaining)
                    {
                        return false;
                    }
                    std::uint32_t Offset = Flags & 15;
                    if (Large)
                    {
                        Offset = (Offset << 8) | Middle;
                    }
                    else
                    {
                        if (Flags & DEFFILE_HNAMES_FLAGS_POOL_SIZE_2MB)
                        {
                            Offset |= 16;
                        }
                        if (Flags & DEFFILE_HNAMES_FLAGS_POOL_SIZE_4MB)
                        {
                            Offset |= 32;
                        }
                    }
                    Offset = (Offset << 16) | Low;
                    bool Narrow = Flags & DEFFILE_HNAMES_FLAGS_NAME_IS_ASCII;
                    std::uint32_t PoolSize = Narrow ? AsciiCount : WideCount;
                    if (Offset > PoolSize || Length > PoolSize - Offset)
                    {
                        return false;
                    }
                    Remaining -= Length;
                    for (std::uint32_t J = 0; J < Length; ++J)
                    {
                        wchar_t Ch = Narrow
                            ? this->ReadUInt8(Ascii + Offset + J)
                            : this->ReadUInt16(
                                Wide + (Offset + J) * sizeof(std::uint16_t));
                        if (Ch < L' ' || ::wcschr(L"<>:\"/\\|?*", Ch))
                        {
                            Ch = L'_';
                        }
                        Path[Remaining + J] = Ch;
                    }
                    wchar_t& Last = Path[Remaining + Length - 1];
                    if (Last == L'.' || Last == L' ')
                    {
                        Last = L'_';
                    }
                    if (Node)
                    {
                        if (!Remaining)
                        {
                            return false;
                        }
                        Path[--Remaining] = L'\\';
                    }
                }
                if (Remaining || Path.empty())
                {
                    return false;
                }
                Section.Names.push_back(std::move(Path));
            }
            return true;
        }

        HRESULT TrimStringTerminator(
            PriItem& Item,
            _In_opt_ const std::uint8_t* Data)
        {
            bool Wide = Item.Type == PriUtf16String;
            std::size_t Width = Wide ? sizeof(wchar_t) : sizeof(char);
            if (!Item.PackSize || Item.PackSize % Width)
            {
                return S_OK;
            }

            std::size_t LastOffset = Item.PackSize - Width;
            std::uint8_t Buffer[sizeof(wchar_t)];
            if (Data)
            {
                Data += LastOffset;
            }
            else
            {
                HRESULT hr = this->ReadFileStream(
                    Item.Block.Offset + LastOffset,
                    Buffer,
                    Width);
                if (S_OK != hr)
                {
                    return hr;
                }
                Data = Buffer;
            }
            std::uint16_t Last = Wide
                ? this->ReadUInt16(Data) : this->ReadUInt8(Data);
            if (!Last)
            {
                Item.Block.Size = LastOffset;
            }
            return S_OK;
        }

        bool AppendFilePath(
            _In_ std::uint32_t Type,
            _In_ const std::uint8_t* Data,
            _In_ std::size_t Size)
        {
            const char* Path = reinterpret_cast<const char*>(Data);
            std::size_t Length = Size;
            std::string Utf8;
            if (Type == PriUtf16Path)
            {
                if (Size % sizeof(wchar_t))
                {
                    return false;
                }
                std::wstring Wide(Size / sizeof(wchar_t), L'\0');
                for (wchar_t& Ch : Wide)
                {
                    Ch = this->ReadUInt16(Data);
                    Data += sizeof(wchar_t);
                }
                Utf8 = Mile::ToString(CP_UTF8, Wide);
                Path = Utf8.data();
                Length = Utf8.size();
            }
            if (Length && !Path[Length - 1])
            {
                --Length;
            }
            if (!Length)
            {
                return false;
            }
            for (std::size_t I = 0; I < Length; ++I)
            {
                std::uint8_t Ch = this->ReadUInt8(Path + I);
                if (!Ch ||
                    Ch == '\r' ||
                    Ch == '\n' ||
                    (Type == PriAsciiPath && Ch > 0x7F))
                {
                    return false;
                }
            }
            this->m_FileList.append(Path, Length);
            this->m_FileList += "\r\n";
            return true;
        }

        HRESULT ReadMap(
            PriBuffer& Buffer,
            _In_ std::uint32_t Index,
            std::vector<PriSection> const& Sections,
            _In_ bool MultipleMaps,
            std::size_t& CandidateCount)
        {
            const std::uint8_t* Start = Buffer.Data;
            MRMFILE_RESOURCE_MAP_HEADER Header = {};
            if (!this->ReadArray(Buffer, sizeof(Header)))
            {
                return S_FALSE;
            }
            std::memcpy(&Header, Start, sizeof(Header));
            std::uint32_t SchemaSize = this->ReadUInt16(&Header.cbSchemaRef);
            std::uint32_t TypeCount = this->ReadUInt16(
                &Header.numResourceValueTypes);
            std::size_t DirCount = this->ReadUInt16(&Header.numDirEntries);
            std::size_t RangeCount = this->ReadUInt16(&Header.numRanges);
            std::size_t ItemCount = this->ReadUInt16(&Header.numItems);
            std::uint32_t ValueCount = this->ReadUInt32(&Header.numValues);
            std::uint32_t InternalSize = this->ReadUInt32(
                &Header.cbInternalValueData);
            std::uint32_t LargeSize = this->ReadUInt32(&Header.cbLargeItemData);
            std::uint32_t EnvironmentSize = this->ReadUInt16(
                &Header.cbEnvironmentRefs);
            if (ValueCount > g_MaximumItems ||
                !this->ReadArray(Buffer, EnvironmentSize))
            {
                return S_FALSE;
            }
            // Language packs can keep an empty schema section and only
            // supply a reference. Preserve the local values by resource ID.
            const PriSection* Schema = nullptr;
            std::size_t NameCount = 0;
            if (SchemaSize)
            {
                MRMFILE_HSCHEMA_REF Reference = {};
                const std::uint8_t* Data = this->ReadArray(Buffer, SchemaSize);
                if (!Data || SchemaSize < sizeof(Reference))
                {
                    return S_FALSE;
                }
                std::memcpy(&Reference, Data, sizeof(Reference));
                if (this->ReadUInt16(&Reference.cchUniqueId) >
                    (SchemaSize - sizeof(Reference)) / sizeof(wchar_t))
                {
                    return S_FALSE;
                }
                NameCount = this->ReadUInt32(&Reference.version.numItems);
            }
            else
            {
                std::size_t Section = static_cast<std::size_t>(
                    this->ReadInt16(&Header.schemaSectionIndex));
                if (Section >= Sections.size())
                {
                    return S_FALSE;
                }
                Schema = &Sections[Section];
                NameCount = Schema->Names.size();
            }
            const std::uint8_t* Types = this->ReadArray(
                Buffer,
                TypeCount,
                sizeof(DEF_ATOM));
            const std::uint8_t* Dir = this->ReadArray(
                Buffer,
                DirCount,
                sizeof(MRMFILE_MAP_DIR_ENTRY));
            const std::uint8_t* Ranges = this->ReadArray(
                Buffer,
                RangeCount,
                sizeof(MRMFILE_MAP_RANGE));
            const std::uint8_t* Items = this->ReadArray(
                Buffer,
                ItemCount,
                sizeof(MRMFILE_MAP_ITEM));
            if (!Types || !Dir || !Ranges || !Items)
            {
                return S_FALSE;
            }
            std::size_t NumDirs = DirCount;
            std::size_t NumRanges = RangeCount;
            std::size_t NumItems = ItemCount;
            const std::uint8_t* LargeDir = nullptr;
            const std::uint8_t* LargeRanges = nullptr;
            const std::uint8_t* LargeItems = nullptr;
            if (LargeSize)
            {
                MRMFILE_RESOURCE_MAP_HEADER_LARGE Large = {};
                PriBuffer Extra = {};
                Extra.Size = LargeSize;
                Extra.Data = this->ReadArray(Buffer, Extra.Size);
                if (!Extra.Data || Extra.Size < sizeof(Large))
                {
                    return S_FALSE;
                }
                std::memcpy(&Large, Extra.Data, sizeof(Large));
                Extra.Data += sizeof(Large);
                Extra.Size -= sizeof(Large);
                NumDirs += this->ReadUInt32(&Large.numDirEntries);
                NumRanges += this->ReadUInt32(&Large.numRanges);
                NumItems += this->ReadUInt32(&Large.numItems);
                LargeDir = this->ReadArray(
                    Extra,
                    NumDirs - DirCount,
                    sizeof(MRMFILE_MAP_DIR_ENTRY_LARGE));
                LargeRanges = this->ReadArray(
                    Extra,
                    NumRanges - RangeCount,
                    sizeof(MRMFILE_MAP_RANGE_LARGE));
                LargeItems = this->ReadArray(
                    Extra,
                    NumItems - ItemCount,
                    sizeof(MRMFILE_MAP_ITEM_LARGE));
                if (!LargeDir || !LargeRanges || !LargeItems)
                {
                    return S_FALSE;
                }
            }
            std::uint16_t Flags = this->ReadUInt16(&Header.flags);
            std::size_t Width = Flags & MRMFILE_RESOURCE_MAP_BUILD_LARGE_VALUE
                ? sizeof(MRMFILE_MAP_VALUE_LARGE) : sizeof(MRMFILE_MAP_VALUE);
            const std::uint8_t* Values = this->ReadArray(
                Buffer,
                ValueCount,
                Width);
            if (!Values || InternalSize > Buffer.Size)
            {
                return S_FALSE;
            }
            std::size_t DecisionSection = static_cast<std::size_t>(
                this->ReadInt16(&Header.decisionInfoSectionIndex));
            if (DecisionSection >= Sections.size())
            {
                return S_FALSE;
            }
            auto const& Info = Sections[DecisionSection];
            std::vector<std::uint8_t> PathData;
            std::size_t Processed = 0;
            for (std::size_t I = 0; I < NumDirs; ++I)
            {
                std::uint32_t Name = 0;
                std::size_t Reference = 0;
                if (I < DirCount)
                {
                    MRMFILE_MAP_DIR_ENTRY Entry = {};
                    std::memcpy(&Entry, Dir, sizeof(Entry));
                    Dir += sizeof(Entry);
                    Name = this->ReadUInt16(&Entry.itemIndex);
                    Reference = this->ReadUInt16(&Entry.rangeOrItemOffset);
                }
                else
                {
                    MRMFILE_MAP_DIR_ENTRY_LARGE Entry = {};
                    std::memcpy(&Entry, LargeDir, sizeof(Entry));
                    LargeDir += sizeof(Entry);
                    Name = this->ReadUInt32(&Entry.itemIndex);
                    Reference = this->ReadUInt32(&Entry.rangeOrItemOffset);
                }
                std::size_t Count = 1;
                std::size_t First = 0;
                if (Reference < RangeCount)
                {
                    MRMFILE_MAP_RANGE Range = {};
                    std::memcpy(
                        &Range,
                        Ranges + Reference * sizeof(Range),
                        sizeof(Range));
                    Count = this->ReadUInt16(&Range.numItems);
                    First = this->ReadUInt16(&Range.firstItemOffset);
                }
                else if (Reference < NumRanges)
                {
                    MRMFILE_MAP_RANGE_LARGE Range = {};
                    std::memcpy(
                        &Range,
                        LargeRanges + (Reference - RangeCount) * sizeof(Range),
                        sizeof(Range));
                    Count = this->ReadUInt32(&Range.numItems);
                    First = this->ReadUInt32(&Range.firstItemOffset);
                }
                else
                {
                    First = Reference - NumRanges;
                }
                if (First + Count > NumItems ||
                    Name + Count > NameCount ||
                    Processed + Count > NumItems)
                {
                    return S_FALSE;
                }
                Processed += Count;
                for (std::size_t J = 0; J < Count; ++J)
                {
                    std::size_t Slot = First + J;
                    std::uint32_t Decision = 0;
                    std::uint32_t ValueIndex = 0;
                    if (Slot < ItemCount)
                    {
                        MRMFILE_MAP_ITEM Item = {};
                        std::memcpy(
                            &Item,
                            Items + Slot * sizeof(Item),
                            sizeof(Item));
                        Decision = this->ReadUInt16(&Item.decisionIndex);
                        ValueIndex = this->ReadUInt16(
                            &Item.firstCandidateValueOffset);
                    }
                    else
                    {
                        MRMFILE_MAP_ITEM_LARGE Item = {};
                        std::memcpy(
                            &Item,
                            LargeItems + (Slot - ItemCount) * sizeof(Item),
                            sizeof(Item));
                        Decision = this->ReadUInt16(&Item.decisionIndex);
                        ValueIndex = this->ReadUInt32(
                            &Item.firstCandidateValueOffset);
                    }
                    if (Decision >= Info.Decisions.size())
                    {
                        return S_FALSE;
                    }
                    auto const& Choice = Info.Decisions[Decision];
                    if (!Choice.numQualifierSetRefs)
                    {
                        continue;
                    }
                    if (ValueIndex > ValueCount ||
                        Choice.numQualifierSetRefs > ValueCount - ValueIndex)
                    {
                        return S_FALSE;
                    }
                    for (std::uint32_t K = 0;
                        K < Choice.numQualifierSetRefs;
                        ++K, ++ValueIndex)
                    {
                        MRMFILE_MAP_VALUE_LARGE Value = {};
                        std::memcpy(&Value, Values + Width * ValueIndex, Width);
                        std::uint32_t TypeIndex = this->ReadUInt8(
                            &Value.resourceValueTypeOffset);
                        if (TypeIndex >= TypeCount)
                        {
                            return S_FALSE;
                        }
                        PriItem Item;
                        const std::uint8_t* Data = nullptr;
                        std::uint8_t Locator = this->ReadUInt8(
                            &Value.valueLocatorType);
                        std::uint32_t Detail = this->ReadUInt16(&Value.detail);
                        std::uint32_t Data1 = this->ReadUInt16(&Value.data1);
                        std::uint32_t Data2 = this->ReadUInt16(&Value.data2);
                        if (MRMFILE_MAP_VALUE_LOCATOR_INTERNAL == Locator)
                        {
                            std::uint32_t Local = Data1 | (Data2 << 16);
                            if (Local > InternalSize ||
                                Detail > InternalSize - Local)
                            {
                                return S_FALSE;
                            }
                            Data = Buffer.Data + Local;
                            Item.Block.Offset = Sections[Index].Offset +
                                (Data - Start);
                            Item.Block.Size = Detail;
                        }
                        else if (!Detail &&
                            MRMFILE_MAP_VALUE_LOCATOR_DATA_ITEM == Locator)
                        {
                            std::uint32_t Data3 = this->ReadUInt16(
                                &Value.data3);
                            std::uint32_t Id = Data1 | (Data3 << 16);
                            if (Data2 >= Sections.size() ||
                                Id >= Sections[Data2].Values.size())
                            {
                                return S_FALSE;
                            }
                            Item.Block = Sections[Data2].Values[Id];
                        }
                        else
                        {
                            continue;
                        }
                        if (++CandidateCount > g_MaximumItems)
                        {
                            return S_FALSE;
                        }
                        Item.Type = this->ReadUInt32(
                            Types + TypeIndex * sizeof(DEF_ATOM) +
                            offsetof(DEF_ATOM, s.index));
                        Item.PackSize = static_cast<std::uint32_t>(
                            Item.Block.Size);
                        bool IsString = Item.Type == PriUtf16String ||
                            Item.Type == PriAsciiString ||
                            Item.Type == PriUtf8String;
                        bool IsPath = Item.Type == PriUtf16Path ||
                            Item.Type == PriAsciiPath ||
                            Item.Type == PriUtf8Path;
                        if (IsString)
                        {
                            HRESULT hr = this->TrimStringTerminator(Item, Data);
                            if (S_OK != hr)
                            {
                                return hr;
                            }
                        }
                        else if (IsPath && Item.Block.Size)
                        {
                            std::size_t Size = Item.Block.Size;
                            std::size_t Length = Item.Type == PriUtf16Path
                                ? Size / sizeof(wchar_t) : Size;
                            if (Length >
                                g_MaximumNameLength - this->m_NameLength)
                            {
                                return S_FALSE;
                            }
                            this->m_NameLength += Length;
                            if (!Data)
                            {
                                PathData.resize(Size);
                                HRESULT hr = this->ReadFileStream(
                                    Item.Block.Offset,
                                    PathData.data(),
                                    Size);
                                if (S_OK != hr)
                                {
                                    return hr;
                                }
                                Data = PathData.data();
                            }
                            // Keep an invalid path as its original value.
                            if (this->AppendFilePath(Item.Type, Data, Size))
                            {
                                continue;
                            }
                        }
                        if (MultipleMaps && Schema && !Schema->MapName.empty())
                        {
                            Item.Path = Schema->MapName + L"\\";
                        }
                        Item.Path += Schema ? Schema->Names[Name + J] :
                            Mile::FormatWideString(L"#%zu", Name + J);
                        std::uint32_t Set =
                            Info.References[Choice.firstQualifierSetRef + K];
                        auto const& Qualifiers = Info.QualifierSets[Set];
                        if (!Qualifiers.empty() ||
                            Choice.numQualifierSetRefs > 1)
                        {
                            Item.Path += L'\\';
                            Item.Path += Qualifiers.empty()
                                ? L"[Default]"
                                : Qualifiers;
                            if (Item.Type == PriEmbeddedData)
                            {
                                Item.Path += L".bin";
                            }
                            else if (IsString)
                            {
                                Item.Path += L".txt";
                            }
                        }
                        if (Item.Path.size() >
                            g_MaximumNameLength - this->m_NameLength)
                        {
                            return S_FALSE;
                        }
                        this->m_NameLength += Item.Path.size();
                        this->m_Items.push_back(std::move(Item));
                    }
                }
            }
            return S_OK;
        }

        HRESULT OpenImage(_In_opt_ IArchiveOpenCallback* OpenCallback)
        {
            DEFFILE_HEADER Header = {};
            HRESULT hr = this->ReadFileStream(0, &Header, sizeof(Header));
            if (S_OK != hr)
            {
                return hr;
            }
            bool Recognized = false;
            for (const char* Magic : g_Magic)
            {
                if (!std::memcmp(
                    Header.magic.bMagic,
                    Magic,
                    sizeof(Header.magic)))
                {
                    Recognized = true;
                    break;
                }
            }
            std::size_t Size = this->ReadUInt32(&Header.cbTotal);
            std::int16_t Count = this->ReadInt16(&Header.sizeToc);
            std::size_t TocOffset = this->ReadUInt32(&Header.tocOffset);
            std::size_t DataOffset = this->ReadUInt32(
                &Header.sectionDataOffset);
            std::uint16_t Version = this->ReadUInt16(&Header.majorVersion);
            if (!Recognized ||
                DEFFILE_VERSION_MAJOR != Version ||
                Size < sizeof(Header) + sizeof(DEFFILE_TRAILER) ||
                Size > this->m_PhysicalSize ||
                Count <= 0 ||
                TocOffset < sizeof(Header) ||
                TocOffset % DEFFILE_DEFAULT_ALIGN ||
                DataOffset % DEFFILE_DEFAULT_ALIGN ||
                TocOffset > DataOffset ||
                Count * sizeof(DEFFILE_TOC_ENTRY) > DataOffset - TocOffset ||
                DataOffset >= Size - sizeof(DEFFILE_TRAILER))
            {
                return S_FALSE;
            }
            this->m_PhysicalSize = Size;
            DEFFILE_TRAILER Trailer = {};
            Size -= sizeof(Trailer);
            hr = this->ReadFileStream(Size, &Trailer, sizeof(Trailer));
            if (S_OK != hr)
            {
                return hr;
            }
            if (DEFFILE_FILE_END_MARKER != this->ReadUInt32(&Trailer.marker) ||
                this->ReadUInt32(&Trailer.cbTotal) != this->m_PhysicalSize ||
                std::memcmp(
                    &Trailer.magic,
                    &Header.magic,
                    sizeof(Header.magic)))
            {
                return S_FALSE;
            }
            std::vector<DEFFILE_TOC_ENTRY> Table(Count);
            hr = this->ReadFileStream(
                TocOffset,
                Table.data(),
                Table.size() * sizeof(Table[0]));
            if (S_OK != hr)
            {
                return hr;
            }
            std::vector<PriSection> Sections(Table.size());
            std::vector<std::uint8_t> Data;
            std::size_t Metadata = 0;
            std::vector<std::uint32_t> Maps;
            for (std::uint32_t Index = 0; Index < Table.size(); ++Index)
            {
                DEFFILE_TOC_ENTRY const& Entry = Table[Index];
                std::size_t Length = this->ReadUInt32(&Entry.cbSectionTotal);
                std::size_t Offset = this->ReadUInt32(&Entry.offset);
                if (!Length && !Offset)
                {
                    continue;
                }
                DEFFILE_SECTION_HEADER Start = {};
                DEFFILE_SECTION_TRAILER End = {};
                if (Length < sizeof(Start) + sizeof(End) ||
                    Offset > Size - DataOffset ||
                    Length > Size - DataOffset - Offset ||
                    Length % DEFFILE_DEFAULT_ALIGN)
                {
                    return S_FALSE;
                }
                Offset += DataOffset;
                hr = this->ReadFileStream(Offset, &Start, sizeof(Start));
                if (S_OK == hr)
                {
                    hr = this->ReadFileStream(
                        Offset + Length - sizeof(End),
                        &End,
                        sizeof(End));
                }
                if (S_OK != hr)
                {
                    return hr;
                }
                if (std::memcmp(&Start.type, &Entry.type, sizeof(Entry.type)) ||
                    this->ReadUInt32(&Start.qualifier) !=
                        this->ReadUInt32(&Entry.qualifier) ||
                    this->ReadUInt16(&Start.flags) !=
                        this->ReadUInt16(&Entry.flags) ||
                    this->ReadUInt16(&Start.sectionFlags) !=
                        this->ReadUInt16(&Entry.sectionFlags) ||
                    this->ReadUInt32(&Start.cbSectionTotal) != Length ||
                    this->ReadUInt32(&End.cbSectionTotal) != Length ||
                    this->ReadUInt32(&End.marker) != DEFFILE_SECTION_END_MARKER)
                {
                    return S_FALSE;
                }
                PriSection& Section = Sections[Index];
                Section.Offset = Offset + sizeof(Start);
                Section.Size = static_cast<std::uint32_t>(
                    Length - sizeof(Start) - sizeof(End));
                std::wstring Type = this->SectionType(Entry.type);
                bool Map = Type == L"[mrm_res_map__]" ||
                    Type == L"[mrm_res_map2_]" ||
                    Type == L"[mrm_res_map3_]";
                bool Schema = Type == L"[mrm_hschema]" ||
                    Type == L"[mrm_hschemaex]";
                if (Type == L"[mrm_dataitem]")
                {
                    hr = this->ReadDataItems(Section);
                    if (S_OK != hr)
                    {
                        return hr;
                    }
                    Metadata += Section.Values.size() *
                        sizeof(NANAZIP_CODECS_ARCHIVE_BLOCK_RANGE);
                    if (Metadata > g_MaximumTableSize)
                    {
                        return S_FALSE;
                    }
                }
                else if (Map ||
                    Type == L"[mrm_decn_info]" ||
                    (Schema && Section.Size))
                {
                    if (!Section.Size ||
                        Section.Size > g_MaximumTableSize - Metadata)
                    {
                        return S_FALSE;
                    }
                    Metadata += Section.Size;
                    if (Map)
                    {
                        Maps.push_back(Index);
                    }
                    else
                    {
                        Data.resize(Section.Size);
                        hr = this->ReadFileStream(
                            Section.Offset,
                            Data.data(),
                            Data.size());
                        if (S_OK != hr)
                        {
                            return hr;
                        }
                        PriBuffer Buffer = {};
                        Buffer.Data = Data.data();
                        Buffer.Size = Data.size();
                        bool Valid = Schema
                            ? this->ReadSchema(
                                Buffer,
                                Section,
                                Type == L"[mrm_hschemaex]")
                            : this->ReadDecisions(Buffer, Section);
                        if (!Valid)
                        {
                            return S_FALSE;
                        }
                    }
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

            // Maps can refer to sections on either side of their TOC entry.
            std::size_t CandidateCount = 0;
            for (std::uint32_t Index : Maps)
            {
                PriSection const& Section = Sections[Index];
                Data.resize(Section.Size);
                hr = this->ReadFileStream(
                    Section.Offset,
                    Data.data(),
                    Data.size());
                if (S_OK != hr)
                {
                    return hr;
                }
                PriBuffer Buffer = {};
                Buffer.Data = Data.data();
                Buffer.Size = Data.size();
                hr = this->ReadMap(
                    Buffer,
                    Index,
                    Sections,
                    Maps.size() > 1,
                    CandidateCount);
                if (S_OK != hr)
                {
                    return hr;
                }
                if (Index == Maps.back() && !this->m_FileList.empty())
                {
                    this->m_FileListIndex = static_cast<std::uint32_t>(
                        this->m_Items.size());
                    PriItem Item;
                    Item.Path = L"[FileList].txt";
                    Item.Type = PriUtf8String;
                    Item.Block.Size = this->m_FileList.size();
                    this->m_Items.push_back(std::move(Item));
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
            return Metadata ? S_OK : S_FALSE;
        }

    public:

        Pri()
        {
        }

        virtual ~Pri()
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
            this->m_NameLength = 0;
            this->m_Items.clear();
            std::string().swap(this->m_FileList);
            this->m_FileListIndex = UINT32_MAX;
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

            PriItem const& Item = this->m_Items[Index];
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
                Value->uhVal.QuadPart = ::GetItemSize(Item);
                Value->vt = VT_UI8;
                break;
            }
            case SevenZipArchivePackSize:
            {
                Value->uhVal.QuadPart = Item.PackSize;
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
                TotalSize += ::GetItemSize(this->m_Items[ActualIndex]);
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
                PriItem const& Item = this->m_Items[ActualIndex];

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
                        TotalCompleted += ::GetItemSize(Item);
                        continue;
                    }
                    hr = ExtractCallback->PrepareOperation(AskMode);
                }

                PriBuffer Bom = ::GetItemBom(Item);
                if (S_OK == hr && Bom.Size)
                {
                    UINT32 Written = 0;
                    while (!TestMode && Written < Bom.Size)
                    {
                        UINT32 Done = 0;
                        hr = OutputStream->Write(
                            Bom.Data + Written,
                            static_cast<UINT32>(Bom.Size) - Written,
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
                        TotalCompleted += Bom.Size;
                        hr = ExtractCallback->SetCompleted(&TotalCompleted);
                    }
                }
                INT32 Result = SevenZipExtractOperationResultSuccess;
                if (S_OK == hr && ActualIndex != this->m_FileListIndex)
                {
                    UINT64 NumberOfBytesWritten = 0;
                    hr = ::NanaZipCodecsExtractArchiveFileItem(
                        this->m_FileStream,
                        &Item.Block,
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
                    const char* Data = this->m_FileList.data();
                    std::size_t Remaining = this->m_FileList.size();
                    while (S_OK == hr && Remaining)
                    {
                        UINT32 Size = static_cast<UINT32>(
                            MO_MIN(Remaining, g_BufferSize));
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
                Value->bstrVal = ::SysAllocString(L"PRI");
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

    IInArchive* CreatePri()
    {
        return new Pri();
    }
}
