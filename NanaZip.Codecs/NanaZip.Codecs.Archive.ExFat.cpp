/*
 * PROJECT:    NanaZip
 * FILE:       NanaZip.Codecs.Archive.ExFat.cpp
 * PURPOSE:    Implementation for exFAT file system image readonly support
 *
 * LICENSE:    The MIT License
 *
 * MAINTAINER: MouriNaruto (Kenji.Mouri@outlook.com)
 */

#include "NanaZip.Codecs.h"

#include "NanaZip.Codecs.SevenZipWrapper.h"

#include <cstdint>
#include <cstring>
#include <set>
#include <string>
#include <vector>

#include <Mile.Mobility.Utilities.FixedInteger.h>

#include "NanaZip.Codecs.Specification.ExFat.h"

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
        { SevenZipArchiveClusterSize, VT_UI4 },
        { SevenZipArchiveSectorSize, VT_UI4 },
        { SevenZipArchivePhysicalSize, VT_UI8 },
        { SevenZipArchiveFreeSpace, VT_UI8 },
        { SevenZipArchiveHeadersSize, VT_UI8 },
        { SevenZipArchiveVolumeName, VT_BSTR },
        { SevenZipArchiveId, VT_UI4 },
    };

    const std::size_t g_ArchivePropertyItemsCount =
        sizeof(g_ArchivePropertyItems) / sizeof(*g_ArchivePropertyItems);

    const PropertyItem g_PropertyItems[] =
    {
        { SevenZipArchivePath, VT_BSTR },
        { SevenZipArchiveIsDirectory, VT_BOOL },
        { SevenZipArchiveSize, VT_UI8 },
        { SevenZipArchivePackSize, VT_UI8 },
        { SevenZipArchiveAttributes, VT_UI4 },
        { SevenZipArchiveCreationTime, VT_FILETIME },
        { SevenZipArchiveModifiedTime, VT_FILETIME },
        { SevenZipArchiveAccessTime, VT_FILETIME },
    };

    const std::size_t g_PropertyItemsCount =
        sizeof(g_PropertyItems) / sizeof(*g_PropertyItems);

    const MO_UINT64 g_TicksPerTenMilliseconds = 100000ULL;
    const MO_UINT64 g_TicksPerQuarterHour = 15ULL * 60ULL * 10000000ULL;

    struct ExFatItem
    {
        std::wstring Path;
        bool IsDirectory = false;
        std::uint16_t Attributes = 0;
        std::uint64_t FileSize = 0;
        std::uint64_t PackSize = 0;
        std::vector<NANAZIP_CODECS_ARCHIVE_BLOCK_RANGE> Blocks;
        bool HasDataError = false;
        bool HasCreationTime = false;
        bool HasModifiedTime = false;
        bool HasAccessTime = false;
        FILETIME CreationTime = {};
        FILETIME ModifiedTime = {};
        FILETIME AccessTime = {};
    };

    std::uint32_t ComputeBootChecksum(
        _In_ const std::uint8_t* Buffer,
        _In_ std::size_t Length)
    {
        std::uint32_t Checksum = 0;
        for (std::size_t Index = 0; Index < Length; ++Index)
        {
            if (106 == Index || 107 == Index || 112 == Index)
            {
                continue;
            }
            Checksum =
                ((Checksum & 1U) ? 0x80000000U : 0U) +
                (Checksum >> 1) +
                static_cast<std::uint32_t>(Buffer[Index]);
        }
        return Checksum;
    }

    std::uint16_t ComputeEntrySetChecksum(
        _In_ const std::uint8_t* Entries,
        _In_ std::uint8_t SecondaryCount)
    {
        std::size_t NumberOfBytes =
            (static_cast<std::size_t>(SecondaryCount) + 1U) *
            sizeof(FPP_DIRENT);
        std::uint16_t Checksum = 0;
        for (std::size_t Index = 0; Index < NumberOfBytes; ++Index)
        {
            if (2 == Index || 3 == Index)
            {
                continue;
            }
            Checksum = static_cast<std::uint16_t>(
                ((Checksum & 1U) ? 0x8000U : 0U) +
                (Checksum >> 1) +
                static_cast<std::uint16_t>(Entries[Index]));
        }
        return Checksum;
    }

    std::uint8_t CountZeroBitsInByte(
        _In_ std::uint8_t Value,
        _In_ std::uint8_t BitCount)
    {
        std::uint8_t ZeroCount = 0;
        for (std::uint8_t Bit = 0; Bit < BitCount; ++Bit)
        {
            if (0 == (Value & (static_cast<std::uint8_t>(1U) << Bit)))
            {
                ++ZeroCount;
            }
        }
        return ZeroCount;
    }
}

namespace NanaZip::Codecs::Archive
{
    struct ExFat : public Mile::ComObject<ExFat, IInArchive>
    {
    private:

        IInStream* m_FileStream = nullptr;
        std::uint64_t m_StreamSize = 0;
        std::uint64_t m_PhysicalSize = 0;
        std::uint64_t m_FreeSpace = 0;
        std::uint64_t m_ActiveFatByteOffset = 0;
        std::uint64_t m_ClusterHeapByteOffset = 0;
        std::uint32_t m_SectorSize = 0;
        std::uint32_t m_ClusterSize = 0;
        std::uint32_t m_ClusterCount = 0;
        std::uint32_t m_FirstClusterOfRoot = 0;
        std::uint32_t m_VolumeSerialNumber = 0;
        std::uint8_t m_MajorRevision = 0;
        std::uint8_t m_MinorRevision = 0;
        std::uint8_t m_ActiveFatIndex = 0;
        bool m_HasVolumeName = false;
        std::wstring m_VolumeName;
        std::uint64_t m_CachedFatSectorOffset = MO_UINT64_MAX;
        std::vector<std::uint8_t> m_CachedFatSector;
        std::vector<ExFatItem> m_Items;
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

        std::int64_t ReadInt64(
            const void* BaseAddress)
        {
            return static_cast<std::int64_t>(this->ReadUInt64(BaseAddress));
        }

