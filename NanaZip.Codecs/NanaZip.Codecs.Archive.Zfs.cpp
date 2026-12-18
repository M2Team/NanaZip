/*
 * PROJECT:    NanaZip
 * FILE:       NanaZip.Codecs.Archive.Zfs.cpp
 * PURPOSE:    Implementation for ZFS file system image readonly support
 *
 * LICENSE:    The MIT License
 *
 * MAINTAINER: MouriNaruto (Kenji.Mouri@outlook.com)
 */

#include "NanaZip.Codecs.h"

#include "NanaZip.Codecs.SevenZipWrapper.h"
#include "NanaZip.Codecs.Specification.Zfs.h"

#include <K7Base.h>
#include <Mile.Helpers.CppBase.h>
#include <Mile.Mobility.Utilities.FixedInteger.h>

#include <cstring>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "Mile.Helpers.Portable.Base.Unstaged.h"

namespace
{
    const std::uint32_t g_MaximumGangDepth = 8;
    const std::uint32_t g_MaximumDirectoryDepth = 256;
    const std::uint32_t g_MaximumDatasetDepth = 64;
    const std::uint32_t g_MaximumItems = 1U << 20;
    const std::size_t g_MaximumZapChunksPerEntry = 256;
    const std::uint8_t g_SaBonusType = 44;
    const std::uint32_t g_SaMagic = 0x002F505AU;
    const std::size_t g_MaximumMetadataCacheEntries = 64;
    // Repeated indirect references can expand far beyond the input size.
    const std::size_t g_MaximumBlockIndexSize = 1U << 30;

    struct PropertyItem
    {
        PROPID Property;
        VARTYPE Type;
    };

    const PropertyItem g_ArchivePropertyItems[] =
    {
        { SevenZipArchiveFileSystem, VT_BSTR },
        { SevenZipArchiveVolumeName, VT_BSTR },
        { SevenZipArchivePhysicalSize, VT_UI8 },
        { SevenZipArchiveFreeSpace, VT_UI8 },
        { SevenZipArchiveModifiedTime, VT_FILETIME },
        { SevenZipArchiveUnpackVersion, VT_UI8 },
    };

    const PropertyItem g_PropertyItems[] =
    {
        { SevenZipArchivePath, VT_BSTR },
        { SevenZipArchiveIsDirectory, VT_BOOL },
        { SevenZipArchiveSize, VT_UI8 },
        { SevenZipArchivePackSize, VT_UI8 },
        { SevenZipArchiveMethod, VT_BSTR },
        { SevenZipArchiveCreationTime, VT_FILETIME },
        { SevenZipArchiveAccessTime, VT_FILETIME },
        { SevenZipArchiveModifiedTime, VT_FILETIME },
        { SevenZipArchiveMetadataChangedTime, VT_FILETIME },
        { SevenZipArchivePosixAttributes, VT_UI4 },
        { SevenZipArchiveSymbolicLink, VT_BSTR },
        { SevenZipArchiveLinks, VT_UI8 },
        { SevenZipArchiveInode, VT_UI8 },
        { SevenZipArchiveUserId, VT_UI4 },
        { SevenZipArchiveGroupId, VT_UI4 },
    };

    struct LabelConfigInfo
    {
        std::string PoolName;
        std::string TopVdevType;
        std::uint64_t Version = 0;
        std::uint64_t PoolState = 0;
        std::uint64_t TransactionGroup = 0;
        std::uint64_t TopVdevId = 0;
        std::uint64_t AllocatableSize = 0;
        std::uint32_t SlotSize = ZFS_UBERBLOCK_MINIMUM_SIZE;
    };

    struct ZfsDnode
    {
        ZFS_DNODE_PHYS Raw = {};
        std::uint64_t Offset = 0;
        bool IsBigEndian = false;
        std::uint16_t BonusLength = 0;
        std::uint32_t BlockSize = 0;
        std::uint32_t PointersPerBlock = 0;
        std::uint64_t BlocksPerRoot = 1;
        std::uint64_t MaxBlockId = 0;
    };

    // Only used while walking an object during Open.
    struct ZfsBlock
    {
        std::uint64_t Offset = 0;
        std::uint64_t Size = 0;
        std::uint32_t PackSize = 0;
        std::uint8_t Compression = ZFS_COMPRESSION_OFF;
        bool IsBigEndian = false;
        bool IsGang = false;
    };

    struct CachedBlock
    {
        std::vector<std::uint8_t> Data;
        std::vector<NANAZIP_CODECS_ARCHIVE_BLOCK_RANGE> Parts;
    };

    typedef std::multimap<std::string, std::uint64_t> ZapEntries;
    typedef std::map<std::string, std::vector<std::uint16_t>> SaLayouts;

    struct SaAttribute
    {
        std::string Name;
        std::uint16_t Size = 0;
    };

    // Attribute IDs and layout numbers are local to a ZPL object set.
    struct SaTables
    {
        std::unordered_map<std::uint16_t, SaAttribute> Registry;
        SaLayouts Layouts;
    };

    struct ZfsArchiveItem
    {
        std::string Path;
        bool IsDirectory = false;
        std::uint64_t Size = 0;
        std::uint64_t PackSize = 0;
        std::uint64_t Inode = 0;
        std::uint64_t Links = 1;
        std::uint32_t Mode = 0;
        std::uint32_t UserId = 0;
        std::uint32_t GroupId = 0;
        bool HasTimestamps = false;
        FILETIME AccessTime = {};
        FILETIME ModifiedTime = {};
        FILETIME ChangeTime = {};
        FILETIME CreationTime = {};
        std::string SymbolicLinkTarget;
        std::vector<NANAZIP_CODECS_ARCHIVE_BLOCK_RANGE> Blocks;
        bool Unsupported = false;
        bool HasLzjb = false;
    };

    FILETIME ToFileTime(
        _In_ std::uint64_t UnixTimeSeconds,
        _In_ std::uint64_t UnixTimeNanoseconds)
    {
        if (UnixTimeSeconds > INT64_MAX)
        {
            return {};
        }
        std::uint64_t RawResult = ::MileConvertUnixTimeToFileTime(
            static_cast<std::int64_t>(UnixTimeSeconds),
            UnixTimeNanoseconds);
        FILETIME Result = {};
        Result.dwLowDateTime = static_cast<DWORD>(RawResult);
        Result.dwHighDateTime = static_cast<DWORD>(RawResult >> 32);
        return Result;
    }

    bool IsValidPathComponent(std::string const& Name)
    {
        return !Name.empty() &&
            Name != "." &&
            Name != ".." &&
            Name.find('\0') == std::string::npos &&
            Name.find_first_of("/\\") == std::string::npos;
    }

    bool ReadXdrString(
        _In_ const std::uint8_t* Data,
        _In_ std::size_t Size,
        std::size_t& Offset,
        std::string& Value)
    {
        if (Offset > Size || Size - Offset < 4)
        {
            return false;
        }
        std::size_t Length = ::MoMileFixedIntegerReadBigEndian32(Data + Offset);
        Offset += 4;
        if (Length > Size - Offset)
        {
            return false;
        }
        Value.assign(reinterpret_cast<const char*>(Data + Offset), Length);
        Offset += (Length + 3) & ~static_cast<std::size_t>(3);
        return Offset <= Size;
    }

    bool ReadNvlist(
        _In_ const std::uint8_t* Data,
        _In_ std::size_t Size,
        LabelConfigInfo& Info,
        _In_ bool VdevTree = false)
    {
        if (!VdevTree)
        {
            if (Size < sizeof(ZFS_NVLIST_HEADER) ||
                ZFS_NVLIST_ENCODE_XDR != ::MoMileFixedIntegerRead8(Data))
            {
                return false;
            }
            Data += sizeof(ZFS_NVLIST_HEADER);
            Size -= sizeof(ZFS_NVLIST_HEADER);
        }
        if (Size < 8 || ::MoMileFixedIntegerReadBigEndian32(Data))
        {
            return false;
        }

        // Only the top-level vdev describes the address space of this input.
        auto NameKey = VdevTree
            ? ZFS_VDEV_TREE_TYPE_KEY : ZFS_VDEV_LABEL_NAME_KEY;
        for (std::size_t Offset = 8; Offset + 8 <= Size;)
        {
            auto Pair = Data + Offset;
            std::size_t Length = ::MoMileFixedIntegerReadBigEndian32(Pair);
            if (!Length)
            {
                return !::MoMileFixedIntegerReadBigEndian32(Pair + 4) &&
                    (VdevTree || Info.Version);
            }
            if (Length > Size - Offset || (Length & 3))
            {
                return false;
            }
            Offset += Length;
            std::string Key;
            std::size_t Cursor = 8;
            if (!::ReadXdrString(Pair, Length, Cursor, Key) ||
                Length - Cursor < 8)
            {
                return false;
            }
            auto Type = ::MoMileFixedIntegerReadBigEndian32(Pair + Cursor);
            Cursor += 4;
            if (1 != ::MoMileFixedIntegerReadBigEndian32(Pair + Cursor))
            {
                continue;
            }
            Cursor += 4;
            if (ZFS_NVPAIR_DATA_TYPE_UINT64 == Type && Length - Cursor >= 8)
            {
                auto Value = ::MoMileFixedIntegerReadBigEndian64(Pair + Cursor);
                if (!VdevTree && ZFS_VDEV_LABEL_VERSION_KEY == Key)
                {
                    Info.Version = Value;
                }
                else if (!VdevTree && ZFS_VDEV_LABEL_STATE_KEY == Key)
                {
                    Info.PoolState = Value;
                }
                else if (!VdevTree && ZFS_VDEV_LABEL_TXG_KEY == Key)
                {
                    Info.TransactionGroup = Value;
                }
                else if (VdevTree && ZFS_VDEV_TREE_ID_KEY == Key)
                {
                    Info.TopVdevId = Value;
                }
                else if (VdevTree && ZFS_VDEV_TREE_ASIZE_KEY == Key)
                {
                    Info.AllocatableSize = Value;
                }
                else if (VdevTree &&
                    ZFS_VDEV_TREE_ASHIFT_KEY == Key &&
                    Value >= ZFS_UBERBLOCK_MINIMUM_SHIFT &&
                    Value <= 13)
                {
                    Info.SlotSize = 1U << Value;
                }
            }
            else if (ZFS_NVPAIR_DATA_TYPE_STRING == Type && Key == NameKey)
            {
                if (!::ReadXdrString(
                    Pair,
                    Length,
                    Cursor,
                    VdevTree ? Info.TopVdevType : Info.PoolName))
                {
                    return false;
                }
            }
            else if (!VdevTree &&
                ZFS_NVPAIR_DATA_TYPE_NVLIST == Type &&
                ZFS_VDEV_LABEL_TREE_KEY == Key &&
                !::ReadNvlist(Pair + Cursor, Length - Cursor, Info, true))
            {
                return false;
            }
        }
        return false;
    }

