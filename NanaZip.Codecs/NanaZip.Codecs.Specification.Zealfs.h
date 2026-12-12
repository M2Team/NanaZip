/*
 * PROJECT:    NanaZip
 * FILE:       NanaZip.Codecs.Specification.Zealfs.h
 * PURPOSE:    Definition for the ZealFS series file system on-disk structure
 *
 * LICENSE:    The MIT License
 *
 * MAINTAINER: MouriNaruto (Kenji.Mouri@outlook.com)
 */

// References
// - https://github.com/Zeal8bit/Zeal-8-bit-OS
//   - include/time_h.asm
//   - kernel_headers/sdcc/include/zos_time.h
// - https://github.com/Zeal8bit/ZealFS
//   - include/zealfs_v1.h
//   - include/zealfs_v2.h

#ifndef NANAZIP_CODECS_SPECIFICATION_ZEALFS
#define NANAZIP_CODECS_SPECIFICATION_ZEALFS

#include <Mile.Mobility.Portable.Types.h>

/**
 * @brief Specifies a date and time, using individual members for the month,
 *        day, year, weekday, hour, minute, and second, with the format used
 *        in the Zeal 8-bit OS, which is using BCD encoding for all values.
 */
typedef struct _ZEALOS_TIME
{
    /**
     * @brief The year. The valid values for this member are 1970 through 2999.
     *        The Year[0] member contains the high part (hundreds) of the year,
     *        and the Year[1] member contains the low part of the year.
     */
    MO_UINT8 Year[2];

    /**
     * @brief The month. The valid values for this member are 1 through 12. The
     *        1 is January, 2 is February, and so on.
     */
    MO_UINT8 Month;

    /**
     * @brief The day of the month. The valid values for this member are 1
     *        through 31.
     */
    MO_UINT8 Day;

    /**
     * @brief The day of the week. The valid values for this member are 0
     *        through 6. The 0 is Sunday, 1 is Monday, and so on.
     */
    MO_UINT8 Date;

    /**
     * @brief The hour. The valid values for this member are 0 through 23.
     */
    MO_UINT8 Hours;

    /**
     * @brief The minute. The valid values for this member are 0 through 59.
     */
    MO_UINT8 Minutes;

    /**
     * @brief The second. The valid values for this member are 0 through 59.
     */
    MO_UINT8 Seconds;
} ZEALOS_TIME, *PZEALOS_TIME;
MO_C_STATIC_ASSERT(sizeof(ZEALOS_TIME) == 8);

/**
 * @brief The signature for all ZealFS versions, must be 'Z' ascii code.
 */
#define ZEALFS_MAGIC 'Z'

/**
 * @brief The maximum length of file and directory names in all ZealFS versions,
 *        including the extension.
 */
#define ZEALFS_MAXIMUM_NAME_LENGTH 16

/**
 * @brief Entry flag bit indicating the entry represents a directory.
 */
#define ZEALFS_ENTRY_FLAG_IS_DIRECTORY 0x01

/**
 * @brief Entry flag bit indicating the entry slot is occupied.
 */
#define ZEALFS_ENTRY_FLAG_IS_OCCUPIED 0x80

/**
 * @brief The structure of the common partition header for all ZealFS versions.
 */
typedef struct _ZEALFS_COMMON_HEADER
{
    /**
     * @brief Must be ZEALFS_MAGIC.
     */
    MO_UINT8 Magic;

    /**
     * @brief Version of the file system.
     */
    MO_UINT8 Version;
} ZEALFS_COMMON_HEADER, *PZEALFS_COMMON_HEADER;
MO_C_STATIC_ASSERT(sizeof(ZEALFS_COMMON_HEADER) == 2);

/**
 * @brief The file system version number for ZealFS v1.
 */
#define ZEALFS_V1_VERSION 1

/**
 * @brief The page size for ZealFS v1.
 */
#define ZEALFS_V1_PAGE_SIZE 256

/**
 * @brief The maximum number of pages for ZealFS v1.
 */
#define ZEALFS_V1_MAXIMUM_PAGE_COUNT 256

/**
 * @brief The bitmap size for ZealFS v1.
 */
#define ZEALFS_V1_BITMAP_SIZE (ZEALFS_V1_MAXIMUM_PAGE_COUNT / 8)

/**
 * @brief The reserved size in partition header for ZealFS v1.
 */