        HRESULT ReadFileStream(
            _In_ std::uint64_t Offset,
            _Out_ PVOID Buffer,
            _In_ SIZE_T NumberOfBytesToRead)
        {
            if (Offset > MAXLONGLONG ||
                Offset > this->m_StreamSize ||
                NumberOfBytesToRead > this->m_StreamSize - Offset)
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

            SIZE_T NumberOfBytesRead = 0;
            hr = ::NanaZipCodecsReadInputStream(
                this->m_FileStream,
                Buffer,
                NumberOfBytesToRead,
                &NumberOfBytesRead);
            if (S_OK != hr)
            {
                return hr;
            }
            return NumberOfBytesToRead == NumberOfBytesRead ? S_OK : S_FALSE;
        }

        bool ConvertTimestamp(
            _In_ FAT_TIME_STAMP const& TimeStampAddress,
            _In_ std::uint8_t TenMsIncrement,
            _In_ FAT_TIME_ZONE TimeZone,
            _Out_ PFILETIME Result)
        {
            if (!Result)
            {
                return false;
            }
            *Result = {};

            std::uint32_t RawTimeStamp = this->ReadUInt32(&TimeStampAddress);
            if (0 == RawTimeStamp)
            {
                return false;
            }

            FAT_TIME_STAMP TimeStamp = {};
            std::memcpy(&TimeStamp, &RawTimeStamp, sizeof(FAT_TIME_STAMP));

            if (TimeStamp.Time.DoubleSeconds > 29 ||
                TimeStamp.Time.Minute > 59 ||
                TimeStamp.Time.Hour > 23 ||
                TimeStamp.Date.Day < 1 ||
                TimeStamp.Date.Day > 31 ||
                TimeStamp.Date.Month < 1 ||
                TimeStamp.Date.Month > 12)
            {
                return false;
            }

            SYSTEMTIME BaseTime = {};
            BaseTime.wYear = static_cast<WORD>(
                FAT_TIMESTAMP_BASE_YEAR + TimeStamp.Date.Year);
            BaseTime.wMonth = TimeStamp.Date.Month;
            BaseTime.wDay = TimeStamp.Date.Day;
            BaseTime.wHour = TimeStamp.Time.Hour;
            BaseTime.wMinute = TimeStamp.Time.Minute;
            BaseTime.wSecond = static_cast<WORD>(
                TimeStamp.Time.DoubleSeconds * 2U);
            BaseTime.wMilliseconds = 0;

            FILETIME BaseFileTime = {};
            if (!::SystemTimeToFileTime(&BaseTime, &BaseFileTime))
            {
                return false;
            }

            MO_UINT64 Ticks =
                (static_cast<MO_UINT64>(BaseFileTime.dwHighDateTime) << 32) |
                static_cast<MO_UINT64>(BaseFileTime.dwLowDateTime);

            if (TenMsIncrement <= FPP_MAX_10MS_INCREMENT)
            {
                MO_UINT64 SubSecondTicks = 0;
                if (!::MoMileFixedIntegerCheckedMultiplication64(
                    &SubSecondTicks,
                    MO_FALSE,
                    static_cast<MO_UINT64>(TenMsIncrement),
                    g_TicksPerTenMilliseconds) ||
                    !::MoMileFixedIntegerCheckedAddition64(
                        &Ticks,
                        MO_FALSE,
                        Ticks,
                        SubSecondTicks))
                {
                    return false;
                }
            }

            if (TimeZone.Valid)
            {
                MO_INT8 SignedBias = TimeZone.Bias;
                if (SignedBias > 0)
                {
                    MO_UINT64 BiasTicks = 0;
                    if (!::MoMileFixedIntegerCheckedMultiplication64(
                        &BiasTicks,
                        MO_FALSE,
                        static_cast<MO_UINT64>(SignedBias),
                        g_TicksPerQuarterHour) ||
                        !::MoMileFixedIntegerCheckedSubtraction64(
                            &Ticks,
                            MO_FALSE,
                            Ticks,
                            BiasTicks))
                    {
                        return false;
                    }
                }
                else if (SignedBias < 0)
                {
                    MO_UINT64 PositiveBias = static_cast<MO_UINT64>(
                        -static_cast<int>(SignedBias));
                    MO_UINT64 BiasTicks = 0;
                    if (!::MoMileFixedIntegerCheckedMultiplication64(
                        &BiasTicks,
                        MO_FALSE,
                        PositiveBias,
                        g_TicksPerQuarterHour) ||
                        !::MoMileFixedIntegerCheckedAddition64(
                            &Ticks,
                            MO_FALSE,
                            Ticks,
                            BiasTicks))
                    {
                        return false;
                    }
                }
            }
            else
            {
                FILETIME LocalTime = {};
                LocalTime.dwLowDateTime = static_cast<DWORD>(Ticks);
                LocalTime.dwHighDateTime = static_cast<DWORD>(Ticks >> 32);
                FILETIME UtcTime = {};
                if (!::LocalFileTimeToFileTime(&LocalTime, &UtcTime))
                {
                    return false;
                }
                *Result = UtcTime;
                return true;
            }

            Result->dwLowDateTime = static_cast<DWORD>(Ticks);
            Result->dwHighDateTime = static_cast<DWORD>(Ticks >> 32);
            return true;
        }

        bool IsValidClusterIndex(
            _In_ std::uint32_t ClusterIndex) const
        {
            return ClusterIndex >= FPP_FIRST_DATA_CLUSTER &&
                ClusterIndex - FPP_FIRST_DATA_CLUSTER < this->m_ClusterCount;
        }

        std::uint64_t GetClusterAlignedSize(_In_ std::uint64_t Size) const
        {
            // Lengths were checked as nonnegative signed 64-bit values.
            std::uint64_t Mask = this->m_ClusterSize - 1U;
            return (Size + Mask) & ~Mask;
        }