    const std::uint8_t* GetDnodeBonus(
        ZfsDnode const& Dnode,
        _In_ std::size_t RequiredSize)
    {
        auto Count = ::MoMileFixedIntegerRead8(&Dnode.Raw.BlockPointerCount);
        if (Dnode.BonusLength < RequiredSize ||
            Dnode.BonusLength > ZFS_DNODE_BONUS_CAPACITY(Count))
        {
            return nullptr;
        }
        return Dnode.Raw.Payload + Count * ZFS_BLOCK_POINTER_SIZE;
    }
}

namespace NanaZip::Codecs::Archive
{
    struct Zfs : public Mile::ComObject<Zfs, IInArchive>
    {
    private:

        IInStream* m_FileStream = nullptr;
        bool m_IsInitialized = false;
        bool m_IsCurrentBlockBigEndian = false;
        HRESULT m_ReadError = S_OK;
        std::uint64_t m_PoolVersion = 0;
        std::uint64_t m_PhysicalSize = 0;
        std::uint64_t m_AllocatableSize = 0;
        std::uint64_t m_FreeSpace = 0;
        bool m_HasFreeSpace = false;
        FILETIME m_ModifiedTime = {};
        std::string m_VolumeName;
        std::uint64_t m_LocalTopVdevId = 0;
        std::vector<ZfsArchiveItem> m_Items;
        std::size_t m_BlockIndexSize = 0;
        IArchiveOpenCallback* m_OpenCallback = nullptr;
        std::unordered_set<std::string> m_DirectoryPaths;
        std::unordered_map<std::uint64_t, CachedBlock> m_BlockCache;

        std::uint8_t ReadUInt8(_In_ const void* BaseAddress)
        {
            return ::MoMileFixedIntegerRead8(BaseAddress);
        }

        std::uint16_t ReadUInt16(_In_ const void* BaseAddress)
        {
            return this->m_IsCurrentBlockBigEndian
                ? ::MoMileFixedIntegerReadBigEndian16(BaseAddress)
                : ::MoMileFixedIntegerReadLittleEndian16(BaseAddress);
        }

        std::uint32_t ReadUInt32(_In_ const void* BaseAddress)
        {
            return this->m_IsCurrentBlockBigEndian
                ? ::MoMileFixedIntegerReadBigEndian32(BaseAddress)
                : ::MoMileFixedIntegerReadLittleEndian32(BaseAddress);
        }

        std::uint64_t ReadUInt64(_In_ const void* BaseAddress)
        {
            return this->m_IsCurrentBlockBigEndian
                ? ::MoMileFixedIntegerReadBigEndian64(BaseAddress)
                : ::MoMileFixedIntegerReadLittleEndian64(BaseAddress);
        }

        bool ReadFileStream(
            _In_ std::uint64_t Offset,
            _Out_ PVOID Buffer,
            _In_ std::size_t Size,
            _In_ bool Label = false)
        {
            if (S_OK != this->m_ReadError ||
                Offset > MAXLONGLONG ||
                Size > MAXLONGLONG - Offset ||
                Offset > this->m_PhysicalSize ||
                Size > this->m_PhysicalSize - Offset)
            {
                return false;
            }
            HRESULT hr = this->m_FileStream->Seek(
                static_cast<INT64>(Offset),
                STREAM_SEEK_SET,
                nullptr);
            if (S_OK == hr)
            {
                SIZE_T Read = 0;
                hr = ::NanaZipCodecsReadInputStream(
                    this->m_FileStream,
                    Buffer,
                    Size,
                    &Read);
                if (S_OK == hr && Read != Size)
                {
                    hr = S_FALSE;
                }
            }
            // A missing label does not rule out another copy of the label.
            if (!Label || E_ABORT == hr || E_OUTOFMEMORY == hr)
            {
                this->m_ReadError = hr;
            }
            return S_OK == hr;
        }

        bool VerifyHeader(
            _In_ PBYTE Data,
            _In_ std::uint32_t Size,
            _In_ std::uint64_t Offset)
        {
            auto Tail = Data + Size - sizeof(ZFS_ZIO_BLOCK_TAIL);
            if (ZFS_ZIO_BLOCK_TAIL_MAGIC != this->ReadUInt64(Tail))
            {
                return false;
            }

            // Hash the header with the location in place of its digest.
            ZFS_ZIO_CHECKSUM Seed = {};
            if (this->m_IsCurrentBlockBigEndian)
            {
                ::MoMileFixedIntegerWriteBigEndian64(&Seed, Offset);
            }
            else
            {
                ::MoMileFixedIntegerWriteLittleEndian64(&Seed, Offset);
            }
            K7_BASE_HASH_HANDLE Hash = nullptr;
            if (MO_RESULT_SUCCESS_OK != ::K7BaseHashCreate(
                &Hash,
                K7_BASE_HASH_ALGORITHM_SHA256,
                nullptr,
                0))
            {
                return false;
            }
            ZFS_ZIO_CHECKSUM Digest = {};
            Size -= sizeof(Digest);
            bool Valid = MO_RESULT_SUCCESS_OK ==
                ::K7BaseHashUpdate(Hash, Data, Size) &&
                MO_RESULT_SUCCESS_OK ==
                    ::K7BaseHashUpdate(Hash, &Seed, sizeof(Seed)) &&
                MO_RESULT_SUCCESS_OK ==
                    ::K7BaseHashFinal(Hash, &Digest, sizeof(Digest));
            ::K7BaseHashDestroy(Hash);
            if (!Valid)
            {
                return false;
            }
            if (!std::memcmp(Data + Size, &Digest, sizeof(Digest)))
            {
                return true;
            }
            for (std::size_t I = 0; I < ARRAYSIZE(Digest.Words); ++I)
            {
                if (this->ReadUInt64(Data + Size + I * sizeof(MO_UINT64)) !=
                    ::MoMileFixedIntegerReadBigEndian64(&Digest.Words[I]))
                {
                    return false;
                }
            }
            return true;
        }

        bool FindActiveUberblock(
            LabelConfigInfo& Config,
            ZFS_UBERBLOCK& Active)
        {
            std::uint64_t Size = this->m_PhysicalSize &
                ~static_cast<std::uint64_t>(ZFS_VDEV_LABEL_SIZE - 1U);
            std::uint32_t Count = Size >=
                ZFS_VDEV_DATA_OFFSET + ZFS_VDEV_END_LABELS_SIZE
                ? ZFS_VDEV_LABEL_COUNT : 2;
            std::uint64_t BestTransaction = 0;
            std::uint64_t BestTime = 0;
            bool BigEndian = false;
            std::vector<std::uint8_t> Nvlist(ZFS_VDEV_LABEL_NVLIST_SIZE);
            std::vector<std::uint8_t> Slots(
                ZFS_VDEV_LABEL_UBERBLOCK_ARRAY_SIZE);

            for (std::uint32_t Index = 0; Index < Count; ++Index)
            {
                std::uint64_t Base = Index < 2
                    ? Index * ZFS_VDEV_LABEL_SIZE
                    : Size - (Count - Index) * ZFS_VDEV_LABEL_SIZE;
                LabelConfigInfo Label;
                if (!this->ReadFileStream(
                    Base + ZFS_VDEV_LABEL_NVLIST_OFFSET,
                    Nvlist.data(),
                    Nvlist.size(),
                    true) ||
                    !::ReadNvlist(
                        Nvlist.data(),
                        Nvlist.size() - sizeof(ZFS_ZIO_BLOCK_TAIL),
                        Label))
                {
                    Label = {};
                }
                if (ZFS_POOL_STATE_DESTROYED == Label.PoolState ||
                    ZFS_VDEV_TYPE_RAIDZ == Label.TopVdevType)
                {
                    continue;
                }
                Base += ZFS_VDEV_LABEL_UBERBLOCK_ARRAY_OFFSET;
                if (!this->ReadFileStream(
                    Base,
                    Slots.data(),
                    Slots.size(),
                    true))
                {
                    continue;
                }
                for (std::size_t Pos = 0; Pos < Slots.size();
                    Pos += Label.SlotSize)
                {
                    auto Slot = Slots.data() + Pos;
                    auto Magic = ::MoMileFixedIntegerReadLittleEndian64(Slot);
                    if (ZFS_UBERBLOCK_MAGIC != Magic &&
                        ZFS_UBERBLOCK_MAGIC_SWAPPED != Magic)
                    {
                        continue;
                    }
                    this->m_IsCurrentBlockBigEndian =
                        ZFS_UBERBLOCK_MAGIC_SWAPPED == Magic;
                    ZFS_UBERBLOCK Header = {};
                    std::memcpy(&Header, Slot, sizeof(Header));
                    auto Txg = this->ReadUInt64(&Header.TransactionGroup);
                    auto Time = this->ReadUInt64(&Header.Timestamp);
                    if (!Txg ||
                        !this->ReadUInt64(&Header.Version) ||
                        Txg < Label.TransactionGroup ||
                        Txg < BestTransaction ||
                        (Txg == BestTransaction && Time <= BestTime) ||
                        !this->VerifyHeader(Slot, Label.SlotSize, Base + Pos))
                    {
                        continue;
                    }
                    BestTransaction = Txg;
                    BestTime = Time;
                    BigEndian = this->m_IsCurrentBlockBigEndian;
                    Active = Header;
                    Config = Label;
                }
            }
            this->m_IsCurrentBlockBigEndian = BigEndian;
            return 0 != BestTransaction;
        }