#define ZEALFS_V1_RESERVED_SIZE 28

/**
 * @brief The minimum partition size for ZealFS v1. According to related FUSE
 *        implementation, the minimum bitmap size seems to be 1 a.k.a. 8 bits
 *        which for 8 pages.
 */
#define ZEALFS_V1_MINIMUM_PARTITION_SIZE (8 * ZEALFS_V1_PAGE_SIZE)

/**
 * @brief The usable file payload size in bytes per page for ZealFS v1.
 */
#define ZEALFS_V1_FILE_DATA_SIZE (ZEALFS_V1_PAGE_SIZE - 1)

/**
 * @brief The reserved size in a file or directory entry for ZealFS v1.
 */
#define ZEALFS_V1_ENTRY_RESERVED_SIZE 4

/**
 * @brief The partition header for ZealFS v1.
 */
typedef struct _ZEALFS_V1_HEADER
{
    /**
     * @brief The common partition header for all ZealFS versions.
     */
    ZEALFS_COMMON_HEADER Common;

    /**
     * @brief Number of bytes composing the bitmap. No matter how big the disk
     *        actually is, the bitmap is always ZEALFS_V1_BITMAP_SIZE bytes big,
     *        thus we need field to mark the actual number of bytes we will be
     *        using.
     */
    MO_UINT8 BitmapSize;

    /**
     * @brief Number of free pages.
     */
    MO_UINT8 FreePages;

    /**
     * @brief Bitmap for the free pages. A used page is marked as 1, else 0.
     *        (256 pages/8-bit = 32)
     */
    MO_UINT8 PagesBitmap[ZEALFS_V1_BITMAP_SIZE];

    /**
     * @brief Reserved bytes, to align the entries and for future use, such as
     *        extended root directory, volume name, extra bitmap, etc...
     */
    MO_UINT8 Reserved[ZEALFS_V1_RESERVED_SIZE];
} ZEALFS_V1_HEADER, *PZEALFS_V1_HEADER;
MO_C_STATIC_ASSERT(sizeof(ZEALFS_V1_HEADER) == 64);

/**
 * @brief The directory and file table entry for ZealFS v1.
 */
typedef struct _ZEALFS_V1_ENTRY
{
    /**
     * @brief Entry flags (ZEALFS_ENTRY_FLAG_IS_*).
     */
    MO_UINT8 Flags;

    /**
     * @brief File or directory ASCII name, padded with NUL bytes if shorter
     *        than ZEALFS_MAXIMUM_NAME_LENGTH.
     */
    MO_CHAR Name[ZEALFS_MAXIMUM_NAME_LENGTH];

    /**
     * @brief Starting page index of the file or directory content.
     */
    MO_UINT8 StartPage;

    /**
     * @brief Size of the file in bytes in little-endian, or ZEALFS_V1_PAGE_SIZE
     *        for directories.
     */
    MO_UINT16 Size;

    /**
     * @brief Date and time of creation in Zeal 8-bit OS BCD format.
     */
    ZEALOS_TIME CreationTime;

    /**
     * @brief Reserved bytes for future use and 32-byte entry alignment.
     */
    MO_UINT8 Reserved[ZEALFS_V1_ENTRY_RESERVED_SIZE];
} ZEALFS_V1_ENTRY, *PZEALFS_V1_ENTRY;
MO_C_STATIC_ASSERT(sizeof(ZEALFS_V1_ENTRY) == 32);

/**
 * @brief The on-disk layout of a file data page for ZealFS v1.
 */
typedef struct _ZEALFS_V1_FILE_PAGE
{
    /**
     * @brief Page index of the next page in the file chain, or 0 if this is the
     *        last page.
     */
    MO_UINT8 NextPage;

    /**
     * @brief Raw file content bytes stored in this page.
     */
    MO_UINT8 Data[ZEALFS_V1_FILE_DATA_SIZE];
} ZEALFS_V1_FILE_PAGE, *PZEALFS_V1_FILE_PAGE;
MO_C_STATIC_ASSERT(sizeof(ZEALFS_V1_FILE_PAGE) == ZEALFS_V1_PAGE_SIZE);

/**
 * @brief The file system version number for ZealFS v2.
 */
#define ZEALFS_V2_VERSION 2

/**
 * @brief The base page size in bytes (when PageSize shift is 0) for ZealFS v2.
 */
