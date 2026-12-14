/*
 * PROJECT:    NanaZip
 * FILE:       NanaZip.Codecs.Archive.StorageSpaces.cpp
 * PURPOSE:    Implementation for Windows Storage Spaces image readonly support
 *
 * LICENSE:    The MIT License
 *
 * MAINTAINER: MouriNaruto (Kenji.Mouri@outlook.com)
 */

#include "NanaZip.Codecs.h"

#include "NanaZip.Codecs.SevenZipWrapper.h"
#include "NanaZip.Codecs.Specification.StorageSpaces.h"

#include <Mile.Helpers.CppBase.h>
#include <Mile.Mobility.Utilities.FixedInteger.h>

#include <algorithm>
#include <climits>
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace
{
    const std::uint32_t g_BufferSize = 1U << 16;
    const std::uint32_t g_MaximumStoreSize = 64U << 20;
    const std::size_t g_MaximumDiskNameLength = 200;
    const std::size_t g_GuidStringSize = 39;

    // Disk image hints follow the VHDX handler in HandlerCont.cpp.
    const std::uint8_t g_GptSignature[] =
    {
        'E', 'F', 'I', ' ', 'P', 'A', 'R', 'T', 0, 0, 1, 0
    };

    struct PropertyItem
    {
        PROPID Property;
        VARTYPE Type;
    };

    const PropertyItem g_ArchivePropertyItems[] =
    {
        { SevenZipArchivePhysicalSize, VT_UI8 },
        { SevenZipArchiveSectorSize, VT_UI4 },
        { SevenZipArchiveVolumeName, VT_BSTR },
        { SevenZipArchiveId, VT_BSTR },
    };

    const std::size_t g_ArchivePropertyItemsCount =
        sizeof(g_ArchivePropertyItems) / sizeof(*g_ArchivePropertyItems);

    const PropertyItem g_PropertyItems[] =
    {
        { SevenZipArchivePath, VT_BSTR },
        { SevenZipArchiveIsDirectory, VT_BOOL },
        { SevenZipArchiveSize, VT_UI8 },
        { SevenZipArchivePackSize, VT_UI8 },
        { SevenZipArchiveCharacteristics, VT_BSTR },
        { SevenZipArchiveId, VT_BSTR },
    };

    const std::size_t g_PropertyItemsCount =
        sizeof(g_PropertyItems) / sizeof(*g_PropertyItems);

    struct StorageSpacesRange
    {
        std::uint64_t Offset = 0;
        std::uint64_t Size = 0;
    };

    struct StorageSpacesDisk
    {
        MO_GUID Id = {};
        std::wstring Path;
        std::uint64_t Size = 0;
        std::uint64_t SlabSize = 0;
        std::uint64_t MappedSize = 0;
        std::uint32_t Interleave = 0;
        std::uint32_t SlotCount = 0;
        bool Thin = false;
        // Logical boundary to member offset. Zero denotes a thin hole.
        std::map<std::uint64_t, std::uint64_t> BlockOffsets;
    };

    struct StorageSpacesExtent
    {
        std::uint64_t Size = 0;
        std::uint64_t SpaceOffset = 0;
        std::uint32_t SpaceRecordId = 0;
        std::uint32_t DriveRecordId = 0;
    };

    struct StorageSpacesConfiguration
    {
        MO_GUID DriveId = {};
        std::uint32_t DriveRecordId = 0;
        std::uint64_t ReservedSize = 0;
        std::uint64_t AllocationUnit = SDB_DEFAULT_ALLOCATION_UNIT;
        std::uint64_t BytesRead = 0;
        std::set<std::uint32_t> RecordIds;
        std::vector<StorageSpacesRange> Regions;
        std::map<std::uint32_t, StorageSpacesDisk> Disks;
        std::map<std::uint64_t, StorageSpacesExtent> Extents;
        const StorageSpacesDisk* ConfigurationSpace = nullptr;
        std::map<std::uint32_t, const StorageSpacesDisk*> Slots;
    };

    struct StorageSpacesRecord
    {
        const std::uint8_t* Data = nullptr;
        std::size_t Size = 0;
    };

    std::uint32_t ComputeCrc32(
        _In_ const void* Buffer,
        _In_ std::size_t Size)
    {
        static const std::uint32_t CrcTable[16] =
        {
            0x00000000U, 0x1DB71064U, 0x3B6E20C8U, 0x26D930ACU,
            0x76DC4190U, 0x6B6B51F4U, 0x4DB26158U, 0x5005713CU,
            0xEDB88320U, 0xF00F9344U, 0xD6D6A3E8U, 0xCB61B38CU,
            0x9B64C2B0U, 0x86D3D2D4U, 0xA00AE278U, 0xBDBDF21CU,
        };

        std::uint32_t Crc = UINT32_MAX;
        const std::uint8_t* Data = static_cast<const std::uint8_t*>(Buffer);
        for (std::size_t Index = 0; Index < Size; ++Index)
        {
            Crc ^= Data[Index];
            Crc = (Crc >> 4) ^ CrcTable[Crc & 15];
            Crc = (Crc >> 4) ^ CrcTable[Crc & 15];
        }
        return ~Crc;
    }
}