        ZfsBlock DecodeBlockPointer(ZFS_BLOCK_POINTER const& Pointer)
        {
            ZfsBlock Block;
            ZFS_BLOCK_POINTER_PROPERTIES Properties = {};
            Properties.Value = this->ReadUInt64(&Pointer.Properties.Value);
            auto const& Info = Properties.Information;
            Block.Compression = static_cast<std::uint8_t>(Info.Compression);
            if (Properties.Value & ZFS_BLOCK_POINTER_EMBEDDED_MASK)
            {
                // An embedded payload has no DVA, not even a sparse one.
                return Block;
            }
            Block.IsBigEndian = ZFS_BLOCK_ENDIAN_BIG == Info.Endian;
            Block.Size = (Info.LogicalSize + 1) * ZFS_SECTOR_SIZE;
            Block.PackSize = static_cast<std::uint32_t>(
                Info.PhysicalSize + 1) * ZFS_SECTOR_SIZE;
            if (Block.Size > ZFS_MAXIMUM_BLOCK_SIZE ||
                Block.PackSize > Block.Size ||
                (ZFS_COMPRESSION_OFF == Block.Compression &&
                    Block.PackSize != Block.Size))
            {
                return {};
            }

            for (auto const& Raw : Pointer.Dva)
            {
                ZFS_DVA Dva = {};
                Dva.Word0.Value = this->ReadUInt64(&Raw.Word0.Value);
                Dva.Word1.Value = this->ReadUInt64(&Raw.Word1.Value);
                if (!Dva.Word0.Value && !Dva.Word1.Value)
                {
                    continue;
                }
                auto Sector = Dva.Word1.Information.Offset;
                if (!Dva.Word0.Information.AllocatedSize ||
                    Dva.Word0.Information.Vdev != this->m_LocalTopVdevId ||
                    Sector > (MAXLONGLONG - ZFS_VDEV_DATA_OFFSET) /
                        ZFS_SECTOR_SIZE)
                {
                    continue;
                }
                auto Offset = ZFS_VDEV_DATA_OFFSET + Sector * ZFS_SECTOR_SIZE;
                auto Size = Dva.Word1.Information.Gang
                    ? ZFS_GANG_BLOCK_SIZE : Block.PackSize;
                if (Offset <= this->m_PhysicalSize &&
                    Size <= this->m_PhysicalSize - Offset &&
                    Size <= MAXLONGLONG - Offset)
                {
                    Block.Offset = Offset;
                    Block.IsGang = 0 != Dva.Word1.Information.Gang;
                    return Block;
                }
            }
            // An unavailable or malformed allocation is not a sparse branch.
            const ZFS_BLOCK_POINTER Empty = {};
            if (!std::memcmp(&Pointer, &Empty, sizeof(Empty)))
            {
                Block.Offset = UINT64_MAX;
                Block.Compression = ZFS_COMPRESSION_OFF;
                Block.PackSize = 0;
            }
            return Block;
        }

        bool AppendBlock(
            ZfsBlock const& Block,
            _In_ std::uint64_t Size,
            std::vector<NANAZIP_CODECS_ARCHIVE_BLOCK_RANGE>& Blocks,
            _In_ std::uint32_t Depth = 0)
        {
            if (!Block.Offset || S_OK != this->m_ReadError)
            {
                return false;
            }
            std::size_t Cost = Block.IsGang
                ? ZFS_GANG_BLOCK_SIZE
                : sizeof(NANAZIP_CODECS_ARCHIVE_BLOCK_RANGE);
            this->m_BlockIndexSize += Cost;
            if (this->m_BlockIndexSize > g_MaximumBlockIndexSize)
            {
                this->m_ReadError = E_OUTOFMEMORY;
                return false;
            }
            if (this->m_OpenCallback &&
                this->m_BlockIndexSize % (1U << 20) < Cost)
            {
                UINT64 Files = this->m_Items.size();
                this->m_ReadError = this->m_OpenCallback->SetCompleted(
                    &Files,
                    nullptr);
                if (S_OK != this->m_ReadError)
                {
                    return false;
                }
            }

            if (!Block.IsGang)
            {
                if (UINT64_MAX == Block.Offset &&
                    !Blocks.empty() &&
                    UINT64_MAX == Blocks.back().Offset)
                {
                    Blocks.back().Size += Size;
                }
                else if (Size)
                {
                    NANAZIP_CODECS_ARCHIVE_BLOCK_RANGE Range = {};
                    Range.Offset = Block.Offset;
                    Range.Size = Size;
                    Blocks.push_back(Range);
                }
                return true;
            }

            ZFS_GANG_BLOCK_HEADER Header = {};
            if (Depth == g_MaximumGangDepth ||
                !this->ReadFileStream(Block.Offset, &Header, sizeof(Header)))
            {
                return false;
            }
            bool BigEndian = ZFS_ZIO_BLOCK_TAIL_MAGIC ==
                ::MoMileFixedIntegerReadBigEndian64(&Header.Tail.Magic);
            this->m_IsCurrentBlockBigEndian = BigEndian;
            auto Data = reinterpret_cast<PBYTE>(&Header);
            if (!this->VerifyHeader(
                Data,
                sizeof(Header),
                Block.Offset - ZFS_VDEV_DATA_OFFSET) &&
                !this->VerifyHeader(Data, sizeof(Header), Block.Offset))
            {
                return false;
            }

            // Validate the full allocation even when EOF falls in a child.
            std::uint32_t Remaining = Block.PackSize;
            for (auto const& Pointer : Header.BlockPointers)
            {
                this->m_IsCurrentBlockBigEndian = BigEndian;
                auto Part = this->DecodeBlockPointer(Pointer);
                if (UINT64_MAX == Part.Offset)
                {
                    continue;
                }
                std::uint64_t Length = MO_MIN(Size, Part.PackSize);
                if (Part.PackSize > Remaining ||
                    ZFS_COMPRESSION_OFF != Part.Compression ||
                    !this->AppendBlock(Part, Length, Blocks, Depth + 1))
                {
                    return false;
                }
                Remaining -= Part.PackSize;
                Size -= Length;
            }
            return !Remaining && !Size;
        }

        // The returned bytes are borrowed until the next metadata lookup.
        const CachedBlock* ReadMetadataBlock(ZfsBlock const& Block)
        {
            if (!Block.Offset ||
                UINT64_MAX == Block.Offset ||
                ZFS_COMPRESSION_OFF != Block.Compression ||
                S_OK != this->m_ReadError)
            {
                return nullptr;
            }
            auto Found = this->m_BlockCache.find(Block.Offset);
            if (Found != this->m_BlockCache.end() &&
                Block.IsGang != Found->second.Parts.empty() &&
                Found->second.Data.size() == Block.PackSize)
            {
                this->m_IsCurrentBlockBigEndian = Block.IsBigEndian;
                return &Found->second;
            }
            if (this->m_BlockCache.size() >= g_MaximumMetadataCacheEntries)
            {
                this->m_BlockCache.clear();
            }
            CachedBlock Entry;
            Entry.Data.resize(Block.PackSize);
            if (Block.IsGang)
            {
                if (!this->AppendBlock(Block, Block.PackSize, Entry.Parts))
                {
                    return nullptr;
                }
                auto Destination = Entry.Data.data();
                for (auto const& Part : Entry.Parts)
                {
                    if (!this->ReadFileStream(
                        Part.Offset,
                        Destination,
                        static_cast<std::size_t>(Part.Size)))
                    {
                        return nullptr;
                    }
                    Destination += Part.Size;
                }
            }
            else if (!this->ReadFileStream(
                Block.Offset,
                Entry.Data.data(),
                Entry.Data.size()))
            {
                return nullptr;
            }
            this->m_IsCurrentBlockBigEndian = Block.IsBigEndian;
            auto& Cached = this->m_BlockCache[Block.Offset];
            Cached = std::move(Entry);
            return &Cached;
        }