        HRESULT ReadFatEntry(
            _In_ std::uint32_t ClusterIndex,
            _Out_ PMO_UINT32 EntryValue)
        {
            std::uint64_t EntryByteOffsetInFat =
                static_cast<std::uint64_t>(ClusterIndex) * sizeof(*EntryValue);
            std::uint64_t SectorOffsetInFat = EntryByteOffsetInFat &
                ~static_cast<std::uint64_t>(this->m_SectorSize - 1U);
            std::uint64_t AbsoluteSectorOffset =
                this->m_ActiveFatByteOffset + SectorOffsetInFat;

            if (AbsoluteSectorOffset != this->m_CachedFatSectorOffset)
            {
                HRESULT hr = this->ReadFileStream(
                    AbsoluteSectorOffset,
                    this->m_CachedFatSector.data(),
                    this->m_SectorSize);
                if (S_OK != hr)
                {
                    return hr;
                }
                this->m_CachedFatSectorOffset = AbsoluteSectorOffset;
            }

            std::size_t OffsetInSector = static_cast<std::size_t>(
                EntryByteOffsetInFat - SectorOffsetInFat);
            *EntryValue = this->ReadUInt32(
                this->m_CachedFatSector.data() + OffsetInSector);
            return S_OK;
        }

        // Only the root directory has no declared length. A broken chain
        // leaves no blocks; an input error must instead abort the open.
        HRESULT BuildBlockList(
            _In_ std::uint32_t Cluster,
            _In_ bool NoFatChain,
            _In_ std::uint64_t DataLength,
            _In_ std::uint64_t ValidDataLength,
            std::vector<NANAZIP_CODECS_ARCHIVE_BLOCK_RANGE>& Blocks)
        {
            Blocks.clear();
            std::uint64_t ClusterSize = this->m_ClusterSize;
            std::uint64_t Count = DataLength
                ? this->GetClusterAlignedSize(DataLength) / ClusterSize
                : FPP_MAX_DIRECTORY_SIZE / ClusterSize;
            if (DataLength && Count > this->m_ClusterCount)
            {
                return S_OK;
            }

            std::uint64_t Remaining = DataLength
                ? ValidDataLength
                : FPP_MAX_DIRECTORY_SIZE;
            std::set<std::uint32_t> Visited;
            while (Count && this->IsValidClusterIndex(Cluster))
            {
                std::uint32_t Relative = Cluster - FPP_FIRST_DATA_CLUSTER;
                if (NoFatChain)
                {
                    if (Count > this->m_ClusterCount - Relative)
                    {
                        break;
                    }
                    Count = 0;
                }
                else
                {
                    if (!Visited.insert(Cluster).second)
                    {
                        break;
                    }
                    std::uint32_t Next = 0;
                    HRESULT hr = this->ReadFatEntry(Cluster, &Next);
                    if (S_OK != hr)
                    {
                        return hr;
                    }
                    if (FPP_CLUSTER_BAD == Next ||
                        FPP_CLUSTER_FREE == Next ||
                        (DataLength && Count > 1 && FPP_CLUSTER_LAST == Next))
                    {
                        break;
                    }
                    Cluster = Next;
                    --Count;
                }

                if (Remaining)
                {
                    NANAZIP_CODECS_ARCHIVE_BLOCK_RANGE Block = {};
                    Block.Offset = this->m_ClusterHeapByteOffset +
                        Relative * ClusterSize;
                    Block.Size = NoFatChain
                        ? Remaining
                        : MO_MIN(Remaining, ClusterSize);
                    if (!Blocks.empty() &&
                        Blocks.back().Offset + Blocks.back().Size ==
                            Block.Offset)
                    {
                        Blocks.back().Size += Block.Size;
                    }
                    else
                    {
                        Blocks.push_back(Block);
                    }
                    Remaining -= Block.Size;
                }

                if (DataLength ? !Count : FPP_CLUSTER_LAST == Cluster)
                {
                    if (DataLength > ValidDataLength)
                    {
                        NANAZIP_CODECS_ARCHIVE_BLOCK_RANGE Tail = {};
                        Tail.Offset = UINT64_MAX;
                        Tail.Size = DataLength - ValidDataLength;
                        Blocks.push_back(Tail);
                    }
                    return S_OK;
                }
            }
            Blocks.clear();
            return S_OK;
        }

