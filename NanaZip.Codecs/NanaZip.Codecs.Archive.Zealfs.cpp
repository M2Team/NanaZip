/*
 * PROJECT:    NanaZip
 * FILE:       NanaZip.Codecs.Archive.Zealfs.cpp
 * PURPOSE:    Implementation for ZealFS file system image readonly support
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
#include <map>
#include <set>
#include <string>
#include <vector>

#include <Mile.Mobility.Utilities.FixedInteger.h>

#include "NanaZip.Codecs.Specification.Zealfs.h"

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
        { SevenZipArchiveCreationTime, VT_FILETIME },
        { SevenZipArchiveInode, VT_UI8 },
    };

    const std::size_t g_PropertyItemsCount =
        sizeof(g_PropertyItems) / sizeof(*g_PropertyItems);

    struct ZealfsItem
    {
        std::string Path;
        bool IsDirectory = false;
        bool HasCreationTime = false;
        std::uint16_t StartPage = 0;
        std::uint32_t Size = 0;
        std::uint64_t PackSize = 0;
        FILETIME CreationTime = {};
    };

    std::uint8_t CountZeroBitsInByte(
        _In_ std::uint8_t Value)
    {
        std::uint8_t FreeBits = 8;
        while (Value)
        {
            Value &= static_cast<std::uint8_t>(Value - 1U);
            --FreeBits;
        }
        return FreeBits;
    }
}

namespace NanaZip::Codecs::Archive
{
    struct Zealfs : public Mile::ComObject<Zealfs, IInArchive>
    {
    private:

        IInStream* m_FileStream = nullptr;
        std::uint8_t m_Version = 0;
        std::uint32_t m_PageSize = 0;
        std::uint32_t m_ActualPageCount = 0;
        std::uint32_t m_FirstDataPage = 0;
        std::uint64_t m_PhysicalSize = 0;
        std::uint64_t m_FreeSpace = 0;
        std::vector<std::uint8_t> m_PagesBitmap;
        std::vector<std::uint8_t> m_V2Fat;
        std::map<std::string, ZealfsItem> m_TemporaryItems;
        std::vector<ZealfsItem> m_Items;
        bool m_IsInitialized = false;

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

        std::uint64_t ReadUInt64(
            _In_ const void* BaseAddress)
        {
            return ::MoMileFixedIntegerReadLittleEndian64(BaseAddress);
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

        bool DecodeBcdByte(
            _In_ const void* BaseAddress,
            _Out_ PMO_UINT8 Result)
        {
            if (!Result)
            {
                return false;
            }

            std::uint8_t Raw = this->ReadUInt8(BaseAddress);
            std::uint8_t High = static_cast<std::uint8_t>(Raw >> 4);
            std::uint8_t Low = static_cast<std::uint8_t>(Raw & 0x0FU);
            if (High > 9 || Low > 9)
            {
                *Result = 0;
                return false;
            }

            *Result = static_cast<MO_UINT8>(High * 10U + Low);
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

        bool ConvertTimestamp(
            _In_ ZEALOS_TIME const& Value,
            _Out_ PFILETIME Result)
        {
            if (!Result)
            {
                return false;
            }
            *Result = {};

            MO_UINT8 YearHigh = 0;
            MO_UINT8 YearLow = 0;
            MO_UINT8 Month = 0;
            MO_UINT8 Day = 0;
            MO_UINT8 DayOfWeek = 0;
            MO_UINT8 Hours = 0;
            MO_UINT8 Minutes = 0;
            MO_UINT8 Seconds = 0;
            if (!this->DecodeBcdByte(&Value.Year[0], &YearHigh) ||
                !this->DecodeBcdByte(&Value.Year[1], &YearLow) ||
                !this->DecodeBcdByte(&Value.Month, &Month) ||
                !this->DecodeBcdByte(&Value.Day, &Day) ||
                !this->DecodeBcdByte(&Value.Date, &DayOfWeek) ||
                !this->DecodeBcdByte(&Value.Hours, &Hours) ||
                !this->DecodeBcdByte(&Value.Minutes, &Minutes) ||
                !this->DecodeBcdByte(&Value.Seconds, &Seconds))
            {
                return false;
            }

            WORD Year = static_cast<WORD>(
                static_cast<WORD>(YearHigh) * 100U + YearLow);
            if (Year < 1970 ||
                Year > 2999 ||
                Month < 1 ||
                Month > 12 ||
                Day < 1 ||
                Day > 31 ||
                DayOfWeek > 6 ||
                Hours > 23 ||
                Minutes > 59 ||
                Seconds > 59)
            {
                return false;
            }

            SYSTEMTIME LocalTime = {};
            LocalTime.wYear = Year;
            LocalTime.wMonth = Month;
            LocalTime.wDayOfWeek = DayOfWeek;
            LocalTime.wDay = Day;
            LocalTime.wHour = Hours;
            LocalTime.wMinute = Minutes;
            LocalTime.wSecond = Seconds;

            SYSTEMTIME SystemTime = {};
            if (!::TzSpecificLocalTimeToSystemTime(
                nullptr,
                &LocalTime,
                &SystemTime))
            {
                return false;
            }

            return FALSE != ::SystemTimeToFileTime(&SystemTime, Result);
        }

        bool IsValidDataPage(
            _In_ std::uint32_t PageIndex) const
        {
            if (PageIndex < this->m_FirstDataPage ||
                PageIndex >= this->m_ActualPageCount)
            {
                return false;
            }

            std::size_t ByteIndex = PageIndex / 8U;
            std::uint8_t BitMask =
                static_cast<std::uint8_t>(1U << (PageIndex % 8U));
            if (ByteIndex >= this->m_PagesBitmap.size())
            {
                return false;
            }

            return 0 != (this->m_PagesBitmap[ByteIndex] & BitMask);
        }

        bool GetPageByteOffset(
            _In_ std::uint32_t PageIndex,
            _Out_ PMO_UINT64 ByteOffset) const
        {
            return ::MoMileFixedIntegerCheckedMultiplication64(
                ByteOffset,
                MO_FALSE,
                static_cast<MO_UINT64>(PageIndex),
                static_cast<MO_UINT64>(this->m_PageSize));
        }

        std::uint16_t GetV2NextPage(
            _In_ std::uint16_t CurrentPage)
        {
            if (ZEALFS_V2_BASE_PAGE_SIZE == this->m_PageSize)
            {
                if (CurrentPage >= this->m_V2Fat.size())
                {
                    return 0;
                }
                return this->ReadUInt8(&this->m_V2Fat[CurrentPage]);
            }

            std::size_t Offset = static_cast<std::size_t>(CurrentPage) * 2U;
            if ((Offset + sizeof(std::uint16_t)) > this->m_V2Fat.size())
            {
                return 0;
            }
            return this->ReadUInt16(&this->m_V2Fat[Offset]);
        }

        bool ExtractEntryName(
            _In_ const MO_CHAR* RawName,
            _Out_ std::string& OutputName) const
        {
            OutputName.clear();
            OutputName.reserve(ZEALFS_MAXIMUM_NAME_LENGTH);

            for (std::size_t i = 0; i < ZEALFS_MAXIMUM_NAME_LENGTH; ++i)
            {
                unsigned char Ch = static_cast<unsigned char>(RawName[i]);
                if ('\0' == Ch)
                {
                    break;
                }
                if (Ch < 0x20U || 0x7FU == Ch || '/' == Ch || '\\' == Ch)
                {
                    return false;
                }
                OutputName.push_back(static_cast<char>(Ch));
            }

            if (OutputName.empty() ||
                "." == OutputName ||
                ".." == OutputName)
            {
                return false;
            }

            return true;
        }

        std::uint32_t GetExpectedFilePageCount(
            _In_ std::uint32_t FileSize,
            _In_ std::uint16_t StartPage) const
        {
            if (0 == FileSize)
            {
                return (0 != StartPage) ? 1U : 0U;
            }

            std::uint32_t PayloadPerPage =
                (ZEALFS_V1_VERSION == this->m_Version)
                ? ZEALFS_V1_FILE_DATA_SIZE
                : this->m_PageSize;

            return static_cast<std::uint32_t>(
                (static_cast<std::uint64_t>(FileSize) + PayloadPerPage - 1U) /
                PayloadPerPage);
        }

        bool ComputeFilePackSize(
            _In_ std::uint32_t FileSize,
            _In_ std::uint16_t StartPage,
            _Out_ PMO_UINT64 PackSize) const
        {
            std::uint32_t PageCount =
                this->GetExpectedFilePageCount(FileSize, StartPage);
            return ::MoMileFixedIntegerCheckedMultiplication64(
                PackSize,
                MO_FALSE,
                static_cast<MO_UINT64>(PageCount),
                static_cast<MO_UINT64>(this->m_PageSize));
        }

        bool EnumerateV1Directory(
            _In_ std::uint64_t Offset,
            _In_ std::size_t EntryCount,
            _In_ std::string const& ParentPath,
            _Inout_ std::set<std::uint32_t>& VisitedDirectories)
        {
            std::vector<ZEALFS_V1_ENTRY> Entries(EntryCount);
            if (S_OK != this->ReadFileStream(
                Offset,
                Entries.data(),
                EntryCount * sizeof(ZEALFS_V1_ENTRY)))
            {
                return false;
            }

            for (std::size_t i = 0; i < EntryCount; ++i)
            {
                ZEALFS_V1_ENTRY const& RawEntry = Entries[i];
                std::uint8_t EntryFlags = this->ReadUInt8(&RawEntry.Flags);
                if (0 == (EntryFlags & ZEALFS_ENTRY_FLAG_IS_OCCUPIED))
                {
                    continue;
                }

                std::string Name;
                if (!this->ExtractEntryName(RawEntry.Name, Name))
                {
                    return false;
                }

                bool IsDirectory =
                    0 != (EntryFlags & ZEALFS_ENTRY_FLAG_IS_DIRECTORY);
                std::uint8_t StartPage = this->ReadUInt8(&RawEntry.StartPage);
                std::uint16_t FileSize = this->ReadUInt16(&RawEntry.Size);

                if (IsDirectory)
                {
                    if (!this->IsValidDataPage(StartPage) ||
                        !VisitedDirectories.insert(StartPage).second)
                    {
                        return false;
                    }
                }
                else if (0 != FileSize || 0 != StartPage)
                {
                    if (!this->IsValidDataPage(StartPage))
                    {
                        return false;
                    }
                }

                MO_UINT64 PackSize = 0;
                if (!IsDirectory &&
                    !this->ComputeFilePackSize(FileSize, StartPage, &PackSize))
                {
                    return false;
                }

                ZealfsItem Item;
                Item.Path = ParentPath + Name;
                Item.IsDirectory = IsDirectory;
                Item.StartPage = StartPage;
                Item.Size = IsDirectory ? 0 : FileSize;
                Item.PackSize = PackSize;
                Item.HasCreationTime = this->ConvertTimestamp(
                    RawEntry.CreationTime,
                    &Item.CreationTime);

                if (!this->m_TemporaryItems.emplace(Item.Path, Item).second)
                {
                    return false;
                }

                if (IsDirectory)
                {
                    MO_UINT64 SubDirOffset = 0;
                    if (!this->GetPageByteOffset(StartPage, &SubDirOffset))
                    {
                        return false;
                    }

                    if (!this->EnumerateV1Directory(
                        SubDirOffset,
                        ZEALFS_V1_PAGE_SIZE / sizeof(ZEALFS_V1_ENTRY),
                        Item.Path + "/",
                        VisitedDirectories))
                    {
                        return false;
                    }
                }
            }

            return true;
        }

        bool EnumerateV2Directory(
            _In_ std::uint16_t StartPage,
            _In_ std::uint32_t FirstPageEntryOffset,
            _In_ std::string const& ParentPath,
            _Inout_ std::set<std::uint32_t>& VisitedDirectories)
        {
            std::uint16_t CurrentPage = StartPage;
            std::uint32_t EntryByteOffsetInPage = FirstPageEntryOffset;
            std::set<std::uint16_t> ChainPages;

            for (;;)
            {
                if (!ChainPages.insert(CurrentPage).second)
                {
                    return false;
                }

                if (0 != CurrentPage && !this->IsValidDataPage(CurrentPage))
                {
                    return false;
                }

                if (EntryByteOffsetInPage >= this->m_PageSize ||
                    0 != ((this->m_PageSize - EntryByteOffsetInPage) %
                        sizeof(ZEALFS_V2_ENTRY)))
                {
                    return false;
                }

                std::size_t EntryCount =
                    (this->m_PageSize - EntryByteOffsetInPage) /
                    sizeof(ZEALFS_V2_ENTRY);

                MO_UINT64 PageOffset = 0;
                MO_UINT64 ReadOffset = 0;
                if (!this->GetPageByteOffset(CurrentPage, &PageOffset) ||
                    !::MoMileFixedIntegerCheckedAddition64(
                        &ReadOffset,
                        MO_FALSE,
                        PageOffset,
                        EntryByteOffsetInPage))
                {
                    return false;
                }

                std::vector<ZEALFS_V2_ENTRY> Entries(EntryCount);
                if (S_OK != this->ReadFileStream(
                    ReadOffset,
                    Entries.data(),
                    EntryCount * sizeof(ZEALFS_V2_ENTRY)))
                {
                    return false;
                }

                for (std::size_t i = 0; i < EntryCount; ++i)
                {
                    ZEALFS_V2_ENTRY const& RawEntry = Entries[i];
                    std::uint8_t EntryFlags = this->ReadUInt8(&RawEntry.Flags);
                    if (0 == (EntryFlags & ZEALFS_ENTRY_FLAG_IS_OCCUPIED))
                    {
                        continue;
                    }

                    std::string Name;
                    if (!this->ExtractEntryName(RawEntry.Name, Name))
                    {
                        return false;
                    }

                    bool IsDirectory =
                        0 != (EntryFlags & ZEALFS_ENTRY_FLAG_IS_DIRECTORY);
                    std::uint16_t ChildStartPage =
                        this->ReadUInt16(&RawEntry.StartPage);
                    std::uint32_t FileSize = this->ReadUInt32(&RawEntry.Size);

                    if (IsDirectory)
                    {
                        if (!this->IsValidDataPage(ChildStartPage) ||
                            !VisitedDirectories.insert(ChildStartPage).second)
                        {
                            return false;
                        }
                    }
                    else if (0 != FileSize || 0 != ChildStartPage)
                    {
                        if (!this->IsValidDataPage(ChildStartPage))
                        {
                            return false;
                        }
                    }

                    MO_UINT64 PackSize = 0;
                    if (!IsDirectory &&
                        !this->ComputeFilePackSize(
                            FileSize,
                            ChildStartPage,
                            &PackSize))
                    {
                        return false;
                    }

                    ZealfsItem Item;
                    Item.Path = ParentPath + Name;
                    Item.IsDirectory = IsDirectory;
                    Item.StartPage = ChildStartPage;
                    Item.Size = IsDirectory ? 0 : FileSize;
                    Item.PackSize = PackSize;
                    Item.HasCreationTime = this->ConvertTimestamp(
                        RawEntry.CreationTime,
                        &Item.CreationTime);

                    if (!this->m_TemporaryItems.emplace(Item.Path, Item).second)
                    {
                        return false;
                    }

                    if (IsDirectory)
                    {
                        if (!this->EnumerateV2Directory(
                            ChildStartPage,
                            0,
                            Item.Path + "/",
                            VisitedDirectories))
                        {
                            return false;
                        }
                    }
                }

                std::uint16_t NextPage = this->GetV2NextPage(CurrentPage);
                if (0 == NextPage)
                {
                    break;
                }

                CurrentPage = NextPage;
                EntryByteOffsetInPage = 0;
            }

            return true;
        }

        bool OpenV1(
            _In_ std::uint64_t BundleSize)
        {
            if (BundleSize < ZEALFS_V1_MINIMUM_PARTITION_SIZE)
            {
                return false;
            }

            ZEALFS_V1_HEADER Header = {};
            if (S_OK != this->ReadFileStream(
                0,
                &Header,
                sizeof(ZEALFS_V1_HEADER)))
            {
                return false;
            }

            std::uint8_t BitmapSize = this->ReadUInt8(&Header.BitmapSize);
            if (0 == BitmapSize || BitmapSize > ZEALFS_V1_BITMAP_SIZE)
            {
                return false;
            }

            std::uint32_t BitmapPageCount =
                static_cast<std::uint32_t>(BitmapSize) * 8U;
            MO_UINT64 PhysicalSize = 0;
            if (!::MoMileFixedIntegerCheckedMultiplication64(
                &PhysicalSize,
                MO_FALSE,
                static_cast<MO_UINT64>(BitmapPageCount),
                ZEALFS_V1_PAGE_SIZE) ||
                PhysicalSize > BundleSize)
            {
                return false;
            }

            if (0 == (Header.PagesBitmap[0] & 0x01U))
            {
                return false;
            }

            std::uint32_t FreePageCount = 0;
            this->m_PagesBitmap.assign(
                Header.PagesBitmap,
                Header.PagesBitmap + BitmapSize);
            for (std::uint8_t ByteValue : this->m_PagesBitmap)
            {
                FreePageCount += ::CountZeroBitsInByte(ByteValue);
            }

            std::uint8_t StoredFreePages = this->ReadUInt8(&Header.FreePages);
            if (FreePageCount > StoredFreePages ||
                StoredFreePages >= BitmapPageCount)
            {
                return false;
            }

            MO_UINT64 FreeSpace = 0;
            if (!::MoMileFixedIntegerCheckedMultiplication64(
                &FreeSpace,
                MO_FALSE,
                static_cast<MO_UINT64>(FreePageCount),
                ZEALFS_V1_PAGE_SIZE))
            {
                return false;
            }

            this->m_Version = ZEALFS_V1_VERSION;
            this->m_PageSize = ZEALFS_V1_PAGE_SIZE;
            this->m_ActualPageCount = BitmapPageCount;
            this->m_FirstDataPage = 1U;
            this->m_PhysicalSize = PhysicalSize;
            this->m_FreeSpace = FreeSpace;

            std::set<std::uint32_t> VisitedDirectories;
            VisitedDirectories.insert(0U);

            return this->EnumerateV1Directory(
                sizeof(ZEALFS_V1_HEADER),
                (ZEALFS_V1_PAGE_SIZE - sizeof(ZEALFS_V1_HEADER)) /
                    sizeof(ZEALFS_V1_ENTRY),
                "",
                VisitedDirectories);
        }

        bool OpenV2(
            _In_ std::uint64_t BundleSize)
        {
            if (BundleSize < ZEALFS_V2_MINIMUM_PARTITION_SIZE)
            {
                return false;
            }

            ZEALFS_V2_HEADER Header = {};
            if (S_OK != this->ReadFileStream(
                0,
                &Header,
                sizeof(ZEALFS_V2_HEADER)))
            {
                return false;
            }

            std::uint8_t PageSizeShift = this->ReadUInt8(&Header.PageSize);
            if (PageSizeShift > ZEALFS_V2_MAXIMUM_PAGE_SIZE_SHIFT)
            {
                return false;
            }

            std::uint32_t PageSize =
                static_cast<std::uint32_t>(ZEALFS_V2_BASE_PAGE_SIZE) <<
                PageSizeShift;

            std::uint16_t BitmapSize = this->ReadUInt16(&Header.BitmapSize);
            if (0 == BitmapSize || BitmapSize > ZEALFS_V2_MAXIMUM_BITMAP_SIZE)
            {
                return false;
            }

            std::uint32_t RawHeaderSize =
                static_cast<std::uint32_t>(sizeof(ZEALFS_V2_HEADER)) +
                BitmapSize;
            std::uint32_t AlignedHeaderSize = static_cast<std::uint32_t>(
                ((RawHeaderSize + sizeof(ZEALFS_V2_ENTRY) - 1U) /
                    sizeof(ZEALFS_V2_ENTRY)) *
                sizeof(ZEALFS_V2_ENTRY));
            if (AlignedHeaderSize >= PageSize)
            {
                return false;
            }

            std::uint32_t BitmapPageCount =
                static_cast<std::uint32_t>(BitmapSize) * 8U;
            std::uint64_t RealPageCount = BundleSize / PageSize;
            MO_UINT64 MaxCoveredPages = 0;
            if (!::MoMileFixedIntegerCheckedAddition64(
                &MaxCoveredPages,
                MO_FALSE,
                RealPageCount,
                7U) ||
                MaxCoveredPages < BitmapPageCount)
            {
                return false;
            }

            std::uint32_t ActualPageCount = static_cast<std::uint32_t>(
                (std::min)(
                    static_cast<std::uint64_t>(BitmapPageCount),
                    RealPageCount));

            std::uint32_t FatEntrySize =
                (ZEALFS_V2_BASE_PAGE_SIZE == PageSize) ? 1U : 2U;
            std::uint32_t FatBytesNeeded = BitmapPageCount * FatEntrySize;
            std::uint32_t FatPageCount =
                (FatBytesNeeded + PageSize - 1U) / PageSize;
            if (0 == FatPageCount ||
                FatPageCount > ZEALFS_V2_MAXIMUM_FAT_PAGE_COUNT)
            {
                return false;
            }

            std::uint32_t FirstDataPage =
                ZEALFS_V2_FAT_START_PAGE + FatPageCount;
            if (FirstDataPage > ActualPageCount)
            {
                return false;
            }

            this->m_PagesBitmap.resize(BitmapSize);
            if (S_OK != this->ReadFileStream(
                sizeof(ZEALFS_V2_HEADER),
                this->m_PagesBitmap.data(),
                BitmapSize))
            {
                return false;
            }

            std::uint8_t RequiredReservedMask = static_cast<std::uint8_t>(
                (1U << (1U + FatPageCount)) - 1U);
            if ((this->m_PagesBitmap[0] & RequiredReservedMask) !=
                RequiredReservedMask)
            {
                return false;
            }

            std::uint32_t FreePageCount = 0;
            for (std::uint8_t ByteValue : this->m_PagesBitmap)
            {
                FreePageCount += ::CountZeroBitsInByte(ByteValue);
            }

            std::uint16_t StoredFreePages = this->ReadUInt16(&Header.FreePages);
            if (FreePageCount > StoredFreePages ||
                StoredFreePages >= BitmapPageCount)
            {
                return false;
            }

            MO_UINT64 FatByteOffset = 0;
            MO_UINT64 FatByteLength = 0;
            if (!::MoMileFixedIntegerCheckedMultiplication64(
                &FatByteOffset,
                MO_FALSE,
                ZEALFS_V2_FAT_START_PAGE,
                static_cast<MO_UINT64>(PageSize)) ||
                !::MoMileFixedIntegerCheckedMultiplication64(
                    &FatByteLength,
                    MO_FALSE,
                    static_cast<MO_UINT64>(FatPageCount),
                    static_cast<MO_UINT64>(PageSize)))
            {
                return false;
            }

            this->m_V2Fat.resize(static_cast<std::size_t>(FatByteLength));
            if (S_OK != this->ReadFileStream(
                FatByteOffset,
                this->m_V2Fat.data(),
                this->m_V2Fat.size()))
            {
                return false;
            }

            MO_UINT64 PhysicalSize = 0;
            MO_UINT64 FreeSpace = 0;
            if (!::MoMileFixedIntegerCheckedMultiplication64(
                &PhysicalSize,
                MO_FALSE,
                static_cast<MO_UINT64>(ActualPageCount),
                static_cast<MO_UINT64>(PageSize)) ||
                !::MoMileFixedIntegerCheckedMultiplication64(
                    &FreeSpace,
                    MO_FALSE,
                    static_cast<MO_UINT64>(FreePageCount),
                    static_cast<MO_UINT64>(PageSize)))
            {
                return false;
            }

            this->m_Version = ZEALFS_V2_VERSION;
            this->m_PageSize = PageSize;
            this->m_ActualPageCount = ActualPageCount;
            this->m_FirstDataPage = FirstDataPage;
            this->m_PhysicalSize = PhysicalSize;
            this->m_FreeSpace = FreeSpace;

            std::set<std::uint32_t> VisitedDirectories;
            VisitedDirectories.insert(0U);

            return this->EnumerateV2Directory(
                0,
                AlignedHeaderSize,
                "",
                VisitedDirectories);
        }

        HRESULT ExtractV1File(
            _In_ ZealfsItem const& Item,
            _In_opt_ ISequentialOutStream* OutputStream,
            _In_ IArchiveExtractCallback* ExtractCallback,
            _Inout_ PMO_UINT64 Completed,
            _Out_ PINT32 OperationResult)
        {
            *OperationResult = SevenZipExtractOperationResultSuccess;
            if (0 == Item.Size)
            {
                return S_OK;
            }

            std::uint32_t ExpectedPages =
                this->GetExpectedFilePageCount(Item.Size, Item.StartPage);
            std::uint32_t CurrentPage = Item.StartPage;
            std::uint32_t RemainingBytes = Item.Size;
            std::set<std::uint32_t> VisitedPages;

            for (std::uint32_t PageStep = 0;
                PageStep < ExpectedPages && RemainingBytes > 0;
                ++PageStep)
            {
                if (!this->IsValidDataPage(CurrentPage) ||
                    !VisitedPages.insert(CurrentPage).second)
                {
                    *OperationResult = SevenZipExtractOperationResultDataError;
                    return S_OK;
                }

                MO_UINT64 PageOffset = 0;
                if (!this->GetPageByteOffset(CurrentPage, &PageOffset))
                {
                    *OperationResult = SevenZipExtractOperationResultDataError;
                    return S_OK;
                }

                ZEALFS_V1_FILE_PAGE Page = {};
                if (S_OK != this->ReadFileStream(
                    PageOffset,
                    &Page,
                    sizeof(ZEALFS_V1_FILE_PAGE)))
                {
                    *OperationResult = SevenZipExtractOperationResultDataError;
                    return S_OK;
                }

                std::uint32_t ChunkSize = (std::min)(
                    RemainingBytes,
                    static_cast<std::uint32_t>(ZEALFS_V1_FILE_DATA_SIZE));

                if (OutputStream)
                {
                    std::uint32_t WrittenTotal = 0;
                    while (WrittenTotal < ChunkSize)
                    {
                        UINT32 ProceededSize = 0;
                        HRESULT hr = OutputStream->Write(
                            &Page.Data[WrittenTotal],
                            ChunkSize - WrittenTotal,
                            &ProceededSize);
                        if (FAILED(hr))
                        {
                            return hr;
                        }
                        if (0 == ProceededSize)
                        {
                            return E_FAIL;
                        }
                        WrittenTotal += ProceededSize;
                    }
                }

                RemainingBytes -= ChunkSize;
                if (!::MoMileFixedIntegerCheckedAddition64(
                    Completed,
                    MO_FALSE,
                    *Completed,
                    ChunkSize))
                {
                    *OperationResult = SevenZipExtractOperationResultDataError;
                    return S_OK;
                }

                UINT64 CompletedValue = *Completed;
                HRESULT hr = ExtractCallback->SetCompleted(&CompletedValue);
                if (FAILED(hr))
                {
                    return hr;
                }

                std::uint8_t NextPage = this->ReadUInt8(&Page.NextPage);
                if (0 == RemainingBytes)
                {
                    if (0 != NextPage)
                    {
                        *OperationResult =
                            SevenZipExtractOperationResultDataError;
                    }
                    break;
                }

                if (0 == NextPage)
                {
                    *OperationResult = SevenZipExtractOperationResultDataError;
                    return S_OK;
                }
                CurrentPage = NextPage;
            }

            if (0 != RemainingBytes)
            {
                *OperationResult = SevenZipExtractOperationResultDataError;
            }

            return S_OK;
        }

        HRESULT ExtractV2File(
            _In_ ZealfsItem const& Item,
            _In_opt_ ISequentialOutStream* OutputStream,
            _In_ IArchiveExtractCallback* ExtractCallback,
            _Inout_ std::vector<std::uint8_t>& PageBuffer,
            _Inout_ PMO_UINT64 Completed,
            _Out_ PINT32 OperationResult)
        {
            *OperationResult = SevenZipExtractOperationResultSuccess;
            if (0 == Item.Size)
            {
                return S_OK;
            }

            std::uint32_t ExpectedPages =
                this->GetExpectedFilePageCount(Item.Size, Item.StartPage);
            std::uint16_t CurrentPage = Item.StartPage;
            std::uint32_t RemainingBytes = Item.Size;
            std::set<std::uint16_t> VisitedPages;

            for (std::uint32_t PageStep = 0;
                PageStep < ExpectedPages && RemainingBytes > 0;
                ++PageStep)
            {
                if (!this->IsValidDataPage(CurrentPage) ||
                    !VisitedPages.insert(CurrentPage).second)
                {
                    *OperationResult = SevenZipExtractOperationResultDataError;
                    return S_OK;
                }

                MO_UINT64 PageOffset = 0;
                if (!this->GetPageByteOffset(CurrentPage, &PageOffset))
                {
                    *OperationResult = SevenZipExtractOperationResultDataError;
                    return S_OK;
                }

                if (S_OK != this->ReadFileStream(
                    PageOffset,
                    PageBuffer.data(),
                    this->m_PageSize))
                {
                    *OperationResult = SevenZipExtractOperationResultDataError;
                    return S_OK;
                }

                std::uint32_t ChunkSize = (std::min)(
                    RemainingBytes,
                    this->m_PageSize);

                if (OutputStream)
                {
                    std::uint32_t WrittenTotal = 0;
                    while (WrittenTotal < ChunkSize)
                    {
                        UINT32 ProceededSize = 0;
                        HRESULT hr = OutputStream->Write(
                            &PageBuffer[WrittenTotal],
                            ChunkSize - WrittenTotal,
                            &ProceededSize);
                        if (FAILED(hr))
                        {
                            return hr;
                        }
                        if (0 == ProceededSize)
                        {
                            return E_FAIL;
                        }
                        WrittenTotal += ProceededSize;
                    }
                }

                RemainingBytes -= ChunkSize;
                if (!::MoMileFixedIntegerCheckedAddition64(
                    Completed,
                    MO_FALSE,
                    *Completed,
                    ChunkSize))
                {
                    *OperationResult = SevenZipExtractOperationResultDataError;
                    return S_OK;
                }

                UINT64 CompletedValue = *Completed;
                HRESULT hr = ExtractCallback->SetCompleted(&CompletedValue);
                if (FAILED(hr))
                {
                    return hr;
                }

                std::uint16_t NextPage = this->GetV2NextPage(CurrentPage);
                if (0 == RemainingBytes)
                {
                    if (0 != NextPage)
                    {
                        *OperationResult =
                            SevenZipExtractOperationResultDataError;
                    }
                    break;
                }

                if (0 == NextPage)
                {
                    *OperationResult = SevenZipExtractOperationResultDataError;
                    return S_OK;
                }
                CurrentPage = NextPage;
            }

            if (0 != RemainingBytes)
            {
                *OperationResult = SevenZipExtractOperationResultDataError;
            }

            return S_OK;
        }

    public:

        Zealfs()
        {
        }

        virtual ~Zealfs()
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

            this->m_FileStream = Stream;
            this->m_FileStream->AddRef();

            UINT64 BundleSize = 0;
            if (FAILED(this->m_FileStream->Seek(
                0,
                STREAM_SEEK_END,
                &BundleSize)))
            {
                this->Close();
                return S_FALSE;
            }

            ZEALFS_COMMON_HEADER CommonHeader = {};
            if (S_OK != this->ReadFileStream(
                0,
                &CommonHeader,
                sizeof(ZEALFS_COMMON_HEADER)))
            {
                this->Close();
                return S_FALSE;
            }

            if (ZEALFS_MAGIC != this->ReadUInt8(&CommonHeader.Magic))
            {
                this->Close();
                return S_FALSE;
            }

            std::uint8_t Version = this->ReadUInt8(&CommonHeader.Version);
            bool Parsed = false;
            if (ZEALFS_V1_VERSION == Version)
            {
                Parsed = this->OpenV1(BundleSize);
            }
            else if (ZEALFS_V2_VERSION == Version)
            {
                Parsed = this->OpenV2(BundleSize);
            }

            if (!Parsed || this->m_TemporaryItems.size() > MO_UINT32_MAX)
            {
                this->Close();
                return S_FALSE;
            }

            this->m_Items.reserve(this->m_TemporaryItems.size());
            for (auto const& Entry : this->m_TemporaryItems)
            {
                this->m_Items.push_back(Entry.second);
            }
            this->m_TemporaryItems.clear();

            if (OpenCallback)
            {
                UINT64 TotalFiles = this->m_Items.size();
                UINT64 TotalBytes = this->m_PhysicalSize;
                HRESULT CallbackResult = OpenCallback->SetTotal(
                    &TotalFiles,
                    &TotalBytes);
                if (FAILED(CallbackResult))
                {
                    this->Close();
                    return CallbackResult;
                }
            }

            this->m_IsInitialized = true;
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE Close()
        {
            this->m_IsInitialized = false;
            this->m_Items.clear();
            this->m_TemporaryItems.clear();
            this->m_V2Fat.clear();
            this->m_PagesBitmap.clear();
            this->m_FreeSpace = 0;
            this->m_PhysicalSize = 0;
            this->m_FirstDataPage = 0;
            this->m_ActualPageCount = 0;
            this->m_PageSize = 0;
            this->m_Version = 0;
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

            ZealfsItem const& Item = this->m_Items[Index];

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
            case SevenZipArchiveCreationTime:
            {
                if (Item.HasCreationTime)
                {
                    Value->filetime = Item.CreationTime;
                    Value->vt = VT_FILETIME;
                }
                break;
            }
            case SevenZipArchiveInode:
            {
                Value->uhVal.QuadPart = Item.StartPage;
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
            else if (NumItems > 0 && !Indices)
            {
                return E_INVALIDARG;
            }

            MO_UINT64 TotalSize = 0;
            for (UINT32 i = 0; i < NumItems; ++i)
            {
                UINT32 ActualIndex = AllFilesMode ? i : Indices[i];
                if (ActualIndex >= this->m_Items.size())
                {
                    return E_INVALIDARG;
                }

                ZealfsItem const& Item = this->m_Items[ActualIndex];
                if (!Item.IsDirectory &&
                    !::MoMileFixedIntegerCheckedAddition64(
                        &TotalSize,
                        MO_FALSE,
                        TotalSize,
                        Item.Size))
                {
                    return E_ABORT;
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

            std::vector<std::uint8_t> V2PageBuffer;
            if (ZEALFS_V2_VERSION == this->m_Version)
            {
                V2PageBuffer.resize(this->m_PageSize);
            }

            MO_UINT64 Completed = 0;
            for (UINT32 i = 0; i < NumItems; ++i)
            {
                UINT64 CompletedValue = Completed;
                hr = ExtractCallback->SetCompleted(&CompletedValue);
                if (FAILED(hr))
                {
                    return hr;
                }

                UINT32 ActualIndex = AllFilesMode ? i : Indices[i];
                ZealfsItem const& Item = this->m_Items[ActualIndex];

                ISequentialOutStream* OutputStream = nullptr;
                hr = ExtractCallback->GetStream(
                    ActualIndex,
                    &OutputStream,
                    AskMode);
                if (FAILED(hr))
                {
                    return hr;
                }

                if (Item.IsDirectory)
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

                if (!OutputStream && !TestMode)
                {
                    ::MoMileFixedIntegerCheckedAddition64(
                        &Completed,
                        MO_FALSE,
                        Completed,
                        Item.Size);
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
                HRESULT ExtractHr = S_OK;
                if (ZEALFS_V1_VERSION == this->m_Version)
                {
                    ExtractHr = this->ExtractV1File(
                        Item,
                        OutputStream,
                        ExtractCallback,
                        &Completed,
                        &OperationResult);
                }
                else
                {
                    ExtractHr = this->ExtractV2File(
                        Item,
                        OutputStream,
                        ExtractCallback,
                        V2PageBuffer,
                        &Completed,
                        &OperationResult);
                }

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
                std::wstring VersionText = Mile::FormatWideString(
                    L"ZealFS v%u",
                    static_cast<unsigned int>(this->m_Version));
                Value->bstrVal = ::SysAllocStringLen(
                    VersionText.data(),
                    static_cast<UINT>(VersionText.size()));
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
                Value->ulVal = this->m_PageSize;
                Value->vt = VT_UI4;
                break;
            }
            case SevenZipArchiveUnpackVersion:
            {
                Value->uhVal.QuadPart = this->m_Version;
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

    IInArchive* CreateZealfs()
    {
        return new Zealfs();
    }
}
