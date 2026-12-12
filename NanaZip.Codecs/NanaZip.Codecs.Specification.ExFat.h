/*
 * PROJECT:    NanaZip
 * FILE:       NanaZip.Codecs.Specification.ExFat.h
 * PURPOSE:    Definition for the exFAT file system on-disk structure
 *
 * LICENSE:    The MIT License
 *
 * MAINTAINER: MouriNaruto (Kenji.Mouri@outlook.com)
 */

// References
// - https://learn.microsoft.com/en-us/windows/win32/fileio/exfat-specification

#ifndef NANAZIP_CODECS_SPECIFICATION_EXFAT
#define NANAZIP_CODECS_SPECIFICATION_EXFAT

#include <Mile.Mobility.Portable.Types.h>

// FAT compatible directory entry attribute and timestamp constants.

#define FAT_DIRENT_ATTR_READ_ONLY 0x01
#define FAT_DIRENT_ATTR_HIDDEN 0x02
#define FAT_DIRENT_ATTR_SYSTEM 0x04
#define FAT_DIRENT_ATTR_VOLUME_ID 0x08
#define FAT_DIRENT_ATTR_DIRECTORY 0x10
#define FAT_DIRENT_ATTR_ARCHIVE 0x20
#define FAT_DIRENT_ATTR_DEVICE 0x40

#define FAT_TIMESTAMP_BASE_YEAR 1980

// Main and Backup Boot Region sector layout and signature constants.

#define FPP_MAIN_BOOT_SECTOR_OFFSET 0
#define FPP_BACKUP_BOOT_SECTOR_OFFSET 12
#define FPP_BOOT_REGION_SECTOR_COUNT 12
#define FPP_BOOT_CHECKSUM_SECTOR_INDEX 11
#define FPP_MINIMUM_FAT_OFFSET 24

#define FPP_FILESYSTEM_NAME "EXFAT   "
#define FPP_FILESYSTEM_NAME_LENGTH 8

#define FPP_MAJOR_REVISION 1

#define FPP_MIN_BYTES_PER_SECTOR_SHIFT 9
#define FPP_MAX_BYTES_PER_SECTOR_SHIFT 12
#define FPP_MAX_CLUSTER_SHIFT 25

#define FPP_BOOT_SIGNATURE 0xAA55
#define FPP_EXTENDED_BOOT_SIGNATURE 0xAA550000U

#define FPP_PERCENT_IN_USE_UNKNOWN 0xFF

// FAT table entry and cluster index constants.

#define FPP_FIRST_DATA_CLUSTER 2U
#define FPP_MAXIMUM_CLUSTER_COUNT 0xFFFFFFF5U
#define FPP_MAXIMUM_CLUSTER_INDEX 0xFFFFFFF6U

#define FPP_CLUSTER_FREE 0x00000000U
#define FPP_CLUSTER_BAD 0xFFFFFFF7U
#define FPP_CLUSTER_MEDIA 0xFFFFFFF8U
#define FPP_CLUSTER_LAST 0xFFFFFFFFU

// Directory entry limits and flag constants.

#define FPP_MAX_DIRECTORY_SIZE 0x10000000ULL
#define FPP_MAX_VOLUME_LABEL_LENGTH 11
#define FPP_FILE_NAME_CHARS_PER_ENTRY 15
#define FPP_MAX_FILE_NAME_LENGTH 255
#define FPP_MAX_FILE_NAME_ENTRIES 17
#define FPP_MAX_SECONDARY_ENTRIES 255

#define FPP_MAX_10MS_INCREMENT 199

#define FPP_ALLOCATION_FLAG_POSSIBLE 0x01
#define FPP_ALLOCATION_FLAG_NO_FAT_CHAIN 0x02

#define FPP_BITMAP_FLAG_SECOND_BITMAP 0x01

typedef enum _FPP_TYPE_CODE
{
    NeverUsed = 0x0,
    Invalid = 0x80,
    MinPrimaryCritical = 0x81,
    BitmapType = 0x81,
    UpCaseTableType = 0x82,
    VolumeLabelType = 0x83,
    EncryptionMetaDataType = 0x84,
    FileType = 0x85,
    MaxPrimaryCritical = 0x9F,
    MinPrimaryBenign = 0xA0,
    VolumeGUIDType = 0xA0,
    DummyDirEntryType = 0xA1,
    WindowsCePrimaryType = 0xA2,
    MaxPrimaryBenign = 0xBF,
    MinSecondaryCritical = 0xC0,
    StreamType = 0xC0,
    NameType = 0xC1,
    WindowsCeSecondaryType = 0xC2,
    MaxSecondaryCritical = 0xDF,
    MinSecondaryBenign = 0xE0,
    MaxSecondaryBenign = 0xFF,
} FPP_TYPE_CODE, *PFPP_TYPE_CODE;