namespace NanaZip::Codecs::Archive
{
    struct StorageSpaces : public Mile::ComObject<
        StorageSpaces,
        IInArchive,
        IInArchiveGetStream,
        IInStream>
    {
    private:

        IInStream* m_FileStream = nullptr;
        bool m_IsInitialized = false;
        std::uint64_t m_PhysicalSize = 0;
        std::uint32_t m_SectorSize = 0;
        MO_GUID m_PoolId = {};
        std::wstring m_VolumeName;
        std::vector<StorageSpacesDisk> m_Items;
        std::mutex m_Lock;
        std::uint32_t m_StreamIndex = 0;
        std::uint64_t m_StreamPosition = 0;

    private:

        std::uint8_t ReadUInt8(
            _In_ const void* BaseAddress)
        {
            return ::MoMileFixedIntegerRead8(BaseAddress);
        }

        std::uint16_t ReadUInt16(
            _In_ const void* BaseAddress)
        {
            return ::MoMileFixedIntegerReadBigEndian16(BaseAddress);
        }

        std::uint32_t ReadUInt32(
            _In_ const void* BaseAddress)
        {
            return ::MoMileFixedIntegerReadBigEndian32(BaseAddress);
        }

        std::uint64_t ReadUInt64(
            _In_ const void* BaseAddress)
        {
            return ::MoMileFixedIntegerReadBigEndian64(BaseAddress);
        }

        MO_GUID ReadGuid(_In_ const std::uint8_t* Data)
        {
            MO_GUID Id = {};
            Id.Data1 = this->ReadUInt32(Data);
            Id.Data2 = this->ReadUInt16(Data + offsetof(MO_GUID, Data2));
            Id.Data3 = this->ReadUInt16(Data + offsetof(MO_GUID, Data3));
            Data += offsetof(MO_GUID, Data4);
            for (std::size_t Index = 0; Index < sizeof(Id.Data4); ++Index)
            {
                Id.Data4[Index] = this->ReadUInt8(Data + Index);
            }
            return Id;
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

        HRESULT ReadHeader(
            _In_ std::uint64_t Offset,
            _In_ const char* Signature,
            _Out_ PBYTE Data)
        {
            HRESULT hr = this->ReadFileStream(Offset, Data, SC_HEADER_SIZE);
            if (S_OK != hr)
            {
                return hr;
            }

            SC_HEADER Header = {};
            std::memcpy(&Header, Data, sizeof(Header));
            if (std::memcmp(Data, Signature, sizeof(Header.Signature)) ||
                SC_HEADER_SIZE != this->ReadUInt16(&Header.Size))
            {
                return S_FALSE;
            }
            std::memset(
                Data + offsetof(SC_HEADER, CheckSum),
                0,
                sizeof(Header.CheckSum));
            return ::ComputeCrc32(Data, SC_HEADER_SIZE) ==
                this->ReadUInt32(&Header.CheckSum) ? S_OK : S_FALSE;
        }

        const std::uint8_t* ReadFields(
            StorageSpacesRecord& Record,
            _In_ std::size_t Size)
        {
            if (Size > Record.Size)
            {
                return nullptr;
            }
            const std::uint8_t* Data = Record.Data;
            Record.Data += Size;
            Record.Size -= Size;
            return Data;
        }

        // A variable integer starts with its byte count, including zero.
        bool ReadVariableUInt64(
            StorageSpacesRecord& Record,
            std::uint64_t& Value)
        {
            if (!Record.Size)
            {
                return false;
            }
            std::uint8_t Width = this->ReadUInt8(Record.Data);
            if (Width > sizeof(Value) || Width >= Record.Size)
            {
                return false;
            }
            Value = 0;
            for (std::size_t Index = 1; Index <= Width; ++Index)
            {
                Value <<= CHAR_BIT;
                Value |= this->ReadUInt8(Record.Data + Index);
            }
            Record.Data += Width + 1;
            Record.Size -= Width + 1;
            return true;
        }

        bool ReadVariableUInt32(
            StorageSpacesRecord& Record,
            std::uint32_t& Value)
        {
            std::uint64_t Number = 0;
            if (!Record.Size ||
                this->ReadUInt8(Record.Data) > sizeof(Value) ||
                !this->ReadVariableUInt64(Record, Number))
            {
                return false;
            }
            Value = static_cast<std::uint32_t>(Number);
            return true;
        }

        bool ReadString(
            StorageSpacesRecord& Record,
            _Out_opt_ std::wstring* Text = nullptr)
        {
            const std::uint8_t* Data = this->ReadFields(
                Record,
                sizeof(std::uint16_t));
            if (!Data)
            {
                return false;
            }
            std::size_t Size = this->ReadUInt16(Data) * sizeof(std::uint16_t);
            if (!Size)
            {
                return true;
            }
            Data = this->ReadFields(Record, Size);
            if (!Data || this->ReadUInt16(Data + Size - sizeof(std::uint16_t)))
            {
                return false;
            }
            if (Text)
            {
                while (std::uint16_t Code = this->ReadUInt16(Data))
                {
                    Text->push_back(static_cast<wchar_t>(Code));
                    Data += sizeof(Code);
                }
            }
            return true;
        }

        bool ReadPool(
            StorageSpacesRecord& Record,
            _In_ std::uint8_t Version,
            StorageSpacesConfiguration& Pool)
        {
            const std::uint8_t* Data = this->ReadFields(
                Record,
                sizeof(MO_GUID));
            if (!Data ||
                this->m_SectorSize ||
                Version > SDB_POOL_MAX_VERSION ||
                this->ReadGuid(Data) != this->m_PoolId ||
                !this->ReadString(Record, &this->m_VolumeName) ||
                !this->ReadString(Record))
            {
                return false;
            }

            // The byte after Flags is reserved in v1/v2 and absent in v3.
            const std::size_t SectorOffset = sizeof(std::uint16_t) +
                (3 != Version);
            // Sector shifts, threshold, RapidRegeneration, RetireMissingDrives.
            Data = this->ReadFields(
                Record,
                SectorOffset + 3 + (Version >= 7) + (Version >= 3));
            std::uint16_t Mask = Version < 8
                ? SDB_POOL_FLAG_MASK_V1
                : Version < 11 ? SDB_POOL_FLAG_MASK_V8 : SDB_POOL_FLAG_MASK_V11;
            if (!Data || (this->ReadUInt16(Data) & ~Mask))
            {
                return false;
            }
            if (Version >= 4)
            {
                std::uint8_t CompatibleVersion = this->ReadUInt8(
                    Data + sizeof(std::uint16_t));
                if (!CompatibleVersion ||
                    CompatibleVersion > SC_MAX_COMPATIBLE_VERSION)
                {
                    return false;
                }
            }
            std::uint8_t Logical = this->ReadUInt8(Data + SectorOffset);
            std::uint8_t Physical = this->ReadUInt8(Data + SectorOffset + 1);
            if (Logical < SC_MIN_LOGICAL_SECTOR_SHIFT ||
                Logical > SC_MAX_LOGICAL_SECTOR_SHIFT ||
                Physical < SC_MIN_PHYSICAL_SECTOR_SHIFT ||
                Physical >= sizeof(std::uint32_t) * CHAR_BIT)
            {
                return false;
            }
            this->m_SectorSize = 1U << Logical;
            if (Version >= SDB_POOL_ALLOCATION_UNIT_VERSION)
            {
                Data = this->ReadFields(Record, sizeof(Pool.AllocationUnit));
                if (!Data)
                {
                    return false;
                }
                Pool.AllocationUnit = this->ReadUInt64(Data);
                if (Pool.AllocationUnit < SDB_MIN_ALLOCATION_UNIT ||
                    Pool.AllocationUnit > INT64_MAX ||
                    (Pool.AllocationUnit & (Pool.AllocationUnit - 1)))
                {
                    return false;
                }
            }

            // Each space carries its own layout. The remaining pool defaults,
            // security descriptor and resiliency templates are not needed.
            return true;
        }

        bool ReadDrive(
            StorageSpacesRecord& Record,
            _In_ std::uint8_t Version,
            _In_ std::uint32_t Id,
            StorageSpacesConfiguration& Pool)
        {
            const std::uint8_t* Data = this->ReadFields(
                Record,
                sizeof(MO_GUID));
            if (!Id ||
                Pool.DriveRecordId ||
                Version > SDB_DRIVE_MAX_VERSION ||
                !Data ||
                this->ReadGuid(Data) != Pool.DriveId ||
                !this->ReadString(Record) ||
                !this->ReadString(Record))
            {
                return false;
            }
            Pool.DriveRecordId = Id;
            Data = this->ReadFields(Record, sizeof(std::uint16_t) + 1);
            if (!Data)
            {
                return false;
            }
            std::uint16_t Flags = this->ReadUInt16(Data);
            std::uint8_t Usage = this->ReadUInt8(Data + sizeof(Flags));
            // Before v3 the configuration flag was implicit.
            std::uint16_t Required = Version < 3 ? 0 : SDB_DRIVE_FLAG_CONFIG;
            if ((Flags & ~SDB_DRIVE_FLAG_MASK_V1) != Required ||
                !Usage ||
                Usage >= SpDriveUsageMax)
            {
                return false;
            }
            if (Version >= 6)
            {
                for (std::size_t Index = 0;
                    Index < SDB_DRIVE_EXTRA_STRING_COUNT;
                    ++Index)
                {
                    if (!this->ReadString(Record))
                    {
                        return false;
                    }
                }
                if (!this->ReadFields(Record, 1))
                {
                    return false;
                }
            }
            if (Version >= 2)
            {
                Data = this->ReadFields(Record, 1);
                if (!Data || this->ReadUInt8(Data) >= ScMediaTypeMax)
                {
                    return false;
                }
            }
            if (Version >= 6 && !this->ReadFields(Record, 2 * sizeof(MO_GUID)))
            {
                return false;
            }
            std::uint64_t DriveSize = 0;
            if (Version >= 5 && !this->ReadVariableUInt64(Record, DriveSize))
            {
                return false;
            }
            if (Version >= SDB_DRIVE_BYTE_CAPACITY_VERSION &&
                (DriveSize < this->m_PhysicalSize ||
                    DriveSize > INT64_MAX))
            {
                return false;
            }

            if (Version >= SDB_DRIVE_REGIONS_VERSION)
            {
                std::uint32_t Count = 0;
                if (!this->ReadVariableUInt32(Record, Count) ||
                    !Count ||
                    Count > SDB_MAX_DRIVE_REGIONS)
                {
                    return false;
                }
                Pool.Regions.resize(Count);
                for (StorageSpacesRange& Region : Pool.Regions)
                {
                    Data = this->ReadFields(Record, 2 * sizeof(std::uint64_t));
                    if (!Data)
                    {
                        return false;
                    }
                    Region.Offset = this->ReadUInt64(Data);
                    Region.Size = this->ReadUInt64(
                        Data + sizeof(Region.Offset));
                }
            }
            else
            {
                Pool.Regions.resize(1);
                StorageSpacesRange& Region = Pool.Regions[0];
                Region.Offset = SDB_DRIVE_DEFAULT_OFFSET;
                if (!this->ReadVariableUInt64(Record, Region.Size) ||
                    (Version >= SDB_DRIVE_DATA_OFFSET_VERSION &&
                        !this->ReadVariableUInt64(Record, Region.Offset)))
                {
                    return false;
                }
                if (Version < SDB_DRIVE_BYTE_CAPACITY_VERSION &&
                    !::MoMileFixedIntegerCheckedMultiplication64(
                        &Region.Size,
                        MO_FALSE,
                        Region.Size,
                        SDB_DEFAULT_ALLOCATION_UNIT))
                {
                    return false;
                }
                if (SDB_DRIVE_DEFAULT_OFFSET == Region.Offset)
                {
                    Region.Offset = Pool.ReservedSize;
                    return Region.Size &&
                        Region.Size <= this->m_PhysicalSize - Region.Offset;
                }
            }

            // Absolute addresses require a unique member origin.
            std::uint64_t End = 0;
            for (StorageSpacesRange const& Region : Pool.Regions)
            {
                if (!Region.Size ||
                    Region.Offset < End ||
                    Region.Offset > DriveSize ||
                    Region.Size > DriveSize - Region.Offset)
                {
                    return false;
                }
                End = Region.Offset + Region.Size;
            }
            std::uint64_t Start = Pool.Regions.front().Offset;
            std::uint64_t Origin = End > this->m_PhysicalSize
                ? End - this->m_PhysicalSize : 0;
            if (Start < Pool.ReservedSize ||
                Origin != (std::min)(
                    Start - Pool.ReservedSize,
                    DriveSize - this->m_PhysicalSize))
            {
                return false;
            }
            for (StorageSpacesRange& Region : Pool.Regions)
            {
                Region.Offset -= Origin;
            }
            return true;
        }

        bool ReadSpace(
            StorageSpacesRecord& Record,
            _In_ std::uint8_t Version,
            _In_ std::uint32_t Id,
            StorageSpacesConfiguration& Pool)
        {
            const std::uint8_t* Data = this->ReadFields(
                Record,
                sizeof(MO_GUID));
            if (!Data ||
                !Id ||
                Version < SDB_SPACE_MIN_FD_TYPE_VERSION ||
                Version > SDB_SPACE_MAX_VERSION)
            {
                return false;
            }
            StorageSpacesDisk& Disk = Pool.Disks[Id];
            Disk.Id = this->ReadGuid(Data);
            if (GUID_NULL == Disk.Id ||
                !this->ReadString(Record, &Disk.Path) ||
                !this->ReadString(Record))
            {
                return false;
            }
            Data = this->ReadFields(Record, sizeof(std::uint16_t) + 1);
            if (!Data)
            {
                return false;
            }
            std::uint16_t Flags = this->ReadUInt16(Data);
            std::uint8_t Usage = this->ReadUInt8(Data + sizeof(Flags));
            std::uint16_t DataFlags = Version >= 11
                ? SDB_SPACE_FLAG_SYSTEM | SDB_SPACE_FLAG_CRITICAL : 0;
            if (ScSpaceUsageConfig == Usage)
            {
                if (Pool.ConfigurationSpace ||
                    (Flags & ~SDB_SPACE_FLAG_UNFINALIZED))
                {
                    return false;
                }
                Pool.ConfigurationSpace = &Disk;
            }
            else if (ScSpaceUsageData != Usage || (Flags & ~DataFlags))
            {
                return false;
            }

            if (!this->ReadVariableUInt64(Record, Disk.Size))
            {
                return false;
            }
            if (Version < SDB_SPACE_BYTE_CAPACITY_VERSION &&
                !::MoMileFixedIntegerCheckedMultiplication64(
                    &Disk.Size,
                    MO_FALSE,
                    Disk.Size,
                    SDB_DEFAULT_ALLOCATION_UNIT))
            {
                return false;
            }
            std::uint32_t Slot = 0;
            if (!Disk.Size ||
                Disk.Size > INT64_MAX ||
                !this->ReadVariableUInt32(Record, Slot))
            {
                return false;
            }
            Disk.SlotCount = SDB_INVALID_SLOT == Slot ? 0 : 1;
            if (Version >= SDB_SPACE_SLOT_RANGES_VERSION)
            {
                std::uint32_t SecondSlot = 0;
                std::uint32_t SecondCount = 0;
                if (!this->ReadVariableUInt32(Record, Disk.SlotCount) ||
                    !this->ReadVariableUInt32(Record, SecondSlot) ||
                    !this->ReadVariableUInt32(Record, SecondCount) ||
                    SecondCount ||
                    (SDB_INVALID_SLOT != SecondSlot &&
                        (SecondSlot ||
                            SDB_INVALID_SLOT != Slot)) ||
                    (!Disk.SlotCount) != (SDB_INVALID_SLOT == Slot) ||
                    Disk.SlotCount * SDB_CONFIG_SLOT_SIZE > UINT32_MAX)
                {
                    return false;
                }
            }
            if (Disk.SlotCount &&
                (ScSpaceUsageConfig == Usage ||
                    !Pool.Slots.emplace(Slot, &Disk).second))
            {
                return false;
            }

            Data = this->ReadFields(Record, 1);
            if (!Data)
            {
                return false;
            }
            std::uint8_t Provisioning = this->ReadUInt8(Data);
            Disk.Thin = SpProvisioningTypeThin == Provisioning;
            if (!Disk.Thin && SpProvisioningTypeFixed != Provisioning)
            {
                return false;
            }
            if (!this->ReadVariableUInt64(Record, Disk.SlabSize) ||
                !Disk.SlabSize ||
                Disk.Size % Disk.SlabSize)
            {
                return false;
            }
            const bool HasMedia = Version >= SDB_SPACE_MEDIA_TYPE_VERSION;
            const bool HasNestedFd = Version >= 17;
            const bool HasDriveFd = Version >= 10;
            Data = this->ReadFields(
                Record,
                2 + HasMedia + HasNestedFd + HasDriveFd);
            if (!Data)
            {
                return false;
            }
            std::uint8_t MediaType = HasMedia
                ? this->ReadUInt8(Data++) : ScMediaTypeUnknown;
            std::uint8_t MinFdType = this->ReadUInt8(Data++);
            std::uint8_t NestedFdType = HasNestedFd
                ? this->ReadUInt8(Data++) : 0;
            std::uint8_t MaxFdType = this->ReadUInt8(Data++);
            // Unlike drive media, provisioning accepts ScMediaTypeMax itself.
            if (MediaType > ScMediaTypeMax ||
                !MinFdType ||
                MinFdType > MaxFdType ||
                MaxFdType >= ScFdTypeMax)
            {
                return false;
            }
            if (NestedFdType &&
                (NestedFdType < MinFdType ||
                    NestedFdType >= MaxFdType))
            {
                return false;
            }
            if (HasDriveFd && this->ReadUInt8(Data) >= ScFdTypeMax)
            {
                return false;
            }

            std::uint32_t NumberOfDrives = 0;
            if (!this->ReadVariableUInt32(Record, NumberOfDrives))
            {
                return false;
            }
            Data = this->ReadFields(Record, 1);
            std::uint32_t FaultTolerance = 0;
            std::uint32_t Copies = 0;
            std::uint32_t Groups = 0;
            std::uint32_t Columns = 0;
            if (!Data ||
                SpResiliencyTypeSimple != this->ReadUInt8(Data) ||
                !this->ReadVariableUInt32(Record, FaultTolerance) ||
                !this->ReadVariableUInt32(Record, Copies) ||
                !this->ReadVariableUInt32(Record, Groups) ||
                !this->ReadVariableUInt32(Record, Columns) ||
                FaultTolerance ||
                1 != Copies ||
                1 != Groups ||
                1 != Columns)
            {
                return false;
            }
            Data = this->ReadFields(Record, 1);
            if (!Data)
            {
                return false;
            }
            std::uint8_t Shift = this->ReadUInt8(Data);
            if (Shift < SDB_MIN_INTERLEAVE_SHIFT ||
                Shift > SDB_MAX_INTERLEAVE_SHIFT)
            {
                return false;
            }
            Disk.Interleave = 1U << Shift;

            std::uint64_t Size = 0;
            std::size_t CacheSizes = 1 +
                (Version >= SDB_SPACE_READ_CACHE_VERSION) + (Version >= 16);
            for (std::size_t Index = 0; Index < CacheSizes; ++Index)
            {
                if (!this->ReadVariableUInt64(Record, Size))
                {
                    return false;
                }
            }
            Data = this->ReadFields(Record, sizeof(std::uint16_t));
            std::uint32_t Link = 0;
            if (!Data ||
                !this->ReadFields(Record, this->ReadUInt16(Data)) ||
                (Version >= 16 &&
                    !this->ReadVariableUInt32(Record, Link)))
            {
                return false;
            }
            std::size_t Links = 1 + (Version >= 12) + (Version >= 14);
            for (std::size_t Index = 0; Index < Links; ++Index)
            {
                if (!this->ReadVariableUInt32(Record, Link) || Link)
                {
                    return false;
                }
            }
            if (Version >= 15 &&
                (!this->ReadVariableUInt64(Record, Size) ||
                    !this->ReadVariableUInt64(Record, Size)))
            {
                return false;
            }
            return this->ReadFields(Record, NumberOfDrives * sizeof(MO_GUID));
        }

        bool ReadExtent(
            StorageSpacesRecord& Record,
            _In_ std::uint8_t Version,
            StorageSpacesConfiguration& Pool)
        {
            if (Version > SDB_EXTENT_MAX_VERSION)
            {
                return false;
            }
            if (Version >= 2)
            {
                const std::uint8_t* Flags = this->ReadFields(
                    Record,
                    sizeof(std::uint16_t));
                if (!Flags || this->ReadUInt16(Flags))
                {
                    return false;
                }
            }
            StorageSpacesExtent Extent;
            std::uint32_t Column = 0;
            if (!this->ReadVariableUInt64(Record, Extent.Size) ||
                !this->ReadVariableUInt32(Record, Extent.SpaceRecordId) ||
                !this->ReadVariableUInt64(Record, Extent.SpaceOffset) ||
                !this->ReadVariableUInt32(Record, Column) ||
                Column)
            {
                return false;
            }
            if (Version >= 2)
            {
                std::uint32_t CopyId = 0;
                std::uint32_t ReplacementCopyId = 0;
                if (!this->ReadVariableUInt32(Record, CopyId) ||
                    !this->ReadVariableUInt32(Record, ReplacementCopyId) ||
                    CopyId ||
                    SDB_INVALID_COPY_ID != ReplacementCopyId)
                {
                    return false;
                }
            }
            std::uint64_t DriveOffset = 0;
            return this->ReadVariableUInt32(Record, Extent.DriveRecordId) &&
                this->ReadVariableUInt64(Record, DriveOffset) &&
                Pool.Extents.emplace(DriveOffset, Extent).second;
        }

        bool DecodeRecord(
            StorageSpacesConfiguration& Pool,
            SDB_RECORD_HEADER const& Header,
            StorageSpacesRecord& Record,
            _In_ std::uint64_t Sequence,
            _In_ bool Primary)
        {
            std::uint8_t Version = this->ReadUInt8(&Header.Version);
            std::uint8_t Type = this->ReadUInt8(&Header.Type);
            std::uint32_t Id = 0;
            if (!Version || !this->ReadVariableUInt32(Record, Id))
            {
                return false;
            }
            // Space v10 alone omits UpdateSequence after the record ID.
            if (SdbRecordTypeSpace != Type || 10 != Version)
            {
                std::uint64_t UpdateSequence = 0;
                if (!this->ReadVariableUInt64(Record, UpdateSequence) ||
                    UpdateSequence > Sequence)
                {
                    return false;
                }
            }
            if (!Primary)
            {
                std::uint32_t Count = 0;
                return SdbRecordTypeMetadata == Type &&
                    SDB_METADATA_VERSION == Version &&
                    this->ReadVariableUInt32(Record, Count) &&
                    1 == Count &&
                    sizeof(MO_GUID) == Record.Size &&
                    this->ReadGuid(Record.Data) == Pool.DriveId;
            }

            // Zero is an unindexed record, not a free block.
            if (Id && !Pool.RecordIds.insert(Id).second)
            {
                return false;
            }
            switch (Type)
            {
            case SdbRecordTypePool:
                return this->ReadPool(Record, Version, Pool);
            case SdbRecordTypeDrive:
                return this->ReadDrive(Record, Version, Id, Pool) &&
                    !Record.Size;
            case SdbRecordTypeSpace:
                return this->ReadSpace(Record, Version, Id, Pool) &&
                    !Record.Size;
            case SdbRecordTypeExtent:
                return this->ReadExtent(Record, Version, Pool) && !Record.Size;
            default:
                return false;
            }
        }

        HRESULT ReadStore(
            StorageSpacesConfiguration& Pool,
            _In_ std::uint64_t Offset,
            _In_opt_ const StorageSpacesDisk* Space,
            _In_opt_ IArchiveOpenCallback* OpenCallback)
        {
            std::uint8_t Data[SC_HEADER_SIZE];
            HRESULT hr = this->ReadHeader(Offset, SDB_CONFIG_SIGNATURE, Data);
            if (S_OK != hr)
            {
                return hr;
            }
            const std::uint8_t* Store = Data + sizeof(SC_HEADER);
            MO_GUID Id = this->ReadGuid(
                Store + offsetof(SDB_CONFIG_HEADER, Id));
            std::uint32_t BlockSize = this->ReadUInt32(
                Store + offsetof(SDB_CONFIG_HEADER, BlockSize));
            std::uint16_t Status = this->ReadUInt16(
                Store + offsetof(SDB_CONFIG_HEADER, ConfigStatus));
            std::uint16_t Version = this->ReadUInt16(
                Data + offsetof(SC_HEADER, Version));
            if (SDB_CONFIG_HEADER_VERSION != Version ||
                Id != (Space ? Space->Id : this->m_PoolId) ||
                SDB_BLOCK_SIZE != BlockSize ||
                SdbConfigStatusClean != Status)
            {
                return S_FALSE;
            }
            std::uint64_t Sequence = this->ReadUInt64(
                Store + offsetof(SDB_CONFIG_HEADER, ActiveSequence));
            std::uint64_t Blocks = this->ReadUInt32(
                Store + offsetof(SDB_CONFIG_HEADER, BlocksCount));
            std::uint64_t Watermark = this->ReadUInt32(
                Store + offsetof(SDB_CONFIG_HEADER, BlockWatermark));
            std::uint64_t Capacity = Blocks * SDB_BLOCK_SIZE;
            std::uint64_t Size = Watermark * SDB_BLOCK_SIZE;
            if (Watermark > Blocks ||
                Size < SC_HEADER_SIZE ||
                Size > g_MaximumStoreSize)
            {
                return S_FALSE;
            }
            if (!Space)
            {
                Pool.ReservedSize = SDB_DATA_OFFSET_BASE + Capacity;
                if (Pool.ReservedSize >= this->m_PhysicalSize ||
                    Pool.ReservedSize > UINT32_MAX)
                {
                    return S_FALSE;
                }
            }
            else if (Capacity != Space->SlotCount * SDB_CONFIG_SLOT_SIZE)
            {
                return S_FALSE;
            }

            const std::size_t Payload =
                SDB_BLOCK_SIZE - sizeof(SDB_BLOCK_HEADER);
            std::map<std::uint32_t, std::vector<std::uint8_t>> Pending;
            std::vector<std::uint8_t> Buffer((std::min<std::uint64_t>)(
                Size - SC_HEADER_SIZE,
                g_BufferSize));
            std::uint32_t ActiveCount = 0;
            std::uint64_t Position = SC_HEADER_SIZE;
            Pool.BytesRead += SC_HEADER_SIZE;
            while (Position < Size)
            {
                std::size_t Length = (std::min)(Size - Position, Buffer.size());
                hr = this->ReadFileStream(
                    Offset + Position,
                    Buffer.data(),
                    Length);
                if (S_OK != hr)
                {
                    return hr;
                }
                for (std::size_t Index = 0; Index < Length;
                    Index += SDB_BLOCK_SIZE)
                {
                    const std::uint8_t* Block = Buffer.data() + Index;
                    SDB_BLOCK_HEADER Header = {};
                    std::memcpy(&Header, Block, sizeof(Header));
                    std::uint32_t Number = this->ReadUInt32(
                        &Header.BlockNumber);
                    if (std::memcmp(
                        Block,
                        SDB_BLOCK_SIGNATURE,
                        sizeof(Header.Signature)) ||
                        Number != (Position + Index) / SDB_BLOCK_SIZE)
                    {
                        return S_FALSE;
                    }
                    std::uint32_t First = this->ReadUInt32(
                        &Header.FirstBlockNumber);
                    if (!First)
                    {
                        continue;
                    }
                    std::uint16_t Part = this->ReadUInt16(
                        &Header.OffsetInRecord);
                    std::uint16_t Parts = this->ReadUInt16(
                        &Header.BlocksInRecord);
                    if (Part >= Parts ||
                        (Part ? First >= Number : First != Number))
                    {
                        return S_FALSE;
                    }

                    // Only fragmented records need storage across batches.
                    const std::uint8_t* Bytes = Block + sizeof(Header);
                    if (Parts > 1)
                    {
                        std::vector<std::uint8_t>& Body = Pending[First];
                        if (Body.size() != Part * Payload)
                        {
                            return S_FALSE;
                        }
                        Body.insert(Body.end(), Bytes, Bytes + Payload);
                        Bytes = Body.data();
                    }
                    SDB_RECORD_HEADER Info = {};
                    std::memcpy(&Info, Bytes, sizeof(Info));
                    std::uint16_t Flags = this->ReadUInt16(&Info.Flags);
                    std::size_t BodySize = this->ReadUInt16(&Info.Size);
                    std::size_t Required = sizeof(Info) + BodySize;
                    if (Flags &&
                        SDB_RECORD_FLAG_SKIP_ON_COMMIT != Flags &&
                        SDB_RECORD_FLAG_SKIP_ON_CLEAN != Flags)
                    {
                        return S_FALSE;
                    }
                    if (!BodySize ||
                        BodySize > SDB_MAX_RECORD_SIZE ||
                        Parts != (Required + Payload - 1) / Payload)
                    {
                        return S_FALSE;
                    }
                    if (Part + 1 != Parts)
                    {
                        continue;
                    }
                    if (SDB_RECORD_FLAG_SKIP_ON_CLEAN != Flags)
                    {
                        StorageSpacesRecord Record;
                        Record.Data = Bytes + sizeof(Info);
                        Record.Size = BodySize;
                        ++ActiveCount;
                        if (Space && ActiveCount != 1)
                        {
                            return S_FALSE;
                        }
                        if (!this->DecodeRecord(
                            Pool,
                            Info,
                            Record,
                            Sequence,
                            !Space))
                        {
                            return S_FALSE;
                        }
                    }
                    if (Parts > 1)
                    {
                        Pending.erase(First);
                    }
                }
                Position += Length;
                Pool.BytesRead += Length;
                if (OpenCallback)
                {
                    hr = OpenCallback->SetCompleted(nullptr, &Pool.BytesRead);
                    if (FAILED(hr))
                    {
                        return hr;
                    }
                }
            }
            return Pending.empty() && ActiveCount ? S_OK : S_FALSE;
        }

        bool MapExtents(StorageSpacesConfiguration& Pool)
        {
            if (!this->m_SectorSize || !Pool.DriveRecordId)
            {
                return false;
            }
            const std::uint64_t Unit = Pool.AllocationUnit;
            std::uint64_t PreviousEnd = 0;
            for (auto const& Entry : Pool.Extents)
            {
                StorageSpacesExtent const& Extent = Entry.second;
                auto Space = Pool.Disks.find(Extent.SpaceRecordId);
                if (Space == Pool.Disks.end() ||
                    Extent.DriveRecordId != Pool.DriveRecordId)
                {
                    return false;
                }
                StorageSpacesDisk& Disk = Space->second;
                // Check both coordinates in allocation units before scaling.
                std::uint64_t Size = Disk.SlabSize;
                if (Size % Unit ||
                    Extent.Size != Size / Unit ||
                    Extent.SpaceOffset >= Disk.Size / Unit ||
                    Extent.SpaceOffset % Extent.Size ||
                    Entry.first < PreviousEnd ||
                    Entry.first >= this->m_PhysicalSize / Unit)
                {
                    return false;
                }
                PreviousEnd = Entry.first + Extent.Size;
                std::uint64_t Offset = Extent.SpaceOffset * Unit;
                std::uint64_t Address = Entry.first * Unit;
                Disk.MappedSize += Size;
                for (StorageSpacesRange const& Region : Pool.Regions)
                {
                    if (Address >= Region.Size)
                    {
                        Address -= Region.Size;
                        continue;
                    }
                    std::uint64_t& Block = Disk.BlockOffsets[Offset];
                    if (Block)
                    {
                        return false;
                    }
                    Block = Region.Offset + Address;
                    std::uint64_t Length = (std::min)(
                        Size,
                        Region.Size - Address);
                    Offset += Length;
                    Size -= Length;
                    if (!Size)
                    {
                        break;
                    }
                    Address = 0;
                }
                if (Size)
                {
                    return false;
                }
                if (Disk.Thin)
                {
                    // Mark a gap only if the next slab is not already mapped.
                    Disk.BlockOffsets.emplace(Offset, 0);
                }
            }
            std::vector<MO_GUID> Ids;
            for (auto& Entry : Pool.Disks)
            {
                StorageSpacesDisk& Disk = Entry.second;
                if (!Disk.MappedSize ||
                    (!Disk.Thin &&
                        Disk.MappedSize != Disk.Size))
                {
                    return false;
                }
                // Every in-bounds read now lies between two known boundaries.
                Disk.BlockOffsets.emplace(0, 0);
                Disk.BlockOffsets.emplace(Disk.Size, 0);
                Ids.push_back(Disk.Id);
            }
            std::sort(
                Ids.begin(),
                Ids.end(),
                [](
                    MO_GUID const& Left,
                    MO_GUID const& Right)
                {
                    return std::memcmp(&Left, &Right, sizeof(MO_GUID)) < 0;
                });
            return std::adjacent_find(Ids.begin(), Ids.end()) == Ids.end();
        }

        StorageSpacesRange GetRange(
            StorageSpacesDisk const& Disk,
            _In_ std::uint64_t Offset,
            _In_ std::uint64_t Size)
        {
            StorageSpacesRange Range;
            auto Block = Disk.BlockOffsets.upper_bound(Offset);
            Range.Size = (std::min)(Size, Block->first - Offset);
            --Block;
            if (Block->second)
            {
                Range.Offset = Block->second + (Offset - Block->first);
            }
            return Range;
        }

        HRESULT ReadSpaceStores(
            StorageSpacesConfiguration& Pool,
            _In_opt_ IArchiveOpenCallback* OpenCallback)
        {
            if (Pool.Slots.empty())
            {
                return S_OK;
            }
            if (!Pool.ConfigurationSpace)
            {
                return S_FALSE;
            }
            StorageSpacesDisk const& Disk = *Pool.ConfigurationSpace;
            if (Disk.Thin ||
                Disk.SlabSize % SDB_CONFIG_SLOT_SIZE ||
                Disk.SlabSize % Disk.Interleave ||
                Disk.Size / SDB_CONFIG_SLOT_SIZE > SDB_MAX_CONFIG_SLOTS)
            {
                return S_FALSE;
            }
            std::uint64_t PreviousEnd = 0;
            for (auto const& Slot : Pool.Slots)
            {
                std::uint64_t Offset = Slot.first * SDB_CONFIG_SLOT_SIZE;
                std::uint64_t Size =
                    Slot.second->SlotCount * SDB_CONFIG_SLOT_SIZE;
                if (Offset < PreviousEnd || Offset >= Disk.Size)
                {
                    return S_FALSE;
                }
                // The store must fit in one slab and one member region.
                StorageSpacesRange Store = this->GetRange(Disk, Offset, Size);
                if (Size != Store.Size)
                {
                    return S_FALSE;
                }
                PreviousEnd = Offset + Size;
                HRESULT hr = this->ReadStore(
                    Pool,
                    Store.Offset,
                    Slot.second,
                    OpenCallback);
                if (S_OK != hr)
                {
                    return hr;
                }
            }
            return S_OK;
        }

        HRESULT ReadDisk(
            StorageSpacesDisk const& Disk,
            _In_ std::uint64_t Offset,
            _Out_ PBYTE Buffer,
            _In_ std::uint32_t Size,
            std::uint32_t& Processed)
        {
            Processed = 0;
            while (Processed < Size)
            {
                StorageSpacesRange Range = this->GetRange(
                    Disk,
                    Offset + Processed,
                    Size - Processed);
                if (!Range.Offset)
                {
                    std::memset(Buffer + Processed, 0, Range.Size);
                }
                else
                {
                    HRESULT hr = this->ReadFileStream(
                        Range.Offset,
                        Buffer + Processed,
                        Range.Size);
                    if (S_OK != hr)
                    {
                        return hr;
                    }
                }
                Processed += static_cast<std::uint32_t>(Range.Size);
            }
            return S_OK;
        }

        HRESULT SetDiskPath(
            _In_ std::uint32_t Index,
            StorageSpacesDisk& Disk)
        {
            // A failed signature probe must not hide an otherwise mapped disk.
            std::uint8_t Header[2U << SC_MAX_LOGICAL_SECTOR_SHIFT];
            std::uint32_t Processed = 0;
            if (Disk.Size >= sizeof(Header))
            {
                HRESULT hr = this->ReadDisk(
                    Disk,
                    0,
                    Header,
                    sizeof(Header),
                    Processed);
                if (E_ABORT == hr)
                {
                    return hr;
                }
            }
            LPCWSTR Extension = L"img";
            if (sizeof(Header) == Processed &&
                0x55 == Header[0x1FE] &&
                0xAA == Header[0x1FF])
            {
                Extension = L"mbr";
                for (std::uint32_t Shift = SC_MIN_LOGICAL_SECTOR_SHIFT;
                    Shift <= SC_MAX_LOGICAL_SECTOR_SHIFT;
                    ++Shift)
                {
                    if (!std::memcmp(
                        Header + (1ULL << Shift),
                        g_GptSignature,
                        sizeof(g_GptSignature)))
                    {
                        Extension = L"gpt";
                        break;
                    }
                }
            }

            std::wstring Name = Disk.Path.substr(0, g_MaximumDiskNameLength);
            for (wchar_t& Character : Name)
            {
                if (Character < L' ' || ::wcschr(L"<>:\"/\\|?*", Character))
                {
                    Character = L'_';
                }
            }
            std::size_t Start = Name.find_first_not_of(L" .");
            if (std::wstring::npos == Start)
            {
                Disk.Path = Mile::FormatWideString(L"%u.%s", Index, Extension);
            }
            else
            {
                Name.resize(Name.find_last_not_of(L" .") + 1);
                Disk.Path = Mile::FormatWideString(
                    L"%u.%s.%s",
                    Index,
                    Name.c_str() + Start,
                    Extension);
            }
            return S_OK;
        }

        HRESULT OpenPool(_In_opt_ IArchiveOpenCallback* OpenCallback)
        {
            std::uint8_t Data[SC_HEADER_SIZE];
            HRESULT hr = this->ReadHeader(0, SC_DRIVE_SIGNATURE, Data);
            if (S_OK != hr)
            {
                return hr;
            }
            std::uint16_t Version = this->ReadUInt16(
                Data + offsetof(SC_HEADER, Version));
            if (!Version || Version > SC_DRIVE_HEADER_MAX_VERSION)
            {
                return S_FALSE;
            }
            const std::uint8_t* Ids = Data + sizeof(SC_HEADER);
            if (Version >= 2)
            {
                // UpdateSequence and UpdateTime precede the IDs from v2 on.
                Ids += 2 * sizeof(std::uint64_t);
                if (SC_DRIVE_HEADER_FLAG_CONFIG !=
                    this->ReadUInt16(Ids + 2 * sizeof(MO_GUID)))
                {
                    return S_FALSE;
                }
            }
            StorageSpacesConfiguration Pool;
            this->m_PoolId = this->ReadGuid(Ids);
            Pool.DriveId = this->ReadGuid(Ids + sizeof(MO_GUID));
            if (GUID_NULL == this->m_PoolId || GUID_NULL == Pool.DriveId)
            {
                return S_FALSE;
            }
            if (OpenCallback)
            {
                hr = OpenCallback->SetTotal(nullptr, &this->m_PhysicalSize);
                if (FAILED(hr))
                {
                    return hr;
                }
            }
            hr = this->ReadStore(
                Pool,
                SDB_CONFIG_OFFSET,
                nullptr,
                OpenCallback);
            if (S_OK != hr)
            {
                return hr;
            }
            if (!this->MapExtents(Pool))
            {
                return S_FALSE;
            }
            hr = this->ReadSpaceStores(Pool, OpenCallback);
            if (S_OK != hr)
            {
                return hr;
            }

            // Each data space is a complete virtual disk, starting at byte 0.
            for (auto& Entry : Pool.Disks)
            {
                StorageSpacesDisk& Disk = Entry.second;
                if (&Disk == Pool.ConfigurationSpace)
                {
                    continue;
                }
                hr = this->SetDiskPath(
                    static_cast<std::uint32_t>(this->m_Items.size()),
                    Disk);
                if (FAILED(hr))
                {
                    return hr;
                }
                this->m_Items.push_back(std::move(Disk));
            }
            if (OpenCallback)
            {
                std::uint64_t Files = this->m_Items.size();
                hr = OpenCallback->SetCompleted(&Files, nullptr);
                if (FAILED(hr))
                {
                    return hr;
                }
            }
            return this->m_Items.empty() ? S_FALSE : S_OK;
        }

        HRESULT ExtractItemData(
            StorageSpacesDisk const& Item,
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
                std::uint32_t BytesRead = 0;
                HRESULT hr = this->ReadDisk(
                    Item,
                    Position,
                    Buffer.data(),
                    Size,
                    BytesRead);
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
                        if (FAILED(hr))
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
                    if (FAILED(hr))
                    {
                        return hr;
                    }
                }
            }
            return S_OK;
        }