        HRESULT TryInitializeBootRegion(_In_ std::uint32_t BootSectorByteOffset)
        {
            FPP_BOOT_SECTOR BootSector = {};
            HRESULT hr = this->ReadFileStream(
                BootSectorByteOffset,
                &BootSector,
                sizeof(BootSector));
            if (S_OK != hr)
            {
                return hr;
            }

            if (0 != std::memcmp(
                BootSector.Oem,
                FPP_FILESYSTEM_NAME,
                FPP_FILESYSTEM_NAME_LENGTH))
            {
                return S_FALSE;
            }

            for (std::size_t i = 0; i < sizeof(BootSector.MustBeZero); ++i)
            {
                if (0 != BootSector.MustBeZero[i])
                {
                    return S_FALSE;
                }
            }

            if (FPP_BOOT_SIGNATURE !=
                this->ReadUInt16(&BootSector.EndOfSectorSignature))
            {
                return S_FALSE;
            }

            decltype(FPP_BOOT_SECTOR::FileSystemVersion) FileSystemVersion = {};
            FileSystemVersion.Value =
                this->ReadUInt16(&BootSector.FileSystemVersion.Value);
            std::uint8_t MinorRevision = FileSystemVersion.Version.Minor;
            std::uint8_t MajorRevision = FileSystemVersion.Version.Major;
            if (FPP_MAJOR_REVISION != MajorRevision || MinorRevision > 99)
            {
                return S_FALSE;
            }

            std::uint8_t BytesPerSectorShift =
                this->ReadUInt8(&BootSector.BytesPerSectorShift);
            if (BytesPerSectorShift < FPP_MIN_BYTES_PER_SECTOR_SHIFT ||
                BytesPerSectorShift > FPP_MAX_BYTES_PER_SECTOR_SHIFT)
            {
                return S_FALSE;
            }

            std::uint8_t SectorsPerClusterShift =
                this->ReadUInt8(&BootSector.SectorsPerClusterShift);
            if (SectorsPerClusterShift >
                (FPP_MAX_CLUSTER_SHIFT - BytesPerSectorShift))
            {
                return S_FALSE;
            }

            std::uint32_t SectorSize = 1U << BytesPerSectorShift;
            std::uint32_t ClusterSize =
                1U << (BytesPerSectorShift + SectorsPerClusterShift);

            if (BootSectorByteOffset &&
                BootSectorByteOffset != FPP_BACKUP_BOOT_SECTOR_OFFSET *
                    SectorSize)
            {
                return S_FALSE;
            }

            std::size_t ChecksummedBytes =
                static_cast<std::size_t>(SectorSize) *
                FPP_BOOT_CHECKSUM_SECTOR_INDEX;
            std::vector<std::uint8_t> BootRegionBuffer(
                ChecksummedBytes + SectorSize);
            hr = this->ReadFileStream(
                BootSectorByteOffset + sizeof(BootSector),
                BootRegionBuffer.data() + sizeof(BootSector),
                BootRegionBuffer.size() - sizeof(BootSector));
            if (S_OK != hr)
            {
                return hr;
            }
            std::memcpy(
                BootRegionBuffer.data(),
                &BootSector,
                sizeof(BootSector));

            for (std::uint32_t Sector = 1; Sector <= 8; ++Sector)
            {
                std::size_t SignatureOffset =
                    static_cast<std::size_t>(Sector + 1U) * SectorSize -
                    sizeof(std::uint32_t);
                std::uint32_t ExtendedSignature = this->ReadUInt32(
                    BootRegionBuffer.data() + SignatureOffset);
                if (FPP_EXTENDED_BOOT_SIGNATURE != ExtendedSignature)
                {
                    return S_FALSE;
                }
            }

            std::uint32_t CalculatedChecksum = ::ComputeBootChecksum(
                BootRegionBuffer.data(),
                ChecksummedBytes);
            std::uint32_t StoredChecksum = this->ReadUInt32(
                BootRegionBuffer.data() + ChecksummedBytes);
            if (CalculatedChecksum != StoredChecksum)
            {
                return S_FALSE;
            }

            std::uint8_t NumberOfFats =
                this->ReadUInt8(&BootSector.NumberOfFats);
            if (1 != NumberOfFats && 2 != NumberOfFats)
            {
                return S_FALSE;
            }

            decltype(FPP_BOOT_SECTOR::ExtendedFlags) ExtendedFlags = {};
            ExtendedFlags.Value =
                this->ReadUInt16(&BootSector.ExtendedFlags.Value);
            std::uint8_t ActiveFatIndex = static_cast<std::uint8_t>(
                ExtendedFlags.Flags.UseSecondaryFat);
            if (0 != ActiveFatIndex && 2 != NumberOfFats)
            {
                return S_FALSE;
            }

            std::uint32_t FatOffset =
                this->ReadUInt32(&BootSector.FatOffset);
            std::uint32_t FatLength =
                this->ReadUInt32(&BootSector.FatLength);
            std::uint32_t ClusterHeapOffset =
                this->ReadUInt32(&BootSector.ClusterHeapOffset);
            std::uint32_t ClusterCount =
                this->ReadUInt32(&BootSector.ClusterCount);
            std::uint32_t FirstClusterOfRoot =
                this->ReadUInt32(&BootSector.FirstClusterOfRoot);
            std::uint64_t VolumeLength =
                this->ReadUInt64(&BootSector.PartitionLength);

            if (FatOffset < FPP_MINIMUM_FAT_OFFSET ||
                0 == FatLength ||
                0 == ClusterCount ||
                ClusterCount > FPP_MAXIMUM_CLUSTER_COUNT)
            {
                return S_FALSE;
            }

            // The sector and cluster counts are 32-bit. Their byte sizes
            // are bounded by the sector and cluster shifts checked above.
            std::uint64_t FatSectors = FatLength;
            std::uint64_t RequiredEntries =
                static_cast<std::uint64_t>(ClusterCount) +
                FPP_FIRST_DATA_CLUSTER;
            std::uint64_t FatBytes = FatSectors * SectorSize;
            std::uint64_t ClusterHeapByteOffset =
                static_cast<std::uint64_t>(ClusterHeapOffset) * SectorSize;
            if (FatOffset + FatSectors * NumberOfFats > ClusterHeapOffset ||
                RequiredEntries * sizeof(std::uint32_t) > FatBytes ||
                ClusterHeapByteOffset >= this->m_StreamSize)
            {
                return S_FALSE;
            }

            std::uint64_t MinimumDataEnd = ClusterHeapByteOffset +
                static_cast<std::uint64_t>(ClusterCount) * ClusterSize;
            std::uint64_t PhysicalSize = MinimumDataEnd;
            MO_UINT64 DeclaredVolumeBytes = 0;
            if (0 != VolumeLength &&
                ::MoMileFixedIntegerCheckedMultiplication64(
                    &DeclaredVolumeBytes,
                    MO_FALSE,
                    VolumeLength,
                    static_cast<MO_UINT64>(SectorSize)) &&
                DeclaredVolumeBytes >= MinimumDataEnd)
            {
                PhysicalSize = DeclaredVolumeBytes;
            }

            this->m_SectorSize = SectorSize;
            this->m_ClusterSize = ClusterSize;
            this->m_ClusterCount = ClusterCount;
            this->m_FirstClusterOfRoot = FirstClusterOfRoot;
            this->m_VolumeSerialNumber =
                this->ReadUInt32(&BootSector.VolumeSerialNumber);
            this->m_MajorRevision = MajorRevision;
            this->m_MinorRevision = MinorRevision;
            this->m_ActiveFatIndex = ActiveFatIndex;
            this->m_ActiveFatByteOffset =
                (FatOffset + ActiveFatIndex * FatSectors) * SectorSize;
            this->m_ClusterHeapByteOffset = ClusterHeapByteOffset;
            this->m_PhysicalSize = PhysicalSize;

            return this->IsValidClusterIndex(FirstClusterOfRoot)
                ? S_OK : S_FALSE;
        }

