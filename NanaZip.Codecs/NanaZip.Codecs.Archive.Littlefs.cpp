/*
 * PROJECT:    NanaZip
 * FILE:       NanaZip.Codecs.Archive.Littlefs.cpp
 * PURPOSE:    Implementation for littlefs file system image readonly support
 *
 * LICENSE:    The MIT License
 *
 * MAINTAINER: MouriNaruto (Kenji.Mouri@outlook.com)
 */

#include "NanaZip.Codecs.h"

#include "NanaZip.Codecs.SevenZipWrapper.h"
#include "NanaZip.Codecs.Specification.Littlefs.h"

#include <Mile.Helpers.CppBase.h>
#include <Mile.Mobility.Utilities.FixedInteger.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <unordered_set>
#include <vector>

namespace
{
    struct PropertyItem
    {
        PROPID Property;
        VARTYPE Type;
    };

    const PropertyItem g_ArchivePropertyItems[] =
    {
        { SevenZipArchiveFileSystem, VT_BSTR },
        { SevenZipArchivePhysicalSize, VT_UI8 },
        { SevenZipArchiveFreeSpace, VT_UI8 },
        { SevenZipArchiveClusterSize, VT_UI4 },
        { SevenZipArchiveUnpackVersion, VT_UI8 },
    };

    const std::size_t g_ArchivePropertyItemsCount =
        sizeof(g_ArchivePropertyItems) / sizeof(*g_ArchivePropertyItems);

    const PropertyItem g_PropertyItems[] =
    {
        { SevenZipArchivePath, VT_BSTR },
        { SevenZipArchiveIsDirectory, VT_BOOL },
        { SevenZipArchiveSize, VT_UI8 },
        { SevenZipArchivePackSize, VT_UI8 },
        { SevenZipArchiveInode, VT_UI8 },
    };

    const std::size_t g_PropertyItemsCount =
        sizeof(g_PropertyItems) / sizeof(*g_PropertyItems);

    constexpr std::size_t g_ExtractBufferSize = 1U << 16;
    constexpr std::uint32_t g_MaximumBlockSize = 1U << 24;
    constexpr std::uint64_t g_MaximumSuperBlockScanBytes = 1U << 20;
    constexpr std::uint32_t g_MaximumDirectoryDepth = 256;

    struct LittlefsItem
    {
        std::string Path;
        std::uint64_t Inode = 0;
        std::uint32_t Size = 0;
        std::uint64_t PackSize = 0;
        bool IsDirectory = false;
        bool IsInline = false;
        std::uint64_t InlineOffset = 0;
        std::vector<std::uint32_t> CtzBlocks;
    };

    struct V2Slot
    {
        bool HasName = false;
        std::uint16_t NameType = 0;
        std::string Name;
        bool HasStruct = false;
        std::uint16_t StructType = 0;
        std::uint32_t Pair[2] = { LITTLEFS_NULL_BLOCK, LITTLEFS_NULL_BLOCK };
        std::uint32_t CtzHead = LITTLEFS_NULL_BLOCK;
        std::uint32_t FileSize = 0;
        std::uint64_t InlineOffset = 0;
    };

    struct V2ParsedMetadataPair
    {
        std::uint32_t ActiveBlock = LITTLEFS_NULL_BLOCK;
        std::uint32_t BackupBlock = LITTLEFS_NULL_BLOCK;
        std::uint32_t Revision = 0;
        std::uint32_t Tail[2] = { LITTLEFS_NULL_BLOCK, LITTLEFS_NULL_BLOCK };
        bool IsHardTail = false;
        bool HasSuperBlock = false;
        LITTLEFS_V2_SUPERBLOCK_INLINE_STRUCTURE SuperBlock = {};
        bool HasMoveState = false;
        LITTLEFS_V2_MOVE_STATE MoveState = {};
        std::vector<V2Slot> Slots;
    };
}

namespace NanaZip::Codecs::Archive
{
    struct Littlefs : public Mile::ComObject<Littlefs, IInArchive>
    {
    private:

        IInStream* m_FileStream = nullptr;
        std::uint64_t m_PhysicalSize = 0;
        std::uint64_t m_FreeSpace = 0;
        std::uint32_t m_BlockSize = 0;
        std::uint32_t m_BlockCount = 0;
        std::uint16_t m_VersionMajor = 0;
        std::uint16_t m_VersionMinor = 0;
        std::uint32_t m_MaximumNameLength = 0;
        std::uint32_t m_MaximumFileLength = 0;
        std::vector<LittlefsItem> m_Items;
        bool m_IsInitialized = false;

    private:

        std::uint8_t ReadUInt8(
            const void* BaseAddress)
        {
            return ::MoMileFixedIntegerRead8(BaseAddress);
        }

        std::uint16_t ReadUInt16(
            const void* BaseAddress)
        {
            return ::MoMileFixedIntegerReadLittleEndian16(BaseAddress);
        }

        std::uint32_t ReadUInt32(
            const void* BaseAddress)
        {
            return ::MoMileFixedIntegerReadLittleEndian32(BaseAddress);
        }

        std::uint64_t ReadUInt64(
            const void* BaseAddress)
        {
            return ::MoMileFixedIntegerReadLittleEndian64(BaseAddress);
        }

        std::int8_t ReadInt8(
            const void* BaseAddress)
        {
            return static_cast<std::int8_t>(this->ReadUInt8(BaseAddress));
        }

        std::int16_t ReadInt16(
            const void* BaseAddress)
        {
            return static_cast<std::int16_t>(this->ReadUInt16(BaseAddress));
        }

        std::int32_t ReadInt32(
            const void* BaseAddress)
        {
            return static_cast<std::int32_t>(this->ReadUInt32(BaseAddress));
        }

        std::int64_t ReadInt64(
            const void* BaseAddress)
        {
            return static_cast<std::int64_t>(this->ReadUInt64(BaseAddress));
        }

        std::uint32_t ReadBigEndianUInt32(
            const void* BaseAddress)
        {
            return ::MoMileFixedIntegerReadBigEndian32(BaseAddress);
        }

        static std::uint32_t ComputeCrc32(
            std::uint32_t InitialCrc,
            const void* Buffer,
            std::size_t Size)
        {
            static const std::uint32_t CrcTable[16] =
            {
                0x00000000U, 0x1DB71064U, 0x3B6E20C8U, 0x26D930ACU,
                0x76DC4190U, 0x6B6B51F4U, 0x4DB26158U, 0x5005713CU,
                0xEDB88320U, 0xF00F9344U, 0xD6D6A3E8U, 0xCB61B38CU,
                0x9B64C2B0U, 0x86D3D2D4U, 0xA00AE278U, 0xBDBDF21CU,
            };

            std::uint32_t Crc = InitialCrc;
            const std::uint8_t* Data =
                reinterpret_cast<const std::uint8_t*>(Buffer);
            for (std::size_t i = 0; i < Size; ++i)
            {
                Crc = (Crc >> 4) ^ CrcTable[(Crc ^ (Data[i] >> 0)) & 0x0FU];
                Crc = (Crc >> 4) ^ CrcTable[(Crc ^ (Data[i] >> 4)) & 0x0FU];
            }
            return Crc;
        }

        static std::int32_t CompareSequence(
            std::uint32_t Left,
            std::uint32_t Right)
        {
            return static_cast<std::int32_t>(Left - Right);
        }

        static std::uint32_t PopCount32(
            std::uint32_t Value)
        {
            Value = Value - ((Value >> 1) & 0x55555555U);
            Value = (Value & 0x33333333U) + ((Value >> 2) & 0x33333333U);
            return (((Value + (Value >> 4)) & 0x0F0F0F0FU) * 0x01010101U) >> 24;
        }

        static std::uint32_t CountTrailingZeros32(
            std::uint32_t Value)
        {
            if (0 == Value)
            {
                return 32;
            }
            std::uint32_t Count = 0;
            while (0 == (Value & 1U))
            {
                Value >>= 1;
                ++Count;
            }
            return Count;
        }

        static bool IsNullPair(
            const std::uint32_t Pair[2])
        {
            return (
                LITTLEFS_NULL_BLOCK == Pair[0] ||
                LITTLEFS_NULL_BLOCK == Pair[1]);
        }

        static bool PairsShareBlock(
            const std::uint32_t Left[2],
            const std::uint32_t Right[2])
        {
            return (
                Left[0] == Right[0] ||
                Left[1] == Right[1] ||
                Left[0] == Right[1] ||
                Left[1] == Right[0]);
        }

        static std::uint64_t MakePairKey(
            std::uint32_t First,
            std::uint32_t Second)
        {
            std::uint32_t Low = (std::min)(First, Second);
            std::uint32_t High = (std::max)(First, Second);
            return (static_cast<std::uint64_t>(High) << 32) | Low;
        }

        static bool IsValidUtf8(
            const char* Data,
            std::size_t Length)
        {
            const std::uint8_t* Bytes =
                reinterpret_cast<const std::uint8_t*>(Data);
            std::size_t i = 0;
            while (i < Length)
            {
                std::uint8_t b0 = Bytes[i];
                if (b0 < 0x80U)
                {
                    if (b0 < 0x20U || 0x7FU == b0)
                    {
                        return false;
                    }
                    ++i;
                }
                else if ((b0 & 0xE0U) == 0xC0U)
                {
                    if (i + 1 >= Length)
                    {
                        return false;
                    }
                    std::uint8_t b1 = Bytes[i + 1];
                    if ((b1 & 0xC0U) != 0x80U || b0 < 0xC2U)
                    {
                        return false;
                    }
                    i += 2;
                }
                else if ((b0 & 0xF0U) == 0xE0U)
                {
                    if (i + 2 >= Length)
                    {
                        return false;
                    }
                    std::uint8_t b1 = Bytes[i + 1];
                    std::uint8_t b2 = Bytes[i + 2];
                    if ((b1 & 0xC0U) != 0x80U || (b2 & 0xC0U) != 0x80U)
                    {
                        return false;
                    }
                    if ((0xE0U == b0 && b1 < 0xA0U) ||
                        (0xEDU == b0 && b1 >= 0xA0U))
                    {
                        return false;
                    }
                    i += 3;
                }
                else if ((b0 & 0xF8U) == 0xF0U)
                {
                    if (i + 3 >= Length)
                    {
                        return false;
                    }
                    std::uint8_t b1 = Bytes[i + 1];
                    std::uint8_t b2 = Bytes[i + 2];
                    std::uint8_t b3 = Bytes[i + 3];
                    if ((b1 & 0xC0U) != 0x80U ||
                        (b2 & 0xC0U) != 0x80U ||
                        (b3 & 0xC0U) != 0x80U)
                    {
                        return false;
                    }
                    if ((0xF0U == b0 && b1 < 0x90U) ||
                        (0xF4U == b0 && b1 >= 0x90U) ||
                        b0 > 0xF4U)
                    {
                        return false;
                    }
                    i += 4;
                }
                else
                {
                    return false;
                }
            }
            return true;
        }

