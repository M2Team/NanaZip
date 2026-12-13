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

#include <algorithm>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace
{
    // Win32 time epoch is 00:00:00, January 1 1601.
    // UNIX time epoch is 00:00:00, January 1 1970.
    // There are 11644473600 seconds between these two epochs.
    const std::uint64_t g_SecondsBetweenWin32AndUnix = 11644473600ULL;
    const std::uint64_t g_TicksPerSecond = 10000000ULL;

    const std::uint32_t g_MaximumGangDepth = 8;
    const std::uint32_t g_MaximumDirectoryDepth = 256;
    const std::uint32_t g_MaximumDatasetDepth = 64;
    const std::uint32_t g_MaximumItems = 1U << 20;
    const std::uint32_t g_MaximumZapChunksPerEntry = 256;
    const std::size_t g_MaximumMetadataCacheEntries = 64;

    // Inline system attributes in ZPL 5 dnode bonus buffers.
    const std::uint8_t g_SaBonusType = 44;
    const std::uint32_t g_SaMagic = 0x002F505AU;

    bool TryConvertUnixTimeToFileTime(
        std::uint64_t Seconds,
        std::uint64_t Nanoseconds,
        PFILETIME OutFileTime)
    {
        if (!OutFileTime)
        {
            return false;
        }

        MO_UINT64 TotalSeconds = 0;
        MO_UINT64 BaseTicks = 0;
        MO_UINT64 FinalTicks = 0;
        if (!::MoMileFixedIntegerCheckedAddition64(
            &TotalSeconds,
            MO_FALSE,
            Seconds,
            g_SecondsBetweenWin32AndUnix) ||
            !::MoMileFixedIntegerCheckedMultiplication64(
                &BaseTicks,
                MO_FALSE,
                TotalSeconds,
                g_TicksPerSecond) ||
            !::MoMileFixedIntegerCheckedAddition64(
                &FinalTicks,
                MO_FALSE,
                BaseTicks,
                Nanoseconds / 100ULL))
        {
            return false;
        }

        OutFileTime->dwLowDateTime = static_cast<DWORD>(FinalTicks);
        OutFileTime->dwHighDateTime = static_cast<DWORD>(FinalTicks >> 32);
        return true;
    }

    bool IsValidUtf8Component(
        std::string const& Name)
    {
        if (Name.empty() || Name == "." || Name == "..")
        {
            return false;
        }

        const std::size_t Length = Name.size();
        std::size_t Index = 0;
        while (Index < Length)
        {
            std::uint8_t Byte0 = static_cast<std::uint8_t>(Name[Index]);
            if (0 == Byte0 || '/' == Byte0 || '\\' == Byte0)
            {
                return false;
            }

            if (Byte0 < 0x80)
            {
                ++Index;
            }
            else if (Byte0 >= 0xC2 && Byte0 <= 0xDF)
            {
                if (Index + 1 >= Length)
                {
                    return false;
                }
                std::uint8_t Byte1 = static_cast<std::uint8_t>(Name[Index + 1]);
                if (0x80 != (Byte1 & 0xC0))
                {
                    return false;
                }
                Index += 2;
            }
            else if (Byte0 >= 0xE0 && Byte0 <= 0xEF)
            {
                if (Index + 2 >= Length)
                {
                    return false;
                }
                std::uint8_t Byte1 = static_cast<std::uint8_t>(Name[Index + 1]);
                std::uint8_t Byte2 = static_cast<std::uint8_t>(Name[Index + 2]);
                if (0x80 != (Byte1 & 0xC0) || 0x80 != (Byte2 & 0xC0))
                {
                    return false;
                }
                if ((0xE0 == Byte0 && Byte1 < 0xA0) ||
                    (0xED == Byte0 && Byte1 >= 0xA0))
                {
                    return false;
                }
                Index += 3;
            }
            else if (Byte0 >= 0xF0 && Byte0 <= 0xF4)
            {
                if (Index + 3 >= Length)
                {
                    return false;
                }
                std::uint8_t Byte1 = static_cast<std::uint8_t>(Name[Index + 1]);
                std::uint8_t Byte2 = static_cast<std::uint8_t>(Name[Index + 2]);
                std::uint8_t Byte3 = static_cast<std::uint8_t>(Name[Index + 3]);
                if (0x80 != (Byte1 & 0xC0) ||
                    0x80 != (Byte2 & 0xC0) ||
                    0x80 != (Byte3 & 0xC0))
                {
                    return false;
                }
                if ((0xF0 == Byte0 && Byte1 < 0x90) ||
                    (0xF4 == Byte0 && Byte1 >= 0x90))
                {
                    return false;
                }
                Index += 4;
            }
            else
            {
                return false;
            }
        }

        return true;
    }

    bool DecompressLzjb(
        const std::uint8_t* Source,
        std::size_t SourceSize,
        PMO_UINT8 Destination,
        std::size_t DestinationSize)
    {
        const std::uint32_t MatchBits = 6;
        const std::uint32_t MatchMinimum = 3;
        const std::uint32_t OffsetMask = (1U << (16U - MatchBits)) - 1U;

        std::size_t SrcPos = 0;
        std::size_t DstPos = 0;
        std::uint8_t CopyMap = 0;
        std::uint32_t CopyMask = 1U << 7;

        while (DstPos < DestinationSize)
        {
            CopyMask <<= 1;
            if (CopyMask == (1U << 8))
            {
                if (SrcPos >= SourceSize)
                {
                    return false;
                }
                CopyMask = 1U;
                CopyMap = Source[SrcPos++];
            }

            if (0 != (CopyMap & CopyMask))
            {
                if (SrcPos + 2 > SourceSize)
                {
                    return false;
                }

                std::uint32_t Byte0 = Source[SrcPos];
                std::uint32_t Byte1 = Source[SrcPos + 1];
                SrcPos += 2;

                std::size_t MatchLength =
                    (Byte0 >> (8U - MatchBits)) + MatchMinimum;
                std::size_t MatchOffset =
                    ((Byte0 << 8) | Byte1) & OffsetMask;
                if (0 == MatchOffset || MatchOffset > DstPos)
                {
                    return false;
                }

                std::size_t CopyPosition = DstPos - MatchOffset;
                while (MatchLength > 0 && DstPos < DestinationSize)
                {
                    Destination[DstPos++] = Destination[CopyPosition++];
                    --MatchLength;
                }
            }
            else
            {
                if (SrcPos >= SourceSize)
                {
                    return false;
                }
                Destination[DstPos++] = Source[SrcPos++];
            }
        }

        return true;
    }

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

    const std::size_t g_ArchivePropertyItemsCount =
        sizeof(g_ArchivePropertyItems) / sizeof(*g_ArchivePropertyItems);

    const PropertyItem g_PropertyItems[] =
    {
        { SevenZipArchivePath, VT_BSTR },
        { SevenZipArchiveIsDirectory, VT_BOOL },
        { SevenZipArchiveSize, VT_UI8 },
        { SevenZipArchivePackSize, VT_UI8 },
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

    const std::size_t g_PropertyItemsCount =
        sizeof(g_PropertyItems) / sizeof(*g_PropertyItems);

    struct ParsedDnode
    {
        bool IsBigEndian = false;
        std::uint16_t BonusLength = 0;
        std::uint32_t DataBlockSize = 0;
        ZFS_DNODE_PHYS Raw = {};
    };

    struct ParsedBlockPointer
    {
        ZFS_DVA Dva[ZFS_BLOCK_POINTER_MAX_DVAS] = {};
        ZFS_BLOCK_POINTER_PROPERTIES Properties = {};
        std::uint64_t BirthTransactionGroup = 0;
        std::uint64_t FillCount = 0;
        ZFS_ZIO_CHECKSUM DecodedChecksum = {};
        ZFS_ZIO_CHECKSUM RawChecksum = {};
    };

    struct LabelConfigInfo
    {
        bool Valid = false;
        std::string PoolName;
        std::string TopVdevType;
        std::uint64_t Version = 0;
        std::uint64_t PoolState = 0;
        std::uint64_t LabelTransactionGroup = 0;
        std::uint64_t PoolGuid = 0;
        std::uint64_t TopGuid = 0;
        std::uint64_t LeafGuid = 0;
        std::uint64_t TopVdevId = 0;
        std::uint64_t Ashift = ZFS_SECTOR_SHIFT;
        std::uint64_t AllocatableSize = 0;
    };

    struct ZapAttribute
    {
        std::string Name;
        std::uint8_t IntegerSize = 8;
        std::vector<std::uint64_t> Integers;
        std::string RawBytes;
    };

    // SA attribute IDs and layout numbers are local to each ZPL object set.
    struct SaTables
    {
        struct Attribute
        {
            std::string Name;
            std::uint16_t Size;
        };
        std::unordered_map<std::uint64_t, Attribute> Registry;
        std::unordered_map<std::string, std::vector<std::uint64_t>> Layouts;
    };

    struct ZfsArchiveItem
    {
        std::string Path;
        bool IsDirectory = false;
        bool IsSymbolicLink = false;
        bool HasDataDnode = false;
        std::uint64_t Size = 0;
        std::uint64_t PackSize = 0;
        std::uint64_t Inode = 0;
        std::uint64_t Links = 1;
        std::uint32_t Mode = 0;
        std::uint32_t UserId = 0;
        std::uint32_t GroupId = 0;
        bool HasAccessTime = false;
        bool HasModifiedTime = false;
        bool HasChangeTime = false;
        bool HasCreationTime = false;
        FILETIME AccessTime = {};
        FILETIME ModifiedTime = {};
        FILETIME ChangeTime = {};
        FILETIME CreationTime = {};
        std::string SymbolicLinkTarget;
        ParsedDnode DataDnode;
    };

    std::uint32_t ReadXdrUInt32(
        _In_ const void* BaseAddress)
    {
        return ::MoMileFixedIntegerReadBigEndian32(BaseAddress);
    }

    std::uint64_t ReadXdrUInt64(
        _In_ const void* BaseAddress)
    {
        return ::MoMileFixedIntegerReadBigEndian64(BaseAddress);
    }

    HRESULT WriteSequentialStream(
        _In_ ISequentialOutStream* Stream,
        _In_ const void* Data,
        _In_ std::size_t Size)
    {
        const std::uint8_t* Current =
            static_cast<const std::uint8_t*>(Data);
        std::size_t Remaining = Size;
        while (Remaining > 0)
        {
            UINT32 RequestSize = static_cast<UINT32>(
                (std::min)(
                    Remaining,
                    static_cast<std::size_t>(1U << 20)));
            UINT32 Processed = 0;
            HRESULT Result = Stream->Write(Current, RequestSize, &Processed);
            if (FAILED(Result))
            {
                return Result;
            }
            if (0 == Processed)
            {
                return E_FAIL;
            }
            Current += Processed;
            Remaining -= Processed;
        }
        return S_OK;
    }

    bool IsHoleBlockPointer(
        ParsedBlockPointer const& Pointer)
    {
        return 0 == Pointer.Dva[0].Word0.Information.AllocatedSize;
    }

    bool ReadXdrString(
        _In_ const std::uint8_t* Data,
        _In_ std::size_t Size,
        std::size_t& InOutOffset,
        std::string& OutString)
    {
        if (InOutOffset + sizeof(MO_UINT32) > Size)
        {
            return false;
        }

        std::uint32_t Length = ::ReadXdrUInt32(Data + InOutOffset);
        InOutOffset += sizeof(MO_UINT32);

        std::size_t PaddedLength =
            (static_cast<std::size_t>(Length) + 3U) &
            ~static_cast<std::size_t>(3U);
        if (Length > Size || PaddedLength > Size - InOutOffset)
        {
            return false;
        }

        OutString.assign(
            reinterpret_cast<const char*>(Data + InOutOffset),
            Length);
        InOutOffset += PaddedLength;
        return true;
    }

    bool ParseXdrNvlist(
        _In_ const std::uint8_t* Data,
        _In_ std::size_t Size,
        std::size_t& InOutOffset,
        _In_ bool IsVdevTreeNode,
        _In_ std::uint32_t Depth,
        LabelConfigInfo& InOutInfo)
    {
        if (Depth > 16U || InOutOffset + 8U > Size)
        {
            return false;
        }

        std::uint32_t NvlVersion = ::ReadXdrUInt32(Data + InOutOffset);
        InOutOffset += 8U;
        if (0 != NvlVersion)
        {
            return false;
        }

        for (;;)
        {
            if (InOutOffset + 8U > Size)
            {
                return false;
            }

            std::uint32_t EncodedSize =
                ::ReadXdrUInt32(Data + InOutOffset);
            std::uint32_t DecodedSize =
                ::ReadXdrUInt32(Data + InOutOffset + 4U);
            if (0 == EncodedSize && 0 == DecodedSize)
            {
                InOutOffset += 8U;
                return true;
            }

            if (EncodedSize < 16U ||
                0 != (EncodedSize & 3U) ||
                EncodedSize > Size - InOutOffset)
            {
                return false;
            }

            const std::size_t PairEnd = InOutOffset + EncodedSize;
            std::size_t Cursor = InOutOffset + 8U;

            std::string Key;
            if (!::ReadXdrString(Data, PairEnd, Cursor, Key) ||
                Cursor + 8U > PairEnd)
            {
                return false;
            }

            std::uint32_t DataType = ::ReadXdrUInt32(Data + Cursor);
            std::uint32_t ElementCount =
                ::ReadXdrUInt32(Data + Cursor + 4U);
            Cursor += 8U;

            if (ZFS_NVPAIR_DATA_TYPE_UINT64 == DataType &&
                1U == ElementCount &&
                Cursor + 8U <= PairEnd)
            {
                std::uint64_t Value = ::ReadXdrUInt64(Data + Cursor);
                if (!IsVdevTreeNode)
                {
                    if ("version" == Key)
                    {
                        InOutInfo.Version = Value;
                    }
                    else if ("state" == Key)
                    {
                        InOutInfo.PoolState = Value;
                    }
                    else if ("txg" == Key)
                    {
                        InOutInfo.LabelTransactionGroup = Value;
                    }
                    else if ("pool_guid" == Key)
                    {
                        InOutInfo.PoolGuid = Value;
                    }
                    else if ("top_guid" == Key)
                    {
                        InOutInfo.TopGuid = Value;
                    }
                    else if ("guid" == Key)
                    {
                        InOutInfo.LeafGuid = Value;
                    }
                }
                else if (1U == Depth)
                {
                    if ("id" == Key)
                    {
                        InOutInfo.TopVdevId = Value;
                    }
                    else if ("ashift" == Key)
                    {
                        InOutInfo.Ashift = Value;
                    }
                    else if ("asize" == Key)
                    {
                        InOutInfo.AllocatableSize = Value;
                    }
                }
            }
            else if (ZFS_NVPAIR_DATA_TYPE_STRING == DataType &&
                1U == ElementCount)
            {
                std::string Value;
                if (!::ReadXdrString(Data, PairEnd, Cursor, Value))
                {
                    return false;
                }
                if (!IsVdevTreeNode && "name" == Key)
                {
                    InOutInfo.PoolName = Value;
                }
                else if (IsVdevTreeNode && 1U == Depth && "type" == Key)
                {
                    InOutInfo.TopVdevType = Value;
                }
            }
            else if (ZFS_NVPAIR_DATA_TYPE_NVLIST == DataType &&
                1U == ElementCount)
            {
                bool NextIsVdevTree =
                    IsVdevTreeNode || ("vdev_tree" == Key);
                std::uint32_t NextDepth =
                    NextIsVdevTree ? (Depth + 1U) : Depth;
                if (!::ParseXdrNvlist(
                    Data,
                    PairEnd,
                    Cursor,
                    NextIsVdevTree,
                    NextDepth,
                    InOutInfo))
                {
                    return false;
                }
            }

            InOutOffset = PairEnd;
        }
    }

    bool ParsePackedNvlistBuffer(
        _In_ const std::uint8_t* Buffer,
        _In_ std::size_t BufferSize,
        LabelConfigInfo& OutInfo)
    {
        OutInfo = LabelConfigInfo();
        if (BufferSize < sizeof(ZFS_NVLIST_HEADER) + 16U)
        {
            return false;
        }

        ZFS_NVLIST_HEADER Header = {};
        std::memcpy(&Header, Buffer, sizeof(Header));
        if (ZFS_NVLIST_ENCODE_XDR != Header.Encoding)
        {
            return false;
        }

        std::size_t Offset = sizeof(ZFS_NVLIST_HEADER);
        if (!::ParseXdrNvlist(
            Buffer,
            BufferSize,
            Offset,
            false,
            0,
            OutInfo))
        {
            return false;
        }

        OutInfo.Valid = (0 != OutInfo.Version);
        return OutInfo.Valid;
    }

    const std::uint8_t* GetDnodeBonusPointer(
        ParsedDnode const& Dnode)
    {
        if (Dnode.Raw.BlockPointerCount < ZFS_DNODE_MIN_BLKPTR ||
            Dnode.Raw.BlockPointerCount > ZFS_DNODE_MAX_BLKPTR)
        {
            return nullptr;
        }
        std::size_t Offset =
            static_cast<std::size_t>(Dnode.Raw.BlockPointerCount) *
            sizeof(ZFS_BLOCK_POINTER);
        if (Offset + Dnode.BonusLength > sizeof(Dnode.Raw.Payload))
        {
            return nullptr;
        }
        return Dnode.Raw.Payload + Offset;
    }

    bool FindZapUInt64(
        std::vector<ZapAttribute> const& Attributes,
        _In_ const char* Name,
        _Out_ PMO_UINT64 OutValue)
    {
        for (ZapAttribute const& Attr : Attributes)
        {
            if (Attr.Name == Name && !Attr.Integers.empty())
            {
                *OutValue = Attr.Integers[0];
                return true;
            }
        }
        return false;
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
        std::uint64_t m_PoolVersion = 0;
        std::uint64_t m_PhysicalSize = 0;
        std::uint64_t m_AllocatableSize = 0;
        std::uint64_t m_FreeSpace = 0;
        bool m_HasFreeSpace = false;
        bool m_HasModifiedTime = false;
        FILETIME m_ModifiedTime = {};
        std::string m_VolumeName;
        std::uint32_t m_LocalTopVdevId = 0;
        std::vector<ZfsArchiveItem> m_Items;
        std::unordered_set<std::string> m_DirectoryPaths;
        std::unordered_map<std::uint64_t, std::vector<std::uint8_t>>
            m_BlockCache;

    private:

        std::uint8_t ReadUInt8(
            _In_ const void* BaseAddress)
        {
            return ::MoMileFixedIntegerRead8(BaseAddress);
        }

        std::uint16_t ReadUInt16(
            _In_ const void* BaseAddress)
        {
            return this->m_IsCurrentBlockBigEndian
                ? ::MoMileFixedIntegerReadBigEndian16(BaseAddress)
                : ::MoMileFixedIntegerReadLittleEndian16(BaseAddress);
        }

        std::uint32_t ReadUInt32(
            _In_ const void* BaseAddress)
        {
            return this->m_IsCurrentBlockBigEndian
                ? ::MoMileFixedIntegerReadBigEndian32(BaseAddress)
                : ::MoMileFixedIntegerReadLittleEndian32(BaseAddress);
        }

        std::uint64_t ReadUInt64(
            _In_ const void* BaseAddress)
        {
            return this->m_IsCurrentBlockBigEndian
                ? ::MoMileFixedIntegerReadBigEndian64(BaseAddress)
                : ::MoMileFixedIntegerReadLittleEndian64(BaseAddress);
        }

        std::int8_t ReadInt8(
            _In_ const void* BaseAddress)
        {
            return static_cast<std::int8_t>(this->ReadUInt8(BaseAddress));
        }

        std::int16_t ReadInt16(
            _In_ const void* BaseAddress)
        {
            return static_cast<std::int16_t>(this->ReadUInt16(BaseAddress));
        }

        std::int32_t ReadInt32(
            _In_ const void* BaseAddress)
        {
            return static_cast<std::int32_t>(this->ReadUInt32(BaseAddress));
        }

        std::int64_t ReadInt64(
            _In_ const void* BaseAddress)
        {
            return static_cast<std::int64_t>(this->ReadUInt64(BaseAddress));
        }

        void DecodeDnode(
            _In_ const void* BaseAddress,
            ParsedDnode& Dnode)
        {
            std::memcpy(&Dnode.Raw, BaseAddress, sizeof(Dnode.Raw));
            Dnode.IsBigEndian = this->m_IsCurrentBlockBigEndian;
            Dnode.BonusLength = this->ReadUInt16(&Dnode.Raw.BonusLength);
            Dnode.DataBlockSize =
                this->ReadUInt16(&Dnode.Raw.DataBlockSizeSectors) *
                ZFS_SECTOR_SIZE;
        }

        ParsedBlockPointer DecodeBlockPointer(
            ZFS_BLOCK_POINTER const& RawPointer)
        {
            ParsedBlockPointer Result;
            for (std::size_t Index = 0;
                Index < ZFS_BLOCK_POINTER_MAX_DVAS;
                ++Index)
            {
                Result.Dva[Index].Word0.Value = this->ReadUInt64(
                    &RawPointer.Dva[Index].Word0.Value);
                Result.Dva[Index].Word1.Value = this->ReadUInt64(
                    &RawPointer.Dva[Index].Word1.Value);
            }
            Result.Properties.Value = this->ReadUInt64(
                &RawPointer.Properties.Value);
            Result.BirthTransactionGroup = this->ReadUInt64(
                &RawPointer.BirthTransactionGroup);
            Result.FillCount = this->ReadUInt64(&RawPointer.FillCount);
            Result.RawChecksum = RawPointer.Checksum;
            for (std::size_t Index = 0; Index < 4; ++Index)
            {
                Result.DecodedChecksum.Words[Index] = this->ReadUInt64(
                    &RawPointer.Checksum.Words[Index]);
            }
            return Result;
        }

        bool VerifyBlockChecksum(
            _In_ const std::uint8_t* Data,
            _In_ std::size_t Size,
            _In_ std::uint8_t ChecksumType,
            ZFS_ZIO_CHECKSUM const& DecodedExpected,
            ZFS_ZIO_CHECKSUM const& RawExpected)
        {
            if (ZFS_CHECKSUM_OFF == ChecksumType)
            {
                return true;
            }

            if (ZFS_CHECKSUM_ON == ChecksumType ||
                ZFS_CHECKSUM_ZILOG == ChecksumType ||
                ZFS_CHECKSUM_FLETCHER_2 == ChecksumType)
            {
                if (0 != (Size % 16U))
                {
                    return false;
                }
                std::uint64_t A0 = 0;
                std::uint64_t A1 = 0;
                std::uint64_t B0 = 0;
                std::uint64_t B1 = 0;
                for (std::size_t Pos = 0; Pos < Size; Pos += 16U)
                {
                    A0 += this->ReadUInt64(Data + Pos);
                    A1 += this->ReadUInt64(Data + Pos + 8U);
                    B0 += A0;
                    B1 += A1;
                }
                return A0 == DecodedExpected.Words[0] &&
                    A1 == DecodedExpected.Words[1] &&
                    B0 == DecodedExpected.Words[2] &&
                    B1 == DecodedExpected.Words[3];
            }

            if (ZFS_CHECKSUM_FLETCHER_4 == ChecksumType)
            {
                if (0 != (Size % 4U))
                {
                    return false;
                }
                std::uint64_t A = 0;
                std::uint64_t B = 0;
                std::uint64_t C = 0;
                std::uint64_t D = 0;
                for (std::size_t Pos = 0; Pos < Size; Pos += 4U)
                {
                    A += this->ReadUInt32(Data + Pos);
                    B += A;
                    C += B;
                    D += C;
                }
                return A == DecodedExpected.Words[0] &&
                    B == DecodedExpected.Words[1] &&
                    C == DecodedExpected.Words[2] &&
                    D == DecodedExpected.Words[3];
            }

            if (ZFS_CHECKSUM_LABEL == ChecksumType ||
                ZFS_CHECKSUM_GANG_HEADER == ChecksumType ||
                ZFS_CHECKSUM_SHA256 == ChecksumType)
            {
                if (Size > MO_UINT32_MAX)
                {
                    return false;
                }

                K7_BASE_HASH_HANDLE HashHandle = nullptr;
                if (MO_RESULT_SUCCESS_OK != ::K7BaseHashCreate(
                    &HashHandle,
                    K7_BASE_HASH_ALGORITHM_SHA256,
                    nullptr,
                    0))
                {
                    return false;
                }

                ZFS_ZIO_CHECKSUM Digest = {};
                MO_RESULT Result = ::K7BaseHashUpdate(
                    HashHandle,
                    const_cast<PMO_UINT8>(Data),
                    static_cast<MO_UINT32>(Size));
                if (MO_RESULT_SUCCESS_OK == Result)
                {
                    Result = ::K7BaseHashFinal(
                        HashHandle,
                        &Digest,
                        sizeof(Digest));
                }
                ::K7BaseHashDestroy(HashHandle);
                if (MO_RESULT_SUCCESS_OK != Result)
                {
                    return false;
                }

                for (std::size_t Index = 0; Index < 4; ++Index)
                {
                    std::uint64_t Word = ::MoMileFixedIntegerReadBigEndian64(
                        &Digest.Words[Index]);
                    if (DecodedExpected.Words[Index] != Word)
                    {
                        return 0 == std::memcmp(
                            &Digest,
                            &RawExpected,
                            sizeof(Digest));
                    }
                }
                return true;
            }

            return false;
        }

        bool VerifySelfChecksummingSha256Block(
            _In_ const void* BaseAddress,
            _In_ std::size_t BlockSize,
            _In_ std::uint64_t SeedOffsetPrimary,
            _In_ std::uint64_t SeedOffsetAlternate)
        {
            if (BlockSize < sizeof(ZFS_ZIO_BLOCK_TAIL))
            {
                return false;
            }

            const std::uint8_t* Block =
                static_cast<const std::uint8_t*>(BaseAddress);
            const std::size_t TailOffset =
                BlockSize - sizeof(ZFS_ZIO_BLOCK_TAIL);
            ZFS_ZIO_BLOCK_TAIL RawTail = {};
            std::memcpy(&RawTail, Block + TailOffset, sizeof(RawTail));

            if (ZFS_ZIO_BLOCK_TAIL_MAGIC != this->ReadUInt64(&RawTail.Magic))
            {
                return false;
            }

            ZFS_ZIO_CHECKSUM DecodedExpected = {};
            for (std::size_t Index = 0; Index < 4; ++Index)
            {
                DecodedExpected.Words[Index] = this->ReadUInt64(
                    &RawTail.Checksum.Words[Index]);
            }

            std::vector<std::uint8_t> Scratch(Block, Block + BlockSize);
            std::uint8_t* Seed = Scratch.data() + TailOffset +
                sizeof(RawTail.Magic);
            std::memset(Seed, 0, sizeof(RawTail.Checksum));
            auto VerifySeed = [&](_In_ std::uint64_t Offset)
            {
                if (this->m_IsCurrentBlockBigEndian)
                {
                    ::MoMileFixedIntegerWriteBigEndian64(Seed, Offset);
                }
                else
                {
                    ::MoMileFixedIntegerWriteLittleEndian64(Seed, Offset);
                }

                return this->VerifyBlockChecksum(
                    Scratch.data(),
                    Scratch.size(),
                    ZFS_CHECKSUM_SHA256,
                    DecodedExpected,
                    RawTail.Checksum);
            };

            return VerifySeed(SeedOffsetPrimary) ||
                (SeedOffsetAlternate != SeedOffsetPrimary &&
                    VerifySeed(SeedOffsetAlternate));
        }

        bool ReadFatZapArrayChain(
            _In_ const std::uint8_t* ChunksBase,
            _In_ std::size_t NumChunks,
            _In_ std::uint16_t StartChunk,
            _In_ std::size_t ByteLength,
            std::vector<std::uint8_t>& OutBytes)
        {
            OutBytes.clear();
            OutBytes.reserve(ByteLength);

            std::uint16_t CurrentChunk = StartChunk;
            std::uint32_t Steps = 0;
            while (OutBytes.size() < ByteLength)
            {
                if (ZFS_ZAP_LEAF_CHAIN_END == CurrentChunk ||
                    CurrentChunk >= NumChunks ||
                    ++Steps > g_MaximumZapChunksPerEntry)
                {
                    return false;
                }

                ZFS_ZAP_LEAF_ARRAY ArrayChunk = {};
                std::memcpy(
                    &ArrayChunk,
                    ChunksBase + (CurrentChunk * ZFS_ZAP_LEAF_CHUNK_SIZE),
                    sizeof(ArrayChunk));
                if (ZFS_ZAP_LEAF_CHUNK_ARRAY != ArrayChunk.Type)
                {
                    return false;
                }

                std::size_t Remaining = ByteLength - OutBytes.size();
                std::size_t CopyCount = (std::min)(
                    Remaining,
                    static_cast<std::size_t>(ZFS_ZAP_LEAF_ARRAY_BYTES));
                OutBytes.insert(
                    OutBytes.end(),
                    ArrayChunk.Array,
                    ArrayChunk.Array + CopyCount);

                CurrentChunk = this->ReadUInt16(&ArrayChunk.NextChunk);
            }

            return true;
        }

        bool ReadZnode(
            ParsedDnode const& Dnode,
            SaTables const& Tables,
            ZFS_ZNODE_PHYS& Znode,
            const std::uint8_t*& InlineData,
            std::size_t& InlineSize)
        {
            this->m_IsCurrentBlockBigEndian = Dnode.IsBigEndian;
            const std::uint8_t* Bonus = ::GetDnodeBonusPointer(Dnode);
            std::size_t Size = Dnode.BonusLength;
            if (!Bonus)
            {
                return false;
            }
            if (g_SaBonusType != Dnode.Raw.BonusType)
            {
                if (Size < sizeof(Znode))
                {
                    return false;
                }
                std::memcpy(&Znode, Bonus, sizeof(Znode));
                InlineData = Bonus + sizeof(Znode);
                InlineSize = Size - sizeof(Znode);
                return true;
            }

            // Inline SA: low 10 bits select the layout, high bits give the
            // header length in 8-byte units. Variable lengths start at byte 6.
            if (Size < 8 || g_SaMagic != this->ReadUInt32(Bonus))
            {
                return false;
            }
            std::uint16_t Info = this->ReadUInt16(Bonus + 4);
            auto Layout = Tables.Layouts.find(std::to_string(Info & 0x3FFU));
            std::size_t HeaderSize = (Info >> 10) * 8U;
            if (Layout == Tables.Layouts.end() ||
                HeaderSize < 8 || HeaderSize > Size)
            {
                return false;
            }

            // Keep the original byte order for the existing znode reader.
            const struct
            {
                const char* Name;
                void* Data;
                std::size_t Size;
            } Fields[] =
            {
                { "ZPL_MODE", &Znode.Mode, sizeof(Znode.Mode) },
                { "ZPL_SIZE", &Znode.Size, sizeof(Znode.Size) },
                { "ZPL_LINKS", &Znode.Links, sizeof(Znode.Links) },
                { "ZPL_UID", &Znode.UserId, sizeof(Znode.UserId) },
                { "ZPL_GID", &Znode.GroupId, sizeof(Znode.GroupId) },
                { "ZPL_ATIME", Znode.AccessTime, sizeof(Znode.AccessTime) },
                { "ZPL_MTIME", Znode.ModifiedTime, sizeof(Znode.ModifiedTime) },
                { "ZPL_CTIME", Znode.ChangeTime, sizeof(Znode.ChangeTime) },
                {
                    "ZPL_CRTIME",
                    Znode.CreationTime,
                    sizeof(Znode.CreationTime)
                },
            };
            bool HasSize = false;
            std::size_t Offset = HeaderSize;
            std::size_t LengthOffset = 6;
            for (std::uint64_t Id : Layout->second)
            {
                auto It = Tables.Registry.find(Id);
                if (It == Tables.Registry.end())
                {
                    return false;
                }
                SaTables::Attribute const& Attr = It->second;
                std::size_t Length = Attr.Size;
                if (0 == Length)
                {
                    if (LengthOffset + 2 > HeaderSize)
                    {
                        return false;
                    }
                    Length = this->ReadUInt16(Bonus + LengthOffset);
                    LengthOffset += 2;
                }
                if (Offset + Length > Size)
                {
                    return false;
                }
                if ("ZPL_SYMLINK" == Attr.Name)
                {
                    InlineData = Bonus + Offset;
                    InlineSize = Length;
                }
                for (auto const& Field : Fields)
                {
                    if (Attr.Name == Field.Name)
                    {
                        if (Length != Field.Size)
                        {
                            return false;
                        }
                        std::memcpy(Field.Data, Bonus + Offset, Length);
                        HasSize = HasSize || Field.Data == &Znode.Size;
                        break;
                    }
                }
                Offset = (Offset + Length + 7U) & ~static_cast<std::size_t>(7U);
            }
            return HasSize && 0 != Znode.Mode;
        }

        HRESULT ReadFileStream(
            std::uint64_t Offset,
            PVOID Buffer,
            std::size_t BytesToRead)
        {
            if (!this->m_FileStream)
            {
                return S_FALSE;
            }
            if (0 == BytesToRead)
            {
                return S_OK;
            }
            if (Offset > static_cast<std::uint64_t>(MO_INT64_MAX))
            {
                return S_FALSE;
            }

            HRESULT hr = this->m_FileStream->Seek(
                static_cast<INT64>(Offset),
                STREAM_SEEK_SET,
                nullptr);
            if (FAILED(hr))
            {
                return hr;
            }

            std::size_t TotalBytesRead = 0;
            HRESULT Result = ::NanaZipCodecsReadInputStream(
                this->m_FileStream,
                Buffer,
                BytesToRead,
                &TotalBytesRead);
            if (FAILED(Result))
            {
                return Result;
            }

            return (TotalBytesRead == BytesToRead) ? S_OK : S_FALSE;
        }

        bool ReadRawDataFromDva(
            ZFS_DVA const& Dva,
            _In_ std::size_t ExpectedPhysicalBytes,
            _In_ std::uint32_t GangDepth,
            std::vector<std::uint8_t>& OutRawBytes)
        {
            if (GangDepth > g_MaximumGangDepth)
            {
                return false;
            }

            if (0 == Dva.Word0.Information.AllocatedSize ||
                Dva.Word0.Information.Vdev != this->m_LocalTopVdevId)
            {
                return false;
            }

            MO_UINT64 SpaOffset = 0;
            MO_UINT64 PhysicalOffset = 0;
            if (!::MoMileFixedIntegerCheckedMultiplication64(
                &SpaOffset,
                MO_FALSE,
                Dva.Word1.Information.Offset,
                ZFS_SECTOR_SIZE) ||
                !::MoMileFixedIntegerCheckedAddition64(
                    &PhysicalOffset,
                    MO_FALSE,
                    SpaOffset,
                    ZFS_VDEV_DATA_OFFSET))
            {
                return false;
            }

            if (0 == Dva.Word1.Information.Gang)
            {
                OutRawBytes.resize(ExpectedPhysicalBytes);
                return S_OK == this->ReadFileStream(
                    PhysicalOffset,
                    OutRawBytes.data(),
                    ExpectedPhysicalBytes);
            }

            ZFS_GANG_BLOCK_HEADER GangHeader = {};
            if (S_OK != this->ReadFileStream(
                PhysicalOffset,
                &GangHeader,
                sizeof(GangHeader)))
            {
                return false;
            }

            const bool GangIsBigEndian = ZFS_ZIO_BLOCK_TAIL_MAGIC ==
                ::MoMileFixedIntegerReadBigEndian64(&GangHeader.Tail.Magic);
            this->m_IsCurrentBlockBigEndian = GangIsBigEndian;
            if (!this->VerifySelfChecksummingSha256Block(
                &GangHeader,
                sizeof(GangHeader),
                SpaOffset,
                PhysicalOffset))
            {
                return false;
            }

            OutRawBytes.clear();
            OutRawBytes.reserve(ExpectedPhysicalBytes);

            for (auto const& RawPointer : GangHeader.BlockPointers)
            {
                this->m_IsCurrentBlockBigEndian = GangIsBigEndian;
                ParsedBlockPointer ChildBp = this->DecodeBlockPointer(
                    RawPointer);
                if (::IsHoleBlockPointer(ChildBp))
                {
                    continue;
                }

                std::size_t ChildPhysicalBytes =
                    (static_cast<std::size_t>(
                        ChildBp.Properties.Information.PhysicalSize) + 1U) *
                    ZFS_SECTOR_SIZE;
                if (ChildPhysicalBytes > ZFS_MAXIMUM_BLOCK_SIZE)
                {
                    return false;
                }

                bool ChildOk = false;
                std::vector<std::uint8_t> ChildBytes;
                for (auto const& ChildDva : ChildBp.Dva)
                {
                    if (!this->ReadRawDataFromDva(
                        ChildDva,
                        ChildPhysicalBytes,
                        GangDepth + 1U,
                        ChildBytes))
                    {
                        continue;
                    }

                    this->m_IsCurrentBlockBigEndian = ZFS_BLOCK_ENDIAN_BIG ==
                        ChildBp.Properties.Information.Endian;
                    if (!this->VerifyBlockChecksum(
                        ChildBytes.data(),
                        ChildBytes.size(),
                        static_cast<std::uint8_t>(
                            ChildBp.Properties.Information.Checksum),
                        ChildBp.DecodedChecksum,
                        ChildBp.RawChecksum))
                    {
                        continue;
                    }

                    ChildOk = true;
                    break;
                }

                if (!ChildOk)
                {
                    return false;
                }

                OutRawBytes.insert(
                    OutRawBytes.end(),
                    ChildBytes.begin(),
                    ChildBytes.end());
            }

            return OutRawBytes.size() >= ExpectedPhysicalBytes;
        }

        bool ReadBlockFromPointer(
            ParsedBlockPointer const& Pointer,
            _In_ bool CacheableMetadata,
            std::vector<std::uint8_t>& OutLogicalBytes)
        {
            std::size_t LogicalBytes =
                (static_cast<std::size_t>(
                    Pointer.Properties.Information.LogicalSize) + 1U) *
                ZFS_SECTOR_SIZE;
            std::size_t PhysicalBytes =
                (static_cast<std::size_t>(
                    Pointer.Properties.Information.PhysicalSize) + 1U) *
                ZFS_SECTOR_SIZE;
            if (LogicalBytes > ZFS_MAXIMUM_BLOCK_SIZE ||
                PhysicalBytes > ZFS_MAXIMUM_BLOCK_SIZE ||
                PhysicalBytes > LogicalBytes)
            {
                return false;
            }

            const bool BlockIsBigEndian = ZFS_BLOCK_ENDIAN_BIG ==
                Pointer.Properties.Information.Endian;
            if (::IsHoleBlockPointer(Pointer))
            {
                this->m_IsCurrentBlockBigEndian = BlockIsBigEndian;
                OutLogicalBytes.assign(LogicalBytes, 0);
                return true;
            }

            std::uint64_t CacheKey = 0;
            bool HasCacheKey = false;
            if (CacheableMetadata &&
                0 == Pointer.Dva[0].Word1.Information.Gang &&
                Pointer.Dva[0].Word0.Information.Vdev == this->m_LocalTopVdevId)
            {
                CacheKey =
                    (static_cast<std::uint64_t>(
                        Pointer.Properties.Information.LogicalSize) << 48) |
                    (Pointer.Dva[0].Word1.Information.Offset &
                        0x0000FFFFFFFFFFFFULL);
                HasCacheKey = true;
                auto Found = this->m_BlockCache.find(CacheKey);
                if (Found != this->m_BlockCache.end())
                {
                    this->m_IsCurrentBlockBigEndian = BlockIsBigEndian;
                    OutLogicalBytes = Found->second;
                    return true;
                }
            }

            std::uint8_t Compression = static_cast<std::uint8_t>(
                Pointer.Properties.Information.Compression);
            std::uint8_t Checksum = static_cast<std::uint8_t>(
                Pointer.Properties.Information.Checksum);

            std::vector<std::uint8_t> RawBytes;
            bool ReadSuccess = false;
            for (auto const& Dva : Pointer.Dva)
            {
                if (!this->ReadRawDataFromDva(Dva, PhysicalBytes, 0, RawBytes))
                {
                    continue;
                }

                this->m_IsCurrentBlockBigEndian = BlockIsBigEndian;
                if (!this->VerifyBlockChecksum(
                    RawBytes.data(),
                    PhysicalBytes,
                    Checksum,
                    Pointer.DecodedChecksum,
                    Pointer.RawChecksum))
                {
                    continue;
                }

                ReadSuccess = true;
                break;
            }

            if (!ReadSuccess)
            {
                return false;
            }

            if (ZFS_COMPRESSION_OFF == Compression)
            {
                if (PhysicalBytes != LogicalBytes)
                {
                    return false;
                }
                RawBytes.resize(LogicalBytes);
                OutLogicalBytes = std::move(RawBytes);
            }
            else if (ZFS_COMPRESSION_ON == Compression ||
                ZFS_COMPRESSION_LZJB == Compression)
            {
                OutLogicalBytes.assign(LogicalBytes, 0);
                if (!::DecompressLzjb(
                    RawBytes.data(),
                    PhysicalBytes,
                    OutLogicalBytes.data(),
                    LogicalBytes))
                {
                    return false;
                }
            }
            else
            {
                return false;
            }

            if (HasCacheKey)
            {
                if (this->m_BlockCache.size() >= g_MaximumMetadataCacheEntries)
                {
                    this->m_BlockCache.clear();
                }
                this->m_BlockCache.emplace(CacheKey, OutLogicalBytes);
            }

            return true;
        }

        bool ReadDnodeDataBlock(
            ParsedDnode const& Dnode,
            _In_ std::uint64_t BlockId,
            _In_ bool CacheableMetadata,
            std::vector<std::uint8_t>& OutDataBlock)
        {
            std::uint32_t DataBlockSize = Dnode.DataBlockSize;
            if (0 == DataBlockSize || DataBlockSize > ZFS_MAXIMUM_BLOCK_SIZE)
            {
                return false;
            }

            this->m_IsCurrentBlockBigEndian = Dnode.IsBigEndian;
            std::uint64_t MaxBlockId = this->ReadUInt64(&Dnode.Raw.MaxBlockId);
            if (0 == Dnode.Raw.Levels ||
                0 == Dnode.Raw.BlockPointerCount ||
                Dnode.Raw.BlockPointerCount > ZFS_DNODE_MAX_BLKPTR ||
                Dnode.Raw.Levels > ZFS_DNODE_MAX_LEVELS)
            {
                return false;
            }

            if (BlockId > MaxBlockId)
            {
                OutDataBlock.assign(DataBlockSize, 0);
                return true;
            }

            std::uint64_t SubIndices[ZFS_DNODE_MAX_LEVELS] = {};
            std::uint64_t TopIndex = BlockId;

            if (Dnode.Raw.Levels > 1U)
            {
                if (Dnode.Raw.IndirectBlockShift < 9U ||
                    Dnode.Raw.IndirectBlockShift > 17U)
                {
                    return false;
                }

                std::uint64_t EntriesPerIndirect =
                    (1ULL << Dnode.Raw.IndirectBlockShift) /
                    sizeof(ZFS_BLOCK_POINTER);
                for (std::uint8_t Level = 1; Level < Dnode.Raw.Levels; ++Level)
                {
                    SubIndices[Level - 1U] = TopIndex % EntriesPerIndirect;
                    TopIndex /= EntriesPerIndirect;
                }
            }

            if (TopIndex >= Dnode.Raw.BlockPointerCount)
            {
                OutDataBlock.assign(DataBlockSize, 0);
                return true;
            }

            ZFS_BLOCK_POINTER CurrentRawBp = {};
            std::memcpy(
                &CurrentRawBp,
                Dnode.Raw.Payload + (TopIndex * sizeof(ZFS_BLOCK_POINTER)),
                sizeof(CurrentRawBp));
            ParsedBlockPointer CurrentBp =
                this->DecodeBlockPointer(CurrentRawBp);

            for (std::uint8_t Level = Dnode.Raw.Levels;
                Level > 1U && !::IsHoleBlockPointer(CurrentBp);
                --Level)
            {
                std::vector<std::uint8_t> IndirectBytes;
                if (!this->ReadBlockFromPointer(CurrentBp, true, IndirectBytes))
                {
                    return false;
                }

                std::uint64_t ChildIndex = SubIndices[Level - 2U];
                MO_UINT64 ChildByteOffset = 0;
                if (!::MoMileFixedIntegerCheckedMultiplication64(
                    &ChildByteOffset,
                    MO_FALSE,
                    ChildIndex,
                    sizeof(ZFS_BLOCK_POINTER)) ||
                    ChildByteOffset + sizeof(ZFS_BLOCK_POINTER) >
                        IndirectBytes.size())
                {
                    return false;
                }

                std::memcpy(
                    &CurrentRawBp,
                    IndirectBytes.data() + ChildByteOffset,
                    sizeof(CurrentRawBp));
                CurrentBp = this->DecodeBlockPointer(CurrentRawBp);
            }

            if (::IsHoleBlockPointer(CurrentBp))
            {
                this->m_IsCurrentBlockBigEndian = Dnode.IsBigEndian;
                OutDataBlock.assign(DataBlockSize, 0);
                return true;
            }

            std::vector<std::uint8_t> LeafBytes;
            if (!this->ReadBlockFromPointer(
                CurrentBp,
                CacheableMetadata,
                LeafBytes))
            {
                return false;
            }

            LeafBytes.resize(DataBlockSize, 0);
            OutDataBlock = std::move(LeafBytes);
            return true;
        }

        bool ReadObjectDnode(
            ParsedDnode const& MetaDnode,
            std::uint64_t ObjectId,
            ParsedDnode& OutObjectDnode)
        {
            if (0 == ObjectId)
            {
                return false;
            }

            std::uint32_t MetaBlockSize = MetaDnode.DataBlockSize;
            if (0 == MetaBlockSize || 0 != (MetaBlockSize % ZFS_DNODE_SIZE))
            {
                return false;
            }

            std::uint64_t DnodesPerBlock = MetaBlockSize / ZFS_DNODE_SIZE;
            std::uint64_t BlockId = ObjectId / DnodesPerBlock;
            std::size_t OffsetInBlock = static_cast<std::size_t>(
                (ObjectId % DnodesPerBlock) * ZFS_DNODE_SIZE);

            std::vector<std::uint8_t> DnodeArrayBlock;
            if (!this->ReadDnodeDataBlock(
                MetaDnode,
                BlockId,
                true,
                DnodeArrayBlock))
            {
                return false;
            }

            if (OffsetInBlock + sizeof(ZFS_DNODE_PHYS) > DnodeArrayBlock.size())
            {
                return false;
            }

            this->DecodeDnode(
                DnodeArrayBlock.data() + OffsetInBlock,
                OutObjectDnode);
            return ZFS_DMU_OT_NONE != OutObjectDnode.Raw.Type;
        }

        bool ReadObjectBytes(
            ParsedDnode const& Dnode,
            std::uint64_t ByteSize,
            bool CacheableMetadata,
            std::vector<std::uint8_t>& OutBytes)
        {
            if (ByteSize > (64ULL * 1024ULL * 1024ULL))
            {
                return false;
            }

            OutBytes.clear();
            if (0 == ByteSize)
            {
                return true;
            }

            if (0 == Dnode.DataBlockSize)
            {
                return false;
            }

            OutBytes.reserve(static_cast<std::size_t>(ByteSize));
            std::uint64_t BlockId = 0;
            while (OutBytes.size() < ByteSize)
            {
                std::vector<std::uint8_t> Block;
                if (!this->ReadDnodeDataBlock(
                    Dnode,
                    BlockId,
                    CacheableMetadata,
                    Block))
                {
                    return false;
                }

                std::size_t Need = static_cast<std::size_t>(
                    ByteSize - OutBytes.size());
                std::size_t CopyBytes = (std::min)(Need, Block.size());
                OutBytes.insert(
                    OutBytes.end(),
                    Block.begin(),
                    Block.begin() + CopyBytes);
                ++BlockId;
            }

            return true;
        }

        bool EnumerateZapObject(
            ParsedDnode const& ZapDnode,
            std::vector<ZapAttribute>& OutAttributes)
        {
            OutAttributes.clear();
            std::uint32_t BlockSize = ZapDnode.DataBlockSize;
            if (BlockSize < ZFS_SECTOR_SIZE ||
                BlockSize > ZFS_MAXIMUM_BLOCK_SIZE)
            {
                return false;
            }

            std::vector<std::uint8_t> Block0;
            if (!this->ReadDnodeDataBlock(ZapDnode, 0, true, Block0))
            {
                return false;
            }

            std::uint64_t ZapBlockType = this->ReadUInt64(Block0.data());

            if (ZFS_ZAP_BLOCK_TYPE_MICRO == ZapBlockType)
            {
                for (std::size_t Offset = sizeof(ZFS_MICRO_ZAP_HEADER);
                    Offset + sizeof(ZFS_MICRO_ZAP_ENTRY) <= Block0.size();
                    Offset += sizeof(ZFS_MICRO_ZAP_ENTRY))
                {
                    ZFS_MICRO_ZAP_ENTRY RawEntry = {};
                    std::memcpy(
                        &RawEntry,
                        Block0.data() + Offset,
                        sizeof(RawEntry));
                    if ('\0' == RawEntry.Name[0])
                    {
                        continue;
                    }

                    const void* NullPos = std::memchr(
                        RawEntry.Name,
                        '\0',
                        sizeof(RawEntry.Name));
                    if (!NullPos)
                    {
                        return false;
                    }

                    ZapAttribute Attr;
                    Attr.Name.assign(
                        RawEntry.Name,
                        static_cast<std::size_t>(
                            static_cast<const char*>(NullPos) - RawEntry.Name));
                    Attr.IntegerSize = 8;
                    Attr.Integers.push_back(this->ReadUInt64(&RawEntry.Value));
                    OutAttributes.push_back(std::move(Attr));
                }
                return true;
            }

            if (ZFS_ZAP_BLOCK_TYPE_HEADER != ZapBlockType ||
                Block0.size() < sizeof(ZFS_FAT_ZAP_HEADER))
            {
                return false;
            }

            ZFS_FAT_ZAP_HEADER FatHeader = {};
            std::memcpy(&FatHeader, Block0.data(), sizeof(FatHeader));
            if (ZFS_FAT_ZAP_MAGIC != this->ReadUInt64(&FatHeader.Magic))
            {
                return false;
            }

            std::uint64_t PtrTableBlock = this->ReadUInt64(
                &FatHeader.PointerTable.Block);
            std::uint64_t PtrTableNumBlocks = this->ReadUInt64(
                &FatHeader.PointerTable.NumBlocks);

            std::vector<std::uint64_t> CandidateLeafBlocks;
            if (0 == PtrTableBlock)
            {
                std::size_t TableOffset = Block0.size() / 2U;
                for (std::size_t Pos = TableOffset;
                    Pos + sizeof(MO_UINT64) <= Block0.size();
                    Pos += sizeof(MO_UINT64))
                {
                    std::uint64_t LeafBlk =
                        this->ReadUInt64(Block0.data() + Pos);
                    if (0 != LeafBlk)
                    {
                        CandidateLeafBlocks.push_back(LeafBlk);
                    }
                }
            }
            else
            {
                if (PtrTableNumBlocks > 4096U)
                {
                    return false;
                }
                for (std::uint64_t b = 0; b < PtrTableNumBlocks; ++b)
                {
                    std::vector<std::uint8_t> TableBlock;
                    if (!this->ReadDnodeDataBlock(
                        ZapDnode,
                        PtrTableBlock + b,
                        true,
                        TableBlock))
                    {
                        return false;
                    }
                    for (std::size_t Pos = 0;
                        Pos + sizeof(MO_UINT64) <= TableBlock.size();
                        Pos += sizeof(MO_UINT64))
                    {
                        std::uint64_t LeafBlk = this->ReadUInt64(
                            TableBlock.data() + Pos);
                        if (0 != LeafBlk)
                        {
                            CandidateLeafBlocks.push_back(LeafBlk);
                        }
                    }
                }
            }

            std::unordered_set<std::uint64_t> VisitedLeaves;
            for (std::uint64_t StartLeaf : CandidateLeafBlocks)
            {
                std::uint64_t CurrentLeaf = StartLeaf;
                while (0 != CurrentLeaf &&
                    VisitedLeaves.insert(CurrentLeaf).second)
                {
                    if (VisitedLeaves.size() > 65536U)
                    {
                        return false;
                    }

                    std::vector<std::uint8_t> LeafBytes;
                    if (!this->ReadDnodeDataBlock(
                        ZapDnode,
                        CurrentLeaf,
                        true,
                        LeafBytes))
                    {
                        return false;
                    }

                    std::size_t HashTableBytes = LeafBytes.size() / 16U;
                    if (LeafBytes.size() <
                        sizeof(ZFS_ZAP_LEAF_HEADER) + HashTableBytes)
                    {
                        return false;
                    }

                    ZFS_ZAP_LEAF_HEADER LeafHeader = {};
                    std::memcpy(
                        &LeafHeader,
                        LeafBytes.data(),
                        sizeof(LeafHeader));
                    if (ZFS_ZAP_BLOCK_TYPE_LEAF != this->ReadUInt64(
                            &LeafHeader.BlockType) ||
                        ZFS_ZAP_LEAF_MAGIC != this->ReadUInt32(
                            &LeafHeader.Magic))
                    {
                        return false;
                    }

                    std::size_t ChunksOffset =
                        sizeof(ZFS_ZAP_LEAF_HEADER) + HashTableBytes;
                    std::size_t NumChunks =
                        (LeafBytes.size() - ChunksOffset) /
                        ZFS_ZAP_LEAF_CHUNK_SIZE;
                    const std::uint8_t* ChunksBase =
                        LeafBytes.data() + ChunksOffset;
                    std::size_t HashEntries =
                        HashTableBytes / sizeof(MO_UINT16);

                    std::unordered_set<std::uint16_t> VisitedEntryChunks;
                    for (std::size_t h = 0; h < HashEntries; ++h)
                    {
                        std::uint16_t EntryIdx = this->ReadUInt16(
                            LeafBytes.data() + sizeof(ZFS_ZAP_LEAF_HEADER) +
                                (h * sizeof(MO_UINT16)));
                        while (ZFS_ZAP_LEAF_CHAIN_END != EntryIdx)
                        {
                            if (EntryIdx >= NumChunks ||
                                !VisitedEntryChunks.insert(EntryIdx).second)
                            {
                                return false;
                            }

                            ZFS_ZAP_LEAF_ENTRY Entry = {};
                            std::memcpy(
                                &Entry,
                                ChunksBase +
                                    (EntryIdx * ZFS_ZAP_LEAF_CHUNK_SIZE),
                                sizeof(Entry));
                            if (ZFS_ZAP_LEAF_CHUNK_ENTRY != Entry.Type)
                            {
                                return false;
                            }

                            std::uint16_t NameChunk =
                                this->ReadUInt16(&Entry.NameChunk);
                            std::uint16_t NameLen =
                                this->ReadUInt16(&Entry.NameLength);
                            std::uint16_t ValueChunk =
                                this->ReadUInt16(&Entry.ValueChunk);
                            std::uint16_t ValueCount =
                                this->ReadUInt16(&Entry.ValueLength);
                            if (0 == NameLen ||
                                NameLen > ZFS_ZAP_MAX_NAME_LENGTH ||
                                (1 != Entry.IntegerSize &&
                                 2 != Entry.IntegerSize &&
                                 4 != Entry.IntegerSize &&
                                 8 != Entry.IntegerSize))
                            {
                                return false;
                            }

                            std::vector<std::uint8_t> NameBytes;
                            std::size_t ValueByteLength =
                                static_cast<std::size_t>(ValueCount) *
                                Entry.IntegerSize;
                            std::vector<std::uint8_t> ValueBytes;
                            if (!this->ReadFatZapArrayChain(
                                ChunksBase,
                                NumChunks,
                                NameChunk,
                                NameLen,
                                NameBytes) ||
                                !this->ReadFatZapArrayChain(
                                    ChunksBase,
                                    NumChunks,
                                    ValueChunk,
                                    ValueByteLength,
                                    ValueBytes))
                            {
                                return false;
                            }

                            while (!NameBytes.empty() && 0 == NameBytes.back())
                            {
                                NameBytes.pop_back();
                            }

                            ZapAttribute Attr;
                            Attr.Name.assign(
                                reinterpret_cast<const char*>(NameBytes.data()),
                                NameBytes.size());
                            Attr.IntegerSize = Entry.IntegerSize;
                            if (1 == Entry.IntegerSize)
                            {
                                Attr.RawBytes.assign(
                                    reinterpret_cast<const char*>(
                                        ValueBytes.data()),
                                    ValueBytes.size());
                                for (std::uint8_t Byte : ValueBytes)
                                {
                                    Attr.Integers.push_back(Byte);
                                }
                            }
                            else if (2 == Entry.IntegerSize)
                            {
                                for (std::size_t v = 0;
                                    v + 2 <= ValueBytes.size();
                                    v += 2)
                                {
                                    Attr.Integers.push_back(
                                        ::MoMileFixedIntegerReadBigEndian16(
                                            ValueBytes.data() + v));
                                }
                            }
                            else if (4 == Entry.IntegerSize)
                            {
                                for (std::size_t v = 0;
                                    v + 4 <= ValueBytes.size();
                                    v += 4)
                                {
                                    Attr.Integers.push_back(
                                        ::MoMileFixedIntegerReadBigEndian32(
                                            ValueBytes.data() + v));
                                }
                            }
                            else
                            {
                                for (std::size_t v = 0;
                                    v + 8 <= ValueBytes.size();
                                    v += 8)
                                {
                                    Attr.Integers.push_back(
                                        ::MoMileFixedIntegerReadBigEndian64(
                                            ValueBytes.data() + v));
                                }
                            }

                            OutAttributes.push_back(std::move(Attr));
                            EntryIdx = this->ReadUInt16(
                                &Entry.NextEntryChunk);
                        }
                    }

                    CurrentLeaf = this->ReadUInt64(&LeafHeader.NextLeafBlock);
                }
            }

            return true;
        }

        bool ReadObjectSetFromBlockPointer(
            ParsedBlockPointer const& Bp,
            PMO_UINT64 OutObjectSetType,
            ParsedDnode& OutMetaDnode)
        {
            if (::IsHoleBlockPointer(Bp))
            {
                return false;
            }

            std::vector<std::uint8_t> ObjsetBytes;
            if (!this->ReadBlockFromPointer(Bp, true, ObjsetBytes) ||
                ObjsetBytes.size() < sizeof(ZFS_OBJSET_PHYS))
            {
                return false;
            }

            ZFS_OBJSET_PHYS RawObjset = {};
            std::memcpy(&RawObjset, ObjsetBytes.data(), sizeof(RawObjset));

            *OutObjectSetType = this->ReadUInt64(&RawObjset.ObjectSetType);
            this->DecodeDnode(&RawObjset.MetaDnode, OutMetaDnode);
            return ZFS_DMU_OT_DNODE == OutMetaDnode.Raw.Type;
        }

        void EnsureDirectoryItemChain(
            std::string const& RelativePath)
        {
            if (RelativePath.empty())
            {
                return;
            }

            std::size_t Pos = 0;
            while (Pos < RelativePath.size())
            {
                std::size_t NextSep = RelativePath.find('\\', Pos);
                std::string Prefix = (std::string::npos == NextSep)
                    ? RelativePath
                    : RelativePath.substr(0, NextSep);

                if (this->m_DirectoryPaths.insert(Prefix).second &&
                    this->m_Items.size() < g_MaximumItems)
                {
                    ZfsArchiveItem DirItem;
                    DirItem.Path = Prefix;
                    DirItem.IsDirectory = true;
                    DirItem.Mode = ZFS_MODE_DIRECTORY | 0755U;
                    this->m_Items.push_back(std::move(DirItem));
                }

                if (std::string::npos == NextSep)
                {
                    break;
                }
                Pos = NextSep + 1U;
            }
        }

        bool ReadSaTables(
            ParsedDnode const& MetaDnode,
            std::uint64_t SaObject,
            SaTables& Tables)
        {
            ParsedDnode Dnode;
            std::vector<ZapAttribute> Entries;
            auto ReadZap = [&](std::uint64_t Id)
            {
                return this->ReadObjectDnode(MetaDnode, Id, Dnode) &&
                    this->EnumerateZapObject(Dnode, Entries);
            };

            MO_UINT64 Registry = 0;
            MO_UINT64 Layouts = 0;
            if (!ReadZap(SaObject) ||
                !::FindZapUInt64(Entries, "REGISTRY", &Registry) ||
                !::FindZapUInt64(Entries, "LAYOUTS", &Layouts) ||
                !ReadZap(Registry))
            {
                return false;
            }

            for (ZapAttribute& Entry : Entries)
            {
                if (8 != Entry.IntegerSize || 1 != Entry.Integers.size())
                {
                    return false;
                }
                // Bits 0..15 identify the attribute. Bits 24..39 give its
                // fixed byte length, or zero for a length stored in the SA.
                std::uint64_t Value = Entry.Integers[0];
                SaTables::Attribute Attr =
                {
                    std::move(Entry.Name),
                    static_cast<std::uint16_t>(Value >> 24),
                };
                if (!Tables.Registry.emplace(
                    Value & 0xFFFFU,
                    std::move(Attr)).second)
                {
                    return false;
                }
            }
            if (!ReadZap(Layouts))
            {
                return false;
            }
            for (ZapAttribute& Entry : Entries)
            {
                if (2 != Entry.IntegerSize || !Tables.Layouts.emplace(
                    std::move(Entry.Name), std::move(Entry.Integers)).second)
                {
                    return false;
                }
            }
            return true;
        }

        bool TraverseZplDirectory(
            ParsedDnode const& FsMetaDnode,
            SaTables const& Tables,
            std::uint64_t DirectoryObjectId,
            std::string const& CurrentPrefix,
            std::uint32_t Depth,
            std::unordered_set<std::uint64_t>& VisitedDirectories)
        {
            if (Depth > g_MaximumDirectoryDepth)
            {
                return false;
            }

            ParsedDnode DirDnode;
            if (!this->ReadObjectDnode(
                FsMetaDnode,
                DirectoryObjectId,
                DirDnode))
            {
                return false;
            }

            std::vector<ZapAttribute> Entries;
            if (!this->EnumerateZapObject(DirDnode, Entries))
            {
                return false;
            }

            std::sort(
                Entries.begin(),
                Entries.end(),
                [](ZapAttribute const& Left, ZapAttribute const& Right)
                {
                    return Left.Name < Right.Name;
                });

            for (ZapAttribute const& Entry : Entries)
            {
                if (!::IsValidUtf8Component(Entry.Name) ||
                    Entry.Integers.empty())
                {
                    continue;
                }

                std::uint64_t ChildObjId =
                    Entry.Integers[0] & ZFS_DIRECTORY_ENTRY_OBJECT_MASK;
                if (0 == ChildObjId)
                {
                    continue;
                }

                ParsedDnode ChildDnode;
                if (!this->ReadObjectDnode(FsMetaDnode, ChildObjId, ChildDnode))
                {
                    continue;
                }

                ZFS_ZNODE_PHYS RawZnode = {};
                const std::uint8_t* InlineData = nullptr;
                std::size_t InlineSize = 0;
                if (!this->ReadZnode(
                    ChildDnode,
                    Tables,
                    RawZnode,
                    InlineData,
                    InlineSize))
                {
                    continue;
                }

                std::uint64_t Mode64 = this->ReadUInt64(&RawZnode.Mode);
                std::uint32_t FileType =
                    static_cast<std::uint32_t>(Mode64) & ZFS_MODE_TYPE_MASK;
                std::uint64_t FileSize = this->ReadUInt64(&RawZnode.Size);

                std::string ChildPath = CurrentPrefix.empty()
                    ? Entry.Name
                    : (CurrentPrefix + "\\" + Entry.Name);

                ZfsArchiveItem Item;
                Item.Path = ChildPath;
                Item.Inode = ChildObjId;
                Item.Links = this->ReadUInt64(&RawZnode.Links);
                Item.Mode = static_cast<std::uint32_t>(Mode64);
                Item.UserId = static_cast<std::uint32_t>(
                    this->ReadUInt64(&RawZnode.UserId));
                Item.GroupId = static_cast<std::uint32_t>(
                    this->ReadUInt64(&RawZnode.GroupId));

                Item.HasAccessTime = ::TryConvertUnixTimeToFileTime(
                    this->ReadUInt64(&RawZnode.AccessTime[0]),
                    this->ReadUInt64(&RawZnode.AccessTime[1]),
                    &Item.AccessTime);
                Item.HasModifiedTime = ::TryConvertUnixTimeToFileTime(
                    this->ReadUInt64(&RawZnode.ModifiedTime[0]),
                    this->ReadUInt64(&RawZnode.ModifiedTime[1]),
                    &Item.ModifiedTime);
                Item.HasChangeTime = ::TryConvertUnixTimeToFileTime(
                    this->ReadUInt64(&RawZnode.ChangeTime[0]),
                    this->ReadUInt64(&RawZnode.ChangeTime[1]),
                    &Item.ChangeTime);
                Item.HasCreationTime = ::TryConvertUnixTimeToFileTime(
                    this->ReadUInt64(&RawZnode.CreationTime[0]),
                    this->ReadUInt64(&RawZnode.CreationTime[1]),
                    &Item.CreationTime);

                // With bit 0 set in the dnode flags byte, usage is already
                // measured in bytes rather than 512-byte sectors.
                MO_UINT64 PackBytes = 0;
                if (::MoMileFixedIntegerCheckedMultiplication64(
                    &PackBytes,
                    MO_FALSE,
                    this->ReadUInt64(&ChildDnode.Raw.AllocatedSectors),
                    (ChildDnode.Raw.Padding1[0] & 1U) ? 1U : ZFS_SECTOR_SIZE))
                {
                    Item.PackSize = PackBytes;
                }

                if (ZFS_MODE_DIRECTORY == FileType)
                {
                    if (!VisitedDirectories.insert(ChildObjId).second)
                    {
                        continue;
                    }

                    Item.IsDirectory = true;
                    Item.Size = 0;
                    Item.PackSize = 0;

                    if (this->m_DirectoryPaths.insert(ChildPath).second)
                    {
                        if (this->m_Items.size() >= g_MaximumItems)
                        {
                            return false;
                        }
                        this->m_Items.push_back(std::move(Item));
                    }

                    if (!this->TraverseZplDirectory(
                        FsMetaDnode,
                        Tables,
                        ChildObjId,
                        ChildPath,
                        Depth + 1U,
                        VisitedDirectories))
                    {
                        return false;
                    }
                }
                else if (ZFS_MODE_SYMBOLIC_LINK == FileType)
                {
                    if (FileSize > 65536U)
                    {
                        continue;
                    }

                    Item.IsSymbolicLink = true;
                    Item.Size = FileSize;

                    ZFS_BLOCK_POINTER FirstRawBp = {};
                    std::memcpy(
                        &FirstRawBp,
                        ChildDnode.Raw.Payload,
                        sizeof(FirstRawBp));
                    ParsedBlockPointer FirstBp =
                        this->DecodeBlockPointer(FirstRawBp);

                    if (!::IsHoleBlockPointer(FirstBp))
                    {
                        std::vector<std::uint8_t> LinkBytes;
                        if (this->ReadObjectBytes(
                            ChildDnode,
                            FileSize,
                            true,
                            LinkBytes))
                        {
                            Item.SymbolicLinkTarget.assign(
                                reinterpret_cast<const char*>(LinkBytes.data()),
                                LinkBytes.size());
                        }
                        Item.HasDataDnode = true;
                        Item.DataDnode = ChildDnode;
                    }
                    else if (InlineData && FileSize <= InlineSize)
                    {
                        Item.SymbolicLinkTarget.assign(
                            reinterpret_cast<const char*>(InlineData),
                            static_cast<std::size_t>(FileSize));
                    }

                    if (this->m_Items.size() >= g_MaximumItems)
                    {
                        return false;
                    }
                    this->m_Items.push_back(std::move(Item));
                }
                else if (ZFS_MODE_REGULAR_FILE == FileType)
                {
                    Item.Size = FileSize;
                    Item.HasDataDnode = true;
                    Item.DataDnode = ChildDnode;

                    if (this->m_Items.size() >= g_MaximumItems)
                    {
                        return false;
                    }
                    this->m_Items.push_back(std::move(Item));
                }
            }

            return true;
        }

        bool TraverseZfsObjectSet(
            ParsedBlockPointer const& DatasetBp,
            std::string const& MountPrefix)
        {
            if (::IsHoleBlockPointer(DatasetBp))
            {
                return true;
            }

            MO_UINT64 ObjsetType = 0;
            ParsedDnode ObjsetMetaDnode;
            if (!this->ReadObjectSetFromBlockPointer(
                DatasetBp,
                &ObjsetType,
                ObjsetMetaDnode))
            {
                return false;
            }

            if (ZFS_DMU_OST_ZFS == ObjsetType)
            {
                this->EnsureDirectoryItemChain(MountPrefix);

                ParsedDnode MasterNode;
                std::vector<ZapAttribute> MasterAttrs;
                MO_UINT64 RootDirObj = 0;
                if (!this->ReadObjectDnode(
                    ObjsetMetaDnode,
                    ZFS_ZPL_MASTER_NODE_OBJECT_ID,
                    MasterNode) ||
                    !this->EnumerateZapObject(MasterNode, MasterAttrs) ||
                    !::FindZapUInt64(
                        MasterAttrs,
                        ZFS_ZPL_ROOT_KEY,
                        &RootDirObj) ||
                    0 == RootDirObj)
                {
                    return false;
                }

                SaTables Tables;
                MO_UINT64 SaObject = 0;
                if (::FindZapUInt64(
                    MasterAttrs, ZFS_ZPL_SA_ATTRS_KEY, &SaObject) &&
                    0 != SaObject &&
                    !this->ReadSaTables(ObjsetMetaDnode, SaObject, Tables))
                {
                    return false;
                }

                std::unordered_set<std::uint64_t> VisitedDirs;
                VisitedDirs.insert(RootDirObj);
                return this->TraverseZplDirectory(
                    ObjsetMetaDnode,
                    Tables,
                    RootDirObj,
                    MountPrefix,
                    0,
                    VisitedDirs);
            }

            if (ZFS_DMU_OST_ZVOL == ObjsetType && !MountPrefix.empty())
            {
                std::size_t LastSlash = MountPrefix.rfind('\\');
                if (std::string::npos != LastSlash)
                {
                    this->EnsureDirectoryItemChain(
                        MountPrefix.substr(0, LastSlash));
                }

                ParsedDnode VolDataDnode;
                ParsedDnode VolPropsDnode;
                std::vector<ZapAttribute> VolProps;
                MO_UINT64 VolSize = 0;
                if (!this->ReadObjectDnode(
                    ObjsetMetaDnode,
                    ZFS_ZVOL_DATA_OBJECT_ID,
                    VolDataDnode) ||
                    !this->ReadObjectDnode(
                        ObjsetMetaDnode,
                        ZFS_ZVOL_PROPERTIES_OBJECT_ID,
                        VolPropsDnode) ||
                    !this->EnumerateZapObject(VolPropsDnode, VolProps) ||
                    !::FindZapUInt64(VolProps, ZFS_ZVOL_SIZE_KEY, &VolSize))
                {
                    return false;
                }

                ZfsArchiveItem VolItem;
                VolItem.Path = MountPrefix;
                VolItem.IsDirectory = false;
                VolItem.HasDataDnode = true;
                VolItem.DataDnode = VolDataDnode;
                VolItem.Size = VolSize;
                VolItem.Inode = ZFS_ZVOL_DATA_OBJECT_ID;
                VolItem.Mode = ZFS_MODE_REGULAR_FILE | 0644U;
                this->m_IsCurrentBlockBigEndian = VolDataDnode.IsBigEndian;
                MO_UINT64 PackBytes = 0;
                if (::MoMileFixedIntegerCheckedMultiplication64(
                    &PackBytes,
                    MO_FALSE,
                    this->ReadUInt64(&VolDataDnode.Raw.AllocatedSectors),
                    ZFS_SECTOR_SIZE))
                {
                    VolItem.PackSize = PackBytes;
                }

                if (this->m_Items.size() >= g_MaximumItems)
                {
                    return false;
                }
                this->m_Items.push_back(std::move(VolItem));
            }

            return true;
        }

        bool TraverseDslDirectory(
            ParsedDnode const& MosMetaDnode,
            std::uint64_t DslDirObjectId,
            std::string const& DatasetPrefix,
            std::uint32_t Depth,
            std::unordered_set<std::uint64_t>& VisitedDslDirs)
        {
            if (Depth > g_MaximumDatasetDepth ||
                !VisitedDslDirs.insert(DslDirObjectId).second)
            {
                return false;
            }

            ParsedDnode DslDirDnode;
            if (!this->ReadObjectDnode(
                MosMetaDnode,
                DslDirObjectId,
                DslDirDnode))
            {
                return false;
            }

            const std::uint8_t* DirBonus =
                ::GetDnodeBonusPointer(DslDirDnode);
            if (!DirBonus || DslDirDnode.BonusLength < sizeof(ZFS_DSL_DIR_PHYS))
            {
                return false;
            }

            ZFS_DSL_DIR_PHYS RawDir = {};
            std::memcpy(&RawDir, DirBonus, sizeof(RawDir));

            if (0 == Depth)
            {
                std::uint64_t UsedBytes = this->ReadUInt64(&RawDir.UsedBytes);
                if (this->m_AllocatableSize >= UsedBytes)
                {
                    this->m_FreeSpace = this->m_AllocatableSize - UsedBytes;
                    this->m_HasFreeSpace = true;
                }
            }

            std::uint64_t HeadDatasetId =
                this->ReadUInt64(&RawDir.HeadDatasetObject);
            std::uint64_t ChildMapId =
                this->ReadUInt64(&RawDir.ChildDirectoryZapObject);
            if (0 != HeadDatasetId)
            {
                ParsedDnode DatasetDnode;
                if (!this->ReadObjectDnode(
                    MosMetaDnode,
                    HeadDatasetId,
                    DatasetDnode))
                {
                    return false;
                }

                const std::uint8_t* DsBonus =
                    ::GetDnodeBonusPointer(DatasetDnode);
                if (!DsBonus ||
                    DatasetDnode.BonusLength < sizeof(ZFS_DSL_DATASET_PHYS))
                {
                    return false;
                }

                ZFS_DSL_DATASET_PHYS RawDs = {};
                std::memcpy(&RawDs, DsBonus, sizeof(RawDs));
                std::uint64_t SnapMapId =
                    this->ReadUInt64(&RawDs.SnapshotNamesZapObject);
                ParsedBlockPointer ActiveBp =
                    this->DecodeBlockPointer(RawDs.BlockPointer);
                if (!this->TraverseZfsObjectSet(ActiveBp, DatasetPrefix))
                {
                    return false;
                }

                if (0 != SnapMapId)
                {
                    ParsedDnode SnapZapDnode;
                    std::vector<ZapAttribute> SnapEntries;
                    if (this->ReadObjectDnode(
                        MosMetaDnode,
                        SnapMapId,
                        SnapZapDnode) &&
                        this->EnumerateZapObject(SnapZapDnode, SnapEntries))
                    {
                        std::sort(
                            SnapEntries.begin(),
                            SnapEntries.end(),
                            [](ZapAttribute const& L, ZapAttribute const& R)
                            {
                                return L.Name < R.Name;
                            });

                        for (ZapAttribute const& Snap : SnapEntries)
                        {
                            if (!::IsValidUtf8Component(Snap.Name) ||
                                Snap.Integers.empty() ||
                                0 == Snap.Integers[0])
                            {
                                continue;
                            }

                            ParsedDnode SnapDsDnode;
                            if (!this->ReadObjectDnode(
                                MosMetaDnode,
                                Snap.Integers[0],
                                SnapDsDnode))
                            {
                                continue;
                            }

                            const std::uint8_t* SnapBonus =
                                ::GetDnodeBonusPointer(SnapDsDnode);
                            if (!SnapBonus ||
                                SnapDsDnode.BonusLength <
                                    sizeof(ZFS_DSL_DATASET_PHYS))
                            {
                                continue;
                            }

                            ZFS_DSL_DATASET_PHYS RawSnapDs = {};
                            std::memcpy(
                                &RawSnapDs,
                                SnapBonus,
                                sizeof(RawSnapDs));
                            auto SnapBp = this->DecodeBlockPointer(
                                RawSnapDs.BlockPointer);

                            std::string SnapPrefix = DatasetPrefix.empty()
                                ? (".zfs\\snapshot\\" + Snap.Name)
                                : (DatasetPrefix + "\\.zfs\\snapshot\\" +
                                    Snap.Name);
                            this->TraverseZfsObjectSet(SnapBp, SnapPrefix);
                        }
                    }
                }
            }

            if (0 != ChildMapId)
            {
                ParsedDnode ChildZapDnode;
                std::vector<ZapAttribute> ChildDirs;
                if (!this->ReadObjectDnode(
                    MosMetaDnode,
                    ChildMapId,
                    ChildZapDnode) ||
                    !this->EnumerateZapObject(ChildZapDnode, ChildDirs))
                {
                    return false;
                }

                std::sort(
                    ChildDirs.begin(),
                    ChildDirs.end(),
                    [](ZapAttribute const& L, ZapAttribute const& R)
                    {
                        return L.Name < R.Name;
                    });

                for (ZapAttribute const& Child : ChildDirs)
                {
                    if (Child.Name.empty() ||
                        '$' == Child.Name[0] ||
                        !::IsValidUtf8Component(Child.Name) ||
                        Child.Integers.empty() ||
                        0 == Child.Integers[0])
                    {
                        continue;
                    }

                    std::string ChildPrefix = DatasetPrefix.empty()
                        ? Child.Name
                        : (DatasetPrefix + "\\" + Child.Name);
                    if (!this->TraverseDslDirectory(
                        MosMetaDnode,
                        Child.Integers[0],
                        ChildPrefix,
                        Depth + 1U,
                        VisitedDslDirs))
                    {
                        return false;
                    }
                }
            }

            return true;
        }

        bool FindActiveUberblock(
            _In_ std::uint64_t BundleSize,
            LabelConfigInfo& OutLabelConfig,
            ZFS_UBERBLOCK& OutUberblock)
        {
            if (BundleSize < ZFS_VDEV_DATA_OFFSET + ZFS_SECTOR_SIZE)
            {
                return false;
            }

            std::uint64_t AlignedSize = BundleSize &
                ~static_cast<std::uint64_t>(ZFS_VDEV_LABEL_SIZE - 1U);
            std::uint64_t LabelOffsets[ZFS_VDEV_LABEL_COUNT] =
            {
                0ULL,
                ZFS_VDEV_LABEL_SIZE,
                0ULL,
                0ULL,
            };
            std::size_t LabelCount = 2;
            if (AlignedSize >= ZFS_VDEV_DATA_OFFSET + ZFS_VDEV_END_LABELS_SIZE)
            {
                LabelOffsets[2] = AlignedSize - ZFS_VDEV_END_LABELS_SIZE;
                LabelOffsets[3] = AlignedSize - ZFS_VDEV_LABEL_SIZE;
                LabelCount = 4;
            }

            bool FoundAnyUberblock = false;
            std::uint64_t BestTxg = 0;
            std::uint64_t BestTimestamp = 0;
            bool BestIsBigEndian = false;

            std::vector<std::uint8_t> NvlistBytes(ZFS_VDEV_LABEL_NVLIST_SIZE);
            std::vector<std::uint8_t> UbRingBytes(
                ZFS_VDEV_LABEL_UBERBLOCK_ARRAY_SIZE);

            for (std::size_t l = 0; l < LabelCount; ++l)
            {
                std::uint64_t LabelBase = LabelOffsets[l];
                std::uint64_t NvOffset =
                    LabelBase +
                    ZFS_VDEV_LABEL_BLANK_SIZE +
                    ZFS_VDEV_LABEL_BOOT_HEADER_SIZE;
                std::uint64_t UbArrayOffset =
                    NvOffset + ZFS_VDEV_LABEL_NVLIST_SIZE;

                LabelConfigInfo CurrentConfig;
                if (S_OK == this->ReadFileStream(
                    NvOffset,
                    NvlistBytes.data(),
                    NvlistBytes.size()))
                {
                    ::ParsePackedNvlistBuffer(
                        NvlistBytes.data(),
                        NvlistBytes.size() - sizeof(ZFS_ZIO_BLOCK_TAIL),
                        CurrentConfig);
                }

                if (CurrentConfig.Valid &&
                    (ZFS_POOL_STATE_DESTROYED == CurrentConfig.PoolState ||
                     "raidz" == CurrentConfig.TopVdevType))
                {
                    continue;
                }

                if (S_OK != this->ReadFileStream(
                    UbArrayOffset,
                    UbRingBytes.data(),
                    UbRingBytes.size()))
                {
                    continue;
                }

                std::uint32_t CandidateShifts[4] = { 10U, 11U, 12U, 13U };
                std::size_t ShiftCount = 4;
                if (CurrentConfig.Valid && CurrentConfig.Ashift >= 9U &&
                    CurrentConfig.Ashift <= 13U)
                {
                    CandidateShifts[0] = (std::max)(
                        static_cast<std::uint32_t>(ZFS_UBERBLOCK_MINIMUM_SHIFT),
                        static_cast<std::uint32_t>(CurrentConfig.Ashift));
                    ShiftCount = 1;
                }

                for (std::size_t s = 0; s < ShiftCount; ++s)
                {
                    std::size_t SlotSize = static_cast<std::size_t>(1U)
                        << CandidateShifts[s];
                    for (std::size_t Off = 0;
                        Off + SlotSize <= UbRingBytes.size();
                        Off += SlotSize)
                    {
                        const std::uint8_t* SlotPtr = UbRingBytes.data() + Off;
                        std::uint64_t Magic =
                            ::MoMileFixedIntegerReadLittleEndian64(SlotPtr);
                        if (ZFS_UBERBLOCK_MAGIC != Magic &&
                            ZFS_UBERBLOCK_MAGIC_SWAPPED != Magic)
                        {
                            continue;
                        }

                        this->m_IsCurrentBlockBigEndian =
                            ZFS_UBERBLOCK_MAGIC_SWAPPED == Magic;
                        ZFS_UBERBLOCK RawUb = {};
                        std::memcpy(&RawUb, SlotPtr, sizeof(RawUb));
                        std::uint64_t UbVersion =
                            this->ReadUInt64(&RawUb.Version);
                        std::uint64_t UbTxg =
                            this->ReadUInt64(&RawUb.TransactionGroup);
                        std::uint64_t UbTime =
                            this->ReadUInt64(&RawUb.Timestamp);

                        if (0 == UbVersion || 0 == UbTxg)
                        {
                            continue;
                        }
                        if (CurrentConfig.Valid &&
                            UbTxg < CurrentConfig.LabelTransactionGroup)
                        {
                            continue;
                        }

                        if (!this->VerifySelfChecksummingSha256Block(
                            SlotPtr,
                            SlotSize,
                            UbArrayOffset + Off,
                            UbArrayOffset + Off))
                        {
                            continue;
                        }

                        if (!FoundAnyUberblock ||
                            UbTxg > BestTxg ||
                            (UbTxg == BestTxg && UbTime > BestTimestamp))
                        {
                            FoundAnyUberblock = true;
                            BestTxg = UbTxg;
                            BestTimestamp = UbTime;
                            BestIsBigEndian = this->m_IsCurrentBlockBigEndian;
                            OutUberblock = RawUb;
                            if (CurrentConfig.Valid)
                            {
                                OutLabelConfig = CurrentConfig;
                            }
                        }
                    }
                }
            }

            this->m_IsCurrentBlockBigEndian = BestIsBigEndian;
            return FoundAnyUberblock;
        }

        HRESULT ExtractItemData(
            ZfsArchiveItem const& Item,
            ISequentialOutStream* OutputStream,
            PINT32 OutOperationResult)
        {
            *OutOperationResult = SevenZipExtractOperationResultSuccess;
            if (Item.IsDirectory || 0 == Item.Size)
            {
                return S_OK;
            }

            if (!Item.HasDataDnode)
            {
                if (Item.IsSymbolicLink &&
                    Item.SymbolicLinkTarget.size() == Item.Size)
                {
                    if (OutputStream)
                    {
                        HRESULT hr = ::WriteSequentialStream(
                            OutputStream,
                            Item.SymbolicLinkTarget.data(),
                            Item.SymbolicLinkTarget.size());
                        if (FAILED(hr))
                        {
                            return hr;
                        }
                    }
                    return S_OK;
                }

                *OutOperationResult = SevenZipExtractOperationResultDataError;
                return S_OK;
            }

            if (0 == Item.DataDnode.DataBlockSize)
            {
                *OutOperationResult = SevenZipExtractOperationResultDataError;
                return S_OK;
            }

            std::uint64_t Written = 0;
            std::uint64_t BlockId = 0;
            while (Written < Item.Size)
            {
                std::vector<std::uint8_t> BlockBytes;
                if (!this->ReadDnodeDataBlock(
                    Item.DataDnode,
                    BlockId,
                    false,
                    BlockBytes))
                {
                    *OutOperationResult =
                        SevenZipExtractOperationResultDataError;
                    return S_OK;
                }

                std::size_t ChunkSize = static_cast<std::size_t>(
                    (std::min)(
                        Item.Size - Written,
                        static_cast<std::uint64_t>(BlockBytes.size())));
                if (OutputStream && ChunkSize > 0)
                {
                    HRESULT hr = ::WriteSequentialStream(
                        OutputStream,
                        BlockBytes.data(),
                        ChunkSize);
                    if (FAILED(hr))
                    {
                        return hr;
                    }
                }

                Written += ChunkSize;
                ++BlockId;
            }

            return S_OK;
        }

    public:

        Zfs()
        {
        }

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
            UNREFERENCED_PARAMETER(OpenCallback);

            if (!Stream)
            {
                return E_INVALIDARG;
            }

            this->Close();

            UINT64 BundleSize = 0;
            HRESULT hr = Stream->Seek(0, STREAM_SEEK_END, &BundleSize);
            if (FAILED(hr))
            {
                return hr;
            }

            this->m_FileStream = Stream;
            this->m_FileStream->AddRef();

            LabelConfigInfo LabelConfig;
            ZFS_UBERBLOCK ActiveUb = {};
            if (!this->FindActiveUberblock(BundleSize, LabelConfig, ActiveUb))
            {
                this->Close();
                return S_FALSE;
            }

            this->m_PoolVersion = this->ReadUInt64(&ActiveUb.Version);
            this->m_HasModifiedTime = ::TryConvertUnixTimeToFileTime(
                this->ReadUInt64(&ActiveUb.Timestamp),
                0,
                &this->m_ModifiedTime);

            if (LabelConfig.Valid)
            {
                this->m_VolumeName = LabelConfig.PoolName;
                this->m_LocalTopVdevId =
                    static_cast<std::uint32_t>(LabelConfig.TopVdevId);
                this->m_AllocatableSize = LabelConfig.AllocatableSize;
            }

            this->m_PhysicalSize = BundleSize;
            if (this->m_AllocatableSize > 0)
            {
                MO_UINT64 ComputedPhysical = 0;
                if (::MoMileFixedIntegerCheckedAddition64(
                    &ComputedPhysical,
                    MO_FALSE,
                    this->m_AllocatableSize,
                    ZFS_VDEV_DATA_OFFSET + ZFS_VDEV_END_LABELS_SIZE) &&
                    ComputedPhysical <= BundleSize)
                {
                    this->m_PhysicalSize = ComputedPhysical;
                }
            }

            ParsedBlockPointer RootBp =
                this->DecodeBlockPointer(ActiveUb.RootBlockPointer);
            MO_UINT64 MosType = 0;
            ParsedDnode MosMetaDnode;
            if (!this->ReadObjectSetFromBlockPointer(
                RootBp,
                &MosType,
                MosMetaDnode) ||
                ZFS_DMU_OST_META != MosType)
            {
                this->Close();
                return S_FALSE;
            }

            ParsedDnode ObjDirDnode;
            std::vector<ZapAttribute> ObjDirAttrs;
            MO_UINT64 RootDslDirId = 0;
            if (!this->ReadObjectDnode(
                MosMetaDnode,
                ZFS_MOS_OBJECT_DIRECTORY_ID,
                ObjDirDnode) ||
                !this->EnumerateZapObject(ObjDirDnode, ObjDirAttrs) ||
                !::FindZapUInt64(
                    ObjDirAttrs,
                    ZFS_MOS_ROOT_DATASET_KEY,
                    &RootDslDirId) ||
                0 == RootDslDirId)
            {
                this->Close();
                return S_FALSE;
            }

            if (this->m_VolumeName.empty())
            {
                MO_UINT64 ConfigObjId = 0;
                ParsedDnode ConfigDnode;
                if (::FindZapUInt64(
                    ObjDirAttrs,
                    ZFS_MOS_CONFIG_KEY,
                    &ConfigObjId) &&
                    this->ReadObjectDnode(
                        MosMetaDnode,
                        ConfigObjId,
                        ConfigDnode))
                {
                    const std::uint8_t* ConfigBonus =
                        ::GetDnodeBonusPointer(ConfigDnode);
                    if (ConfigBonus &&
                        ConfigDnode.BonusLength >= sizeof(MO_UINT64))
                    {
                        std::uint64_t NvSize = this->ReadUInt64(ConfigBonus);
                        std::vector<std::uint8_t> NvBytes;
                        LabelConfigInfo MosConfig;
                        if (this->ReadObjectBytes(
                            ConfigDnode,
                            NvSize,
                            true,
                            NvBytes) &&
                            ::ParsePackedNvlistBuffer(
                                NvBytes.data(),
                                NvBytes.size(),
                                MosConfig))
                        {
                            this->m_VolumeName = MosConfig.PoolName;
                        }
                    }
                }
            }

            std::unordered_set<std::uint64_t> VisitedDslDirs;
            if (!this->TraverseDslDirectory(
                MosMetaDnode,
                RootDslDirId,
                std::string(),
                0,
                VisitedDslDirs))
            {
                this->Close();
                return S_FALSE;
            }

            this->m_IsInitialized = true;
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE Close()
        {
            this->m_IsInitialized = false;
            this->m_IsCurrentBlockBigEndian = false;
            this->m_PoolVersion = 0;
            this->m_PhysicalSize = 0;
            this->m_AllocatableSize = 0;
            this->m_FreeSpace = 0;
            this->m_HasFreeSpace = false;
            this->m_HasModifiedTime = false;
            this->m_ModifiedTime = {};
            this->m_VolumeName.clear();
            this->m_LocalTopVdevId = 0;
            this->m_Items.clear();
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
            if (!(Index < this->m_Items.size()))
            {
                return E_INVALIDARG;
            }

            ZfsArchiveItem const& Item = this->m_Items[Index];
            switch (PropId)
            {
            case SevenZipArchivePath:
            {
                std::wstring WidePath =
                    Mile::ToWideString(CP_UTF8, Item.Path);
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
                Value->boolVal =
                    Item.IsDirectory ? VARIANT_TRUE : VARIANT_FALSE;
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
            case SevenZipArchiveCreationTime:
            {
                if (Item.HasCreationTime)
                {
                    Value->filetime = Item.CreationTime;
                    Value->vt = VT_FILETIME;
                }
                break;
            }
            case SevenZipArchiveAccessTime:
            {
                if (Item.HasAccessTime)
                {
                    Value->filetime = Item.AccessTime;
                    Value->vt = VT_FILETIME;
                }
                break;
            }
            case SevenZipArchiveModifiedTime:
            {
                if (Item.HasModifiedTime)
                {
                    Value->filetime = Item.ModifiedTime;
                    Value->vt = VT_FILETIME;
                }
                break;
            }
            case SevenZipArchiveMetadataChangedTime:
            {
                if (Item.HasChangeTime)
                {
                    Value->filetime = Item.ChangeTime;
                    Value->vt = VT_FILETIME;
                }
                break;
            }
            case SevenZipArchivePosixAttributes:
            {
                if (0 != Item.Mode)
                {
                    Value->ulVal = Item.Mode;
                    Value->vt = VT_UI4;
                }
                break;
            }
            case SevenZipArchiveSymbolicLink:
            {
                if (Item.IsSymbolicLink && !Item.SymbolicLinkTarget.empty())
                {
                    std::wstring WideTarget = Mile::ToWideString(
                        CP_UTF8,
                        Item.SymbolicLinkTarget);
                    Value->bstrVal = ::SysAllocStringLen(
                        WideTarget.data(),
                        static_cast<UINT>(WideTarget.size()));
                    if (!Value->bstrVal)
                    {
                        return E_OUTOFMEMORY;
                    }
                    Value->vt = VT_BSTR;
                }
                break;
            }
            case SevenZipArchiveLinks:
            {
                if (0 != Item.Links)
                {
                    Value->uhVal.QuadPart = Item.Links;
                    Value->vt = VT_UI8;
                }
                break;
            }
            case SevenZipArchiveInode:
            {
                if (0 != Item.Inode)
                {
                    Value->uhVal.QuadPart = Item.Inode;
                    Value->vt = VT_UI8;
                }
                break;
            }
            case SevenZipArchiveUserId:
            {
                Value->ulVal = Item.UserId;
                Value->vt = VT_UI4;
                break;
            }
            case SevenZipArchiveGroupId:
            {
                Value->ulVal = Item.GroupId;
                Value->vt = VT_UI4;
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
            else if (0 != NumItems && !Indices)
            {
                return E_INVALIDARG;
            }

            UINT64 TotalSize = 0;
            for (UINT32 i = 0; i < NumItems; ++i)
            {
                UINT32 ActualIndex = AllFilesMode ? i : Indices[i];
                if (!(ActualIndex < this->m_Items.size()))
                {
                    return E_INVALIDARG;
                }
                ZfsArchiveItem const& Item = this->m_Items[ActualIndex];
                if (!Item.IsDirectory)
                {
                    MO_UINT64 UpdatedTotal = 0;
                    TotalSize = ::MoMileFixedIntegerCheckedAddition64(
                        &UpdatedTotal,
                        MO_FALSE,
                        TotalSize,
                        Item.Size)
                        ? UpdatedTotal
                        : MO_UINT64_MAX;
                }
            }

            HRESULT hr = ExtractCallback->SetTotal(TotalSize);
            if (FAILED(hr))
            {
                return hr;
            }

            const INT32 AskMode = TestMode
                ? SevenZipExtractAskModeTest
                : SevenZipExtractAskModeExtract;

            UINT64 Completed = 0;
            for (UINT32 i = 0; i < NumItems; ++i)
            {
                UINT32 ActualIndex = AllFilesMode ? i : Indices[i];
                ZfsArchiveItem const& Item = this->m_Items[ActualIndex];

                hr = ExtractCallback->SetCompleted(&Completed);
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
                    return hr;
                }

                if (!Item.IsDirectory && !OutputStream && !TestMode)
                {
                    MO_UINT64 UpdatedCompleted = 0;
                    Completed = ::MoMileFixedIntegerCheckedAddition64(
                        &UpdatedCompleted,
                        MO_FALSE,
                        Completed,
                        Item.Size)
                        ? UpdatedCompleted
                        : MO_UINT64_MAX;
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
                HRESULT ExtractHr = this->ExtractItemData(
                    Item,
                    OutputStream,
                    &OperationResult);
                if (OutputStream)
                {
                    OutputStream->Release();
                    OutputStream = nullptr;
                }
                if (FAILED(ExtractHr))
                {
                    return ExtractHr;
                }

                hr = ExtractCallback->SetOperationResult(OperationResult);
                if (FAILED(hr))
                {
                    return hr;
                }

                if (!Item.IsDirectory)
                {
                    MO_UINT64 UpdatedCompleted = 0;
                    Completed = ::MoMileFixedIntegerCheckedAddition64(
                        &UpdatedCompleted,
                        MO_FALSE,
                        Completed,
                        Item.Size)
                        ? UpdatedCompleted
                        : MO_UINT64_MAX;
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
            case SevenZipArchiveFileSystem:
            {
                std::wstring Name = Mile::FormatWideString(
                    L"ZFS v%llu",
                    static_cast<unsigned long long>(this->m_PoolVersion));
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
            case SevenZipArchiveVolumeName:
            {
                if (!this->m_VolumeName.empty())
                {
                    std::wstring WideName = Mile::ToWideString(
                        CP_UTF8,
                        this->m_VolumeName);
                    Value->bstrVal = ::SysAllocStringLen(
                        WideName.data(),
                        static_cast<UINT>(WideName.size()));
                    if (!Value->bstrVal)
                    {
                        return E_OUTOFMEMORY;
                    }
                    Value->vt = VT_BSTR;
                }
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
                if (this->m_HasFreeSpace)
                {
                    Value->uhVal.QuadPart = this->m_FreeSpace;
                    Value->vt = VT_UI8;
                }
                break;
            }
            case SevenZipArchiveModifiedTime:
            {
                if (this->m_HasModifiedTime)
                {
                    Value->filetime = this->m_ModifiedTime;
                    Value->vt = VT_FILETIME;
                }
                break;
            }
            case SevenZipArchiveUnpackVersion:
            {
                Value->uhVal.QuadPart = this->m_PoolVersion;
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

    IInArchive* CreateZfs()
    {
        return new Zfs();
    }
}