        HRESULT ComputeFreeSpaceFromBitmap(
            _In_ const FPP_BITMAP_RECORD& BitmapRecord)
        {
            std::uint32_t StartingCluster =
                this->ReadUInt32(&BitmapRecord.StartingCluster);
            std::int64_t SignedBitmapSize =
                this->ReadInt64(&BitmapRecord.Size);
            if (SignedBitmapSize < (this->m_ClusterCount + 7LL) / 8)
            {
                return S_FALSE;
            }

            std::vector<NANAZIP_CODECS_ARCHIVE_BLOCK_RANGE> Blocks;
            HRESULT hr = this->BuildBlockList(
                StartingCluster,
                false,
                SignedBitmapSize,
                SignedBitmapSize,
                Blocks);
            if (S_OK != hr)
            {
                return hr;
            }

            BYTE Buffer[64 * 1024];
            std::uint32_t Remaining = this->m_ClusterCount;
            std::uint64_t FreeClusters = 0;
            for (auto const& Block : Blocks)
            {
                std::uint64_t Position = 0;
                while (Position < Block.Size && Remaining)
                {
                    std::size_t Size = static_cast<std::size_t>(MO_MIN(
                        Block.Size - Position,
                        sizeof(Buffer)));
                    hr = this->ReadFileStream(
                        Block.Offset + Position,
                        Buffer,
                        Size);
                    if (S_OK != hr)
                    {
                        return hr;
                    }
                    for (std::size_t i = 0; i < Size && Remaining; ++i)
                    {
                        std::uint8_t Bits = static_cast<std::uint8_t>(
                            MO_MIN(Remaining, 8U));
                        FreeClusters += ::CountZeroBitsInByte(Buffer[i], Bits);
                        Remaining -= Bits;
                    }
                    Position += Size;
                }
            }
            this->m_FreeSpace = FreeClusters * this->m_ClusterSize;
            return Remaining ? S_FALSE : S_OK;
        }