        bool ValidateEntryName(
            const char* RawName,
            std::size_t NameLength,
            std::string& OutName)
        {
            if (0 == NameLength || NameLength > this->m_MaximumNameLength)
            {
                return false;
            }

            if ((1 == NameLength && '.' == RawName[0]) ||
                (2 == NameLength && '.' == RawName[0] && '.' == RawName[1]))
            {
                return false;
            }

            for (std::size_t i = 0; i < NameLength; ++i)
            {
                if ('/' == RawName[i] || '\\' == RawName[i])
                {
                    return false;
                }
            }

            if (!Littlefs::IsValidUtf8(RawName, NameLength))
            {
                return false;
            }

            OutName.assign(RawName, NameLength);
            return true;
        }

        HRESULT ReadFileStream(
            _In_ std::uint64_t Offset,
            _Out_ PVOID Buffer,
            _In_ SIZE_T NumberOfBytesToRead)
        {
            if (!this->m_FileStream)
            {
                return S_FALSE;
            }

            if (Offset > static_cast<std::uint64_t>(MO_INT64_MAX))
            {
                return S_FALSE;
            }

            if (0 == NumberOfBytesToRead)
            {
                return S_OK;
            }

            if (SUCCEEDED(this->m_FileStream->Seek(
                static_cast<INT64>(Offset),
                STREAM_SEEK_SET,
                nullptr)))
            {
                SIZE_T NumberOfBytesRead = 0;
                if (SUCCEEDED(::NanaZipCodecsReadInputStream(
                    this->m_FileStream,
                    Buffer,
                    NumberOfBytesToRead,
                    &NumberOfBytesRead)))
                {
                    if (NumberOfBytesToRead == NumberOfBytesRead)
                    {
                        return S_OK;
                    }
                }
            }

            return S_FALSE;
        }

        bool GetBlockByteOffset(
            std::uint32_t BlockIndex,
            PMO_UINT64 OutOffset)
        {
            if (BlockIndex >= this->m_BlockCount)
            {
                return false;
            }

            return ::MoMileFixedIntegerCheckedMultiplication64(
                OutOffset,
                MO_FALSE,
                BlockIndex,
                this->m_BlockSize);
        }

        static std::uint32_t ComputeCtzBlockIndex(
            std::uint32_t BlockSize,
            PMO_UINT32 InOutOffset)
        {
            std::uint32_t Offset = *InOutOffset;
            std::uint32_t EffectiveSize =
                BlockSize - (2U * sizeof(std::uint32_t));
            std::uint32_t Index = Offset / EffectiveSize;
            if (0 == Index)
            {
                return 0;
            }

            std::uint32_t PointerOverhead =
                4U * (Littlefs::PopCount32(Index - 1U) + 2U);
            Index = (Offset - PointerOverhead) / EffectiveSize;
            *InOutOffset = Offset - (EffectiveSize * Index) -
                (4U * Littlefs::PopCount32(Index));
            return Index;
        }

        bool BuildCtzBlockList(
            std::uint32_t HeadBlock,
            std::uint32_t FileSize,
            std::vector<bool>& UsedBlocks,
            std::vector<std::uint32_t>& OutBlocks)
        {
            if (FileSize > this->m_MaximumFileLength)
            {
                return false;
            }

            if (0 == FileSize)
            {
                OutBlocks.clear();
                return true;
            }

            if (HeadBlock >= this->m_BlockCount)
            {
                return false;
            }

            std::uint32_t LastByteOffset = FileSize - 1U;
            std::uint32_t LastIndex = Littlefs::ComputeCtzBlockIndex(
                this->m_BlockSize,
                &LastByteOffset);

            std::uint64_t BlockCount64 = 0;
            if (!::MoMileFixedIntegerCheckedAddition64(
                &BlockCount64,
                MO_FALSE,
                LastIndex,
                1U))
            {
                return false;
            }

            if (BlockCount64 > this->m_BlockCount)
            {
                return false;
            }

            std::vector<std::uint32_t> Chain(
                static_cast<std::size_t>(BlockCount64));
            std::unordered_set<std::uint32_t> SeenInFile;
            SeenInFile.reserve(Chain.size());

            std::uint32_t CurrentBlock = HeadBlock;
            std::uint32_t CurrentIndex = LastIndex;

            while (true)
            {
                if (CurrentBlock >= this->m_BlockCount ||
                    !SeenInFile.insert(CurrentBlock).second)
                {
                    return false;
                }

                Chain[CurrentIndex] = CurrentBlock;
                UsedBlocks[CurrentBlock] = true;

                if (0 == CurrentIndex)
                {
                    break;
                }

                std::uint32_t PointerCount = 2U - (CurrentIndex & 1U);
                std::uint64_t BlockOffset = 0;
                if (!this->GetBlockByteOffset(CurrentBlock, &BlockOffset))
                {
                    return false;
                }

                MO_UINT32 RawPointers[2] = {};
                if (S_OK != this->ReadFileStream(
                    BlockOffset,
                    RawPointers,
                    PointerCount * sizeof(MO_UINT32)))
                {
                    return false;
                }

                if (2U == PointerCount)
                {
                    std::uint32_t PrevBlock = this->ReadUInt32(&RawPointers[0]);
                    if (PrevBlock >= this->m_BlockCount ||
                        !SeenInFile.insert(PrevBlock).second)
                    {
                        return false;
                    }

                    Chain[CurrentIndex - 1U] = PrevBlock;
                    UsedBlocks[PrevBlock] = true;
                }

                CurrentBlock = this->ReadUInt32(
                    &RawPointers[PointerCount - 1U]);
                CurrentIndex -= PointerCount;
            }

            OutBlocks = std::move(Chain);
            return true;
        }

        void MarkCtzBlocksUsed(
            std::uint32_t HeadBlock,
            std::uint32_t FileSize,
            std::vector<bool>& UsedBlocks)
        {
            std::vector<std::uint32_t> Discarded;
            this->BuildCtzBlockList(
                HeadBlock,
                FileSize,
                UsedBlocks,
                Discarded);
        }

        bool ProbeV1BlockForBlockSize(
            std::uint64_t BlockStartOffset,
            std::uint32_t ExpectedBlockIndex,
            std::uint64_t BundleSize,
            PMO_UINT32 OutBlockSize)
        {
            std::uint64_t MinSuperBytes = 0;
            if (!::MoMileFixedIntegerCheckedAddition64(
                &MinSuperBytes,
                MO_FALSE,
                BlockStartOffset,
                sizeof(LITTLEFS_V1_METADATA_HEADER) +
                sizeof(LITTLEFS_V1_ENTRY_HEADER) +
                sizeof(LITTLEFS_V1_SUPERBLOCK_ENTRY_CONTENT) +
                LITTLEFS_SUPERBLOCK_MAGIC_LENGTH +
                sizeof(LITTLEFS_V1_METADATA_FOOTER)))
            {
                return false;
            }

            if (MinSuperBytes > BundleSize)
            {
                return false;
            }

            struct V1ProbePrefix
            {
                LITTLEFS_V1_METADATA_HEADER MetadataHeader;
                LITTLEFS_V1_ENTRY_HEADER EntryHeader;
                LITTLEFS_V1_SUPERBLOCK_ENTRY_CONTENT SuperBlock;
            };

            V1ProbePrefix Prefix = {};
            if (S_OK != this->ReadFileStream(
                BlockStartOffset,
                &Prefix,
                sizeof(Prefix)))
            {
                return false;
            }

            std::uint8_t EntryType =
                this->ReadUInt8(&Prefix.EntryHeader.EntryType);
            std::uint8_t EntryLength =
                this->ReadUInt8(&Prefix.EntryHeader.EntryLength);
            std::uint8_t AttributeLength =
                this->ReadUInt8(&Prefix.EntryHeader.AttributeLength);
            std::uint8_t NameLength =
                this->ReadUInt8(&Prefix.EntryHeader.NameLength);

            if (LITTLEFS_V1_ENTRY_TYPE_SUPERBLOCK !=
                (EntryType & LITTLEFS_V1_ENTRY_TYPE_MASK) ||
                sizeof(LITTLEFS_V1_SUPERBLOCK_ENTRY_CONTENT) != EntryLength ||
                LITTLEFS_SUPERBLOCK_MAGIC_LENGTH != NameLength)
            {
                return false;
            }

            std::uint64_t MagicOffset = BlockStartOffset +
                sizeof(Prefix) + AttributeLength;
            if (MagicOffset + LITTLEFS_SUPERBLOCK_MAGIC_LENGTH > BundleSize)
            {
                return false;
            }

            char Magic[LITTLEFS_SUPERBLOCK_MAGIC_LENGTH] = {};
            if (S_OK != this->ReadFileStream(
                MagicOffset,
                Magic,
                sizeof(Magic)))
            {
                return false;
            }

            if (0 != std::memcmp(
                Magic,
                LITTLEFS_SUPERBLOCK_MAGIC,
                LITTLEFS_SUPERBLOCK_MAGIC_LENGTH))
            {
                return false;
            }

            std::uint32_t Version =
                this->ReadUInt32(&Prefix.SuperBlock.Version);
            std::uint16_t Major = static_cast<std::uint16_t>(Version >> 16);
            std::uint16_t Minor = static_cast<std::uint16_t>(Version & 0xFFFFU);
            if (LITTLEFS_V1_VERSION_MAJOR != Major ||
                Minor > LITTLEFS_V1_VERSION_MINOR_MAXIMUM)
            {
                return false;
            }

            std::uint32_t BlockSize =
                this->ReadUInt32(&Prefix.SuperBlock.BlockSize);
            std::uint32_t BlockCount =
                this->ReadUInt32(&Prefix.SuperBlock.BlockCount);
            if (BlockSize < LITTLEFS_MINIMUM_BLOCK_SIZE ||
                BlockSize > g_MaximumBlockSize ||
                BlockCount < 2U)
            {
                return false;
            }

            if (1U == ExpectedBlockIndex &&
                BlockStartOffset != static_cast<std::uint64_t>(BlockSize))
            {
                return false;
            }

            std::uint64_t PhysicalSize = 0;
            if (!::MoMileFixedIntegerCheckedMultiplication64(
                &PhysicalSize,
                MO_FALSE,
                BlockSize,
                BlockCount) ||
                PhysicalSize > BundleSize)
            {
                return false;
            }

            *OutBlockSize = BlockSize;
            return true;
        }