        bool DecodeDnode(
            _In_ const void* Data,
            ZfsDnode& Dnode)
        {
            std::memcpy(&Dnode.Raw, Data, sizeof(Dnode.Raw));
            auto const& Raw = Dnode.Raw;
            Dnode.IsBigEndian = this->m_IsCurrentBlockBigEndian;
            Dnode.BonusLength = this->ReadUInt16(&Raw.BonusLength);
            Dnode.BlockSize = this->ReadUInt16(&Raw.DataBlockSizeSectors) *
                ZFS_SECTOR_SIZE;
            Dnode.MaxBlockId = this->ReadUInt64(&Raw.MaxBlockId);
            Dnode.BlocksPerRoot = 1;
            auto Count = this->ReadUInt8(&Raw.BlockPointerCount);
            auto Levels = this->ReadUInt8(&Raw.Levels);
            if (ZFS_DMU_OT_NONE == this->ReadUInt8(&Raw.Type) ||
                Count < ZFS_DNODE_MIN_BLKPTR ||
                Count > ZFS_DNODE_MAX_BLKPTR ||
                !Levels ||
                Levels > ZFS_DNODE_MAX_LEVELS ||
                Dnode.BlockSize > ZFS_MAXIMUM_BLOCK_SIZE)
            {
                return false;
            }
            if (Levels > 1)
            {
                auto Shift = this->ReadUInt8(&Raw.IndirectBlockShift);
                if (Shift < ZFS_SECTOR_SHIFT || Shift > 17)
                {
                    return false;
                }
                Dnode.PointersPerBlock = (1U << Shift) / ZFS_BLOCK_POINTER_SIZE;
                for (std::uint8_t Level = 1; Level < Levels; ++Level)
                {
                    Dnode.BlocksPerRoot *= Dnode.PointersPerBlock;
                }
            }
            return true;
        }

        ZfsBlock GetDnodeBlock(
            ZfsDnode const& Dnode,
            _In_ std::uint64_t BlockId,
            _In_ std::uint64_t Remaining)
        {
            if (!Dnode.BlockSize || S_OK != this->m_ReadError)
            {
                return {};
            }
            if (BlockId > Dnode.MaxBlockId)
            {
                ZfsBlock Tail;
                Tail.Offset = UINT64_MAX;
                Tail.Size = Remaining;
                return Tail;
            }
            this->m_IsCurrentBlockBigEndian = Dnode.IsBigEndian;
            std::uint64_t Span = Dnode.BlocksPerRoot;
            std::uint64_t Index = BlockId / Span;
            if (Index >= this->ReadUInt8(&Dnode.Raw.BlockPointerCount))
            {
                return {};
            }
            const std::uint8_t* Data = Dnode.Raw.Payload;
            for (;;)
            {
                ZFS_BLOCK_POINTER Pointer = {};
                std::memcpy(
                    &Pointer,
                    Data + Index * sizeof(Pointer),
                    sizeof(Pointer));
                auto Block = this->DecodeBlockPointer(Pointer);
                if (UINT64_MAX == Block.Offset)
                {
                    // Skip an entire sparse branch without expanding leaves.
                    Span -= BlockId % Span;
                    Block.Size = Span > Remaining / Dnode.BlockSize
                        ? Remaining : Span * Dnode.BlockSize;
                    return Block;
                }
                if (1 == Span)
                {
                    return Block;
                }
                if (ZFS_COMPRESSION_OFF != Block.Compression)
                {
                    Block.Offset = 0;
                    return Block;
                }
                auto Table = this->ReadMetadataBlock(Block);
                if (!Table ||
                    Table->Data.size() / sizeof(Pointer) !=
                        Dnode.PointersPerBlock)
                {
                    return {};
                }
                Data = Table->Data.data();
                BlockId %= Span;
                Span /= Dnode.PointersPerBlock;
                Index = BlockId / Span;
            }
        }

        const std::vector<std::uint8_t>* ReadDnodeBlock(
            ZfsDnode const& Dnode,
            _In_ std::uint64_t BlockId,
            _Out_opt_ bool* Unsupported = nullptr)
        {
            auto Block = this->GetDnodeBlock(Dnode, BlockId, Dnode.BlockSize);
            if (Unsupported)
            {
                *Unsupported = ZFS_COMPRESSION_OFF != Block.Compression;
            }
            auto Entry = Block.Size == Dnode.BlockSize
                ? this->ReadMetadataBlock(Block) : nullptr;
            return Entry ? &Entry->Data : nullptr;
        }

        bool ReadObjectDnode(
            ZfsDnode const& Meta,
            _In_ std::uint64_t ObjectId,
            ZfsDnode& Dnode,
            _Out_opt_ bool* Unsupported = nullptr)
        {
            if (Unsupported)
            {
                *Unsupported = false;
            }
            std::uint32_t Count = Meta.BlockSize / ZFS_DNODE_SIZE;
            if (!ObjectId || !Count || ObjectId / Count > Meta.MaxBlockId)
            {
                return false;
            }
            auto Block = this->GetDnodeBlock(
                Meta,
                ObjectId / Count,
                Meta.BlockSize);
            if (Unsupported)
            {
                *Unsupported = ZFS_COMPRESSION_OFF != Block.Compression;
            }
            auto Entry = Block.Size == Meta.BlockSize
                ? this->ReadMetadataBlock(Block) : nullptr;
            auto Offset = (ObjectId % Count) * ZFS_DNODE_SIZE;
            if (!Entry ||
                !this->DecodeDnode(Entry->Data.data() + Offset, Dnode))
            {
                return false;
            }
            // Dnodes and gang parts are both sector aligned. An inline link
            // must refer to the actual dnode, not the header or cached bytes.
            for (auto const& Part : Entry->Parts)
            {
                if (Offset < Part.Size)
                {
                    Dnode.Offset = Part.Offset + Offset;
                    return true;
                }
                Offset -= Part.Size;
            }
            Dnode.Offset = Block.Offset + Offset;
            return !Block.IsGang;
        }

        bool ReadObjectSet(
            ZfsBlock const& Block,
            std::uint64_t& Type,
            ZfsDnode& Meta)
        {
            auto Entry = this->ReadMetadataBlock(Block);
            ZFS_OBJSET_PHYS Raw = {};
            if (!Entry || Entry->Data.size() < sizeof(Raw))
            {
                return false;
            }
            std::memcpy(&Raw, Entry->Data.data(), sizeof(Raw));
            Type = this->ReadUInt64(&Raw.ObjectSetType);
            return ZFS_DMU_OT_DNODE == this->ReadUInt8(&Raw.MetaDnode.Type) &&
                this->DecodeDnode(&Raw.MetaDnode, Meta);
        }

        void BuildFileBlocks(
            ZfsDnode const& Dnode,
            ZfsArchiveItem& Item,
            _In_opt_ const NANAZIP_CODECS_ARCHIVE_BLOCK_RANGE* Link = nullptr)
        {
            this->m_IsCurrentBlockBigEndian = Dnode.IsBigEndian;
            auto Used = this->ReadUInt64(&Dnode.Raw.AllocatedSectors);
            if (g_SaBonusType == this->ReadUInt8(&Dnode.Raw.BonusType) &&
                (this->ReadUInt8(Dnode.Raw.Padding1) & 1U))
            {
                Item.PackSize = Used;
            }
            else if (Used <= UINT64_MAX / ZFS_SECTOR_SIZE)
            {
                Item.PackSize = Used * ZFS_SECTOR_SIZE;
            }
            std::uint64_t Remaining = Item.Size;
            while (Remaining && Dnode.BlockSize)
            {
                auto Block = this->GetDnodeBlock(
                    Dnode,
                    (Item.Size - Remaining) / Dnode.BlockSize,
                    Remaining);
                bool Stored = ZFS_COMPRESSION_OFF == Block.Compression;
                if (!Stored)
                {
                    Item.Unsupported = true;
                    if (!Block.Offset)
                    {
                        return;
                    }
                    if (ZFS_COMPRESSION_ON == Block.Compression ||
                        ZFS_COMPRESSION_LZJB == Block.Compression)
                    {
                        Item.HasLzjb = true;
                    }
                }
                if (UINT64_MAX == Block.Offset &&
                    ZFS_MODE_SYMBOLIC_LINK == (Item.Mode & ZFS_MODE_TYPE_MASK))
                {
                    if (!Link ||
                        Remaining != Item.Size ||
                        Link->Size < Remaining)
                    {
                        Item.Unsupported = true;
                        return;
                    }
                    auto Raw = reinterpret_cast<const char*>(&Dnode.Raw);
                    Item.SymbolicLinkTarget.assign(
                        Raw + (Link->Offset - Dnode.Offset),
                        static_cast<std::size_t>(Remaining));
                    Block.Offset = Link->Offset;
                    Block.Size = Remaining;
                }
                std::uint64_t Size = UINT64_MAX == Block.Offset
                    ? Block.Size : MO_MIN(Remaining, Dnode.BlockSize);
                std::size_t Count = Item.Blocks.size();
                if (!Block.Offset ||
                    Size > Block.Size ||
                    !this->AppendBlock(
                        Block,
                        Stored ? Size : Block.PackSize,
                        Item.Blocks))
                {
                    // Keep only complete blocks preceding the damaged one.
                    Item.Blocks.resize(Count);
                    return;
                }
                Remaining -= Size;
            }
        }