typedef struct _FAT_TIME
{
    MO_UINT16 DoubleSeconds : 5;
    MO_UINT16 Minute : 6;
    MO_UINT16 Hour : 5;
} FAT_TIME, *PFAT_TIME;
MO_C_STATIC_ASSERT(sizeof(FAT_TIME) == 2);

typedef struct _FAT_DATE
{
    MO_UINT16 Day : 5;
    MO_UINT16 Month : 4;
    MO_UINT16 Year : 7;
} FAT_DATE, *PFAT_DATE;
MO_C_STATIC_ASSERT(sizeof(FAT_DATE) == 2);

typedef struct _FAT_TIME_STAMP
{
    FAT_TIME Time;
    FAT_DATE Date;
} FAT_TIME_STAMP, *PFAT_TIME_STAMP;
MO_C_STATIC_ASSERT(sizeof(FAT_TIME_STAMP) == 4);

typedef struct _FAT_TIME_ZONE
{
    MO_INT8 Bias : 7;
    MO_INT8 Valid : 1;
} FAT_TIME_ZONE, *PFAT_TIME_ZONE;
MO_C_STATIC_ASSERT(sizeof(FAT_TIME_ZONE) == 1);

typedef struct _FPP_BOOT_SECTOR
{
    MO_UINT8 Jump[3];
    MO_UINT8 Oem[8];
    MO_UINT8 MustBeZero[53];
    MO_UINT64 PartitionOffset;
    MO_UINT64 PartitionLength;
    MO_UINT32 FatOffset;
    MO_UINT32 FatLength;
    MO_UINT32 ClusterHeapOffset;
    MO_UINT32 ClusterCount;
    MO_UINT32 FirstClusterOfRoot;
    MO_UINT32 VolumeSerialNumber;
    union _FileSystemVersion
    {
        MO_UINT16 Value;
        struct _Version
        {
            MO_UINT8 Minor;
            MO_UINT8 Major;
        } Version;
    } FileSystemVersion;
    union _ExtendedFlags
    {
        MO_UINT16 Value;
        struct _Flags
        {
            MO_UINT16 UseSecondaryFat : 1;
            MO_UINT16 VolumeDirty : 1;
            MO_UINT16 PerformSurfaceScan : 1;
            MO_UINT16 ChangeJournalValid : 1;
            MO_UINT16 Reserved : 12;
        } Flags;
    } ExtendedFlags;
    MO_UINT8 BytesPerSectorShift;
    MO_UINT8 SectorsPerClusterShift;
    MO_UINT8 NumberOfFats;
    MO_UINT8 DriveSelect;
    MO_UINT8 PercentInUse;
    MO_UINT8 Reserved[7];
    MO_UINT8 BootCode[390];
    MO_UINT16 EndOfSectorSignature;
} FPP_BOOT_SECTOR, *PFPP_BOOT_SECTOR;
MO_C_STATIC_ASSERT(sizeof(FPP_BOOT_SECTOR) == 512);

typedef struct _FPP_RECORD_HEADER
{
    union _Record
    {
        struct
        {
            MO_UINT8 Code : 5;
            MO_UINT8 Benign : 1;
            MO_UINT8 Secondary : 1;
            MO_UINT8 InUse : 1;
        } Flags;
        MO_UINT8 Value;
    } Record;
} FPP_RECORD_HEADER, *PFPP_RECORD_HEADER;
MO_C_STATIC_ASSERT(sizeof(FPP_RECORD_HEADER) == 1);

typedef struct _FPP_BITMAP_RECORD
{
    FPP_RECORD_HEADER Type;
    MO_UINT8 BitmapFlags;
    MO_UINT8 Reserved[18];
    MO_UINT32 StartingCluster;
    MO_INT64 Size;
} FPP_BITMAP_RECORD, *PFPP_BITMAP_RECORD;
MO_C_STATIC_ASSERT(sizeof(FPP_BITMAP_RECORD) == 32);

typedef struct _FPP_UPCASE_RECORD
{
    FPP_RECORD_HEADER Type;
    MO_UINT8 Reserved0[3];
    MO_UINT32 Checksum;
    MO_UINT8 Reserved1[12];
    MO_UINT32 StartingCluster;
    MO_INT64 Size;
} FPP_UPCASE_RECORD, *PFPP_UPCASE_RECORD;
MO_C_STATIC_ASSERT(sizeof(FPP_UPCASE_RECORD) == 32);