        bool ProbeV2BlockForBlockSize(
            std::uint64_t BlockStartOffset,
            std::uint32_t ExpectedBlockIndex,
            std::uint64_t BundleSize,
            PMO_UINT32 OutBlockSize)
        {
            std::uint64_t EndOffset = 0;
            if (!::MoMileFixedIntegerCheckedAddition64(
                &EndOffset,
                MO_FALSE,
                BlockStartOffset,
                sizeof(LITTLEFS_V2_SUPERBLOCK_HEADER)) ||
                EndOffset > BundleSize)
            {
                return false;
            }

            LITTLEFS_V2_SUPERBLOCK_HEADER Header = {};
            if (S_OK != this->ReadFileStream(
                BlockStartOffset,
                &Header,
                sizeof(Header)))
            {
                return false;
            }

            LITTLEFS_V2_METADATA_TAG Tag = {};
            Tag.Value = LITTLEFS_V2_INITIAL_TAG ^
                this->ReadBigEndianUInt32(&Header.SuperBlockTag);
            if (0 != Tag.Information.Invalid ||
                LITTLEFS_V2_TYPE_SUPERBLOCK != Tag.Information.Type ||
                0 != Tag.Information.Id ||
                LITTLEFS_SUPERBLOCK_MAGIC_LENGTH != Tag.Information.Length)
            {
                return false;
            }

            if (0 != std::memcmp(
                Header.Magic,
                LITTLEFS_SUPERBLOCK_MAGIC,
                LITTLEFS_SUPERBLOCK_MAGIC_LENGTH))
            {
                return false;
            }

            Tag.Value ^= this->ReadBigEndianUInt32(&Header.StructureTag);
            if (0 != Tag.Information.Invalid ||
                LITTLEFS_V2_TYPE_INLINE_STRUCTURE != Tag.Information.Type ||
                0 != Tag.Information.Id ||
                sizeof(LITTLEFS_V2_SUPERBLOCK_INLINE_STRUCTURE) !=
                    Tag.Information.Length)
            {
                return false;
            }

            std::uint32_t Version =
                this->ReadUInt32(&Header.SuperBlock.Version);
            std::uint16_t Major = static_cast<std::uint16_t>(Version >> 16);
            std::uint16_t Minor = static_cast<std::uint16_t>(Version & 0xFFFFU);
            if (LITTLEFS_V2_VERSION_MAJOR != Major ||
                Minor > LITTLEFS_V2_VERSION_MINOR_MAXIMUM)
            {
                return false;
            }

            std::uint32_t BlockSize =
                this->ReadUInt32(&Header.SuperBlock.BlockSize);
            std::uint32_t BlockCount =
                this->ReadUInt32(&Header.SuperBlock.BlockCount);
            if (BlockSize < LITTLEFS_MINIMUM_BLOCK_SIZE ||
                BlockSize > g_MaximumBlockSize ||
                BlockCount < 2U)
            {
                return false;
            }

            if (1U == ExpectedBlockIndex &&
                BlockStartOffset != static_cast<std::uint64_t>(BlockSize))
            {
                return false;
            }

            std::uint64_t PhysicalSize = 0;
            if (!::MoMileFixedIntegerCheckedMultiplication64(
                &PhysicalSize,
                MO_FALSE,
                BlockSize,
                BlockCount) ||
                PhysicalSize > BundleSize)
            {
                return false;
            }

            *OutBlockSize = BlockSize;
            return true;
        }

        bool FetchV1MetadataPair(
            const std::uint32_t Pair[2],
            std::vector<std::uint8_t>& OutBlockData,
            PMO_UINT32 OutActiveBlock,
            PLITTLEFS_V1_METADATA_HEADER OutHeader)
        {
            if (Pair[0] >= this->m_BlockCount || Pair[1] >= this->m_BlockCount)
            {
                return false;
            }

            bool FoundValid = false;
            LITTLEFS_V1_METADATA_HEADER BestHeader = {};
            std::uint32_t BestBlock = LITTLEFS_NULL_BLOCK;
            std::vector<std::uint8_t> CandidateData;

            for (std::size_t i = 0; i < 2; ++i)
            {
                std::uint32_t BlockIndex = Pair[i];
                std::uint64_t BlockOffset = 0;
                if (!this->GetBlockByteOffset(BlockIndex, &BlockOffset))
                {
                    continue;
                }

                LITTLEFS_V1_METADATA_HEADER RawHeader = {};
                if (S_OK != this->ReadFileStream(
                    BlockOffset,
                    &RawHeader,
                    sizeof(RawHeader)))
                {
                    continue;
                }

                LITTLEFS_V1_METADATA_HEADER DecodedHeader = {};
                DecodedHeader.Revision = this->ReadUInt32(&RawHeader.Revision);
                DecodedHeader.Size = this->ReadUInt32(&RawHeader.Size);
                DecodedHeader.Tail.Blocks[0] =
                    this->ReadUInt32(&RawHeader.Tail.Blocks[0]);
                DecodedHeader.Tail.Blocks[1] =
                    this->ReadUInt32(&RawHeader.Tail.Blocks[1]);

                if (FoundValid &&
                    Littlefs::CompareSequence(
                        DecodedHeader.Revision,
                        BestHeader.Revision) < 0)
                {
                    continue;
                }

                std::uint32_t UsedBytes =
                    DecodedHeader.Size & LITTLEFS_V1_DIRECTORY_SIZE_MASK;
                if (UsedBytes < sizeof(LITTLEFS_V1_METADATA_HEADER) +
                        sizeof(LITTLEFS_V1_METADATA_FOOTER) ||
                    UsedBytes > this->m_BlockSize)
                {
                    continue;
                }

                CandidateData.resize(UsedBytes);
                if (S_OK != this->ReadFileStream(
                    BlockOffset,
                    CandidateData.data(),
                    UsedBytes))
                {
                    continue;
                }

                std::uint32_t Crc = Littlefs::ComputeCrc32(
                    LITTLEFS_CRC_INITIAL_VALUE,
                    CandidateData.data(),
                    UsedBytes);
                if (0 != Crc)
                {
                    continue;
                }

                FoundValid = true;
                BestHeader = DecodedHeader;
                BestBlock = BlockIndex;
                OutBlockData = CandidateData;
            }

            if (!FoundValid)
            {
                return false;
            }

            *OutActiveBlock = BestBlock;
            *OutHeader = BestHeader;
            return true;
        }

        bool TraverseV1Directory(
            const std::uint32_t DirPair[2],
            std::string const& Prefix,
            std::uint32_t Depth,
            std::unordered_set<std::uint64_t>& VisitedDirectories,
            std::unordered_set<std::uint64_t> const& NonMovedPayloads,
            std::vector<bool>& UsedBlocks)
        {
            if (Depth > g_MaximumDirectoryDepth)
            {
                return false;
            }

            std::uint32_t CurrentPair[2] = { DirPair[0], DirPair[1] };
            std::unordered_set<std::uint64_t> SeenPairsInDir;

            while (!Littlefs::IsNullPair(CurrentPair))
            {
                std::uint64_t PairKey =
                    Littlefs::MakePairKey(CurrentPair[0], CurrentPair[1]);
                if (!SeenPairsInDir.insert(PairKey).second)
                {
                    return false;
                }

                if (CurrentPair[0] >= this->m_BlockCount ||
                    CurrentPair[1] >= this->m_BlockCount)
                {
                    return false;
                }

                UsedBlocks[CurrentPair[0]] = true;
                UsedBlocks[CurrentPair[1]] = true;

                std::vector<std::uint8_t> BlockData;
                std::uint32_t ActiveBlock = LITTLEFS_NULL_BLOCK;
                LITTLEFS_V1_METADATA_HEADER Header = {};
                if (!this->FetchV1MetadataPair(
                    CurrentPair,
                    BlockData,
                    &ActiveBlock,
                    &Header))
                {
                    return false;
                }

                std::size_t EntriesEnd =
                    BlockData.size() - sizeof(LITTLEFS_V1_METADATA_FOOTER);
                std::size_t Offset = sizeof(LITTLEFS_V1_METADATA_HEADER);

                while (Offset + sizeof(LITTLEFS_V1_ENTRY_HEADER) <= EntriesEnd)
                {
                    LITTLEFS_V1_ENTRY_HEADER EntryHeader = {};
                    std::memcpy(
                        &EntryHeader,
                        BlockData.data() + Offset,
                        sizeof(EntryHeader));

                    std::size_t TotalEntrySize =
                        sizeof(LITTLEFS_V1_ENTRY_HEADER) +
                        static_cast<std::size_t>(EntryHeader.EntryLength) +
                        static_cast<std::size_t>(EntryHeader.AttributeLength) +
                        static_cast<std::size_t>(EntryHeader.NameLength);

                    if (TotalEntrySize > EntriesEnd - Offset)
                    {
                        break;
                    }

                    const std::uint8_t* PayloadPtr =
                        BlockData.data() + Offset + sizeof(EntryHeader);
                    const char* NamePtr = reinterpret_cast<const char*>(
                        PayloadPtr +
                        EntryHeader.EntryLength +
                        EntryHeader.AttributeLength);

                    std::uint8_t RawType = EntryHeader.EntryType;
                    std::uint8_t BaseType =
                        RawType & LITTLEFS_V1_ENTRY_TYPE_MASK;
                    bool IsMoved =
                        0 != (RawType & LITTLEFS_V1_ENTRY_MOVED_FLAG);

                    if (LITTLEFS_V1_ENTRY_TYPE_FILE == BaseType ||
                        LITTLEFS_V1_ENTRY_TYPE_DIRECTORY == BaseType)
                    {
                        if (sizeof(std::uint64_t) != EntryHeader.EntryLength)
                        {
                            return false;
                        }

                        std::uint64_t RawPayload64 =
                            this->ReadUInt64(PayloadPtr);
                        if (IsMoved &&
                            NonMovedPayloads.find(RawPayload64) !=
                                NonMovedPayloads.end())
                        {
                            Offset += TotalEntrySize;
                            continue;
                        }

                        std::string Name;
                        if (!this->ValidateEntryName(
                            NamePtr,
                            EntryHeader.NameLength,
                            Name))
                        {
                            return false;
                        }

                        std::string FullPath = Prefix.empty()
                            ? Name
                            : (Prefix + "\\" + Name);

                        if (LITTLEFS_V1_ENTRY_TYPE_DIRECTORY == BaseType)
                        {
                            LITTLEFS_V1_DIRECTORY_ENTRY_CONTENT DirContent = {};
                            std::memcpy(
                                &DirContent,
                                PayloadPtr,
                                sizeof(DirContent));
                            std::uint32_t ChildPair[2] =
                            {
                                this->ReadUInt32(
                                    &DirContent.Directory.Blocks[0]),
                                this->ReadUInt32(
                                    &DirContent.Directory.Blocks[1]),
                            };

                            if (Littlefs::IsNullPair(ChildPair) ||
                                ChildPair[0] >= this->m_BlockCount ||
                                ChildPair[1] >= this->m_BlockCount)
                            {
                                return false;
                            }

                            std::uint64_t ChildKey = Littlefs::MakePairKey(
                                ChildPair[0],
                                ChildPair[1]);
                            if (!VisitedDirectories.insert(ChildKey).second)
                            {
                                return false;
                            }

                            LittlefsItem DirItem;
                            DirItem.Path = FullPath;
                            DirItem.IsDirectory = true;
                            DirItem.Inode =
                                (static_cast<std::uint64_t>(
                                    ActiveBlock) << 32) | Offset;
                            this->m_Items.push_back(std::move(DirItem));

                            if (!this->TraverseV1Directory(
                                ChildPair,
                                FullPath,
                                Depth + 1U,
                                VisitedDirectories,
                                NonMovedPayloads,
                                UsedBlocks))
                            {
                                return false;
                            }
                        }
                        else
                        {
                            LITTLEFS_V1_FILE_ENTRY_CONTENT FileContent = {};
                            std::memcpy(
                                &FileContent,
                                PayloadPtr,
                                sizeof(FileContent));
                            std::uint32_t FileHead =
                                this->ReadUInt32(&FileContent.FileHead);
                            std::uint32_t FileSize =
                                this->ReadUInt32(&FileContent.FileSize);

                            LittlefsItem FileItem;
                            FileItem.Path = FullPath;
                            FileItem.IsDirectory = false;
                            FileItem.Size = FileSize;
                            FileItem.Inode =
                                (static_cast<std::uint64_t>(
                                    ActiveBlock) << 32) | Offset;

                            if (!this->BuildCtzBlockList(
                                FileHead,
                                FileSize,
                                UsedBlocks,
                                FileItem.CtzBlocks))
                            {
                                return false;
                            }

                            if (!::MoMileFixedIntegerCheckedMultiplication64(
                                &FileItem.PackSize,
                                MO_FALSE,
                                FileItem.CtzBlocks.size(),
                                this->m_BlockSize))
                            {
                                return false;
                            }

                            this->m_Items.push_back(std::move(FileItem));
                        }
                    }

                    Offset += TotalEntrySize;
                }

                if (0 == (Header.Size & LITTLEFS_V1_DIRECTORY_CONTINUE_FLAG))
                {
                    break;
                }

                CurrentPair[0] = Header.Tail.Blocks[0];
                CurrentPair[1] = Header.Tail.Blocks[1];
            }

            return true;
        }