    public:

        StorageSpaces()
        {
        }

        virtual ~StorageSpaces()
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
            if (FAILED(hr))
            {
                return hr;
            }
            if (BundleSize < SDB_CONFIG_OFFSET + SC_HEADER_SIZE ||
                BundleSize > INT64_MAX)
            {
                return S_FALSE;
            }

            this->m_FileStream = Stream;
            this->m_FileStream->AddRef();
            this->m_PhysicalSize = BundleSize;
            hr = this->OpenPool(OpenCallback);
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
            this->m_StreamIndex = 0;
            this->m_StreamPosition = 0;
            this->m_PhysicalSize = 0;
            this->m_SectorSize = 0;
            this->m_PoolId = GUID_NULL;
            this->m_VolumeName.clear();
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

            StorageSpacesDisk const& Item = this->m_Items[Index];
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
            case SevenZipArchivePackSize:
            {
                Value->uhVal.QuadPart = Item.MappedSize;
                Value->vt = VT_UI8;
                break;
            }
            case SevenZipArchiveCharacteristics:
            {
                Value->bstrVal = ::SysAllocString(
                    Item.Thin ? L"Thin" : L"Fixed");
                if (!Value->bstrVal)
                {
                    return E_OUTOFMEMORY;
                }
                Value->vt = VT_BSTR;
                break;
            }
            case SevenZipArchiveId:
            {
                WCHAR Text[g_GuidStringSize];
                ::StringFromGUID2(Item.Id, Text, ARRAYSIZE(Text));
                Value->bstrVal = ::SysAllocString(Text);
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
                StorageSpacesDisk const& Item = this->m_Items[ActualIndex];
                TotalSize += (std::min)(Item.Size, UINT64_MAX - TotalSize);
            }