        HRESULT EnumerateDirectory(
            _In_ std::uint32_t FirstCluster,
            _In_ bool NoFatChain,
            _In_ std::uint64_t DataLength,
            _In_ bool IsRootDirectory,
            _In_ std::wstring const& ParentPath,
            _Inout_ std::set<std::uint32_t>& VisitedDirectories,
            _In_opt_ IArchiveOpenCallback* OpenCallback)
        {
            if (DataLength > FPP_MAX_DIRECTORY_SIZE)
            {
                return S_FALSE;
            }
            std::vector<NANAZIP_CODECS_ARCHIVE_BLOCK_RANGE> Blocks;
            HRESULT Status = this->BuildBlockList(
                FirstCluster,
                NoFatChain,
                DataLength,
                DataLength,
                Blocks);
            if (S_OK != Status || Blocks.empty())
            {
                return S_OK == Status ? S_FALSE : Status;
            }

            std::size_t TotalEntries = 0;
            for (auto const& Block : Blocks)
            {
                TotalEntries += Block.Size / sizeof(FPP_DIRENT);
            }
            std::vector<FPP_DIRENT> Entries(TotalEntries);
            std::size_t EntriesRead = 0;
            for (auto const& Block : Blocks)
            {
                std::size_t Count = Block.Size / sizeof(FPP_DIRENT);
                if (!Count)
                {
                    continue;
                }
                Status = this->ReadFileStream(
                    Block.Offset,
                    &Entries[EntriesRead],
                    Count * sizeof(FPP_DIRENT));
                if (S_OK != Status)
                {
                    return Status;
                }
                EntriesRead += Count;
            }

            bool BitmapLoaded = false;

            for (std::size_t Index = 0; Index < TotalEntries; ++Index)
            {
                FPP_RECORD_HEADER Header = {};
                Header.Record.Value = this->ReadUInt8(
                    &Entries[Index].Description.Type.Record.Value);
                std::uint8_t EntryType = Header.Record.Value;

                if (FPP_TYPE_CODE::NeverUsed == EntryType)
                {
                    break;
                }

                if (FPP_TYPE_CODE::Invalid == EntryType)
                {
                    return S_FALSE;
                }

                if (!Header.Record.Flags.InUse)
                {
                    continue;
                }

                if (IsRootDirectory &&
                    FPP_TYPE_CODE::VolumeLabelType == EntryType)
                {
                    const FPP_VOLUME_LABEL_RECORD& LabelRecord =
                        Entries[Index].Description.VolumeLabel;
                    std::uint8_t CharCount =
                        this->ReadUInt8(&LabelRecord.CharCount);
                    if (CharCount > FPP_MAX_VOLUME_LABEL_LENGTH)
                    {
                        return S_FALSE;
                    }
                    this->m_VolumeName.clear();
                    this->m_VolumeName.reserve(CharCount);
                    for (std::uint8_t i = 0; i < CharCount; ++i)
                    {
                        wchar_t Ch = static_cast<wchar_t>(
                            this->ReadUInt16(&LabelRecord.Label[i]));
                        if (L'\0' == Ch)
                        {
                            break;
                        }
                        this->m_VolumeName.push_back(Ch);
                    }
                    this->m_HasVolumeName = true;
                    continue;
                }

                if (IsRootDirectory &&
                    FPP_TYPE_CODE::BitmapType == EntryType)
                {
                    const FPP_BITMAP_RECORD& BitmapRecord =
                        Entries[Index].Description.Bitmap;
                    std::uint8_t BitmapFlags =
                        this->ReadUInt8(&BitmapRecord.BitmapFlags);
                    std::uint8_t BitmapId = static_cast<std::uint8_t>(
                        BitmapFlags & FPP_BITMAP_FLAG_SECOND_BITMAP);
                    if (BitmapId == this->m_ActiveFatIndex && !BitmapLoaded)
                    {
                        Status = this->ComputeFreeSpaceFromBitmap(BitmapRecord);
                        if (S_OK != Status)
                        {
                            return Status;
                        }
                        BitmapLoaded = true;
                    }
                    continue;
                }

                if (IsRootDirectory &&
                    FPP_TYPE_CODE::UpCaseTableType == EntryType)
                {
                    continue;
                }

                if (FPP_TYPE_CODE::FileType == EntryType)
                {
                    const FPP_FILE_RECORD& FileRecord =
                        Entries[Index].Description.File;
                    std::uint8_t SecondaryCount =
                        this->ReadUInt8(&FileRecord.SecondaryEntries);
                    if (SecondaryCount < 2 ||
                        (Index + SecondaryCount) >= TotalEntries)
                    {
                        return S_FALSE;
                    }

                    std::uint16_t StoredSetChecksum =
                        this->ReadUInt16(&FileRecord.Checksum);
                    std::uint16_t CalculatedSetChecksum =
                        ::ComputeEntrySetChecksum(
                            reinterpret_cast<const std::uint8_t*>(
                                &Entries[Index]),
                            SecondaryCount);
                    if (StoredSetChecksum != CalculatedSetChecksum)
                    {
                        return S_FALSE;
                    }

                    const FPP_DIRENT& SecondEntry = Entries[Index + 1];
                    std::uint8_t SecondType = this->ReadUInt8(
                        &SecondEntry.Description.Type.Record.Value);
                    if (FPP_TYPE_CODE::StreamType != SecondType)
                    {
                        Index += SecondaryCount;
                        continue;
                    }

                    const FPP_STREAM_RECORD& StreamRecord =
                        SecondEntry.Description.Stream;
                    std::uint8_t AllocationFlags =
                        this->ReadUInt8(&StreamRecord.AllocationFlags);
                    std::uint8_t NameLength =
                        this->ReadUInt8(&StreamRecord.CharCount);
                    if (0 == NameLength)
                    {
                        return S_FALSE;
                    }

                    std::size_t NameEntryCount =
                        (static_cast<std::size_t>(NameLength) +
                            FPP_FILE_NAME_CHARS_PER_ENTRY - 1U) /
                        FPP_FILE_NAME_CHARS_PER_ENTRY;
                    if ((1U + NameEntryCount) > SecondaryCount)
                    {
                        return S_FALSE;
                    }

                    std::int64_t SignedValidLength =
                        this->ReadInt64(&StreamRecord.ValidDataLength);
                    std::int64_t SignedFileSize =
                        this->ReadInt64(&StreamRecord.FileSize);
                    if (SignedValidLength < 0 ||
                        SignedFileSize < 0 ||
                        SignedValidLength > SignedFileSize)
                    {
                        return S_FALSE;
                    }

                    std::uint32_t StreamFirstCluster =
                        this->ReadUInt32(&StreamRecord.FirstClusterOfFile);
                    std::uint64_t FileSize =
                        static_cast<std::uint64_t>(SignedFileSize);
                    std::uint64_t ValidDataLength =
                        static_cast<std::uint64_t>(SignedValidLength);
                    bool StreamNoFatChain =
                        0 != (AllocationFlags &
                            FPP_ALLOCATION_FLAG_NO_FAT_CHAIN);

                    if (!FileSize && StreamFirstCluster)
                    {
                        return S_FALSE;
                    }
                    if (StreamNoFatChain &&
                        (!FileSize ||
                            !this->IsValidClusterIndex(StreamFirstCluster)))
                    {
                        return S_FALSE;
                    }

                    std::wstring FileName;
                    FileName.reserve(NameLength);
                    bool ValidName = true;
                    for (std::size_t NameIdx = 0;
                        NameIdx < NameEntryCount;
                        ++NameIdx)
                    {
                        const FPP_DIRENT& NameDirent =
                            Entries[Index + 2U + NameIdx];
                        std::uint8_t NameType = this->ReadUInt8(
                            &NameDirent.Description.Type.Record.Value);
                        if (FPP_TYPE_CODE::NameType != NameType)
                        {
                            ValidName = false;
                            break;
                        }

                        for (std::size_t CharIdx = 0;
                            CharIdx < FPP_FILE_NAME_CHARS_PER_ENTRY &&
                                FileName.size() < NameLength;
                            ++CharIdx)
                        {
                            wchar_t Ch = static_cast<wchar_t>(this->ReadUInt16(
                                &NameDirent.Description.Name.Name[CharIdx]));
                            if (L'\0' == Ch)
                            {
                                ValidName = false;
                                break;
                            }
                            FileName.push_back(Ch);
                        }
                        if (!ValidName)
                        {
                            break;
                        }
                    }

                    if (!ValidName ||
                        FileName.size() != NameLength ||
                        L"." == FileName ||
                        L".." == FileName)
                    {
                        return S_FALSE;
                    }

                    bool HasUnrecognizedCriticalSecondary = false;
                    for (std::size_t ExtraIdx = 2U + NameEntryCount;
                        ExtraIdx <= SecondaryCount;
                        ++ExtraIdx)
                    {
                        FPP_RECORD_HEADER ExtraHeader = {};
                        ExtraHeader.Record.Value = this->ReadUInt8(
                            &Entries[Index + ExtraIdx]
                                .Description.Type.Record.Value);
                        if (!ExtraHeader.Record.Flags.InUse ||
                            !ExtraHeader.Record.Flags.Secondary)
                        {
                            return S_FALSE;
                        }
                        if (!ExtraHeader.Record.Flags.Benign)
                        {
                            HasUnrecognizedCriticalSecondary = true;
                        }
                    }

                    Index += SecondaryCount;
                    if (HasUnrecognizedCriticalSecondary)
                    {
                        continue;
                    }

                    std::uint16_t Attributes =
                        this->ReadUInt16(&FileRecord.Attributes);
                    bool IsDirectory =
                        0 != (Attributes & FAT_DIRENT_ATTR_DIRECTORY);

                    ExFatItem Item;
                    Item.Path = ParentPath.empty()
                        ? FileName
                        : (ParentPath + L"\\" + FileName);
                    Item.IsDirectory = IsDirectory;
                    Item.Attributes = Attributes;
                    Item.FileSize = IsDirectory ? 0 : FileSize;
                    Item.PackSize = this->GetClusterAlignedSize(Item.FileSize);
                    Item.HasCreationTime = this->ConvertTimestamp(
                        FileRecord.CreationTime,
                        FileRecord.CreationTimeMsec,
                        FileRecord.CreationTimeZone,
                        &Item.CreationTime);
                    Item.HasModifiedTime = this->ConvertTimestamp(
                        FileRecord.LastWriteTime,
                        FileRecord.LastWriteTimeMsec,
                        FileRecord.LastWriteTimeZone,
                        &Item.ModifiedTime);
                    Item.HasAccessTime = this->ConvertTimestamp(
                        FileRecord.LastAccessTime,
                        0,
                        FileRecord.LastAccessTimeZone,
                        &Item.AccessTime);

                    if (this->m_Items.size() >= MO_UINT32_MAX)
                    {
                        return S_FALSE;
                    }
                    this->m_Items.push_back(Item);
                    if (!IsDirectory && FileSize)
                    {
                        ExFatItem& File = this->m_Items.back();
                        HRESULT hr = this->BuildBlockList(
                            StreamFirstCluster,
                            StreamNoFatChain,
                            FileSize,
                            ValidDataLength,
                            File.Blocks);
                        if (S_OK != hr)
                        {
                            return hr;
                        }
                        File.HasDataError = File.Blocks.empty();
                    }

                    if (OpenCallback && !(this->m_Items.size() & 0xFFU))
                    {
                        UINT64 Files = this->m_Items.size();
                        HRESULT hr = OpenCallback->SetCompleted(
                            &Files,
                            nullptr);
                        if (S_OK != hr)
                        {
                            return hr;
                        }
                    }

                    if (IsDirectory && 0 != StreamFirstCluster)
                    {
                        if (!this->IsValidClusterIndex(StreamFirstCluster) ||
                            !VisitedDirectories.insert(
                                StreamFirstCluster).second)
                        {
                            return S_FALSE;
                        }

                        HRESULT hr = this->EnumerateDirectory(
                            StreamFirstCluster,
                            StreamNoFatChain,
                            FileSize,
                            false,
                            Item.Path,
                            VisitedDirectories,
                            OpenCallback);
                        if (S_OK != hr)
                        {
                            return hr;
                        }
                    }

                    continue;
                }

                // Benign primary directory entry (e.g. Volume GUID or TexFAT
                // Padding): skip its secondary entries if any.
                if (Header.Record.Flags.Benign &&
                    !Header.Record.Flags.Secondary)
                {
                    std::uint8_t SecondaryCount = this->ReadUInt8(
                        &Entries[Index]
                            .Description.Generic.Record.Primary
                            .SecondaryEntries);
                    if ((Index + SecondaryCount) >= TotalEntries)
                    {
                        return S_FALSE;
                    }
                    Index += SecondaryCount;
                    continue;
                }

                // Unrecognized critical primary or stray secondary entry.
                return S_FALSE;
            }

            return S_OK;
        }