        bool MountV1(
            std::uint32_t CandidateBlockSize,
            std::uint64_t BundleSize)
        {
            this->m_BlockSize = CandidateBlockSize;
            this->m_BlockCount =
                static_cast<std::uint32_t>(BundleSize / CandidateBlockSize);

            const std::uint32_t SuperPair[2] = { 0, 1 };
            std::vector<std::uint8_t> SuperData;
            std::uint32_t ActiveSuperBlock = LITTLEFS_NULL_BLOCK;
            LITTLEFS_V1_METADATA_HEADER SuperHeader = {};
            if (!this->FetchV1MetadataPair(
                SuperPair,
                SuperData,
                &ActiveSuperBlock,
                &SuperHeader))
            {
                return false;
            }

            std::size_t MinSuperBytes =
                sizeof(LITTLEFS_V1_METADATA_HEADER) +
                sizeof(LITTLEFS_V1_ENTRY_HEADER) +
                sizeof(LITTLEFS_V1_SUPERBLOCK_ENTRY_CONTENT) +
                LITTLEFS_SUPERBLOCK_MAGIC_LENGTH +
                sizeof(LITTLEFS_V1_METADATA_FOOTER);
            if (SuperData.size() < MinSuperBytes)
            {
                return false;
            }

            LITTLEFS_V1_ENTRY_HEADER SuperEntryHeader = {};
            std::memcpy(
                &SuperEntryHeader,
                SuperData.data() + sizeof(LITTLEFS_V1_METADATA_HEADER),
                sizeof(SuperEntryHeader));

            if (LITTLEFS_V1_ENTRY_TYPE_SUPERBLOCK !=
                    (SuperEntryHeader.EntryType &
                     LITTLEFS_V1_ENTRY_TYPE_MASK) ||
                sizeof(LITTLEFS_V1_SUPERBLOCK_ENTRY_CONTENT) !=
                    SuperEntryHeader.EntryLength ||
                LITTLEFS_SUPERBLOCK_MAGIC_LENGTH !=
                    SuperEntryHeader.NameLength)
            {
                return false;
            }

            std::size_t MagicPos =
                sizeof(LITTLEFS_V1_METADATA_HEADER) +
                sizeof(LITTLEFS_V1_ENTRY_HEADER) +
                SuperEntryHeader.EntryLength +
                SuperEntryHeader.AttributeLength;
            if (MagicPos + LITTLEFS_SUPERBLOCK_MAGIC_LENGTH +
                sizeof(LITTLEFS_V1_METADATA_FOOTER) > SuperData.size())
            {
                return false;
            }

            if (0 != std::memcmp(
                SuperData.data() + MagicPos,
                LITTLEFS_SUPERBLOCK_MAGIC,
                LITTLEFS_SUPERBLOCK_MAGIC_LENGTH))
            {
                return false;
            }

            LITTLEFS_V1_SUPERBLOCK_ENTRY_CONTENT SuperContent = {};
            std::memcpy(
                &SuperContent,
                SuperData.data() +
                    sizeof(LITTLEFS_V1_METADATA_HEADER) +
                    sizeof(LITTLEFS_V1_ENTRY_HEADER),
                sizeof(SuperContent));

            std::uint32_t Version = this->ReadUInt32(&SuperContent.Version);
            this->m_VersionMajor = static_cast<std::uint16_t>(Version >> 16);
            this->m_VersionMinor =
                static_cast<std::uint16_t>(Version & 0xFFFFU);
            if (LITTLEFS_V1_VERSION_MAJOR != this->m_VersionMajor ||
                this->m_VersionMinor > LITTLEFS_V1_VERSION_MINOR_MAXIMUM)
            {
                return false;
            }

            std::uint32_t DiskBlockSize =
                this->ReadUInt32(&SuperContent.BlockSize);
            std::uint32_t DiskBlockCount =
                this->ReadUInt32(&SuperContent.BlockCount);
            if (DiskBlockSize != CandidateBlockSize || DiskBlockCount < 2U)
            {
                return false;
            }

            std::uint64_t PhysicalSize = 0;
            if (!::MoMileFixedIntegerCheckedMultiplication64(
                &PhysicalSize,
                MO_FALSE,
                DiskBlockSize,
                DiskBlockCount) ||
                PhysicalSize > BundleSize)
            {
                return false;
            }

            this->m_BlockSize = DiskBlockSize;
            this->m_BlockCount = DiskBlockCount;
            this->m_PhysicalSize = PhysicalSize;
            this->m_MaximumNameLength = LITTLEFS_V1_MAXIMUM_NAME_LENGTH;
            this->m_MaximumFileLength = LITTLEFS_MAXIMUM_FILE_SIZE;

            std::vector<bool> UsedBlocks(this->m_BlockCount, false);
            UsedBlocks[0] = true;
            UsedBlocks[1] = true;

            std::unordered_set<std::uint64_t> NonMovedPayloads;
            {
                std::unordered_set<std::uint64_t> SeenTailPairs;
                SeenTailPairs.insert(Littlefs::MakePairKey(0, 1));
                std::uint32_t TailCursor[2] =
                {
                    SuperHeader.Tail.Blocks[0],
                    SuperHeader.Tail.Blocks[1],
                };

                while (!Littlefs::IsNullPair(TailCursor) &&
                    TailCursor[0] < this->m_BlockCount &&
                    TailCursor[1] < this->m_BlockCount)
                {
                    std::uint64_t Key =
                        Littlefs::MakePairKey(TailCursor[0], TailCursor[1]);
                    if (!SeenTailPairs.insert(Key).second)
                    {
                        break;
                    }

                    std::vector<std::uint8_t> PairData;
                    std::uint32_t PairActive = LITTLEFS_NULL_BLOCK;
                    LITTLEFS_V1_METADATA_HEADER PairHeader = {};
                    if (!this->FetchV1MetadataPair(
                        TailCursor,
                        PairData,
                        &PairActive,
                        &PairHeader))
                    {
                        break;
                    }

                    UsedBlocks[TailCursor[0]] = true;
                    UsedBlocks[TailCursor[1]] = true;

                    std::size_t EndPos =
                        PairData.size() - sizeof(LITTLEFS_V1_METADATA_FOOTER);
                    std::size_t Pos = sizeof(LITTLEFS_V1_METADATA_HEADER);
                    while (Pos + sizeof(LITTLEFS_V1_ENTRY_HEADER) <= EndPos)
                    {
                        LITTLEFS_V1_ENTRY_HEADER Ent = {};
                        std::memcpy(&Ent, PairData.data() + Pos, sizeof(Ent));
                        std::size_t Step =
                            sizeof(LITTLEFS_V1_ENTRY_HEADER) +
                            static_cast<std::size_t>(Ent.EntryLength) +
                            static_cast<std::size_t>(Ent.AttributeLength) +
                            static_cast<std::size_t>(Ent.NameLength);
                        if (Step > EndPos - Pos)
                        {
                            break;
                        }

                        const std::uint8_t* DataPtr =
                            PairData.data() + Pos + sizeof(Ent);
                        if (sizeof(std::uint64_t) == Ent.EntryLength)
                        {
                            if (0 == (Ent.EntryType &
                                LITTLEFS_V1_ENTRY_MOVED_FLAG))
                            {
                                NonMovedPayloads.insert(
                                    this->ReadUInt64(DataPtr));
                            }

                            if ((Ent.EntryType &
                                 LITTLEFS_V1_ENTRY_STRUCTURE_MASK) ==
                                (LITTLEFS_V1_ENTRY_TYPE_FILE &
                                 LITTLEFS_V1_ENTRY_STRUCTURE_MASK))
                            {
                                LITTLEFS_V1_FILE_ENTRY_CONTENT FileEnt = {};
                                std::memcpy(
                                    &FileEnt,
                                    DataPtr,
                                    sizeof(FileEnt));
                                this->MarkCtzBlocksUsed(
                                    this->ReadUInt32(&FileEnt.FileHead),
                                    this->ReadUInt32(&FileEnt.FileSize),
                                    UsedBlocks);
                            }
                        }

                        Pos += Step;
                    }

                    TailCursor[0] = PairHeader.Tail.Blocks[0];
                    TailCursor[1] = PairHeader.Tail.Blocks[1];
                }
            }

            std::uint32_t RootPair[2] =
            {
                this->ReadUInt32(&SuperContent.RootDirectory.Blocks[0]),
                this->ReadUInt32(&SuperContent.RootDirectory.Blocks[1]),
            };

            if (!Littlefs::IsNullPair(RootPair))
            {
                std::unordered_set<std::uint64_t> VisitedDirs;
                VisitedDirs.insert(
                    Littlefs::MakePairKey(RootPair[0], RootPair[1]));
                if (!this->TraverseV1Directory(
                    RootPair,
                    std::string(),
                    0,
                    VisitedDirs,
                    NonMovedPayloads,
                    UsedBlocks))
                {
                    return false;
                }
            }

            std::uint64_t FreeBlocks = 0;
            for (std::uint32_t i = 0; i < this->m_BlockCount; ++i)
            {
                if (!UsedBlocks[i])
                {
                    ++FreeBlocks;
                }
            }

            if (!::MoMileFixedIntegerCheckedMultiplication64(
                &this->m_FreeSpace,
                MO_FALSE,
                FreeBlocks,
                this->m_BlockSize))
            {
                return false;
            }

            return true;
        }