        bool ReadFatZapArray(
            _In_ const std::uint8_t* Chunks,
            _In_ std::size_t Count,
            _In_ std::uint16_t Index,
            _Out_ PBYTE Data,
            _In_ std::size_t Size)
        {
            while (Size)
            {
                if (Index >= Count)
                {
                    return false;
                }
                ZFS_ZAP_LEAF_ARRAY Chunk = {};
                std::memcpy(
                    &Chunk,
                    Chunks + Index * sizeof(Chunk),
                    sizeof(Chunk));
                if (ZFS_ZAP_LEAF_CHUNK_ARRAY != this->ReadUInt8(&Chunk.Type))
                {
                    return false;
                }
                std::size_t Length = MO_MIN(Size, sizeof(Chunk.Array));
                std::memcpy(Data, Chunk.Array, Length);
                Data += Length;
                Size -= Length;
                Index = this->ReadUInt16(&Chunk.NextChunk);
            }
            return ZFS_ZAP_LEAF_CHAIN_END == Index;
        }

        bool ReadFatZapLeaf(
            std::vector<std::uint8_t> const& Data,
            std::uint64_t& Next,
            ZapEntries& Entries,
            _Inout_opt_ SaLayouts* Layouts)
        {
            ZFS_ZAP_LEAF_HEADER Header = {};
            std::size_t HashSize = Data.size() / 16;
            if (Data.size() < sizeof(Header) + HashSize)
            {
                return false;
            }
            std::memcpy(&Header, Data.data(), sizeof(Header));
            auto Type = this->ReadUInt64(&Header.BlockType);
            if (ZFS_ZAP_BLOCK_TYPE_LEAF != Type ||
                ZFS_ZAP_LEAF_MAGIC != this->ReadUInt32(&Header.Magic))
            {
                return false;
            }
            Next = this->ReadUInt64(&Header.NextLeafBlock);
            auto Hash = Data.data() + sizeof(Header);
            auto Chunks = Hash + HashSize;
            std::size_t Count = (Data.size() - sizeof(Header) - HashSize) /
                ZFS_ZAP_LEAF_CHUNK_SIZE;
            std::vector<std::uint8_t> Visited(Count);
            for (std::size_t I = 0; I < HashSize; I += sizeof(MO_UINT16))
            {
                std::uint16_t Index = this->ReadUInt16(Hash + I);
                while (ZFS_ZAP_LEAF_CHAIN_END != Index)
                {
                    if (Index >= Count || Visited[Index])
                    {
                        return false;
                    }
                    Visited[Index] = 1;
                    ZFS_ZAP_LEAF_ENTRY Entry = {};
                    std::memcpy(
                        &Entry,
                        Chunks + Index * sizeof(Entry),
                        sizeof(Entry));
                    auto Kind = this->ReadUInt8(&Entry.Type);
                    if (ZFS_ZAP_LEAF_CHUNK_ENTRY != Kind)
                    {
                        return false;
                    }
                    Index = this->ReadUInt16(&Entry.NextEntryChunk);
                    auto Width = this->ReadUInt8(&Entry.IntegerSize);
                    auto Elements = this->ReadUInt16(&Entry.ValueLength);
                    auto First = this->ReadUInt16(&Entry.ValueChunk);
                    if (!Layouts &&
                        (sizeof(MO_UINT64) != Width || 1 != Elements))
                    {
                        continue;
                    }
                    std::uint8_t Name[ZFS_ZAP_MAX_NAME_LENGTH];
                    std::uint16_t Length = this->ReadUInt16(&Entry.NameLength);
                    if (!Length ||
                        Length > sizeof(Name) ||
                        !this->ReadFatZapArray(
                            Chunks,
                            Count,
                            this->ReadUInt16(&Entry.NameChunk),
                            Name,
                            Length) ||
                        Name[Length - 1])
                    {
                        return false;
                    }
                    std::string Key(
                        reinterpret_cast<const char*>(Name),
                        Length - 1);
                    if (Layouts)
                    {
                        auto Limit = MO_MIN(Count, g_MaximumZapChunksPerEntry);
                        if (sizeof(MO_UINT16) != Width ||
                            !Elements ||
                            Elements > Limit * ZFS_ZAP_LEAF_ARRAY_BYTES / Width)
                        {
                            return false;
                        }
                        std::vector<std::uint16_t> Ids(Elements);
                        if (!this->ReadFatZapArray(
                            Chunks,
                            Count,
                            First,
                            reinterpret_cast<PBYTE>(Ids.data()),
                            Ids.size() * Width))
                        {
                            return false;
                        }
                        for (auto& Id : Ids)
                        {
                            Id = ::MoMileFixedIntegerReadBigEndian16(&Id);
                        }
                        if (!Layouts->emplace(Key, std::move(Ids)).second)
                        {
                            return false;
                        }
                        continue;
                    }
                    std::uint8_t Value[sizeof(MO_UINT64)];
                    if (!this->ReadFatZapArray(
                        Chunks,
                        Count,
                        First,
                        Value,
                        sizeof(Value)))
                    {
                        return false;
                    }
                    Entries.emplace(
                        std::move(Key),
                        ::MoMileFixedIntegerReadBigEndian64(Value));
                }
            }
            return true;
        }

        bool ReadZap(
            ZfsDnode const& Meta,
            _In_ std::uint64_t ObjectId,
            _In_ std::uint8_t ObjectType,
            ZapEntries& Entries,
            _Out_opt_ bool* Unsupported = nullptr,
            _Inout_opt_ SaLayouts* Layouts = nullptr)
        {
            ZfsDnode Dnode;
            if (!this->ReadObjectDnode(Meta, ObjectId, Dnode, Unsupported) ||
                (ObjectType && ObjectType != this->ReadUInt8(&Dnode.Raw.Type)))
            {
                return false;
            }
            auto Data = this->ReadDnodeBlock(Dnode, 0, Unsupported);
            if (!Data)
            {
                return false;
            }
            auto Type = this->ReadUInt64(Data->data());
            if (!Layouts && ZFS_ZAP_BLOCK_TYPE_MICRO == Type)
            {
                for (std::size_t Offset = sizeof(ZFS_MICRO_ZAP_HEADER);
                    Offset + sizeof(ZFS_MICRO_ZAP_ENTRY) <= Data->size();
                    Offset += sizeof(ZFS_MICRO_ZAP_ENTRY))
                {
                    ZFS_MICRO_ZAP_ENTRY Entry = {};
                    std::memcpy(&Entry, Data->data() + Offset, sizeof(Entry));
                    if (!Entry.Name[0])
                    {
                        continue;
                    }
                    if (!std::memchr(Entry.Name, 0, sizeof(Entry.Name)))
                    {
                        return false;
                    }
                    Entries.emplace(Entry.Name, this->ReadUInt64(&Entry.Value));
                }
                return true;
            }

            ZFS_FAT_ZAP_HEADER Header = {};
            if (ZFS_ZAP_BLOCK_TYPE_HEADER != Type ||
                Data->size() < sizeof(Header))
            {
                return false;
            }
            std::memcpy(&Header, Data->data(), sizeof(Header));
            auto First = this->ReadUInt64(&Header.PointerTable.Block);
            auto Count = First
                ? this->ReadUInt64(&Header.PointerTable.NumBlocks) : 1;
            if (ZFS_FAT_ZAP_MAGIC != this->ReadUInt64(&Header.Magic) ||
                Count > 4096 ||
                Count > UINT64_MAX - First)
            {
                return false;
            }
            bool Partial = false;
            std::unordered_set<std::uint64_t> Visited;
            for (std::uint64_t I = 0; I < Count; ++I)
            {
                bool Skip = false;
                auto Table = First
                    ? this->ReadDnodeBlock(Dnode, First + I, &Skip) : Data;
                if (Skip)
                {
                    Partial = true;
                    continue;
                }
                if (!Table)
                {
                    return false;
                }
                // Reading a leaf may evict its pointer table from the cache.
                std::vector<std::uint64_t> Leaves;
                for (std::size_t Pos = First ? 0 : Table->size() / 2;
                    Pos + sizeof(MO_UINT64) <= Table->size();
                    Pos += sizeof(MO_UINT64))
                {
                    auto Leaf = this->ReadUInt64(Table->data() + Pos);
                    if (Leaf && (Leaves.empty() || Leaves.back() != Leaf))
                    {
                        Leaves.push_back(Leaf);
                    }
                }
                for (auto Leaf : Leaves)
                {
                    while (Leaf && Visited.insert(Leaf).second)
                    {
                        if (Visited.size() > 65536)
                        {
                            return false;
                        }
                        auto Bytes = this->ReadDnodeBlock(Dnode, Leaf, &Skip);
                        if (Skip)
                        {
                            // Other buckets can still have readable leaves.
                            Partial = true;
                            break;
                        }
                        if (!Bytes ||
                            !this->ReadFatZapLeaf(
                                *Bytes,
                                Leaf,
                                Entries,
                                Layouts))
                        {
                            return false;
                        }
                    }
                }
            }
            if (Unsupported)
            {
                *Unsupported = Partial;
            }
            return true;
        }