typedef struct _FPP_VOLUME_LABEL_RECORD
{
    FPP_RECORD_HEADER Type;
    MO_UINT8 CharCount;
    MO_WIDE_CHAR Label[15];
} FPP_VOLUME_LABEL_RECORD, *PFPP_VOLUME_LABEL_RECORD;
MO_C_STATIC_ASSERT(sizeof(FPP_VOLUME_LABEL_RECORD) == 32);

typedef struct _FPP_FILE_RECORD
{
    FPP_RECORD_HEADER Type;
    MO_UINT8 SecondaryEntries;
    MO_UINT16 Checksum;
    MO_UINT16 Attributes;
    MO_UINT16 Attributes2;
    FAT_TIME_STAMP CreationTime;
    FAT_TIME_STAMP LastWriteTime;
    FAT_TIME_STAMP LastAccessTime;
    MO_UINT8 CreationTimeMsec;
    MO_UINT8 LastWriteTimeMsec;
    FAT_TIME_ZONE CreationTimeZone;
    FAT_TIME_ZONE LastWriteTimeZone;
    FAT_TIME_ZONE LastAccessTimeZone;
    MO_UINT8 Reserved1[7];
} FPP_FILE_RECORD, *PFPP_FILE_RECORD;
MO_C_STATIC_ASSERT(sizeof(FPP_FILE_RECORD) == 32);

typedef struct _FPP_STREAM_RECORD
{
    FPP_RECORD_HEADER Type;
    MO_UINT8 AllocationFlags;
    MO_UINT8 EfsTailByteCount;
    MO_UINT8 CharCount;
    MO_UINT16 UpcasedNameHash;
    MO_UINT8 EfsHeaderLength;
    MO_UINT8 Reserved2;
    MO_INT64 ValidDataLength;
    MO_UINT32 Reserved3;
    MO_UINT32 FirstClusterOfFile;
    MO_INT64 FileSize;
} FPP_STREAM_RECORD, *PFPP_STREAM_RECORD;
MO_C_STATIC_ASSERT(sizeof(FPP_STREAM_RECORD) == 32);

typedef struct _FPP_NAME_RECORD
{
    FPP_RECORD_HEADER Type;
    MO_UINT8 Reserved;
    MO_WIDE_CHAR Name[15];
} FPP_NAME_RECORD, *PFPP_NAME_RECORD;
MO_C_STATIC_ASSERT(sizeof(FPP_NAME_RECORD) == 32);

typedef struct _FPP_GENERIC_RECORD
{
    union
    {
        struct _Primary
        {
            FPP_RECORD_HEADER Type;
            MO_UINT8 SecondaryEntries;
            MO_UINT16 Checksum;
            MO_UINT16 AllocationFlags;
            MO_UINT8 Data[14];
        } Primary;
        struct _Secondary
        {
            FPP_RECORD_HEADER Type;
            MO_UINT8 AllocationFlags;
            MO_UINT8 Data[18];
        } Secondary;
        FPP_RECORD_HEADER Type;
    } Record;
    MO_UINT32 StartingCluster;
    MO_INT64 Size;
} FPP_GENERIC_RECORD, *PFPP_GENERIC_RECORD;
MO_C_STATIC_ASSERT(sizeof(FPP_GENERIC_RECORD) == 32);

typedef struct _FPP_VOLUME_GUID_RECORD
{
    FPP_RECORD_HEADER Type;
    MO_UINT8 Reserved0;
    MO_UINT16 Checksum;
    MO_UINT16 Flags;
    MO_UINT8 VolumeGUID[16];
    MO_UINT8 Reserved1[10];
} FPP_VOLUME_GUID_RECORD, *PFPP_VOLUME_GUID_RECORD;
MO_C_STATIC_ASSERT(sizeof(FPP_VOLUME_GUID_RECORD) == 32);

typedef struct _FPP_DIRENT
{
    union _Description
    {
        FPP_RECORD_HEADER Type;
        FPP_BITMAP_RECORD Bitmap;
        FPP_UPCASE_RECORD Upcase;
        FPP_VOLUME_LABEL_RECORD VolumeLabel;
        FPP_FILE_RECORD File;
        FPP_STREAM_RECORD Stream;
        FPP_NAME_RECORD Name;
        FPP_GENERIC_RECORD Generic;
        FPP_VOLUME_GUID_RECORD Guid;
    } Description;
} FPP_DIRENT, *PFPP_DIRENT;
MO_C_STATIC_ASSERT(sizeof(FPP_DIRENT) == 32);

#endif // !NANAZIP_CODECS_SPECIFICATION_EXFAT