        bool ParseSingleV2MetadataBlock(
            std::uint32_t BlockIndex,
            std::uint32_t BackupBlock,
            V2ParsedMetadataPair& OutParsed)
        {
            std::uint64_t BlockByteOffset = 0;
            if (!this->GetBlockByteOffset(BlockIndex, &BlockByteOffset))
            {
                return false;
            }

            std::vector<std::uint8_t> BlockBytes(this->m_BlockSize);
            if (S_OK != this->ReadFileStream(
                BlockByteOffset,
                BlockBytes.data(),
                BlockBytes.size()))
            {
                return false;
            }

            V2ParsedMetadataPair Committed = {};
            Committed.ActiveBlock = BlockIndex;
            Committed.BackupBlock = BackupBlock;
            Committed.Revision = this->ReadUInt32(BlockBytes.data());

            V2ParsedMetadataPair Tentative = Committed;
            std::uint32_t CommitCount = 0;
            std::uint32_t Offset = 0;
            std::uint32_t PrevTagValue = LITTLEFS_V2_INITIAL_TAG;
            std::uint32_t Crc = Littlefs::ComputeCrc32(
                LITTLEFS_CRC_INITIAL_VALUE,
                BlockBytes.data(),
                sizeof(LITTLEFS_V2_METADATA_BLOCK_HEADER));

            while (true)
            {
                LITTLEFS_V2_METADATA_TAG PrevTag = {};
                PrevTag.Value = PrevTagValue;
                std::uint32_t PrevPayloadBytes =
                    (LITTLEFS_V2_DELETED_LENGTH == PrevTag.Information.Length)
                    ? 0U
                    : static_cast<std::uint32_t>(PrevTag.Information.Length);
                std::uint32_t StepSize = 0;
                if (!::MoMileFixedIntegerCheckedAddition32(
                    &StepSize,
                    MO_FALSE,
                    sizeof(LITTLEFS_V2_METADATA_TAG),
                    PrevPayloadBytes) ||
                    !::MoMileFixedIntegerCheckedAddition32(
                        &Offset,
                        MO_FALSE,
                        Offset,
                        StepSize))
                {
                    break;
                }

                if (Offset > this->m_BlockSize -
                    sizeof(LITTLEFS_V2_METADATA_TAG))
                {
                    break;
                }

                Crc = Littlefs::ComputeCrc32(
                    Crc,
                    BlockBytes.data() + Offset,
                    sizeof(LITTLEFS_V2_METADATA_TAG));

                LITTLEFS_V2_METADATA_TAG Tag = {};
                Tag.Value = this->ReadBigEndianUInt32(
                    BlockBytes.data() + Offset) ^ PrevTagValue;

                if (0 != Tag.Information.Invalid)
                {
                    break;
                }

                bool IsDeleted =
                    (LITTLEFS_V2_DELETED_LENGTH == Tag.Information.Length);
                std::uint32_t PayloadLength = IsDeleted
                    ? 0U
                    : static_cast<std::uint32_t>(Tag.Information.Length);

                std::uint32_t TagEnd = 0;
                if (!::MoMileFixedIntegerCheckedAddition32(
                    &TagEnd,
                    MO_FALSE,
                    Offset + sizeof(LITTLEFS_V2_METADATA_TAG),
                    PayloadLength) ||
                    TagEnd > this->m_BlockSize)
                {
                    break;
                }

                PrevTagValue = Tag.Value;
                const std::uint8_t* Payload =
                    BlockBytes.data() + Offset +
                    sizeof(LITTLEFS_V2_METADATA_TAG);

                std::uint16_t Type3 =
                    static_cast<std::uint16_t>(Tag.Information.Type);
                std::uint16_t Type2 =
                    static_cast<std::uint16_t>(Type3 & LITTLEFS_V2_TYPE2_MASK);
                std::uint16_t Type1 =
                    static_cast<std::uint16_t>(Type3 & LITTLEFS_V2_TYPE1_MASK);
                std::uint16_t Id =
                    static_cast<std::uint16_t>(Tag.Information.Id);

                if (LITTLEFS_V2_TYPE_CCRC == Type2)
                {
                    if (IsDeleted || PayloadLength < sizeof(MO_UINT32))
                    {
                        break;
                    }

                    std::uint32_t DiskCrc = this->ReadUInt32(Payload);
                    if (Crc != DiskCrc)
                    {
                        break;
                    }

                    PrevTagValue ^= static_cast<std::uint32_t>(
                        Tag.ChunkInformation.Chunk &
                        LITTLEFS_V2_CCRC_VALID_STATE_FLAG) << 31;

                    Committed = Tentative;
                    ++CommitCount;
                    Crc = LITTLEFS_CRC_INITIAL_VALUE;
                    continue;
                }

                Crc = Littlefs::ComputeCrc32(Crc, Payload, PayloadLength);

                if (LITTLEFS_V2_TYPE_SPLICE == Type1)
                {
                    std::int8_t SpliceDelta = static_cast<std::int8_t>(
                        Tag.ChunkInformation.Chunk);
                    if (1 == SpliceDelta && Id <= LITTLEFS_V2_NULL_ID)
                    {
                        if (Tentative.Slots.size() < Id)
                        {
                            Tentative.Slots.resize(Id);
                        }
                        if (Tentative.Slots.size() < LITTLEFS_V2_NULL_ID)
                        {
                            Tentative.Slots.insert(
                                Tentative.Slots.begin() + Id,
                                V2Slot{});
                        }
                    }
                    else if (-1 == SpliceDelta)
                    {
                        if (Id < Tentative.Slots.size())
                        {
                            Tentative.Slots.erase(
                                Tentative.Slots.begin() + Id);
                        }
                    }
                }
                else if (LITTLEFS_V2_TYPE_NAME == Type1)
                {
                    if (Id < LITTLEFS_V2_NULL_ID)
                    {
                        if (Tentative.Slots.size() <= Id)
                        {
                            Tentative.Slots.resize(
                                static_cast<std::size_t>(Id) + 1U);
                        }

                        V2Slot& Slot = Tentative.Slots[Id];
                        if (IsDeleted)
                        {
                            Slot.HasName = false;
                            Slot.NameType = 0;
                            Slot.Name.clear();
                            if (0 == Id &&
                                LITTLEFS_V2_TYPE_SUPERBLOCK == Type3)
                            {
                                Tentative.HasSuperBlock = false;
                            }
                        }
                        else
                        {
                            Slot.HasName = true;
                            Slot.NameType = Type3;
                            Slot.Name.assign(
                                reinterpret_cast<const char*>(Payload),
                                PayloadLength);
                        }
                    }
                }
                else if (LITTLEFS_V2_TYPE_STRUCT == Type1)
                {
                    if (Id < LITTLEFS_V2_NULL_ID)
                    {
                        if (Tentative.Slots.size() <= Id)
                        {
                            Tentative.Slots.resize(
                                static_cast<std::size_t>(Id) + 1U);
                        }

                        V2Slot& Slot = Tentative.Slots[Id];
                        if (0 == Id &&
                            Slot.HasName &&
                            LITTLEFS_V2_TYPE_SUPERBLOCK == Slot.NameType &&
                            LITTLEFS_V2_TYPE_INLINE_STRUCTURE == Type3)
                        {
                            if (IsDeleted)
                            {
                                Tentative.HasSuperBlock = false;
                            }
                            else if (PayloadLength >= sizeof(
                                LITTLEFS_V2_SUPERBLOCK_INLINE_STRUCTURE))
                            {
                                LITTLEFS_V2_SUPERBLOCK_INLINE_STRUCTURE RawSb;
                                std::memcpy(&RawSb, Payload, sizeof(RawSb));
                                Tentative.SuperBlock.Version =
                                    this->ReadUInt32(&RawSb.Version);
                                Tentative.SuperBlock.BlockSize =
                                    this->ReadUInt32(&RawSb.BlockSize);
                                Tentative.SuperBlock.BlockCount =
                                    this->ReadUInt32(&RawSb.BlockCount);
                                Tentative.SuperBlock.MaximumNameLength =
                                    this->ReadUInt32(&RawSb.MaximumNameLength);
                                Tentative.SuperBlock.MaximumFileLength =
                                    this->ReadUInt32(&RawSb.MaximumFileLength);
                                Tentative.SuperBlock.MaximumAttributeLength =
                                    this->ReadUInt32(
                                        &RawSb.MaximumAttributeLength);
                                Tentative.HasSuperBlock =
                                    (Slot.Name == LITTLEFS_SUPERBLOCK_MAGIC);
                            }
                            continue;
                        }

                        if (IsDeleted)
                        {
                            Slot.HasStruct = false;
                            Slot.StructType = 0;
                        }
                        else if (LITTLEFS_V2_TYPE_DIRECTORY_STRUCTURE == Type3)
                        {
                            if (sizeof(LITTLEFS_V2_DIRECTORY_STRUCTURE) ==
                                PayloadLength)
                            {
                                LITTLEFS_V2_DIRECTORY_STRUCTURE RawDir = {};
                                std::memcpy(&RawDir, Payload, sizeof(RawDir));
                                Slot.HasStruct = true;
                                Slot.StructType = Type3;
                                Slot.Pair[0] = this->ReadUInt32(
                                    &RawDir.Directory.Blocks[0]);
                                Slot.Pair[1] = this->ReadUInt32(
                                    &RawDir.Directory.Blocks[1]);
                            }
                        }
                        else if (LITTLEFS_V2_TYPE_CTZ_STRUCTURE == Type3)
                        {
                            if (sizeof(LITTLEFS_V2_CTZ_STRUCTURE) ==
                                PayloadLength)
                            {
                                LITTLEFS_V2_CTZ_STRUCTURE RawCtz = {};
                                std::memcpy(&RawCtz, Payload, sizeof(RawCtz));
                                Slot.HasStruct = true;
                                Slot.StructType = Type3;
                                Slot.CtzHead =
                                    this->ReadUInt32(&RawCtz.FileHead);
                                Slot.FileSize =
                                    this->ReadUInt32(&RawCtz.FileSize);
                            }
                        }
                        else if (LITTLEFS_V2_TYPE_INLINE_STRUCTURE == Type3)
                        {
                            Slot.HasStruct = true;
                            Slot.StructType = Type3;
                            Slot.FileSize = PayloadLength;
                            Slot.InlineOffset = BlockByteOffset +
                                Offset + sizeof(LITTLEFS_V2_METADATA_TAG);
                        }
                    }
                }
                else if (LITTLEFS_V2_TYPE_TAIL == Type1)
                {
                    if (IsDeleted)
                    {
                        Tentative.Tail[0] = LITTLEFS_NULL_BLOCK;
                        Tentative.Tail[1] = LITTLEFS_NULL_BLOCK;
                        Tentative.IsHardTail = false;
                    }
                    else if (sizeof(LITTLEFS_V2_TAIL_STRUCTURE) ==
                        PayloadLength)
                    {
                        LITTLEFS_V2_TAIL_STRUCTURE RawTail = {};
                        std::memcpy(&RawTail, Payload, sizeof(RawTail));
                        Tentative.Tail[0] =
                            this->ReadUInt32(&RawTail.Tail.Blocks[0]);
                        Tentative.Tail[1] =
                            this->ReadUInt32(&RawTail.Tail.Blocks[1]);
                        Tentative.IsHardTail = 0 != (
                            Tag.ChunkInformation.Chunk &
                            LITTLEFS_V2_TAIL_HARD_FLAG);
                    }
                }
                else if (LITTLEFS_V2_TYPE_MOVE_STATE == Type3)
                {
                    if (IsDeleted)
                    {
                        Tentative.HasMoveState = false;
                        Tentative.MoveState = {};
                    }
                    else if (sizeof(LITTLEFS_V2_MOVE_STATE) == PayloadLength)
                    {
                        LITTLEFS_V2_MOVE_STATE RawMove = {};
                        std::memcpy(&RawMove, Payload, sizeof(RawMove));
                        Tentative.HasMoveState = true;
                        Tentative.MoveState.MoveTag.Value =
                            this->ReadUInt32(&RawMove.MoveTag.Value);
                        Tentative.MoveState.Pair.Blocks[0] =
                            this->ReadUInt32(&RawMove.Pair.Blocks[0]);
                        Tentative.MoveState.Pair.Blocks[1] =
                            this->ReadUInt32(&RawMove.Pair.Blocks[1]);
                    }
                }
            }

            if (0 == CommitCount)
            {
                return false;
            }

            OutParsed = std::move(Committed);
            return true;
        }