        bool ReadSaTables(
            ZfsDnode const& Meta,
            _In_ std::uint64_t ObjectId,
            SaTables& Tables,
            bool& Unsupported)
        {
            ZapEntries Objects;
            if (!this->ReadZap(Meta, ObjectId, 0, Objects, &Unsupported))
            {
                return false;
            }
            auto Registry = Objects.find("REGISTRY");
            auto Layouts = Objects.find("LAYOUTS");
            ZapEntries Entries;
            if (Registry == Objects.end() ||
                Layouts == Objects.end() ||
                !this->ReadZap(
                    Meta,
                    Registry->second,
                    0,
                    Entries,
                    &Unsupported))
            {
                return false;
            }
            Unsupported = false;
            for (auto const& Entry : Entries)
            {
                auto Id = static_cast<std::uint16_t>(Entry.second);
                SaAttribute Attribute;
                Attribute.Name = Entry.first;
                Attribute.Size = static_cast<std::uint16_t>(Entry.second >> 24);
                if (!Tables.Registry.emplace(Id, std::move(Attribute)).second)
                {
                    return false;
                }
            }
            return this->ReadZap(
                Meta,
                Layouts->second,
                0,
                Entries,
                &Unsupported,
                &Tables.Layouts);
        }

        bool ReadZnode(
            ZfsDnode const& Dnode,
            SaTables const& Tables,
            ZFS_ZNODE_PHYS& Node,
            NANAZIP_CODECS_ARCHIVE_BLOCK_RANGE& Link)
        {
            auto Type = this->ReadUInt8(&Dnode.Raw.BonusType);
            if (g_SaBonusType != Type)
            {
                auto Bonus = ::GetDnodeBonus(Dnode, sizeof(Node));
                if (!Bonus || (Type && ZFS_DMU_OT_ZNODE != Type))
                {
                    return false;
                }
                std::memcpy(&Node, Bonus, sizeof(Node));
                return true;
            }

            auto Bonus = ::GetDnodeBonus(Dnode, 8);
            if (!Bonus || g_SaMagic != this->ReadUInt32(Bonus))
            {
                return false;
            }
            // Low ten bits select the layout, the rest count header words.
            auto Info = this->ReadUInt16(Bonus + 4);
            auto Layout = Tables.Layouts.find(
                Mile::FormatString("%u", Info & 0x3FFU));
            std::size_t HeaderSize = (Info >> 10) * 8U;
            if (Layout == Tables.Layouts.end() ||
                HeaderSize < 8 ||
                HeaderSize > Dnode.BonusLength)
            {
                return false;
            }
            const struct
            {
                const char* Name;
                void* Data;
                std::size_t Size;
            } Fields[] =
            {
                { "ZPL_MODE", &Node.Mode, sizeof(Node.Mode) },
                { "ZPL_SIZE", &Node.Size, sizeof(Node.Size) },
                { "ZPL_LINKS", &Node.Links, sizeof(Node.Links) },
                { "ZPL_UID", &Node.UserId, sizeof(Node.UserId) },
                { "ZPL_GID", &Node.GroupId, sizeof(Node.GroupId) },
                { "ZPL_ATIME", Node.AccessTime, sizeof(Node.AccessTime) },
                { "ZPL_MTIME", Node.ModifiedTime, sizeof(Node.ModifiedTime) },
                { "ZPL_CTIME", Node.ChangeTime, sizeof(Node.ChangeTime) },
                { "ZPL_CRTIME", Node.CreationTime, sizeof(Node.CreationTime) },
            };
            bool HasSize = false;
            std::size_t Offset = HeaderSize;
            std::size_t LengthOffset = 6;
            for (auto Id : Layout->second)
            {
                auto Found = Tables.Registry.find(Id);
                if (Found == Tables.Registry.end())
                {
                    return false;
                }
                auto const& Attribute = Found->second;
                std::size_t Length = Attribute.Size;
                if (!Length)
                {
                    if (LengthOffset + 2 > HeaderSize)
                    {
                        return false;
                    }
                    Length = this->ReadUInt16(Bonus + LengthOffset);
                    LengthOffset += 2;
                }
                if (Offset + Length > Dnode.BonusLength)
                {
                    return false;
                }
                if ("ZPL_SYMLINK" == Attribute.Name)
                {
                    Link.Offset = Dnode.Offset + ZFS_DNODE_HEADER_SIZE +
                        (Bonus - Dnode.Raw.Payload) + Offset;
                    Link.Size = Length;
                }
                for (auto const& Field : Fields)
                {
                    if (Attribute.Name == Field.Name)
                    {
                        if (Length != Field.Size)
                        {
                            return false;
                        }
                        std::memcpy(Field.Data, Bonus + Offset, Length);
                        HasSize = HasSize || Field.Data == &Node.Size;
                        break;
                    }
                }
                Offset = (Offset + Length + 7) & ~static_cast<std::size_t>(7);
            }
            return HasSize && this->ReadUInt64(&Node.Mode);
        }

        bool TraverseZplDirectory(
            ZfsDnode const& Meta,
            SaTables const& Tables,
            _In_ std::uint64_t ObjectId,
            std::string const& Prefix,
            _In_ std::uint32_t Depth,
            std::unordered_set<std::uint64_t>& Visited)
        {
            ZapEntries Entries;
            bool Unsupported = false;
            if (Depth > g_MaximumDirectoryDepth ||
                !this->ReadZap(
                    Meta,
                    ObjectId,
                    ZFS_DMU_OT_DIRECTORY_CONTENTS,
                    Entries,
                    &Unsupported))
            {
                return Unsupported;
            }
            for (auto const& Entry : Entries)
            {
                if (S_OK != this->m_ReadError ||
                    this->m_Items.size() >= g_MaximumItems)
                {
                    return false;
                }
                auto Inode = Tables.Layouts.empty()
                    ? Entry.second
                    : Entry.second & ZFS_DIRECTORY_ENTRY_OBJECT_MASK;
                ZfsDnode Dnode;
                ZFS_ZNODE_PHYS Node = {};
                NANAZIP_CODECS_ARCHIVE_BLOCK_RANGE Link = {};
                if (!::IsValidPathComponent(Entry.first) ||
                    !this->ReadObjectDnode(Meta, Inode, Dnode) ||
                    !this->ReadZnode(Dnode, Tables, Node, Link))
                {
                    continue;
                }
                ZfsArchiveItem Item;
                Item.Path = Prefix.empty()
                    ? Entry.first : Prefix + "\\" + Entry.first;
                Item.Inode = Inode;
                Item.Mode = static_cast<std::uint32_t>(
                    this->ReadUInt64(&Node.Mode));
                Item.Links = this->ReadUInt64(&Node.Links);
                Item.UserId = static_cast<std::uint32_t>(
                    this->ReadUInt64(&Node.UserId));
                Item.GroupId = static_cast<std::uint32_t>(
                    this->ReadUInt64(&Node.GroupId));
                Item.HasTimestamps = true;
                Item.AccessTime = ::ToFileTime(
                    this->ReadUInt64(&Node.AccessTime[0]),
                    this->ReadUInt64(&Node.AccessTime[1]));
                Item.ModifiedTime = ::ToFileTime(
                    this->ReadUInt64(&Node.ModifiedTime[0]),
                    this->ReadUInt64(&Node.ModifiedTime[1]));
                Item.ChangeTime = ::ToFileTime(
                    this->ReadUInt64(&Node.ChangeTime[0]),
                    this->ReadUInt64(&Node.ChangeTime[1]));
                Item.CreationTime = ::ToFileTime(
                    this->ReadUInt64(&Node.CreationTime[0]),
                    this->ReadUInt64(&Node.CreationTime[1]));

                auto Type = Item.Mode & ZFS_MODE_TYPE_MASK;
                auto ObjectType = this->ReadUInt8(&Dnode.Raw.Type);
                if (ZFS_MODE_DIRECTORY == Type)
                {
                    if (ZFS_DMU_OT_DIRECTORY_CONTENTS != ObjectType ||
                        !Visited.insert(Item.Inode).second)
                    {
                        continue;
                    }
                    Item.IsDirectory = true;
                    if (this->m_DirectoryPaths.insert(Item.Path).second)
                    {
                        this->m_Items.push_back(Item);
                    }
                    if (!this->TraverseZplDirectory(
                        Meta,
                        Tables,
                        Item.Inode,
                        Item.Path,
                        Depth + 1,
                        Visited))
                    {
                        return false;
                    }
                }
                else if (ZFS_MODE_REGULAR_FILE == Type ||
                    ZFS_MODE_SYMBOLIC_LINK == Type)
                {
                    Item.Size = this->ReadUInt64(&Node.Size);
                    if (ZFS_DMU_OT_PLAIN_FILE_CONTENTS != ObjectType ||
                        (ZFS_MODE_SYMBOLIC_LINK == Type && Item.Size > 65536))
                    {
                        continue;
                    }
                    this->BuildFileBlocks(Dnode, Item, &Link);
                    if (ZFS_MODE_SYMBOLIC_LINK == Type &&
                        !Item.Unsupported &&
                        Item.SymbolicLinkTarget.empty())
                    {
                        for (auto const& Range : Item.Blocks)
                        {
                            auto Start = Item.SymbolicLinkTarget.size();
                            auto Size = static_cast<std::size_t>(Range.Size);
                            Item.SymbolicLinkTarget.resize(Start + Size);
                            if (!this->ReadFileStream(
                                Range.Offset,
                                Item.SymbolicLinkTarget.data() + Start,
                                Size))
                            {
                                return false;
                            }
                        }
                        if (Item.SymbolicLinkTarget.size() != Item.Size)
                        {
                            Item.SymbolicLinkTarget.clear();
                        }
                    }
                    this->m_Items.push_back(std::move(Item));
                }
            }
            return true;
        }