#define ZEALFS_V2_BASE_PAGE_SIZE 256

/**
 * @brief The maximum page size shift value (65536-byte pages) for ZealFS v2.
 */
#define ZEALFS_V2_MAXIMUM_PAGE_SIZE_SHIFT 8

/**
 * @brief The maximum page size in bytes for ZealFS v2.
 */
#define ZEALFS_V2_MAXIMUM_PAGE_SIZE \
    (ZEALFS_V2_BASE_PAGE_SIZE << ZEALFS_V2_MAXIMUM_PAGE_SIZE_SHIFT)

/**
 * @brief The maximum number of pages for ZealFS v2.
 */
#define ZEALFS_V2_MAXIMUM_PAGE_COUNT 65536

/**
 * @brief The maximum allocation bitmap size in bytes for ZealFS v2.
 */
#define ZEALFS_V2_MAXIMUM_BITMAP_SIZE (ZEALFS_V2_MAXIMUM_PAGE_COUNT / 8)

/**
 * @brief The minimum partition size in bytes for ZealFS v2.
 */
#define ZEALFS_V2_MINIMUM_PARTITION_SIZE (8 * ZEALFS_V2_BASE_PAGE_SIZE)

/**
 * @brief The page index where the File Allocation Table (FAT) starts in
 *        ZealFS v2.
 */
#define ZEALFS_V2_FAT_START_PAGE 1

/**
 * @brief The maximum number of pages occupied by the FAT in ZealFS v2.
 */
#define ZEALFS_V2_MAXIMUM_FAT_PAGE_COUNT 2

#pragma pack(push, ZEALFS_V2_HEADER_PRAGMA_PACK, 1)
/**
 * @brief The fixed prefix of the partition header for ZealFS v2, followed
 *        immediately on disk by BitmapSize bytes of allocation bitmap and
 *        padding up to a 32-byte boundary.
 */
typedef struct _ZEALFS_V2_HEADER
{
    /**
     * @brief The common partition header for all ZealFS versions.
     */
    ZEALFS_COMMON_HEADER Common;

    /**
     * @brief Number of bytes composing the page allocation bitmap, in
     *        little-endian.
     */
    MO_UINT16 BitmapSize;

    /**
     * @brief Number of free pages in the partition, in little-endian.
     */
    MO_UINT16 FreePages;

    /**
     * @brief Encoded page size shift (0..8), where actual page size in bytes is
     *        (ZEALFS_V2_BASE_PAGE_SIZE << PageSize).
     */
    MO_UINT8 PageSize;
} ZEALFS_V2_HEADER, *PZEALFS_V2_HEADER;
#pragma pack(pop, ZEALFS_V2_HEADER_PRAGMA_PACK)
MO_C_STATIC_ASSERT(sizeof(ZEALFS_V2_HEADER) == 7);

#pragma pack(push, ZEALFS_V2_ENTRY_PRAGMA_PACK, 1)
/**
 * @brief The directory and file table entry for ZealFS v2.
 */
typedef struct _ZEALFS_V2_ENTRY
{
    /**
     * @brief Entry flags (ZEALFS_ENTRY_FLAG_IS_*).
     */
    MO_UINT8 Flags;

    /**
     * @brief File or directory ASCII name, padded with NUL bytes if shorter
     *        than ZEALFS_MAXIMUM_NAME_LENGTH.
     */
    MO_CHAR Name[ZEALFS_MAXIMUM_NAME_LENGTH];

    /**
     * @brief Starting page index of the file or directory content, in
     *        little-endian.
     */
    MO_UINT16 StartPage;

    /**
     * @brief Size of the file in bytes in little-endian, or page size for
     *        directories.
     */
    MO_UINT32 Size;

    /**
     * @brief Date and time of creation in Zeal 8-bit OS BCD format.
     */
    ZEALOS_TIME CreationTime;

    /**
     * @brief Reserved byte for future use.
     */
    MO_UINT8 Reserved;
} ZEALFS_V2_ENTRY, *PZEALFS_V2_ENTRY;
#pragma pack(pop, ZEALFS_V2_ENTRY_PRAGMA_PACK)
MO_C_STATIC_ASSERT(sizeof(ZEALFS_V2_ENTRY) == 32);

#endif // !NANAZIP_CODECS_SPECIFICATION_ZEALFS
