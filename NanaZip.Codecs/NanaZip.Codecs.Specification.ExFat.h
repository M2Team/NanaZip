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