        bool FetchV2MetadataPair(
            const std::uint32_t Pair[2],
            V2ParsedMetadataPair& OutParsed)
        {
            if (Pair[0] >= this->m_BlockCount || Pair[1] >= this->m_BlockCount)
            {
                return false;
            }

            std::uint32_t Revisions[2] = {};
            bool ReadOk[2] = {};
            for (std::size_t i = 0; i < 2; ++i)
            {
                std::uint64_t Offset = 0;
                MO_UINT32 RawRev = 0;
                if (this->GetBlockByteOffset(Pair[i], &Offset) &&
                    S_OK == this->ReadFileStream(
                        Offset,
                        &RawRev,
                        sizeof(RawRev)))
                {
                    Revisions[i] = this->ReadUInt32(&RawRev);
                    ReadOk[i] = true;
                }
            }

            std::size_t FirstIdx = 0;
            if (ReadOk[1] && (!ReadOk[0] ||
                Littlefs::CompareSequence(Revisions[1], Revisions[0]) > 0))
            {
                FirstIdx = 1;
            }

            for (std::size_t Attempt = 0; Attempt < 2; ++Attempt)
            {
                std::size_t Primary = (FirstIdx + Attempt) % 2;
                std::size_t Secondary = (FirstIdx + Attempt + 1) % 2;
                if (!ReadOk[Primary])
                {
                    continue;
                }

                if (this->ParseSingleV2MetadataBlock(
                    Pair[Primary],
                    Pair[Secondary],
                    OutParsed))
                {
                    return true;
                }
            }

            return false;
        }

        bool TraverseV2Directory(
            const std::uint32_t DirPair[2],
            std::string const& Prefix,
            std::uint32_t Depth,
            bool HasPendingMove,
            const std::uint32_t PendingMovePair[2],
            std::uint16_t PendingMoveId,
            std::unordered_set<std::uint64_t>& VisitedDirectories,
            std::vector<bool>& UsedBlocks)
        {
            if (Depth > g_MaximumDirectoryDepth)
            {
                return false;
            }

            std::uint32_t CurrentPair[2] = { DirPair[0], DirPair[1] };
            std::unordered_set<std::uint64_t> SeenPairsInDir;

            while (!Littlefs::IsNullPair(CurrentPair))
            {
                std::uint64_t PairKey =
                    Littlefs::MakePairKey(CurrentPair[0], CurrentPair[1]);
                if (!SeenPairsInDir.insert(PairKey).second)
                {
                    return false;
                }

                if (CurrentPair[0] >= this->m_BlockCount ||
                    CurrentPair[1] >= this->m_BlockCount)
                {
                    return false;
                }

                UsedBlocks[CurrentPair[0]] = true;
                UsedBlocks[CurrentPair[1]] = true;

                V2ParsedMetadataPair Parsed;
                if (!this->FetchV2MetadataPair(CurrentPair, Parsed))
                {
                    return false;
                }

                std::uint32_t OrderedPair[2] =
                {
                    Parsed.ActiveBlock,
                    Parsed.BackupBlock,
                };
                if (HasPendingMove &&
                    Littlefs::PairsShareBlock(OrderedPair, PendingMovePair) &&
                    PendingMoveId < Parsed.Slots.size())
                {
                    Parsed.Slots.erase(
                        Parsed.Slots.begin() + PendingMoveId);
                }

                for (std::size_t SlotIdx = 0;
                    SlotIdx < Parsed.Slots.size();
                    ++SlotIdx)
                {
                    V2Slot const& Slot = Parsed.Slots[SlotIdx];
                    if (!Slot.HasName || !Slot.HasStruct)
                    {
                        continue;
                    }

                    if (LITTLEFS_V2_TYPE_SUPERBLOCK == Slot.NameType)
                    {
                        continue;
                    }

                    if (LITTLEFS_V2_TYPE_DIRECTORY != Slot.NameType &&
                        LITTLEFS_V2_TYPE_REGULAR != Slot.NameType)
                    {
                        continue;
                    }

                    std::string Name;
                    if (!this->ValidateEntryName(
                        Slot.Name.data(),
                        Slot.Name.size(),
                        Name))
                    {
                        return false;
                    }

                    std::string FullPath = Prefix.empty()
                        ? Name
                        : (Prefix + "\\" + Name);
                    std::uint64_t Inode =
                        (static_cast<std::uint64_t>(Parsed.ActiveBlock) << 16) |
                        static_cast<std::uint64_t>(SlotIdx);

                    if (LITTLEFS_V2_TYPE_DIRECTORY == Slot.NameType)
                    {
                        if (LITTLEFS_V2_TYPE_DIRECTORY_STRUCTURE !=
                            Slot.StructType)
                        {
                            return false;
                        }

                        if (Littlefs::IsNullPair(Slot.Pair) ||
                            Slot.Pair[0] >= this->m_BlockCount ||
                            Slot.Pair[1] >= this->m_BlockCount)
                        {
                            return false;
                        }

                        std::uint64_t ChildKey = Littlefs::MakePairKey(
                            Slot.Pair[0],
                            Slot.Pair[1]);
                        if (!VisitedDirectories.insert(ChildKey).second)
                        {
                            return false;
                        }

                        LittlefsItem DirItem;
                        DirItem.Path = FullPath;
                        DirItem.IsDirectory = true;
                        DirItem.Inode = Inode;
                        this->m_Items.push_back(std::move(DirItem));

                        if (!this->TraverseV2Directory(
                            Slot.Pair,
                            FullPath,
                            Depth + 1U,
                            HasPendingMove,
                            PendingMovePair,
                            PendingMoveId,
                            VisitedDirectories,
                            UsedBlocks))
                        {
                            return false;
                        }
                    }
                    else
                    {
                        LittlefsItem FileItem;
                        FileItem.Path = FullPath;
                        FileItem.IsDirectory = false;
                        FileItem.Size = Slot.FileSize;
                        FileItem.Inode = Inode;

                        if (LITTLEFS_V2_TYPE_INLINE_STRUCTURE ==
                            Slot.StructType)
                        {
                            if (Slot.FileSize > this->m_MaximumFileLength ||
                                Slot.FileSize > this->m_BlockSize)
                            {
                                return false;
                            }

                            FileItem.IsInline = true;
                            FileItem.InlineOffset = Slot.InlineOffset;
                            FileItem.PackSize = 0;
                        }
                        else if (LITTLEFS_V2_TYPE_CTZ_STRUCTURE ==
                            Slot.StructType)
                        {
                            if (!this->BuildCtzBlockList(
                                Slot.CtzHead,
                                Slot.FileSize,
                                UsedBlocks,
                                FileItem.CtzBlocks))
                            {
                                return false;
                            }

                            if (!::MoMileFixedIntegerCheckedMultiplication64(
                                &FileItem.PackSize,
                                MO_FALSE,
                                FileItem.CtzBlocks.size(),
                                this->m_BlockSize))
                            {
                                return false;
                            }
                        }
                        else
                        {
                            return false;
                        }

                        this->m_Items.push_back(std::move(FileItem));
                    }
                }

                if (!Parsed.IsHardTail)
                {
                    break;
                }

                CurrentPair[0] = Parsed.Tail[0];
                CurrentPair[1] = Parsed.Tail[1];
            }

            return true;
        }