        void EnsureDirectoryItemChain(std::string const& Path)
        {
            for (std::size_t Pos = 0; Pos < Path.size();)
            {
                auto End = Path.find('\\', Pos);
                std::string Prefix = Path.substr(0, End);
                if (this->m_DirectoryPaths.insert(Prefix).second &&
                    this->m_Items.size() < g_MaximumItems)
                {
                    ZfsArchiveItem Item;
                    Item.Path = std::move(Prefix);
                    Item.IsDirectory = true;
                    Item.Mode = ZFS_MODE_DIRECTORY | 0755U;
                    this->m_Items.push_back(std::move(Item));
                }
                if (std::string::npos == End)
                {
                    break;
                }
                Pos = End + 1;
            }
        }

        bool TraverseObjectSet(
            ZfsBlock const& Block,
            std::string const& Path)
        {
            // The MOS can still locate snapshots and child datasets even
            // when the active object set cannot be decoded.
            if (UINT64_MAX == Block.Offset ||
                ZFS_COMPRESSION_OFF != Block.Compression)
            {
                return true;
            }
            bool Unsupported = false;
            std::uint64_t Type = 0;
            ZfsDnode Meta;
            if (!this->ReadObjectSet(Block, Type, Meta))
            {
                return false;
            }
            ZapEntries Entries;
            if (ZFS_DMU_OST_ZFS == Type)
            {
                if (!this->ReadZap(
                    Meta,
                    ZFS_ZPL_MASTER_NODE_OBJECT_ID,
                    ZFS_DMU_OT_MASTER_NODE,
                    Entries,
                    &Unsupported))
                {
                    return Unsupported;
                }
                auto Root = Entries.find(ZFS_ZPL_ROOT_KEY);
                if (Root == Entries.end())
                {
                    return Unsupported;
                }
                if (!Root->second)
                {
                    return false;
                }
                SaTables Tables;
                auto Sa = Entries.find(ZFS_ZPL_SA_ATTRS_KEY);
                if (Sa != Entries.end() &&
                    Sa->second &&
                    !this->ReadSaTables(Meta, Sa->second, Tables, Unsupported))
                {
                    return Unsupported;
                }
                this->EnsureDirectoryItemChain(Path);
                std::unordered_set<std::uint64_t> Visited;
                Visited.insert(Root->second);
                return this->TraverseZplDirectory(
                    Meta,
                    Tables,
                    Root->second,
                    Path,
                    0,
                    Visited);
            }
            if (ZFS_DMU_OST_ZVOL == Type && !Path.empty())
            {
                ZfsDnode Dnode;
                if (!this->ReadObjectDnode(
                    Meta,
                    ZFS_ZVOL_DATA_OBJECT_ID,
                    Dnode,
                    &Unsupported) ||
                    ZFS_DMU_OT_ZVOL != this->ReadUInt8(&Dnode.Raw.Type) ||
                    !this->ReadZap(
                        Meta,
                        ZFS_ZVOL_PROPERTIES_OBJECT_ID,
                        ZFS_DMU_OT_ZVOL_PROP,
                        Entries,
                        &Unsupported))
                {
                    return Unsupported;
                }
                auto Size = Entries.find(ZFS_ZVOL_SIZE_KEY);
                if (Size == Entries.end())
                {
                    return Unsupported;
                }
                auto End = Path.rfind('\\');
                if (std::string::npos != End)
                {
                    this->EnsureDirectoryItemChain(Path.substr(0, End));
                }
                if (this->m_Items.size() >= g_MaximumItems)
                {
                    return false;
                }
                ZfsArchiveItem Item;
                Item.Path = Path;
                Item.Size = Size->second;
                Item.Inode = ZFS_ZVOL_DATA_OBJECT_ID;
                Item.Mode = ZFS_MODE_REGULAR_FILE | 0644U;
                this->BuildFileBlocks(Dnode, Item);
                this->m_Items.push_back(std::move(Item));
            }
            return true;
        }

        bool TraverseDataset(
            ZfsDnode const& Meta,
            _In_ std::uint64_t ObjectId,
            std::string const& Path,
            _In_ bool Snapshot)
        {
            ZfsDnode Dnode;
            bool Unsupported = false;
            if (!this->ReadObjectDnode(Meta, ObjectId, Dnode, &Unsupported) ||
                ZFS_DMU_OT_DSL_DATASET != this->ReadUInt8(&Dnode.Raw.Type))
            {
                return Unsupported;
            }
            ZFS_DSL_DATASET_PHYS Dataset = {};
            auto Bonus = ::GetDnodeBonus(Dnode, sizeof(Dataset));
            if (!Bonus)
            {
                return false;
            }
            std::memcpy(&Dataset, Bonus, sizeof(Dataset));
            auto Names = this->ReadUInt64(&Dataset.SnapshotNamesZapObject);
            auto Block = this->DecodeBlockPointer(Dataset.BlockPointer);
            if (!this->TraverseObjectSet(Block, Path))
            {
                return false;
            }
            ZapEntries Entries;
            if (!Snapshot &&
                Names &&
                this->ReadZap(Meta, Names, ZFS_DMU_OT_DSL_DS_SNAP_MAP, Entries))
            {
                std::string Prefix = Path.empty()
                    ? ".zfs\\snapshot\\" : Path + "\\.zfs\\snapshot\\";
                for (auto const& Entry : Entries)
                {
                    if (S_OK != this->m_ReadError)
                    {
                        return false;
                    }
                    if (::IsValidPathComponent(Entry.first) && Entry.second)
                    {
                        this->TraverseDataset(
                            Meta,
                            Entry.second,
                            Prefix + Entry.first,
                            true);
                    }
                }
            }
            return true;
        }

        bool TraverseDslDirectory(
            ZfsDnode const& Meta,
            _In_ std::uint64_t ObjectId,
            std::string const& Path,
            _In_ std::uint32_t Depth,
            std::unordered_set<std::uint64_t>& Visited)
        {
            ZfsDnode Dnode;
            bool Unsupported = false;
            if (Depth > g_MaximumDatasetDepth ||
                !Visited.insert(ObjectId).second ||
                !this->ReadObjectDnode(Meta, ObjectId, Dnode, &Unsupported) ||
                ZFS_DMU_OT_DSL_DIR != this->ReadUInt8(&Dnode.Raw.Type))
            {
                return Depth && Unsupported;
            }
            ZFS_DSL_DIR_PHYS Directory = {};
            auto Bonus = ::GetDnodeBonus(Dnode, sizeof(Directory));
            if (!Bonus)
            {
                return false;
            }
            std::memcpy(&Directory, Bonus, sizeof(Directory));
            if (!Depth)
            {
                auto Used = this->ReadUInt64(&Directory.UsedBytes);
                if (this->m_AllocatableSize >= Used)
                {
                    this->m_FreeSpace = this->m_AllocatableSize - Used;
                    this->m_HasFreeSpace = true;
                }
            }
            auto Head = this->ReadUInt64(&Directory.HeadDatasetObject);
            auto Children = this->ReadUInt64(
                &Directory.ChildDirectoryZapObject);
            if (Head && !this->TraverseDataset(Meta, Head, Path, false))
            {
                return false;
            }
            if (!Children)
            {
                return true;
            }
            ZapEntries Entries;
            if (!this->ReadZap(
                Meta,
                Children,
                ZFS_DMU_OT_DSL_DIR_CHILD_MAP,
                Entries,
                &Unsupported))
            {
                return Unsupported;
            }
            for (auto const& Entry : Entries)
            {
                auto const& Name = Entry.first;
                if (!::IsValidPathComponent(Name) ||
                    '$' == Name[0] ||
                    !Entry.second)
                {
                    continue;
                }
                if (!this->TraverseDslDirectory(
                    Meta,
                    Entry.second,
                    Path.empty() ? Name : Path + "\\" + Name,
                    Depth + 1,
                    Visited))
                {
                    return false;
                }
            }
            return true;
        }

        void ReadPoolName(
            ZfsDnode const& Meta,
            _In_ std::uint64_t ObjectId)
        {
            ZfsDnode Dnode;
            if (!this->ReadObjectDnode(Meta, ObjectId, Dnode) ||
                ZFS_DMU_OT_PACKED_NVLIST != this->ReadUInt8(&Dnode.Raw.Type))
            {
                return;
            }
            auto Bonus = ::GetDnodeBonus(
                Dnode,
                sizeof(ZFS_PACKED_NVLIST_BONUS));
            if (!Bonus)
            {
                return;
            }
            auto Size = this->ReadUInt64(Bonus);
            if (!Size || Size > (64U << 20))
            {
                return;
            }
            std::vector<std::uint8_t> Bytes;
            for (std::uint64_t I = 0; Bytes.size() < Size; ++I)
            {
                auto Data = this->ReadDnodeBlock(Dnode, I);
                if (!Data)
                {
                    return;
                }
                auto Length = MO_MIN(Size - Bytes.size(), Data->size());
                Bytes.insert(
                    Bytes.end(),
                    Data->begin(),
                    Data->begin() + Length);
            }
            LabelConfigInfo Config;
            if (::ReadNvlist(Bytes.data(), Bytes.size(), Config))
            {
                this->m_VolumeName = std::move(Config.PoolName);
            }
        }

