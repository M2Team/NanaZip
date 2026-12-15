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

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace
{
    const std::uint32_t g_BufferSize = 1U << 16;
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

    const LPCWSTR g_ValueTypes[] =
    {
        L"Utf16String",
        L"Utf16Path",
        L"EmbeddedData",
        L"AsciiString",
        L"Utf8String",
        L"AsciiPath",
        L"Utf8Path",
    };

    struct PriBuffer
    {
        const std::uint8_t* Data;
        std::size_t Size;
    };

    struct PriRange
    {
        std::uint64_t Offset;
        std::uint32_t Size;
        bool Referenced = false;
    };

    struct PriSection
    {
        std::uint64_t Offset = 0;
        std::uint32_t Size = 0;
        std::wstring Type;
        std::vector<PriRange> Values;
        std::vector<std::wstring> Names;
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
        std::uint64_t Size = 0;
        std::uint64_t Offset = 0;
    };
}

namespace NanaZip::Codecs::Archive
{
    struct Pri : public Mile::ComObject<Pri, IInArchive>
    {
    private:

        IInStream* m_FileStream = nullptr;
        bool m_IsInitialized = false;
        std::uint64_t m_PhysicalSize = 0;
        LPCWSTR m_Characteristics = nullptr;
        std::size_t m_NameLength = 0;
        std::vector<PriItem> m_Items;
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
                if (Byte < 32 || Byte > 126 || ::wcschr(L"<>:\"/\\|?*", Byte))
                {
                    Byte = '_';
                }
                Name += static_cast<wchar_t>(Byte);
            }
            Name.erase(Name.find_last_not_of(L" .") + 1);
            return Name;
        }

        bool AddItem(
            std::wstring const& Path,
            _In_ std::uint64_t Offset,
            _In_ std::uint32_t Size)
        {
            if (this->m_Items.size() >= g_MaximumItems ||
                Path.size() > g_MaximumNameLength - this->m_NameLength)
            {
                return false;
            }
            this->m_NameLength += Path.size();
            PriItem Item;
            Item.Path = Path;
            Item.Offset = Offset;
            Item.Size = Size;
            this->m_Items.push_back(std::move(Item));
            return true;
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
                sizeof(Header) + Size + DataSize > Section.Size)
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
            const std::uint8_t* Entry = Table.data();
            for (std::uint32_t Index = 0; Index < Small + Large; ++Index)
            {
                PriRange Range = {};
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
            std::uint32_t Sets = this->ReadUInt16(&Header.numQualifierSets);
            std::uint32_t References = this->ReadUInt16(&Header.numReferences);
            const std::uint8_t* Decisions = this->ReadArray(
                Buffer,
                Count,
                sizeof(MRMFILE_DECISION));
            if (!Decisions ||
                !this->ReadArray(Buffer, Sets, sizeof(MRMFILE_QUALIFIER_SET)) ||
                !this->ReadArray(
                    Buffer,
                    this->ReadUInt16(&Header.numQualifiers),
                    sizeof(MRMFILE_QUALIFIER)) ||
                !this->ReadArray(
                    Buffer,
                    this->ReadUInt16(&Header.numBaseQualifiers),
                    sizeof(MRMFILE_BASE_QUALIFIER)))
            {
                return false;
            }
            const std::uint8_t* Refs = this->ReadArray(
                Buffer,
                References,
                sizeof(std::uint16_t));
            if (!Refs ||
                !this->ReadArray(
                    Buffer,
                    this->ReadUInt16(&Header.cchLiterals),
                    sizeof(std::uint16_t)))
            {
                return false;
            }
            Section.References.resize(References);
            for (std::uint16_t& Reference : Section.References)
            {
                Reference = this->ReadUInt16(Refs);
                Refs += sizeof(Reference);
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
                    if (Section.References[Index] >= Sets)
                    {
                        return false;
                    }
                }
            }
            return true;
        }

        bool ReadSchema(
            PriBuffer& Buffer,
            PriSection& Section)
        {
            bool Extended = Section.Type == L"[mrm_hschemaex]";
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
            Size += (this->ReadUInt16(&Schema.cchUniqueId) +
                this->ReadUInt16(&Schema.cchSimpleId)) * sizeof(wchar_t);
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

        bool ReadMap(
            PriBuffer& Buffer,
            _In_ std::uint32_t Index,
            std::vector<PriSection>& Sections)
        {
            const std::uint8_t* Start = Buffer.Data;
            MRMFILE_RESOURCE_MAP_HEADER Header = {};
            if (!this->ReadArray(Buffer, sizeof(Header)))
            {
                return false;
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
                return false;
            }
            // Language packs can keep an empty schema section and only
            // supply a reference. Preserve the local values by resource ID.
            const std::vector<std::wstring>* Names = nullptr;
            std::size_t NameCount = 0;
            if (SchemaSize)
            {
                MRMFILE_HSCHEMA_REF Reference = {};
                const std::uint8_t* Data = this->ReadArray(Buffer, SchemaSize);
                if (!Data || SchemaSize < sizeof(Reference))
                {
                    return false;
                }
                std::memcpy(&Reference, Data, sizeof(Reference));
                if (this->ReadUInt16(&Reference.cchUniqueId) >
                    (SchemaSize - sizeof(Reference)) / sizeof(wchar_t))
                {
                    return false;
                }
                NameCount = this->ReadUInt32(&Reference.version.numItems);
            }
            else
            {
                std::size_t Schema = static_cast<std::size_t>(
                    this->ReadInt16(&Header.schemaSectionIndex));
                if (Schema >= Sections.size())
                {
                    return false;
                }
                Names = &Sections[Schema].Names;
                NameCount = Names->size();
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
                return false;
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
                    return false;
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
                    return false;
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
                return false;
            }
            std::size_t DecisionSection = static_cast<std::size_t>(
                this->ReadInt16(&Header.decisionInfoSectionIndex));
            if (DecisionSection >= Sections.size())
            {
                return false;
            }
            auto const& Info = Sections[DecisionSection];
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
                    return false;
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
                        return false;
                    }
                    auto const& Choice = Info.Decisions[Decision];
                    if (!Choice.numQualifierSetRefs)
                    {
                        continue;
                    }
                    std::wstring IdName;
                    if (!Names)
                    {
                        IdName = Mile::FormatWideString(L"#%zu", Name + J);
                    }
                    LPCWSTR Path = Names ? (*Names)[Name + J].c_str() :
                        IdName.c_str();
                    if (ValueIndex > ValueCount ||
                        Choice.numQualifierSetRefs > ValueCount - ValueIndex)
                    {
                        return false;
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
                            return false;
                        }
                        std::uint64_t Offset = 0;
                        std::uint32_t Size = 0;
                        std::uint8_t Locator = this->ReadUInt8(
                            &Value.valueLocatorType);
                        std::uint32_t Detail = this->ReadUInt16(&Value.detail);
                        std::uint32_t Data1 = this->ReadUInt16(&Value.data1);
                        std::uint32_t Data2 = this->ReadUInt16(&Value.data2);
                        if (MRMFILE_MAP_VALUE_LOCATOR_INTERNAL == Locator)
                        {
                            std::uint32_t Local = Data1 | (Data2 << 16);
                            Size = Detail;
                            if (Local > InternalSize ||
                                Size > InternalSize - Local)
                            {
                                return false;
                            }
                            Offset = Sections[Index].Offset +
                                (Buffer.Data - Start) + Local;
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
                                return false;
                            }
                            PriRange& Range = Sections[Data2].Values[Id];
                            Offset = Range.Offset;
                            Size = Range.Size;
                            Range.Referenced = true;
                        }
                        else
                        {
                            continue;
                        }
                        std::uint32_t Kind = this->ReadUInt32(
                            Types + TypeIndex * sizeof(DEF_ATOM) +
                            offsetof(DEF_ATOM, s.index));
                        LPCWSTR TypeName = Kind < ARRAYSIZE(g_ValueTypes)
                            ? g_ValueTypes[Kind] : L"Unknown";
                        std::uint32_t Set =
                            Info.References[Choice.firstQualifierSetRef + K];
                        if (!this->AddItem(
                            Mile::FormatWideString(
                                L"Resources\\%u\\%s\\%u.q%u.%s",
                                Index,
                                Path,
                                ValueIndex,
                                Set,
                                TypeName),
                            Offset,
                            Size))
                        {
                            return false;
                        }
                    }
                }
            }
            return true;
        }

        HRESULT OpenImage(_In_opt_ IArchiveOpenCallback* OpenCallback)
        {
            DEFFILE_HEADER Header = {};
            HRESULT hr = this->ReadFileStream(0, &Header, sizeof(Header));
            if (S_OK != hr)
            {
                return hr;
            }
            this->m_Characteristics = nullptr;
            for (const char* Magic : g_Magic)
            {
                if (!std::memcmp(
                    Header.magic.bMagic,
                    Magic,
                    sizeof(Header.magic)))
                {
                    this->m_Characteristics = L"PRI";
                    break;
                }
            }
            std::size_t Size = this->ReadUInt32(&Header.cbTotal);
            std::int16_t Count = this->ReadInt16(&Header.sizeToc);
            std::size_t TocOffset = this->ReadUInt32(&Header.tocOffset);
            std::size_t DataOffset = this->ReadUInt32(
                &Header.sectionDataOffset);
            std::uint16_t Version = this->ReadUInt16(&Header.majorVersion);
            if (!this->m_Characteristics ||
                DEFFILE_VERSION_MAJOR != Version ||
                Size < sizeof(Header) + sizeof(DEFFILE_TRAILER) ||
                Size > this->m_PhysicalSize ||
                Count <= 0 ||
                TocOffset < sizeof(Header) ||
                TocOffset % DEFFILE_DEFAULT_ALIGN ||
                DataOffset % DEFFILE_DEFAULT_ALIGN ||
                DataOffset < TocOffset + Count * sizeof(DEFFILE_TOC_ENTRY) ||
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
                Offset += DataOffset;
                if (Length < sizeof(Start) + sizeof(End) ||
                    Offset > Size ||
                    Length > Size - Offset ||
                    Length % DEFFILE_DEFAULT_ALIGN)
                {
                    return S_FALSE;
                }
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
                Section.Type = this->SectionType(Entry.type);
                if (!this->AddItem(
                    Mile::FormatWideString(
                        L"Sections\\%u.%s.bin",
                        Index,
                        Section.Type.c_str()),
                    Section.Offset,
                    Section.Size))
                {
                    return S_FALSE;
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
            for (std::uint32_t Pass = 0; Pass < 2; ++Pass)
            {
                for (std::uint32_t I = 0; I < Sections.size(); ++I)
                {
                    PriSection& Section = Sections[I];
                    bool Map = Section.Type == L"[mrm_res_map__]" ||
                        Section.Type == L"[mrm_res_map2_]" ||
                        Section.Type == L"[mrm_res_map3_]";
                    if (Map != (Pass == 1))
                    {
                        continue;
                    }
                    if (Section.Type == L"[mrm_dataitem]")
                    {
                        hr = this->ReadDataItems(Section);
                        if (S_OK != hr)
                        {
                            return hr;
                        }
                        Metadata += Section.Values.size() * sizeof(PriRange);
                        if (Metadata > g_MaximumTableSize)
                        {
                            return S_FALSE;
                        }
                        continue;
                    }
                    bool Decision = Section.Type == L"[mrm_decn_info]";
                    if (!Map &&
                        !Decision &&
                        Section.Type != L"[mrm_hschema]" &&
                        Section.Type != L"[mrm_hschemaex]")
                    {
                        continue;
                    }
                    if (!Section.Size && !Map && !Decision)
                    {
                        continue;
                    }
                    Metadata += Section.Size;
                    if (!Section.Size || Metadata > g_MaximumTableSize)
                    {
                        return S_FALSE;
                    }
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
                    bool Valid = false;
                    if (Map)
                    {
                        Valid = this->ReadMap(Buffer, I, Sections);
                    }
                    else if (Decision)
                    {
                        Valid = this->ReadDecisions(Buffer, Section);
                    }
                    else
                    {
                        Valid = this->ReadSchema(Buffer, Section);
                    }
                    if (!Valid)
                    {
                        return S_FALSE;
                    }
                }
            }
            for (std::uint32_t I = 0; I < Sections.size(); ++I)
            {
                auto const& Values = Sections[I].Values;
                for (std::uint32_t J = 0; J < Values.size(); ++J)
                {
                    if (!Values[J].Referenced &&
                        !this->AddItem(
                            Mile::FormatWideString(
                                L"DataItems\\%u\\%u.bin",
                                I,
                                J),
                            Values[J].Offset,
                            Values[J].Size))
                    {
                        return S_FALSE;
                    }
                }
            }
            return this->m_Items.empty() ? S_FALSE : S_OK;
        }

        HRESULT ExtractItemData(
            PriItem const& Item,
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
                HRESULT hr = this->ReadFileStream(
                    Item.Offset + Position,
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
            this->m_Characteristics = nullptr;
            this->m_NameLength = 0;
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
            case SevenZipArchivePackSize:
            {
                Value->uhVal.QuadPart = Item.Size;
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
                PriItem const& Item = this->m_Items[ActualIndex];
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
                PriItem const& Item = this->m_Items[ActualIndex];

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

    IInArchive* CreatePri()
    {
        return new Pri();
    }
}