        bool MountV2(
            std::uint32_t CandidateBlockSize,
            std::uint64_t BundleSize)
        {
            this->m_BlockSize = CandidateBlockSize;
            this->m_BlockCount =
                static_cast<std::uint32_t>(BundleSize / CandidateBlockSize);

            const std::uint32_t InitialPair[2] = { 0, 1 };
            V2ParsedMetadataPair FirstPair;
            if (!this->FetchV2MetadataPair(InitialPair, FirstPair) ||
                !FirstPair.HasSuperBlock)
            {
                return false;
            }

            LITTLEFS_V2_SUPERBLOCK_INLINE_STRUCTURE SuperBlock =
                FirstPair.SuperBlock;
            std::uint32_t Version = SuperBlock.Version;
            this->m_VersionMajor = static_cast<std::uint16_t>(Version >> 16);
            this->m_VersionMinor =
                static_cast<std::uint16_t>(Version & 0xFFFFU);
            if (LITTLEFS_V2_VERSION_MAJOR != this->m_VersionMajor ||
                this->m_VersionMinor > LITTLEFS_V2_VERSION_MINOR_MAXIMUM)
            {
                return false;
            }

            if (SuperBlock.BlockSize != CandidateBlockSize ||
                SuperBlock.BlockCount < 2U)
            {
                return false;
            }

            std::uint64_t PhysicalSize = 0;
            if (!::MoMileFixedIntegerCheckedMultiplication64(
                &PhysicalSize,
                MO_FALSE,
                SuperBlock.BlockSize,
                SuperBlock.BlockCount) ||
                PhysicalSize > BundleSize)
            {
                return false;
            }

            this->m_BlockSize = SuperBlock.BlockSize;
            this->m_BlockCount = SuperBlock.BlockCount;
            this->m_PhysicalSize = PhysicalSize;
            this->m_MaximumNameLength = (0 != SuperBlock.MaximumNameLength)
                ? (std::min)(
                    static_cast<std::uint32_t>(SuperBlock.MaximumNameLength),
                    static_cast<std::uint32_t>(LITTLEFS_V2_MAXIMUM_NAME_LENGTH))
                : LITTLEFS_V2_MAXIMUM_NAME_LENGTH;
            this->m_MaximumFileLength = (0 != SuperBlock.MaximumFileLength)
                ? (std::min)(
                    static_cast<std::uint32_t>(SuperBlock.MaximumFileLength),
                    static_cast<std::uint32_t>(LITTLEFS_MAXIMUM_FILE_SIZE))
                : LITTLEFS_MAXIMUM_FILE_SIZE;

            if (SuperBlock.MaximumNameLength >
                    LITTLEFS_V2_MAXIMUM_NAME_LENGTH ||
                SuperBlock.MaximumFileLength > LITTLEFS_MAXIMUM_FILE_SIZE ||
                SuperBlock.MaximumAttributeLength >
                    LITTLEFS_V2_MAXIMUM_ATTRIBUTE_LENGTH)
            {
                return false;
            }

            std::vector<bool> UsedBlocks(this->m_BlockCount, false);
            std::uint32_t RootPair[2] =
            {
                FirstPair.ActiveBlock,
                FirstPair.BackupBlock,
            };
            LITTLEFS_V2_MOVE_STATE GlobalMove = {};

            std::unordered_set<std::uint64_t> SeenThreadedPairs;
            std::uint32_t CursorPair[2] = { 0, 1 };
            while (!Littlefs::IsNullPair(CursorPair) &&
                CursorPair[0] < this->m_BlockCount &&
                CursorPair[1] < this->m_BlockCount)
            {
                std::uint64_t Key =
                    Littlefs::MakePairKey(CursorPair[0], CursorPair[1]);
                if (!SeenThreadedPairs.insert(Key).second)
                {
                    break;
                }

                V2ParsedMetadataPair PairState;
                if (!this->FetchV2MetadataPair(CursorPair, PairState))
                {
                    break;
                }

                UsedBlocks[CursorPair[0]] = true;
                UsedBlocks[CursorPair[1]] = true;

                if (PairState.HasSuperBlock)
                {
                    RootPair[0] = PairState.ActiveBlock;
                    RootPair[1] = PairState.BackupBlock;
                }

                if (PairState.HasMoveState)
                {
                    GlobalMove.MoveTag.Value ^=
                        PairState.MoveState.MoveTag.Value;
                    GlobalMove.Pair.Blocks[0] ^=
                        PairState.MoveState.Pair.Blocks[0];
                    GlobalMove.Pair.Blocks[1] ^=
                        PairState.MoveState.Pair.Blocks[1];
                }

                for (V2Slot const& Slot : PairState.Slots)
                {
                    if (Slot.HasStruct &&
                        LITTLEFS_V2_TYPE_CTZ_STRUCTURE == Slot.StructType)
                    {
                        this->MarkCtzBlocksUsed(
                            Slot.CtzHead,
                            Slot.FileSize,
                            UsedBlocks);
                    }
                }

                CursorPair[0] = PairState.Tail[0];
                CursorPair[1] = PairState.Tail[1];
            }

            bool HasPendingMove =
                0 != (GlobalMove.MoveTag.Information.Type &
                    LITTLEFS_V2_TYPE1_MASK);
            std::uint32_t PendingMovePair[2] =
            {
                GlobalMove.Pair.Blocks[0],
                GlobalMove.Pair.Blocks[1],
            };
            std::uint16_t PendingMoveId = static_cast<std::uint16_t>(
                GlobalMove.MoveTag.Information.Id);

            std::unordered_set<std::uint64_t> VisitedDirs;
            VisitedDirs.insert(Littlefs::MakePairKey(RootPair[0], RootPair[1]));
            if (!this->TraverseV2Directory(
                RootPair,
                std::string(),
                0,
                HasPendingMove,
                PendingMovePair,
                PendingMoveId,
                VisitedDirs,
                UsedBlocks))
            {
                return false;
            }

            std::uint64_t FreeBlocks = 0;
            for (std::uint32_t i = 0; i < this->m_BlockCount; ++i)
            {
                if (!UsedBlocks[i])
                {
                    ++FreeBlocks;
                }
            }

            if (!::MoMileFixedIntegerCheckedMultiplication64(
                &this->m_FreeSpace,
                MO_FALSE,
                FreeBlocks,
                this->m_BlockSize))
            {
                return false;
            }

            return true;
        }

        bool DetectAndMount(
            std::uint64_t BundleSize)
        {
            std::uint32_t CandidateBlockSize = 0;
            if (this->ProbeV2BlockForBlockSize(
                0,
                0,
                BundleSize,
                &CandidateBlockSize))
            {
                if (this->MountV2(CandidateBlockSize, BundleSize))
                {
                    return true;
                }
            }

            if (this->ProbeV1BlockForBlockSize(
                0,
                0,
                BundleSize,
                &CandidateBlockSize))
            {
                if (this->MountV1(CandidateBlockSize, BundleSize))
                {
                    return true;
                }
            }

            std::uint64_t ScanBytes = (std::min)(
                BundleSize,
                g_MaximumSuperBlockScanBytes);
            if (ScanBytes < LITTLEFS_MINIMUM_BLOCK_SIZE +
                LITTLEFS_SUPERBLOCK_MAGIC_LENGTH)
            {
                return false;
            }

            std::vector<std::uint8_t> ScanBuffer(
                static_cast<std::size_t>(ScanBytes));
            if (S_OK != this->ReadFileStream(
                0,
                ScanBuffer.data(),
                ScanBuffer.size()))
            {
                return false;
            }

            for (std::size_t Pos = LITTLEFS_MINIMUM_BLOCK_SIZE;
                Pos + LITTLEFS_SUPERBLOCK_MAGIC_LENGTH <= ScanBuffer.size();
                ++Pos)
            {
                if (0 != std::memcmp(
                    ScanBuffer.data() + Pos,
                    LITTLEFS_SUPERBLOCK_MAGIC,
                    LITTLEFS_SUPERBLOCK_MAGIC_LENGTH))
                {
                    continue;
                }

                if (Pos >= 8U)
                {
                    std::uint64_t Block1Start = Pos - 8U;
                    if (this->ProbeV2BlockForBlockSize(
                        Block1Start,
                        1U,
                        BundleSize,
                        &CandidateBlockSize))
                    {
                        this->m_Items.clear();
                        if (this->MountV2(CandidateBlockSize, BundleSize))
                        {
                            return true;
                        }
                    }
                }

                std::size_t V1BasePrefix =
                    sizeof(LITTLEFS_V1_METADATA_HEADER) +
                    sizeof(LITTLEFS_V1_ENTRY_HEADER) +
                    sizeof(LITTLEFS_V1_SUPERBLOCK_ENTRY_CONTENT);
                if (Pos >= V1BasePrefix + LITTLEFS_MINIMUM_BLOCK_SIZE)
                {
                    for (std::uint32_t AttrLen = 0; AttrLen <= 255U; ++AttrLen)
                    {
                        if (Pos < V1BasePrefix + AttrLen)
                        {
                            break;
                        }
                        std::uint64_t Block1Start =
                            Pos - V1BasePrefix - AttrLen;
                        if (Block1Start < LITTLEFS_MINIMUM_BLOCK_SIZE)
                        {
                            break;
                        }
                        if (this->ProbeV1BlockForBlockSize(
                            Block1Start,
                            1U,
                            BundleSize,
                            &CandidateBlockSize))
                        {
                            this->m_Items.clear();
                            if (this->MountV1(CandidateBlockSize, BundleSize))
                            {
                                return true;
                            }
                        }
                    }
                }
            }

            return false;
        }