        bool OpenPool()
        {
            LabelConfigInfo Config;
            ZFS_UBERBLOCK Active = {};
            if (this->m_PhysicalSize < ZFS_VDEV_DATA_OFFSET + ZFS_SECTOR_SIZE ||
                !this->FindActiveUberblock(Config, Active))
            {
                return false;
            }
            this->m_PoolVersion = this->ReadUInt64(&Active.Version);
            this->m_ModifiedTime = ::ToFileTime(
                this->ReadUInt64(&Active.Timestamp),
                0);
            this->m_VolumeName = std::move(Config.PoolName);
            this->m_LocalTopVdevId = Config.TopVdevId;
            this->m_AllocatableSize = Config.AllocatableSize;
            const std::uint64_t Reserved =
                ZFS_VDEV_DATA_OFFSET + ZFS_VDEV_END_LABELS_SIZE;
            if (Config.AllocatableSize &&
                this->m_PhysicalSize >= Reserved &&
                Config.AllocatableSize <= this->m_PhysicalSize - Reserved)
            {
                this->m_PhysicalSize = Config.AllocatableSize + Reserved;
            }

            auto Block = this->DecodeBlockPointer(Active.RootBlockPointer);
            std::uint64_t Type = 0;
            ZfsDnode Meta;
            ZapEntries Entries;
            if (!this->ReadObjectSet(Block, Type, Meta) ||
                ZFS_DMU_OST_META != Type ||
                !this->ReadZap(
                    Meta,
                    ZFS_MOS_OBJECT_DIRECTORY_ID,
                    ZFS_DMU_OT_OBJECT_DIRECTORY,
                    Entries))
            {
                return false;
            }
            auto Root = Entries.find(ZFS_MOS_ROOT_DATASET_KEY);
            if (Root == Entries.end() || !Root->second)
            {
                return false;
            }
            auto Name = Entries.find(ZFS_MOS_CONFIG_KEY);
            if (this->m_VolumeName.empty() && Name != Entries.end())
            {
                this->ReadPoolName(Meta, Name->second);
            }
            std::unordered_set<std::uint64_t> Visited;
            return this->TraverseDslDirectory(
                Meta,
                Root->second,
                std::string(),
                0,
                Visited);
        }

    public:

        virtual ~Zfs()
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
            UINT64 Size = 0;
            HRESULT hr = Stream->Seek(0, STREAM_SEEK_END, &Size);
            if (S_OK == hr && OpenCallback)
            {
                hr = OpenCallback->SetTotal(nullptr, &Size);
            }
            if (S_OK != hr)
            {
                return hr;
            }
            this->m_FileStream = Stream;
            Stream->AddRef();
            this->m_PhysicalSize = Size;
            this->m_OpenCallback = OpenCallback;
            bool Valid = this->OpenPool();
            this->m_OpenCallback = nullptr;
            this->m_DirectoryPaths.clear();
            this->m_BlockCache.clear();
            hr = this->m_ReadError;
            if (S_OK == hr && !Valid)
            {
                hr = S_FALSE;
            }
            if (S_OK == hr && OpenCallback)
            {
                UINT64 Files = this->m_Items.size();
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
            this->m_IsCurrentBlockBigEndian = false;
            this->m_ReadError = S_OK;
            this->m_PoolVersion = 0;
            this->m_PhysicalSize = 0;
            this->m_AllocatableSize = 0;
            this->m_FreeSpace = 0;
            this->m_HasFreeSpace = false;
            this->m_ModifiedTime = {};
            this->m_VolumeName.clear();
            this->m_LocalTopVdevId = 0;
            this->m_Items.clear();
            this->m_BlockIndexSize = 0;
            this->m_DirectoryPaths.clear();
            this->m_BlockCache.clear();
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
            if (Index >= this->m_Items.size())
            {
                return E_INVALIDARG;
            }
            auto const& Item = this->m_Items[Index];
            switch (PropId)
            {
            case SevenZipArchivePath:
            case SevenZipArchiveSymbolicLink:
            {
                bool Link = SevenZipArchiveSymbolicLink == PropId;
                if (Link && Item.SymbolicLinkTarget.empty())
                {
                    break;
                }
                std::wstring Text = Mile::ToWideString(
                    CP_UTF8,
                    Link ? Item.SymbolicLinkTarget : Item.Path);
                Value->bstrVal = ::SysAllocStringLen(
                    Text.data(),
                    static_cast<UINT>(Text.size()));
                if (!Value->bstrVal)
                {
                    return E_OUTOFMEMORY;
                }
                Value->vt = VT_BSTR;
                break;
            }
            case SevenZipArchiveIsDirectory:
                Value->boolVal = Item.IsDirectory
                    ? VARIANT_TRUE : VARIANT_FALSE;
                Value->vt = VT_BOOL;
                break;
            case SevenZipArchiveSize:
            case SevenZipArchivePackSize:
                if (!Item.IsDirectory)
                {
                    Value->uhVal.QuadPart = SevenZipArchiveSize == PropId
                        ? Item.Size : Item.PackSize;
                    Value->vt = VT_UI8;
                }
                break;
            case SevenZipArchiveMethod:
                if (Item.HasLzjb)
                {
                    Value->bstrVal = ::SysAllocString(L"LZJB");
                    if (!Value->bstrVal)
                    {
                        return E_OUTOFMEMORY;
                    }
                    Value->vt = VT_BSTR;
                }
                break;
            case SevenZipArchiveCreationTime:
                if (Item.HasTimestamps)
                {
                    Value->filetime = Item.CreationTime;
                    Value->vt = VT_FILETIME;
                }
                break;
            case SevenZipArchiveAccessTime:
                if (Item.HasTimestamps)
                {
                    Value->filetime = Item.AccessTime;
                    Value->vt = VT_FILETIME;
                }
                break;
            case SevenZipArchiveModifiedTime:
                if (Item.HasTimestamps)
                {
                    Value->filetime = Item.ModifiedTime;
                    Value->vt = VT_FILETIME;
                }
                break;
            case SevenZipArchiveMetadataChangedTime:
                if (Item.HasTimestamps)
                {
                    Value->filetime = Item.ChangeTime;
                    Value->vt = VT_FILETIME;
                }
                break;
            case SevenZipArchivePosixAttributes:
                if (Item.Mode)
                {
                    Value->ulVal = Item.Mode;
                    Value->vt = VT_UI4;
                }
                break;
            case SevenZipArchiveLinks:
                if (Item.Links)
                {
                    Value->uhVal.QuadPart = Item.Links;
                    Value->vt = VT_UI8;
                }
                break;
            case SevenZipArchiveInode:
                if (Item.Inode)
                {
                    Value->uhVal.QuadPart = Item.Inode;
                    Value->vt = VT_UI8;
                }
                break;
            case SevenZipArchiveUserId:
                Value->ulVal = Item.UserId;
                Value->vt = VT_UI4;
                break;
            case SevenZipArchiveGroupId:
                Value->ulVal = Item.GroupId;
                Value->vt = VT_UI4;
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
                auto const& Item = this->m_Items[Index];
                TotalSize += MO_MIN(Item.Size, UINT64_MAX - TotalSize);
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
                    if (!Item.IsDirectory && !OutputStream && !TestMode)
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

                INT32 Result = Item.Unsupported
                    ? SevenZipExtractOperationResultUnsupportedMethod
                    : SevenZipExtractOperationResultSuccess;
                if (S_OK == hr && !Item.IsDirectory && !Item.Unsupported)
                {
                    UINT64 NumberOfBytesWritten = 0;
                    hr = ::NanaZipCodecsExtractArchiveFileItem(
                        this->m_FileStream,
                        Item.Blocks.data(),
                        Item.Blocks.size(),
                        TestMode ? nullptr : OutputStream,
                        ExtractCallback,
                        TotalCompleted,
                        &NumberOfBytesWritten,
                        &Result);
                    TotalCompleted += NumberOfBytesWritten;
                    if (SevenZipExtractOperationResultUnavailable == Result &&
                        E_ABORT != hr &&
                        E_OUTOFMEMORY != hr)
                    {
                        Result = SevenZipExtractOperationResultDataError;
                        hr = S_OK;
                    }
                    if (S_OK == hr &&
                        SevenZipExtractOperationResultSuccess == Result &&
                        NumberOfBytesWritten != Item.Size)
                    {
                        Result = SevenZipExtractOperationResultDataError;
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
            case SevenZipArchiveFileSystem:
            case SevenZipArchiveVolumeName:
            {
                if (SevenZipArchiveVolumeName == PropId &&
                    this->m_VolumeName.empty())
                {
                    break;
                }
                std::wstring Text = SevenZipArchiveFileSystem == PropId
                    ? Mile::FormatWideString(L"ZFS v%llu", this->m_PoolVersion)
                    : Mile::ToWideString(CP_UTF8, this->m_VolumeName);
                Value->bstrVal = ::SysAllocStringLen(
                    Text.data(),
                    static_cast<UINT>(Text.size()));
                if (!Value->bstrVal)
                {
                    return E_OUTOFMEMORY;
                }
                Value->vt = VT_BSTR;
                break;
            }
            case SevenZipArchivePhysicalSize:
                Value->uhVal.QuadPart = this->m_PhysicalSize;
                Value->vt = VT_UI8;
                break;
            case SevenZipArchiveFreeSpace:
                if (this->m_HasFreeSpace)
                {
                    Value->uhVal.QuadPart = this->m_FreeSpace;
                    Value->vt = VT_UI8;
                }
                break;
            case SevenZipArchiveModifiedTime:
                Value->filetime = this->m_ModifiedTime;
                Value->vt = VT_FILETIME;
                break;
            case SevenZipArchiveUnpackVersion:
                Value->uhVal.QuadPart = this->m_PoolVersion;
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

    IInArchive* CreateZfs()
    {
        return new Zfs();
    }
}