            HRESULT hr = ExtractCallback->SetTotal(TotalSize);
            if (FAILED(hr))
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
                StorageSpacesDisk const& Item = this->m_Items[ActualIndex];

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

                std::uint64_t Start = Completed;
                Completed += (std::min)(Item.Size, UINT64_MAX - Completed);
                if (!OutputStream && !TestMode)
                {
                    continue;
                }

                std::int32_t OperationResult =
                    SevenZipExtractOperationResultSuccess;
                hr = ExtractCallback->PrepareOperation(AskMode);
                if (SUCCEEDED(hr))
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
            case SevenZipArchiveSectorSize:
            {
                Value->ulVal = this->m_SectorSize;
                Value->vt = VT_UI4;
                break;
            }
            case SevenZipArchiveVolumeName:
            {
                if (!this->m_VolumeName.empty())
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
                WCHAR Text[g_GuidStringSize];
                ::StringFromGUID2(this->m_PoolId, Text, ARRAYSIZE(Text));
                Value->bstrVal = ::SysAllocString(Text);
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

        HRESULT STDMETHODCALLTYPE GetStream(
            _In_ UINT32 Index,
            _Out_ ISequentialInStream** Stream)
        {
            if (!this->m_IsInitialized)
            {
                return S_FALSE;
            }
            if (!Stream)
            {
                return E_INVALIDARG;
            }

            *Stream = nullptr;
            if (!(Index < this->m_Items.size()))
            {
                return E_INVALIDARG;
            }

            this->m_StreamIndex = Index;
            this->m_StreamPosition = 0;
            this->AddRef();
            *Stream = this;
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE Read(
            _Out_opt_ LPVOID Data,
            _In_ UINT32 Size,
            _Out_opt_ PUINT32 ProcessedSize)
        {
            if (ProcessedSize)
            {
                *ProcessedSize = 0;
            }
            if (!this->m_IsInitialized)
            {
                return S_FALSE;
            }

            StorageSpacesDisk const& Item = this->m_Items[this->m_StreamIndex];
            if (!Size || this->m_StreamPosition >= Item.Size)
            {
                return S_OK;
            }
            if (!Data)
            {
                return E_INVALIDARG;
            }

            std::uint64_t Remaining = Item.Size - this->m_StreamPosition;
            if (Remaining < Size)
            {
                Size = static_cast<UINT32>(Remaining);
            }
            std::uint32_t Processed = 0;
            HRESULT hr = this->ReadDisk(
                Item,
                this->m_StreamPosition,
                static_cast<PBYTE>(Data),
                Size,
                Processed);
            this->m_StreamPosition += Processed;
            if (ProcessedSize)
            {
                *ProcessedSize = Processed;
            }
            return S_FALSE == hr ? HRESULT_FROM_WIN32(ERROR_HANDLE_EOF) : hr;
        }

        HRESULT STDMETHODCALLTYPE Seek(
            _In_ INT64 Offset,
            _In_ UINT32 SeekOrigin,
            _Out_opt_ PUINT64 NewPosition)
        {
            if (!this->m_IsInitialized)
            {
                return S_FALSE;
            }

            std::uint64_t Base = 0;
            switch (SeekOrigin)
            {
            case STREAM_SEEK_SET:
                break;
            case STREAM_SEEK_CUR:
                Base = this->m_StreamPosition;
                break;
            case STREAM_SEEK_END:
                Base = this->m_Items[this->m_StreamIndex].Size;
                break;
            default:
                return STG_E_INVALIDFUNCTION;
            }
            std::uint64_t Position = 0;
            if (!::MoMileFixedIntegerCheckedAddition64(
                &Position,
                MO_TRUE,
                Base,
                static_cast<std::uint64_t>(Offset)))
            {
                return STG_E_INVALIDFUNCTION;
            }
            if (Position > INT64_MAX)
            {
                if (NewPosition)
                {
                    *NewPosition = this->m_StreamPosition;
                }
                return HRESULT_FROM_WIN32(ERROR_NEGATIVE_SEEK);
            }
            this->m_StreamPosition = Position;
            if (NewPosition)
            {
                *NewPosition = Position;
            }
            return S_OK;
        }
    };

    IInArchive* CreateStorageSpaces()
    {
        return new StorageSpaces();
    }
}