        HRESULT ExtractItemData(
            LittlefsItem const& Item,
            ISequentialOutStream* OutputStream,
            std::vector<std::uint8_t>& Buffer,
            PMO_UINT64 InOutCompleted,
            IArchiveExtractCallback* ExtractCallback,
            PINT32 OutResult)
        {
            *OutResult = SevenZipExtractOperationResultUnavailable;

            if (Item.IsDirectory || 0 == Item.Size)
            {
                *OutResult = SevenZipExtractOperationResultSuccess;
                return S_OK;
            }

            if (Item.IsInline)
            {
                std::uint32_t Remaining = Item.Size;
                std::uint64_t ReadPos = Item.InlineOffset;

                while (Remaining > 0)
                {
                    std::size_t Chunk = (std::min)(
                        static_cast<std::size_t>(Remaining),
                        Buffer.size());
                    if (S_OK != this->ReadFileStream(
                        ReadPos,
                        Buffer.data(),
                        Chunk))
                    {
                        *OutResult = SevenZipExtractOperationResultDataError;
                        return S_OK;
                    }

                    if (OutputStream)
                    {
                        std::size_t Written = 0;
                        while (Written < Chunk)
                        {
                            UINT32 StepWritten = 0;
                            HRESULT WriteHr = OutputStream->Write(
                                Buffer.data() + Written,
                                static_cast<UINT32>(Chunk - Written),
                                &StepWritten);
                            if (FAILED(WriteHr))
                            {
                                return WriteHr;
                            }
                            if (0 == StepWritten)
                            {
                                return E_FAIL;
                            }
                            Written += StepWritten;
                        }
                    }

                    ReadPos += Chunk;
                    Remaining -= static_cast<std::uint32_t>(Chunk);

                    std::uint64_t NextCompleted = 0;
                    if (!::MoMileFixedIntegerCheckedAddition64(
                        &NextCompleted,
                        MO_FALSE,
                        *InOutCompleted,
                        Chunk))
                    {
                        NextCompleted = MO_UINT64_MAX;
                    }
                    *InOutCompleted = NextCompleted;
                    UINT64 ReportValue = *InOutCompleted;
                    HRESULT ProgressHr =
                        ExtractCallback->SetCompleted(&ReportValue);
                    if (FAILED(ProgressHr))
                    {
                        return ProgressHr;
                    }
                }

                *OutResult = SevenZipExtractOperationResultSuccess;
                return S_OK;
            }

            std::uint32_t Remaining = Item.Size;
            for (std::size_t BlockIdx = 0;
                BlockIdx < Item.CtzBlocks.size() && Remaining > 0;
                ++BlockIdx)
            {
                std::uint32_t DataOffsetInBlock = (0 == BlockIdx)
                    ? 0U
                    : (4U * (Littlefs::CountTrailingZeros32(
                        static_cast<std::uint32_t>(BlockIdx)) + 1U));
                if (DataOffsetInBlock >= this->m_BlockSize)
                {
                    *OutResult = SevenZipExtractOperationResultHeadersError;
                    return S_OK;
                }

                std::uint32_t BlockPayloadMax =
                    this->m_BlockSize - DataOffsetInBlock;
                std::uint32_t BytesFromBlock =
                    (std::min)(Remaining, BlockPayloadMax);

                std::uint64_t DiskOffset = 0;
                if (!this->GetBlockByteOffset(
                    Item.CtzBlocks[BlockIdx],
                    &DiskOffset) ||
                    !::MoMileFixedIntegerCheckedAddition64(
                        &DiskOffset,
                        MO_FALSE,
                        DiskOffset,
                        DataOffsetInBlock))
                {
                    *OutResult = SevenZipExtractOperationResultHeadersError;
                    return S_OK;
                }

                std::uint32_t BlockRemaining = BytesFromBlock;
                while (BlockRemaining > 0)
                {
                    std::size_t Chunk = (std::min)(
                        static_cast<std::size_t>(BlockRemaining),
                        Buffer.size());
                    if (S_OK != this->ReadFileStream(
                        DiskOffset,
                        Buffer.data(),
                        Chunk))
                    {
                        *OutResult = SevenZipExtractOperationResultDataError;
                        return S_OK;
                    }

                    if (OutputStream)
                    {
                        std::size_t Written = 0;
                        while (Written < Chunk)
                        {
                            UINT32 StepWritten = 0;
                            HRESULT WriteHr = OutputStream->Write(
                                Buffer.data() + Written,
                                static_cast<UINT32>(Chunk - Written),
                                &StepWritten);
                            if (FAILED(WriteHr))
                            {
                                return WriteHr;
                            }
                            if (0 == StepWritten)
                            {
                                return E_FAIL;
                            }
                            Written += StepWritten;
                        }
                    }

                    DiskOffset += Chunk;
                    BlockRemaining -= static_cast<std::uint32_t>(Chunk);
                    Remaining -= static_cast<std::uint32_t>(Chunk);

                    std::uint64_t NextCompleted = 0;
                    if (!::MoMileFixedIntegerCheckedAddition64(
                        &NextCompleted,
                        MO_FALSE,
                        *InOutCompleted,
                        Chunk))
                    {
                        NextCompleted = MO_UINT64_MAX;
                    }
                    *InOutCompleted = NextCompleted;
                    UINT64 ReportValue = *InOutCompleted;
                    HRESULT ProgressHr =
                        ExtractCallback->SetCompleted(&ReportValue);
                    if (FAILED(ProgressHr))
                    {
                        return ProgressHr;
                    }
                }
            }

            if (0 != Remaining)
            {
                *OutResult = SevenZipExtractOperationResultUnexpectedEnd;
                return S_OK;
            }

            *OutResult = SevenZipExtractOperationResultSuccess;
            return S_OK;
        }

    public:

        Littlefs()
        {
        }

        virtual ~Littlefs()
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

            HRESULT hr = S_FALSE;

            try
            {
                do
                {
                    this->m_FileStream = Stream;
                    this->m_FileStream->AddRef();

                    UINT64 BundleSize = 0;
                    if (FAILED(this->m_FileStream->Seek(
                        0,
                        STREAM_SEEK_END,
                        &BundleSize)))
                    {
                        break;
                    }

                    if (BundleSize < 2U * LITTLEFS_MINIMUM_BLOCK_SIZE)
                    {
                        break;
                    }

                    if (!this->DetectAndMount(BundleSize))
                    {
                        break;
                    }

                    if (OpenCallback)
                    {
                        UINT64 TotalFiles = this->m_Items.size();
                        UINT64 TotalBytes = this->m_PhysicalSize;
                        OpenCallback->SetTotal(&TotalFiles, &TotalBytes);
                    }

                    hr = S_OK;
                } while (false);
            }
            catch (const std::bad_alloc&)
            {
                hr = E_OUTOFMEMORY;
            }
            catch (...)
            {
                hr = S_FALSE;
            }

            if (S_OK != hr)
            {
                this->Close();
            }
            else
            {
                this->m_IsInitialized = true;
            }

            return hr;
        }

        HRESULT STDMETHODCALLTYPE Close()
        {
            this->m_IsInitialized = false;
            this->m_PhysicalSize = 0;
            this->m_FreeSpace = 0;
            this->m_BlockSize = 0;
            this->m_BlockCount = 0;
            this->m_VersionMajor = 0;
            this->m_VersionMinor = 0;
            this->m_MaximumNameLength = 0;
            this->m_MaximumFileLength = 0;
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
            if (!Value)
            {
                return E_INVALIDARG;
            }

            ::PropVariantClear(Value);

            if (!this->m_IsInitialized)
            {
                return S_FALSE;
            }

            if (!(Index < this->m_Items.size()))
            {
                return E_INVALIDARG;
            }

            LittlefsItem const& Item = this->m_Items[Index];

            switch (PropId)
            {
            case SevenZipArchivePath:
            {
                std::wstring WidePath = Mile::ToWideString(CP_UTF8, Item.Path);
                Value->bstrVal = ::SysAllocStringLen(
                    WidePath.data(),
                    static_cast<UINT>(WidePath.size()));
                if (!Value->bstrVal)
                {
                    return E_OUTOFMEMORY;
                }
                Value->vt = VT_BSTR;
                break;
            }
            case SevenZipArchiveIsDirectory:
            {
                Value->boolVal = Item.IsDirectory
                    ? VARIANT_TRUE
                    : VARIANT_FALSE;
                Value->vt = VT_BOOL;
                break;
            }
            case SevenZipArchiveSize:
            {
                if (!Item.IsDirectory)
                {
                    Value->uhVal.QuadPart = Item.Size;
                    Value->vt = VT_UI8;
                }
                break;
            }
            case SevenZipArchivePackSize:
            {
                if (!Item.IsDirectory)
                {
                    Value->uhVal.QuadPart = Item.PackSize;
                    Value->vt = VT_UI8;
                }
                break;
            }
            case SevenZipArchiveInode:
            {
                Value->uhVal.QuadPart = Item.Inode;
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
            if (!AllFilesMode && 0 != NumItems && !Indices)
            {
                return E_INVALIDARG;
            }

            if (AllFilesMode)
            {
                NumItems = static_cast<UINT32>(this->m_Items.size());
            }

            std::vector<std::uint8_t> Buffer;
            try
            {
                Buffer.resize(g_ExtractBufferSize);
            }
            catch (const std::bad_alloc&)
            {
                return E_OUTOFMEMORY;
            }

            std::uint64_t TotalSize = 0;
            for (UINT32 i = 0; i < NumItems; ++i)
            {
                UINT32 ActualIndex = AllFilesMode ? i : Indices[i];
                if (!(ActualIndex < this->m_Items.size()))
                {
                    return E_INVALIDARG;
                }

                LittlefsItem const& Item = this->m_Items[ActualIndex];
                if (!Item.IsDirectory)
                {
                    if (!::MoMileFixedIntegerCheckedAddition64(
                        &TotalSize,
                        MO_FALSE,
                        TotalSize,
                        Item.Size))
                    {
                        TotalSize = MO_UINT64_MAX;
                    }
                }
            }

            HRESULT hr = ExtractCallback->SetTotal(TotalSize);
            if (FAILED(hr))
            {
                return hr;
            }

            INT32 AskMode = TestMode
                ? SevenZipExtractAskModeTest
                : SevenZipExtractAskModeExtract;

            std::uint64_t Completed = 0;

            for (UINT32 i = 0; i < NumItems; ++i)
            {
                UINT32 ActualIndex = AllFilesMode ? i : Indices[i];
                LittlefsItem const& Item = this->m_Items[ActualIndex];

                UINT64 ReportCompleted = Completed;
                hr = ExtractCallback->SetCompleted(&ReportCompleted);
                if (FAILED(hr))
                {
                    return hr;
                }

                ISequentialOutStream* OutputStream = nullptr;
                hr = ExtractCallback->GetStream(
                    ActualIndex,
                    &OutputStream,
                    AskMode);
                if (FAILED(hr))
                {
                    if (OutputStream)
                    {
                        OutputStream->Release();
                    }
                    return hr;
                }

                if (!Item.IsDirectory && !OutputStream && !TestMode)
                {
                    std::uint64_t NextCompleted = 0;
                    if (!::MoMileFixedIntegerCheckedAddition64(
                        &NextCompleted,
                        MO_FALSE,
                        Completed,
                        Item.Size))
                    {
                        NextCompleted = MO_UINT64_MAX;
                    }
                    Completed = NextCompleted;
                    continue;
                }

                hr = ExtractCallback->PrepareOperation(AskMode);
                if (FAILED(hr))
                {
                    if (OutputStream)
                    {
                        OutputStream->Release();
                    }
                    return hr;
                }

                INT32 OperationResult = SevenZipExtractOperationResultSuccess;
                hr = this->ExtractItemData(
                    Item,
                    OutputStream,
                    Buffer,
                    &Completed,
                    ExtractCallback,
                    &OperationResult);

                if (OutputStream)
                {
                    OutputStream->Release();
                    OutputStream = nullptr;
                }

                if (FAILED(hr))
                {
                    return hr;
                }

                hr = ExtractCallback->SetOperationResult(OperationResult);
                if (FAILED(hr))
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
            {
                std::wstring Name = Mile::FormatWideString(
                    L"littlefs %u.%u",
                    static_cast<unsigned int>(this->m_VersionMajor),
                    static_cast<unsigned int>(this->m_VersionMinor));
                Value->bstrVal = ::SysAllocStringLen(
                    Name.data(),
                    static_cast<UINT>(Name.size()));
                if (!Value->bstrVal)
                {
                    return E_OUTOFMEMORY;
                }
                Value->vt = VT_BSTR;
                break;
            }
            case SevenZipArchivePhysicalSize:
            {
                Value->uhVal.QuadPart = this->m_PhysicalSize;
                Value->vt = VT_UI8;
                break;
            }
            case SevenZipArchiveFreeSpace:
            {
                Value->uhVal.QuadPart = this->m_FreeSpace;
                Value->vt = VT_UI8;
                break;
            }
            case SevenZipArchiveClusterSize:
            {
                Value->ulVal = this->m_BlockSize;
                Value->vt = VT_UI4;
                break;
            }
            case SevenZipArchiveUnpackVersion:
            {
                Value->uhVal.QuadPart = this->m_VersionMajor;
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

    IInArchive* CreateLittlefs()
    {
        return new Littlefs();
    }
}
