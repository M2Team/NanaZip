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

#include <algorithm>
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

    const std::size_t g_ExtractBufferSize = 64 * 1024;

    const MO_UINT64 g_TicksPerTenMilliseconds = 100000ULL;
    const MO_UINT64 g_TicksPerQuarterHour = 15ULL * 60ULL * 10000000ULL;

    struct ExFatItem
    {
        std::wstring Path;
        bool IsDirectory = false;
        bool NoFatChain = false;
        std::uint16_t Attributes = 0;
        std::uint32_t FirstCluster = 0;
        std::uint64_t FileSize = 0;
        std::uint64_t ValidDataLength = 0;
        std::uint64_t PackSize = 0;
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
        std::uint64_t m_HeadersSize = 0;
        std::uint64_t m_FreeSpace = 0;
        std::uint64_t m_ActiveFatByteOffset = 0;
        std::uint64_t m_ActiveFatByteLength = 0;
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

            MO_UINT64 EndOffset = 0;
            if (!::MoMileFixedIntegerCheckedAddition64(
                &EndOffset,
                MO_FALSE,
                Offset,
                static_cast<MO_UINT64>(NumberOfBytesToRead)))
            {
                return S_FALSE;
            }
            if (EndOffset > this->m_StreamSize)
            {
                return S_FALSE;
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
            if (ClusterIndex < FPP_FIRST_DATA_CLUSTER)
            {
                return false;
            }
            MO_UINT32 RelativeIndex = 0;
            if (!::MoMileFixedIntegerCheckedSubtraction32(
                &RelativeIndex,
                MO_FALSE,
                ClusterIndex,
                FPP_FIRST_DATA_CLUSTER))
            {
                return false;
            }
            return RelativeIndex < this->m_ClusterCount;
        }

        bool GetClusterByteOffset(
            _In_ std::uint32_t ClusterIndex,
            _Out_ PMO_UINT64 ByteOffset) const
        {
            if (!this->IsValidClusterIndex(ClusterIndex))
            {
                return false;
            }

            std::uint32_t RelativeCluster =
                ClusterIndex - FPP_FIRST_DATA_CLUSTER;
            MO_UINT64 RelativeBytes = 0;
            if (!::MoMileFixedIntegerCheckedMultiplication64(
                &RelativeBytes,
                MO_FALSE,
                static_cast<MO_UINT64>(RelativeCluster),
                static_cast<MO_UINT64>(this->m_ClusterSize)))
            {
                return false;
            }

            return ::MoMileFixedIntegerCheckedAddition64(
                ByteOffset,
                MO_FALSE,
                this->m_ClusterHeapByteOffset,
                RelativeBytes);
        }

        bool GetClusterAlignedSize(
            _In_ std::uint64_t DataLength,
            _Out_ PMO_UINT64 AlignedSize) const
        {
            if (0 == DataLength)
            {
                *AlignedSize = 0;
                return true;
            }

            MO_UINT64 ClusterSize64 =
                static_cast<MO_UINT64>(this->m_ClusterSize);
            MO_UINT64 Padded = 0;
            if (!::MoMileFixedIntegerCheckedAddition64(
                &Padded,
                MO_FALSE,
                DataLength,
                ClusterSize64 - 1ULL))
            {
                return false;
            }

            *AlignedSize = Padded & ~(ClusterSize64 - 1ULL);
            return true;
        }

        bool ReadFatEntry(
            _In_ std::uint32_t ClusterIndex,
            _Out_ PMO_UINT32 EntryValue)
        {
            if (!this->IsValidClusterIndex(ClusterIndex))
            {
                return false;
            }

            MO_UINT64 EntryByteOffsetInFat = 0;
            if (!::MoMileFixedIntegerCheckedMultiplication64(
                &EntryByteOffsetInFat,
                MO_FALSE,
                static_cast<MO_UINT64>(ClusterIndex),
                sizeof(std::uint32_t)))
            {
                return false;
            }

            MO_UINT64 EntryEndInFat = 0;
            if (!::MoMileFixedIntegerCheckedAddition64(
                &EntryEndInFat,
                MO_FALSE,
                EntryByteOffsetInFat,
                sizeof(std::uint32_t)) ||
                EntryEndInFat > this->m_ActiveFatByteLength)
            {
                return false;
            }

            MO_UINT64 SectorMask =
                ~static_cast<MO_UINT64>(this->m_SectorSize - 1U);
            MO_UINT64 SectorOffsetInFat = EntryByteOffsetInFat & SectorMask;
            MO_UINT64 AbsoluteSectorOffset = 0;
            if (!::MoMileFixedIntegerCheckedAddition64(
                &AbsoluteSectorOffset,
                MO_FALSE,
                this->m_ActiveFatByteOffset,
                SectorOffsetInFat))
            {
                return false;
            }

            if (AbsoluteSectorOffset != this->m_CachedFatSectorOffset)
            {
                if (this->m_CachedFatSector.size() != this->m_SectorSize)
                {
                    this->m_CachedFatSector.resize(this->m_SectorSize);
                }
                if (S_OK != this->ReadFileStream(
                    AbsoluteSectorOffset,
                    this->m_CachedFatSector.data(),
                    this->m_SectorSize))
                {
                    return false;
                }
                this->m_CachedFatSectorOffset = AbsoluteSectorOffset;
            }

            std::size_t OffsetInSector = static_cast<std::size_t>(
                EntryByteOffsetInFat - SectorOffsetInFat);
            *EntryValue = this->ReadUInt32(
                this->m_CachedFatSector.data() + OffsetInSector);
            return true;
        }

        bool BuildClusterList(
            _In_ std::uint32_t FirstCluster,
            _In_ bool NoFatChain,
            _In_ bool HasKnownLength,
            _In_ std::uint64_t DataLength,
            _Out_ std::vector<std::uint32_t>& Clusters)
        {
            Clusters.clear();

            if (HasKnownLength && 0 == DataLength)
            {
                return 0 == FirstCluster;
            }

            if (!this->IsValidClusterIndex(FirstCluster))
            {
                return false;
            }

            std::uint64_t NeededClusters = this->m_ClusterCount;
            if (HasKnownLength)
            {
                MO_UINT64 AlignedBytes = 0;
                if (!this->GetClusterAlignedSize(DataLength, &AlignedBytes))
                {
                    return false;
                }
                NeededClusters = AlignedBytes / this->m_ClusterSize;
                if (0 == NeededClusters ||
                    NeededClusters > this->m_ClusterCount)
                {
                    return false;
                }
            }

            if (NoFatChain)
            {
                if (!HasKnownLength)
                {
                    return false;
                }

                MO_UINT32 Count32 = static_cast<MO_UINT32>(NeededClusters);
                MO_UINT32 LastClusterOffset = 0;
                if (!::MoMileFixedIntegerCheckedAddition32(
                    &LastClusterOffset,
                    MO_FALSE,
                    FirstCluster - FPP_FIRST_DATA_CLUSTER,
                    Count32 - 1U) ||
                    LastClusterOffset >= this->m_ClusterCount)
                {
                    return false;
                }

                Clusters.reserve(Count32);
                for (std::uint32_t i = 0; i < Count32; ++i)
                {
                    Clusters.push_back(FirstCluster + i);
                }
                return true;
            }

            std::uint32_t CurrentCluster = FirstCluster;
            while (true)
            {
                if (!this->IsValidClusterIndex(CurrentCluster))
                {
                    return false;
                }
                if (Clusters.size() >= NeededClusters ||
                    Clusters.size() >= this->m_ClusterCount)
                {
                    return false;
                }

                Clusters.push_back(CurrentCluster);

                MO_UINT32 NextCluster = 0;
                if (!this->ReadFatEntry(CurrentCluster, &NextCluster))
                {
                    return false;
                }

                if (FPP_CLUSTER_BAD == NextCluster ||
                    FPP_CLUSTER_FREE == NextCluster)
                {
                    return false;
                }

                if (FPP_CLUSTER_LAST == NextCluster)
                {
                    if (HasKnownLength && Clusters.size() != NeededClusters)
                    {
                        return false;
                    }
                    break;
                }

                if (HasKnownLength && Clusters.size() == NeededClusters)
                {
                    break;
                }

                CurrentCluster = NextCluster;
            }

            return true;
        }

        bool TryInitializeBootRegion(
            _In_ std::uint32_t BootRegionSectorOffset)
        {
            MO_UINT64 BootSectorByteOffset = 0;
            if (!::MoMileFixedIntegerCheckedMultiplication64(
                &BootSectorByteOffset,
                MO_FALSE,
                static_cast<MO_UINT64>(BootRegionSectorOffset),
                sizeof(FPP_BOOT_SECTOR)))
            {
                return false;
            }

            FPP_BOOT_SECTOR BootSector = {};
            if (S_OK != this->ReadFileStream(
                BootSectorByteOffset,
                &BootSector,
                sizeof(FPP_BOOT_SECTOR)))
            {
                return false;
            }

            if (0 != std::memcmp(
                BootSector.Oem,
                FPP_FILESYSTEM_NAME,
                FPP_FILESYSTEM_NAME_LENGTH))
            {
                return false;
            }

            for (std::size_t i = 0; i < sizeof(BootSector.MustBeZero); ++i)
            {
                if (0 != BootSector.MustBeZero[i])
                {
                    return false;
                }
            }

            if (FPP_BOOT_SIGNATURE !=
                this->ReadUInt16(&BootSector.EndOfSectorSignature))
            {
                return false;
            }

            decltype(FPP_BOOT_SECTOR::FileSystemVersion) FileSystemVersion = {};
            FileSystemVersion.Value =
                this->ReadUInt16(&BootSector.FileSystemVersion.Value);
            std::uint8_t MinorRevision = FileSystemVersion.Version.Minor;
            std::uint8_t MajorRevision = FileSystemVersion.Version.Major;
            if (FPP_MAJOR_REVISION != MajorRevision || MinorRevision > 99)
            {
                return false;
            }

            std::uint8_t BytesPerSectorShift =
                this->ReadUInt8(&BootSector.BytesPerSectorShift);
            if (BytesPerSectorShift < FPP_MIN_BYTES_PER_SECTOR_SHIFT ||
                BytesPerSectorShift > FPP_MAX_BYTES_PER_SECTOR_SHIFT)
            {
                return false;
            }

            std::uint8_t SectorsPerClusterShift =
                this->ReadUInt8(&BootSector.SectorsPerClusterShift);
            if (SectorsPerClusterShift >
                (FPP_MAX_CLUSTER_SHIFT - BytesPerSectorShift))
            {
                return false;
            }

            std::uint32_t SectorSize = 1U << BytesPerSectorShift;
            std::uint32_t ClusterSize =
                1U << (BytesPerSectorShift + SectorsPerClusterShift);

            MO_UINT64 ActualRegionByteOffset = 0;
            if (!::MoMileFixedIntegerCheckedMultiplication64(
                &ActualRegionByteOffset,
                MO_FALSE,
                static_cast<MO_UINT64>(BootRegionSectorOffset),
                static_cast<MO_UINT64>(SectorSize)))
            {
                return false;
            }

            std::size_t ChecksummedBytes =
                static_cast<std::size_t>(SectorSize) *
                FPP_BOOT_CHECKSUM_SECTOR_INDEX;
            std::vector<std::uint8_t> BootRegionBuffer(
                ChecksummedBytes + SectorSize);
            if (S_OK != this->ReadFileStream(
                ActualRegionByteOffset,
                BootRegionBuffer.data(),
                BootRegionBuffer.size()))
            {
                return false;
            }

            if (ActualRegionByteOffset != BootSectorByteOffset)
            {
                std::memcpy(
                    &BootSector,
                    BootRegionBuffer.data(),
                    sizeof(FPP_BOOT_SECTOR));
                if (0 != std::memcmp(
                    BootSector.Oem,
                    FPP_FILESYSTEM_NAME,
                    FPP_FILESYSTEM_NAME_LENGTH) ||
                    FPP_BOOT_SIGNATURE !=
                        this->ReadUInt16(&BootSector.EndOfSectorSignature))
                {
                    return false;
                }
            }

            for (std::uint32_t Sector = 1; Sector <= 8; ++Sector)
            {
                std::size_t SignatureOffset =
                    static_cast<std::size_t>(Sector + 1U) * SectorSize -
                    sizeof(std::uint32_t);
                std::uint32_t ExtendedSignature = this->ReadUInt32(
                    BootRegionBuffer.data() + SignatureOffset);
                if (FPP_EXTENDED_BOOT_SIGNATURE != ExtendedSignature)
                {
                    return false;
                }
            }

            std::uint32_t CalculatedChecksum = ::ComputeBootChecksum(
                BootRegionBuffer.data(),
                ChecksummedBytes);
            std::uint32_t StoredChecksum = this->ReadUInt32(
                BootRegionBuffer.data() + ChecksummedBytes);
            if (CalculatedChecksum != StoredChecksum)
            {
                return false;
            }

            std::uint8_t NumberOfFats =
                this->ReadUInt8(&BootSector.NumberOfFats);
            if (1 != NumberOfFats && 2 != NumberOfFats)
            {
                return false;
            }

            decltype(FPP_BOOT_SECTOR::ExtendedFlags) ExtendedFlags = {};
            ExtendedFlags.Value =
                this->ReadUInt16(&BootSector.ExtendedFlags.Value);
            std::uint8_t ActiveFatIndex = static_cast<std::uint8_t>(
                ExtendedFlags.Flags.UseSecondaryFat);
            if (0 != ActiveFatIndex && 2 != NumberOfFats)
            {
                return false;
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
                return false;
            }

            MO_UINT64 AllFatsSectors = 0;
            MO_UINT64 FatRegionEndSector = 0;
            if (!::MoMileFixedIntegerCheckedMultiplication64(
                &AllFatsSectors,
                MO_FALSE,
                static_cast<MO_UINT64>(FatLength),
                static_cast<MO_UINT64>(NumberOfFats)) ||
                !::MoMileFixedIntegerCheckedAddition64(
                    &FatRegionEndSector,
                    MO_FALSE,
                    static_cast<MO_UINT64>(FatOffset),
                    AllFatsSectors) ||
                FatRegionEndSector > ClusterHeapOffset)
            {
                return false;
            }

            std::uint64_t ActiveFatSectorOffset =
                static_cast<std::uint64_t>(FatOffset) +
                static_cast<std::uint64_t>(ActiveFatIndex) *
                static_cast<std::uint64_t>(FatLength);
            MO_UINT64 ActiveFatByteOffset = 0;
            MO_UINT64 ActiveFatByteLength = 0;
            MO_UINT64 RequiredFatEntries =
                static_cast<MO_UINT64>(ClusterCount) +
                FPP_FIRST_DATA_CLUSTER;
            MO_UINT64 RequiredFatBytes = 0;
            if (!::MoMileFixedIntegerCheckedMultiplication64(
                &ActiveFatByteOffset,
                MO_FALSE,
                ActiveFatSectorOffset,
                static_cast<MO_UINT64>(SectorSize)) ||
                !::MoMileFixedIntegerCheckedMultiplication64(
                    &ActiveFatByteLength,
                    MO_FALSE,
                    static_cast<MO_UINT64>(FatLength),
                    static_cast<MO_UINT64>(SectorSize)) ||
                !::MoMileFixedIntegerCheckedMultiplication64(
                    &RequiredFatBytes,
                    MO_FALSE,
                    RequiredFatEntries,
                    sizeof(std::uint32_t)) ||
                RequiredFatBytes > ActiveFatByteLength)
            {
                return false;
            }

            MO_UINT64 ClusterHeapByteOffset = 0;
            MO_UINT64 ClusterHeapByteSize = 0;
            MO_UINT64 MinimumDataEnd = 0;
            if (!::MoMileFixedIntegerCheckedMultiplication64(
                &ClusterHeapByteOffset,
                MO_FALSE,
                static_cast<MO_UINT64>(ClusterHeapOffset),
                static_cast<MO_UINT64>(SectorSize)) ||
                !::MoMileFixedIntegerCheckedMultiplication64(
                    &ClusterHeapByteSize,
                    MO_FALSE,
                    static_cast<MO_UINT64>(ClusterCount),
                    static_cast<MO_UINT64>(ClusterSize)) ||
                !::MoMileFixedIntegerCheckedAddition64(
                    &MinimumDataEnd,
                    MO_FALSE,
                    ClusterHeapByteOffset,
                    ClusterHeapByteSize))
            {
                return false;
            }

            if (ClusterHeapByteOffset >= this->m_StreamSize)
            {
                return false;
            }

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
            this->m_ActiveFatByteOffset = ActiveFatByteOffset;
            this->m_ActiveFatByteLength = ActiveFatByteLength;
            this->m_ClusterHeapByteOffset = ClusterHeapByteOffset;
            this->m_HeadersSize = ClusterHeapByteOffset;
            this->m_PhysicalSize = PhysicalSize;

            return this->IsValidClusterIndex(this->m_FirstClusterOfRoot);
        }

        bool ComputeFreeSpaceFromBitmap(
            _In_ const FPP_BITMAP_RECORD& BitmapRecord)
        {
            std::uint32_t StartingCluster =
                this->ReadUInt32(&BitmapRecord.StartingCluster);
            std::int64_t SignedBitmapSize =
                this->ReadInt64(&BitmapRecord.Size);
            if (SignedBitmapSize <= 0)
            {
                return false;
            }

            std::uint64_t BitmapSize =
                static_cast<std::uint64_t>(SignedBitmapSize);
            std::uint64_t RequiredBitmapBytes =
                (static_cast<std::uint64_t>(this->m_ClusterCount) + 7ULL) /
                8ULL;
            if (BitmapSize < RequiredBitmapBytes)
            {
                return false;
            }

            std::vector<std::uint32_t> BitmapClusters;
            if (!this->BuildClusterList(
                StartingCluster,
                false,
                true,
                BitmapSize,
                BitmapClusters))
            {
                return false;
            }

            std::vector<std::uint8_t> ClusterBuffer(this->m_ClusterSize);
            std::uint32_t RemainingClustersToCheck = this->m_ClusterCount;
            std::uint64_t FreeClusters = 0;

            for (std::uint32_t ClusterIndex : BitmapClusters)
            {
                if (0 == RemainingClustersToCheck)
                {
                    break;
                }

                MO_UINT64 ClusterOffset = 0;
                if (!this->GetClusterByteOffset(ClusterIndex, &ClusterOffset))
                {
                    return false;
                }
                if (S_OK != this->ReadFileStream(
                    ClusterOffset,
                    ClusterBuffer.data(),
                    ClusterBuffer.size()))
                {
                    return false;
                }

                for (std::size_t i = 0;
                    i < ClusterBuffer.size() && RemainingClustersToCheck > 0;
                    ++i)
                {
                    std::uint8_t BitsInThisByte =
                        RemainingClustersToCheck >= 8U
                        ? 8U
                        : static_cast<std::uint8_t>(RemainingClustersToCheck);
                    FreeClusters += ::CountZeroBitsInByte(
                        ClusterBuffer[i],
                        BitsInThisByte);
                    RemainingClustersToCheck -= BitsInThisByte;
                }
            }

            if (0 != RemainingClustersToCheck)
            {
                return false;
            }

            MO_UINT64 CalculatedFreeSpace = 0;
            if (!::MoMileFixedIntegerCheckedMultiplication64(
                &CalculatedFreeSpace,
                MO_FALSE,
                FreeClusters,
                static_cast<MO_UINT64>(this->m_ClusterSize)))
            {
                return false;
            }

            this->m_FreeSpace = CalculatedFreeSpace;
            return true;
        }

        bool EnumerateDirectory(
            _In_ std::uint32_t FirstCluster,
            _In_ bool NoFatChain,
            _In_ bool HasKnownLength,
            _In_ std::uint64_t DataLength,
            _In_ bool IsRootDirectory,
            _In_ std::wstring const& ParentPath,
            _Inout_ std::set<std::uint32_t>& VisitedDirectories,
            _In_opt_ IArchiveOpenCallback* OpenCallback)
        {
            if (HasKnownLength && DataLength > FPP_MAX_DIRECTORY_SIZE)
            {
                return false;
            }

            std::vector<std::uint32_t> DirectoryClusters;
            if (!this->BuildClusterList(
                FirstCluster,
                NoFatChain,
                HasKnownLength,
                DataLength,
                DirectoryClusters))
            {
                return false;
            }

            MO_UINT64 TotalClusterBytes = 0;
            if (!::MoMileFixedIntegerCheckedMultiplication64(
                &TotalClusterBytes,
                MO_FALSE,
                static_cast<MO_UINT64>(DirectoryClusters.size()),
                static_cast<MO_UINT64>(this->m_ClusterSize)) ||
                TotalClusterBytes > FPP_MAX_DIRECTORY_SIZE)
            {
                return false;
            }

            std::uint64_t EffectiveBytes = HasKnownLength
                ? (std::min)(
                    DataLength,
                    static_cast<std::uint64_t>(TotalClusterBytes))
                : static_cast<std::uint64_t>(TotalClusterBytes);
            std::size_t TotalEntries = static_cast<std::size_t>(
                EffectiveBytes / sizeof(FPP_DIRENT));

            std::vector<FPP_DIRENT> Entries(TotalEntries);
            std::size_t EntriesRead = 0;
            std::size_t EntriesPerCluster =
                this->m_ClusterSize / sizeof(FPP_DIRENT);

            for (std::uint32_t ClusterIndex : DirectoryClusters)
            {
                if (EntriesRead >= TotalEntries)
                {
                    break;
                }

                MO_UINT64 ClusterOffset = 0;
                if (!this->GetClusterByteOffset(ClusterIndex, &ClusterOffset))
                {
                    return false;
                }

                std::size_t CountThisCluster = (std::min)(
                    EntriesPerCluster,
                    TotalEntries - EntriesRead);
                if (S_OK != this->ReadFileStream(
                    ClusterOffset,
                    &Entries[EntriesRead],
                    CountThisCluster * sizeof(FPP_DIRENT)))
                {
                    return false;
                }
                EntriesRead += CountThisCluster;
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
                    return false;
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
                        return false;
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
                        if (!this->ComputeFreeSpaceFromBitmap(BitmapRecord))
                        {
                            return false;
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
                        return false;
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
                        return false;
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
                        return false;
                    }

                    std::size_t NameEntryCount =
                        (static_cast<std::size_t>(NameLength) +
                            FPP_FILE_NAME_CHARS_PER_ENTRY - 1U) /
                        FPP_FILE_NAME_CHARS_PER_ENTRY;
                    if ((1U + NameEntryCount) > SecondaryCount)
                    {
                        return false;
                    }

                    std::int64_t SignedValidLength =
                        this->ReadInt64(&StreamRecord.ValidDataLength);
                    std::int64_t SignedFileSize =
                        this->ReadInt64(&StreamRecord.FileSize);
                    if (SignedValidLength < 0 ||
                        SignedFileSize < 0 ||
                        SignedValidLength > SignedFileSize)
                    {
                        return false;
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

                    if (0 == FileSize && 0 != StreamFirstCluster)
                    {
                        return false;
                    }
                    if (StreamNoFatChain &&
                        (0 == FileSize ||
                            !this->IsValidClusterIndex(StreamFirstCluster)))
                    {
                        return false;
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
                        return false;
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
                            return false;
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

                    MO_UINT64 PackSize = 0;
                    if (!IsDirectory &&
                        !this->GetClusterAlignedSize(FileSize, &PackSize))
                    {
                        return false;
                    }

                    ExFatItem Item;
                    Item.Path = ParentPath.empty()
                        ? FileName
                        : (ParentPath + L"\\" + FileName);
                    Item.IsDirectory = IsDirectory;
                    Item.NoFatChain = StreamNoFatChain;
                    Item.Attributes = Attributes;
                    Item.FirstCluster = StreamFirstCluster;
                    Item.FileSize = IsDirectory ? 0 : FileSize;
                    Item.ValidDataLength = IsDirectory ? 0 : ValidDataLength;
                    Item.PackSize = PackSize;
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
                        return false;
                    }
                    this->m_Items.push_back(Item);

                    if (OpenCallback && 0 == (this->m_Items.size() & 0xFFU))
                    {
                        UINT64 Files = this->m_Items.size();
                        if (FAILED(OpenCallback->SetCompleted(
                            &Files,
                            nullptr)))
                        {
                            return false;
                        }
                    }

                    if (IsDirectory && 0 != StreamFirstCluster)
                    {
                        if (!this->IsValidClusterIndex(StreamFirstCluster) ||
                            !VisitedDirectories.insert(
                                StreamFirstCluster).second)
                        {
                            return false;
                        }

                        if (!this->EnumerateDirectory(
                            StreamFirstCluster,
                            StreamNoFatChain,
                            0 != FileSize,
                            FileSize,
                            false,
                            Item.Path,
                            VisitedDirectories,
                            OpenCallback))
                        {
                            return false;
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
                        return false;
                    }
                    Index += SecondaryCount;
                    continue;
                }

                // Unrecognized critical primary or stray secondary entry.
                return false;
            }

            return true;
        }

        static bool WriteOutputStream(
            _In_opt_ ISequentialOutStream* OutputStream,
            _In_ const std::uint8_t* Data,
            _In_ std::size_t Size)
        {
            if (!OutputStream)
            {
                return true;
            }

            std::size_t WrittenTotal = 0;
            while (WrittenTotal < Size)
            {
                UINT32 Chunk = static_cast<UINT32>(
                    (std::min)(
                        Size - WrittenTotal,
                        static_cast<std::size_t>(1U << 30)));
                UINT32 Processed = 0;
                if (FAILED(OutputStream->Write(
                    Data + WrittenTotal,
                    Chunk,
                    &Processed)) ||
                    0 == Processed)
                {
                    return false;
                }
                WrittenTotal += Processed;
            }

            return true;
        }

    public:

        ExFat()
        {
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
                    if (FAILED(this->m_FileStream->Seek(
                        0,
                        STREAM_SEEK_END,
                        &StreamSize)))
                    {
                        break;
                    }
                    this->m_StreamSize = StreamSize;

                    if (this->m_StreamSize <
                        (FPP_MINIMUM_FAT_OFFSET * sizeof(FPP_BOOT_SECTOR)))
                    {
                        break;
                    }

                    if (!this->TryInitializeBootRegion(
                        FPP_MAIN_BOOT_SECTOR_OFFSET) &&
                        !this->TryInitializeBootRegion(
                            FPP_BACKUP_BOOT_SECTOR_OFFSET))
                    {
                        break;
                    }

                    if (OpenCallback)
                    {
                        UINT64 TotalBytes = this->m_PhysicalSize;
                        OpenCallback->SetTotal(nullptr, &TotalBytes);
                    }

                    std::set<std::uint32_t> VisitedDirectories;
                    VisitedDirectories.insert(this->m_FirstClusterOfRoot);

                    if (!this->EnumerateDirectory(
                        this->m_FirstClusterOfRoot,
                        false,
                        false,
                        0,
                        true,
                        L"",
                        VisitedDirectories,
                        OpenCallback))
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
            this->m_ActiveFatByteLength = 0;
            this->m_ActiveFatByteOffset = 0;
            this->m_FreeSpace = 0;
            this->m_HeadersSize = 0;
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
            else if (0 != NumItems && !Indices)
            {
                return E_INVALIDARG;
            }

            MO_UINT64 TotalSize = 0;
            for (UINT32 i = 0; i < NumItems; ++i)
            {
                UINT32 ActualIndex = AllFilesMode ? i : Indices[i];
                if (!(ActualIndex < this->m_Items.size()))
                {
                    return E_INVALIDARG;
                }
                ExFatItem const& Information = this->m_Items[ActualIndex];
                if (!Information.IsDirectory)
                {
                    if (!::MoMileFixedIntegerCheckedAddition64(
                        &TotalSize,
                        MO_FALSE,
                        TotalSize,
                        Information.FileSize))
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

            std::vector<std::uint8_t> Buffer;
            try
            {
                Buffer.resize(g_ExtractBufferSize);
            }
            catch (const std::bad_alloc&)
            {
                return E_OUTOFMEMORY;
            }

            INT32 AskMode = TestMode
                ? SevenZipExtractAskModeTest
                : SevenZipExtractAskModeExtract;

            UINT64 Completed = 0;

            for (UINT32 i = 0; i < NumItems; ++i)
            {
                hr = ExtractCallback->SetCompleted(&Completed);
                if (FAILED(hr))
                {
                    return hr;
                }

                UINT32 ActualIndex = AllFilesMode ? i : Indices[i];
                ExFatItem const& Information = this->m_Items[ActualIndex];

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

                if (Information.IsDirectory)
                {
                    if (OutputStream)
                    {
                        OutputStream->Release();
                        OutputStream = nullptr;
                    }
                    hr = ExtractCallback->PrepareOperation(AskMode);
                    if (FAILED(hr))
                    {
                        return hr;
                    }
                    hr = ExtractCallback->SetOperationResult(
                        SevenZipExtractOperationResultSuccess);
                    if (FAILED(hr))
                    {
                        return hr;
                    }
                    continue;
                }

                if (!TestMode && !OutputStream)
                {
                    MO_UINT64 NextCompleted = Completed;
                    if (!::MoMileFixedIntegerCheckedAddition64(
                        &NextCompleted,
                        MO_FALSE,
                        NextCompleted,
                        Information.FileSize))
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

                SEVENZIP_EXTRACT_OPERATION_RESULT OperationResult =
                    SevenZipExtractOperationResultDataError;

                std::vector<std::uint32_t> FileClusters;
                if (this->BuildClusterList(
                    Information.FirstCluster,
                    Information.NoFatChain,
                    true,
                    Information.FileSize,
                    FileClusters))
                {
                    bool StreamOk = true;
                    std::uint64_t RemainingValid = Information.ValidDataLength;

                    for (std::uint32_t ClusterIndex : FileClusters)
                    {
                        if (0 == RemainingValid)
                        {
                            break;
                        }

                        MO_UINT64 ClusterOffset = 0;
                        if (!this->GetClusterByteOffset(
                            ClusterIndex,
                            &ClusterOffset))
                        {
                            StreamOk = false;
                            break;
                        }

                        std::uint64_t BytesInCluster = (std::min)(
                            RemainingValid,
                            static_cast<std::uint64_t>(this->m_ClusterSize));
                        std::uint64_t ClusterDone = 0;

                        while (ClusterDone < BytesInCluster)
                        {
                            std::size_t Chunk = static_cast<std::size_t>(
                                (std::min)(
                                    BytesInCluster - ClusterDone,
                                    static_cast<std::uint64_t>(Buffer.size())));
                            if (S_OK != this->ReadFileStream(
                                ClusterOffset + ClusterDone,
                                Buffer.data(),
                                Chunk))
                            {
                                StreamOk = false;
                                break;
                            }

                            if (!WriteOutputStream(
                                OutputStream,
                                Buffer.data(),
                                Chunk))
                            {
                                StreamOk = false;
                                break;
                            }

                            ClusterDone += Chunk;
                            Completed += Chunk;
                            hr = ExtractCallback->SetCompleted(&Completed);
                            if (FAILED(hr))
                            {
                                if (OutputStream)
                                {
                                    OutputStream->Release();
                                }
                                return hr;
                            }
                        }

                        if (!StreamOk)
                        {
                            break;
                        }

                        RemainingValid -= BytesInCluster;
                    }

                    if (StreamOk &&
                        Information.ValidDataLength < Information.FileSize)
                    {
                        std::uint64_t ZeroTailRemaining =
                            Information.FileSize - Information.ValidDataLength;
                        std::memset(Buffer.data(), 0, Buffer.size());

                        while (ZeroTailRemaining > 0)
                        {
                            std::size_t Chunk = static_cast<std::size_t>(
                                (std::min)(
                                    ZeroTailRemaining,
                                    static_cast<std::uint64_t>(Buffer.size())));
                            if (!WriteOutputStream(
                                OutputStream,
                                Buffer.data(),
                                Chunk))
                            {
                                StreamOk = false;
                                break;
                            }

                            ZeroTailRemaining -= Chunk;
                            Completed += Chunk;
                            hr = ExtractCallback->SetCompleted(&Completed);
                            if (FAILED(hr))
                            {
                                if (OutputStream)
                                {
                                    OutputStream->Release();
                                }
                                return hr;
                            }
                        }
                    }

                    if (StreamOk)
                    {
                        OperationResult =
                            SevenZipExtractOperationResultSuccess;
                    }
                }

                if (OutputStream)
                {
                    OutputStream->Release();
                    OutputStream = nullptr;
                }

                hr = ExtractCallback->SetOperationResult(OperationResult);
                if (FAILED(hr))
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
                Value->uhVal.QuadPart = this->m_HeadersSize;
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