    public:

        ExFat()
        {
        }

        virtual ~ExFat()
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

            HRESULT hr = S_FALSE;

            try
            {
                do
                {
                    this->Close();

                    this->m_FileStream = Stream;
                    this->m_FileStream->AddRef();

                    UINT64 StreamSize = 0;
                    hr = Stream->Seek(0, STREAM_SEEK_END, &StreamSize);
                    if (S_OK != hr)
                    {
                        break;
                    }
                    this->m_StreamSize = StreamSize;

                    hr = S_FALSE;
                    if (StreamSize < FPP_MINIMUM_FAT_OFFSET *
                        sizeof(FPP_BOOT_SECTOR))
                    {
                        break;
                    }
                    hr = this->TryInitializeBootRegion(
                        FPP_MAIN_BOOT_SECTOR_OFFSET);
                    for (unsigned Shift = FPP_MIN_BYTES_PER_SECTOR_SHIFT;
                        S_OK != hr && Shift <= FPP_MAX_BYTES_PER_SECTOR_SHIFT;
                        ++Shift)
                    {
                        if (E_ABORT == hr || E_OUTOFMEMORY == hr)
                        {
                            break;
                        }
                        hr = this->TryInitializeBootRegion(
                            FPP_BACKUP_BOOT_SECTOR_OFFSET << Shift);
                    }
                    if (S_OK != hr)
                    {
                        break;
                    }
                    this->m_CachedFatSector.resize(this->m_SectorSize);

                    if (OpenCallback)
                    {
                        UINT64 TotalBytes = this->m_PhysicalSize;
                        hr = OpenCallback->SetTotal(nullptr, &TotalBytes);
                        if (S_OK != hr)
                        {
                            break;
                        }
                    }

                    std::set<std::uint32_t> VisitedDirectories;
                    VisitedDirectories.insert(this->m_FirstClusterOfRoot);

                    hr = this->EnumerateDirectory(
                        this->m_FirstClusterOfRoot,
                        false,
                        0,
                        true,
                        L"",
                        VisitedDirectories,
                        OpenCallback);
                    if (S_OK == hr && OpenCallback)
                    {
                        UINT64 TotalFiles = this->m_Items.size();
                        UINT64 TotalBytes = this->m_PhysicalSize;
                        hr = OpenCallback->SetTotal(&TotalFiles, &TotalBytes);
                    }

                } while (false);
            }
            catch (const std::bad_alloc&)
            {
                hr = E_OUTOFMEMORY;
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
            this->m_Items.clear();
            this->m_CachedFatSector.clear();
            this->m_CachedFatSectorOffset = MO_UINT64_MAX;
            this->m_VolumeName.clear();
            this->m_HasVolumeName = false;
            this->m_ActiveFatIndex = 0;
            this->m_MinorRevision = 0;
            this->m_MajorRevision = 0;
            this->m_VolumeSerialNumber = 0;
            this->m_FirstClusterOfRoot = 0;
            this->m_ClusterCount = 0;
            this->m_ClusterSize = 0;
            this->m_SectorSize = 0;
            this->m_ClusterHeapByteOffset = 0;
            this->m_ActiveFatByteOffset = 0;
            this->m_FreeSpace = 0;
            this->m_PhysicalSize = 0;
            this->m_StreamSize = 0;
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

            if (!Value || !(Index < this->m_Items.size()))
            {
                return E_INVALIDARG;
            }

            ::PropVariantClear(Value);

            ExFatItem const& Information = this->m_Items[Index];

            switch (PropId)
            {
            case SevenZipArchivePath:
            {
                Value->bstrVal = ::SysAllocStringLen(
                    Information.Path.data(),
                    static_cast<UINT>(Information.Path.size()));
                if (!Value->bstrVal)
                {
                    return E_OUTOFMEMORY;
                }
                Value->vt = VT_BSTR;
                break;
            }
            case SevenZipArchiveIsDirectory:
            {
                Value->boolVal = Information.IsDirectory
                    ? VARIANT_TRUE
                    : VARIANT_FALSE;
                Value->vt = VT_BOOL;
                break;
            }
            case SevenZipArchiveSize:
            {
                if (!Information.IsDirectory)
                {
                    Value->uhVal.QuadPart = Information.FileSize;
                    Value->vt = VT_UI8;
                }
                break;
            }
            case SevenZipArchivePackSize:
            {
                if (!Information.IsDirectory)
                {
                    Value->uhVal.QuadPart = Information.PackSize;
                    Value->vt = VT_UI8;
                }
                break;
            }
            case SevenZipArchiveAttributes:
            {
                Value->ulVal = Information.Attributes;
                Value->vt = VT_UI4;
                break;
            }
            case SevenZipArchiveCreationTime:
            {
                if (Information.HasCreationTime)
                {
                    Value->filetime = Information.CreationTime;
                    Value->vt = VT_FILETIME;
                }
                break;
            }
            case SevenZipArchiveModifiedTime:
            {
                if (Information.HasModifiedTime)
                {
                    Value->filetime = Information.ModifiedTime;
                    Value->vt = VT_FILETIME;
                }
                break;
            }
            case SevenZipArchiveAccessTime:
            {
                if (Information.HasAccessTime)
                {
                    Value->filetime = Information.AccessTime;
                    Value->vt = VT_FILETIME;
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

            UINT64 TotalSize = 0;
            for (UINT32 i = 0; i < NumItems; ++i)
            {
                UINT32 ActualIndex = AllFilesMode ? i : Indices[i];
                if (ActualIndex >= this->m_Items.size())
                {
                    return E_INVALIDARG;
                }
                ExFatItem const& Item = this->m_Items[ActualIndex];
                TotalSize += MO_MIN(Item.FileSize, UINT64_MAX - TotalSize);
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

            for (UINT32 i = 0; i < NumItems; ++i)
            {
                UINT32 ActualIndex = AllFilesMode ? i : Indices[i];
                ExFatItem const& Item = this->m_Items[ActualIndex];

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
                        TotalCompleted += MO_MIN(
                            Item.FileSize,
                            UINT64_MAX - TotalCompleted);
                        continue;
                    }
                    if (!Item.HasDataError &&
                        Item.FileSize > UINT64_MAX - TotalCompleted)
                    {
                        hr = E_INVALIDARG;
                    }
                    else
                    {
                        hr = ExtractCallback->PrepareOperation(AskMode);
                    }
                }

                INT32 Result = Item.HasDataError
                    ? SevenZipExtractOperationResultDataError
                    : SevenZipExtractOperationResultSuccess;
                if (S_OK == hr && !Item.IsDirectory && !Item.HasDataError)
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
                    if (FAILED(hr) &&
                        SevenZipExtractOperationResultUnavailable == Result &&
                        E_ABORT != hr &&
                        E_OUTOFMEMORY != hr)
                    {
                        hr = S_OK;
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
            {
                std::wstring FileSystemName = Mile::FormatWideString(
                    L"exFAT %u.%02u",
                    static_cast<unsigned int>(this->m_MajorRevision),
                    static_cast<unsigned int>(this->m_MinorRevision));
                Value->bstrVal = ::SysAllocStringLen(
                    FileSystemName.data(),
                    static_cast<UINT>(FileSystemName.size()));
                if (!Value->bstrVal)
                {
                    return E_OUTOFMEMORY;
                }
                Value->vt = VT_BSTR;
                break;
            }
            case SevenZipArchiveClusterSize:
            {
                Value->ulVal = this->m_ClusterSize;
                Value->vt = VT_UI4;
                break;
            }
            case SevenZipArchiveSectorSize:
            {
                Value->ulVal = this->m_SectorSize;
                Value->vt = VT_UI4;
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
            case SevenZipArchiveHeadersSize:
            {
                Value->uhVal.QuadPart = this->m_ClusterHeapByteOffset;
                Value->vt = VT_UI8;
                break;
            }
            case SevenZipArchiveVolumeName:
            {
                if (this->m_HasVolumeName)
                {
                    Value->bstrVal = ::SysAllocStringLen(
                        this->m_VolumeName.data(),
                        static_cast<UINT>(this->m_VolumeName.size()));
                    if (!Value->bstrVal)
                    {
                        return E_OUTOFMEMORY;
                    }
                    Value->vt = VT_BSTR;
                }
                break;
            }
            case SevenZipArchiveId:
            {
                if (0 != this->m_VolumeSerialNumber)
                {
                    Value->ulVal = this->m_VolumeSerialNumber;
                    Value->vt = VT_UI4;
                }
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

    IInArchive* CreateExFat()
    {
        return new ExFat();
    }
}
