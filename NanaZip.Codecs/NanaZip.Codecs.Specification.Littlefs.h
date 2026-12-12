/*
 * PROJECT:    NanaZip
 * FILE:       NanaZip.Codecs.Specification.Littlefs.h
 * PURPOSE:    Definition for the littlefs series file system on-disk structure
 *
 * LICENSE:    The MIT License
 *
 * MAINTAINER: MouriNaruto (Kenji.Mouri@outlook.com)
 */

// References
// - https://github.com/littlefs-project/littlefs/blob/v1-prefix/SPEC.md
// - https://github.com/littlefs-project/littlefs/blob/v1-prefix/lfs1.h
// - https://github.com/littlefs-project/littlefs/blob/v2-prefix/SPEC.md
// - https://github.com/littlefs-project/littlefs/blob/v2-prefix/lfs2.h

#ifndef NANAZIP_CODECS_SPECIFICATION_LITTLEFS
#define NANAZIP_CODECS_SPECIFICATION_LITTLEFS

#include <Mile.Mobility.Portable.Types.h>

/**
 * @brief Block pointers are stored in 32 bits, with the special value
 *        0xffffffff representing a null block address.
 */
#define LITTLEFS_NULL_BLOCK 0xFFFFFFFFU

/**
 * @brief Initial value for the standard 32-bit CRC (polynomial 0x04c11db7)
 *        used by littlefs metadata blocks and commits.
 */
#define LITTLEFS_CRC_INITIAL_VALUE 0xFFFFFFFFU

/**
 * @brief Magic string indicating the presence of littlefs on the device. Must
 *        be the 8-byte string "littlefs".
 */
#define LITTLEFS_SUPERBLOCK_MAGIC "littlefs"

/**
 * @brief Length in bytes of LITTLEFS_SUPERBLOCK_MAGIC.
 */
#define LITTLEFS_SUPERBLOCK_MAGIC_LENGTH 8

/**
 * @brief The maximum number of pointers in a CTZ skip-list block is bounded by
 *        the maximum file size divided by the block size. With 32 bits for file
 *        size, this results in a minimum block size of 104 bytes.
 */
#define LITTLEFS_MINIMUM_BLOCK_SIZE 104

/**
 * @brief Maximum size of a file in bytes supported on disk (<= 2147483647).
 */
#define LITTLEFS_MAXIMUM_FILE_SIZE 2147483647U

/**
 * @brief Pair-pointer for pointing to a specific metadata-pair in the
 *        filesystem. As their name suggests, a metadata pair is stored in two
 *        blocks, with one block acting as a redundant backup in case the other
 *        is corrupted. These two blocks could be anywhere on the disk and may
 *        not be next to each other, so any pointers to directory pairs need to
 *        be stored as two block pointers. A null pair-pointer
 *        (0xffffffff, 0xffffffff) indicates the end of the list.
 */
typedef struct _LITTLEFS_METADATA_PAIR_POINTER
{
    MO_UINT32 Blocks[2];
} LITTLEFS_METADATA_PAIR_POINTER, *PLITTLEFS_METADATA_PAIR_POINTER;
MO_C_STATIC_ASSERT(sizeof(LITTLEFS_METADATA_PAIR_POINTER) == 8);

/**
 * @brief On-disk major version number for littlefs v1.
 */
#define LITTLEFS_V1_VERSION_MAJOR 1

/**
 * @brief On-disk version value for littlefs v1.1 (0x00010001), which is the
 *        first version of littlefs.
 */
#define LITTLEFS_V1_DISK_VERSION 0x00010001U

/**
 * @brief Maximum minor version supported for littlefs v1 on-disk format.
 */
#define LITTLEFS_V1_VERSION_MINOR_MAXIMUM 1

/**
 * @brief Default maximum file name size in bytes for littlefs v1.
 */
#define LITTLEFS_V1_MAXIMUM_NAME_LENGTH 255

/**
 * @brief Highest bit of the dir size in littlefs v1, set to indicate that the
 *        directory's contents continue on the next metadata-pair pointed to by
 *        the tail pointer.
 */
#define LITTLEFS_V1_DIRECTORY_CONTINUE_FLAG 0x80000000U

/**
 * @brief Mask for extracting the byte size of the contents in a littlefs v1
 *        metadata block from the Size field.
 */
#define LITTLEFS_V1_DIRECTORY_SIZE_MASK 0x7FFFFFFFU

/**
 * @brief Highest bit of the entry type in littlefs v1, reserved for marking the
 *        entry as "moved". If an entry is marked as "moved", the entry may also
 *        exist somewhere else in the filesystem. If the entry exists elsewhere,
 *        this entry must be treated as though it does not exist.
 */
#define LITTLEFS_V1_ENTRY_MOVED_FLAG 0x80

/**
 * @brief Mask for extracting the entry type without the "moved" flag in
 *        littlefs v1.
 */
#define LITTLEFS_V1_ENTRY_TYPE_MASK 0x7F

/**
 * @brief Mask for the upper 4-bit nibble of a littlefs v1 entry type, which
 *        specifies the type's data structure used when scanning the filesystem.
 */
#define LITTLEFS_V1_ENTRY_STRUCTURE_MASK 0x70

/**
 * @brief Type of the entry in littlefs v1. Additionally, the type is broken
 *        into two 4-bit nibbles, with the upper nibble specifying the type's
 *        data structure used when scanning the filesystem, and the lower nibble
 *        clarifying the type further when multiple entries share the same data
 *        structure.
 */
typedef enum _LITTLEFS_V1_ENTRY_TYPE
{
    /**
     * @brief File entry (0x11).
     */
    LITTLEFS_V1_ENTRY_TYPE_FILE = 0x11,

    /**
     * @brief Directory entry (0x22).
     */
    LITTLEFS_V1_ENTRY_TYPE_DIRECTORY = 0x22,

    /**
     * @brief Superblock entry (0x2e).
     */
    LITTLEFS_V1_ENTRY_TYPE_SUPERBLOCK = 0x2E,
} LITTLEFS_V1_ENTRY_TYPE, *PLITTLEFS_V1_ENTRY_TYPE;

/**
 * @brief The beginning of the metadata block used in littlefs v1 metadata
 *        pairs.
 */
typedef struct _LITTLEFS_V1_METADATA_HEADER
{
    /**
     * @brief Incremented every update, only the uncorrupted metadata-block with
     *        the most recent revision count contains the valid metadata.
     *        Comparison between revision counts must use sequence comparison
     *        since the revision counts may overflow.
     */
    MO_UINT32 Revision;

    /**
     * @brief Size in bytes of the contents in the current metadata block,
     *        including the metadata-pair metadata and trailing 32-bit CRC.
     *        Additionally, the highest bit of the dir size may be set to
     *        indicate that the directory's contents continue on the next
     *        metadata-pair pointed to by the tail pointer.
     */
    MO_UINT32 Size;

    /**
     * @brief Pointer to the next metadata-pair in the filesystem. A null
     *        pair-pointer (0xffffffff, 0xffffffff) indicates the end of the
     *        list. If the highest bit in the dir size is set, this points to
     *        the next metadata-pair in the current directory, otherwise it
     *        points to an arbitrary metadata-pair. Starting with the
     *        superblock, the tail-pointers form a linked-list containing all
     *        metadata-pairs in the filesystem.
     */
    LITTLEFS_METADATA_PAIR_POINTER Tail;
} LITTLEFS_V1_METADATA_HEADER, *PLITTLEFS_V1_METADATA_HEADER;
MO_C_STATIC_ASSERT(sizeof(LITTLEFS_V1_METADATA_HEADER) == 16);

/**
 * @brief The ending of the metadata block used in littlefs v1 metadata pairs.
 */
typedef struct _LITTLEFS_V1_METADATA_FOOTER
{
    /**
     * @brief 32-bit CRC used to detect corruption from power-loss, from block
     *        end-of-life, or just from noise on the storage bus. The CRC is
     *        appended to the end of each metadata-block. The littlefs uses the
     *        standard CRC-32, which uses a polynomial of 0x04c11db7,
     *        initialized with 0xffffffff.
     */
    MO_UINT32 Crc;
} LITTLEFS_V1_METADATA_FOOTER, *PLITTLEFS_V1_METADATA_FOOTER;
MO_C_STATIC_ASSERT(sizeof(LITTLEFS_V1_METADATA_FOOTER) == 4);

/**
 * @brief Standard entry header for entries stored inside a littlefs v1 metadata
 *        block, followed by EntryLength bytes of entry-specific data,
 *        AttributeLength bytes of system-specific attributes, and NameLength
 *        bytes of entry name.
 */
typedef struct _LITTLEFS_V1_ENTRY_HEADER
{
    /**
     * @brief Type of the entry (LITTLEFS_V1_ENTRY_TYPE), optionally combined
     *        with LITTLEFS_V1_ENTRY_MOVED_FLAG.
     */
    MO_UINT8 EntryType;

    /**
     * @brief Length in bytes of the entry-specific data. This does not include
     *        the entry header size, attributes, or name. The full size in bytes
     *        of the entry is 4 + EntryLength + AttributeLength + NameLength.
     */
    MO_UINT8 EntryLength;

    /**
     * @brief Length of system-specific attributes in bytes. Since attributes
     *        are system-specific, there is not much guarantee on the values in
     *        this section, and systems are expected to work even when it is
     *        empty.
     */
    MO_UINT8 AttributeLength;

    /**
     * @brief Length of the entry name. Entry names are stored as UTF-8,
     *        although most systems will probably only support ASCII. Entry
     *        names cannot contain '/' and cannot be '.' or '..' as these are a
     *        part of the syntax of filesystem paths.
     */
    MO_UINT8 NameLength;
} LITTLEFS_V1_ENTRY_HEADER, *PLITTLEFS_V1_ENTRY_HEADER;
MO_C_STATIC_ASSERT(sizeof(LITTLEFS_V1_ENTRY_HEADER) == 4);

/**
 * @brief Superblock entry content for littlefs v1. The superblock is stored as
 *        a metadata pair in blocks 0 and 1 containing a single superblock entry
 *        whose entry name is the 8-byte magic string "littlefs".
 */
typedef struct _LITTLEFS_V1_SUPERBLOCK_ENTRY_CONTENT
{
    /**
     * @brief Pointer to the root directory's metadata pair.
     */
    LITTLEFS_METADATA_PAIR_POINTER RootDirectory;

    /**
     * @brief Size of the logical block size used by the filesystem in bytes.
     */
    MO_UINT32 BlockSize;

    /**
     * @brief Number of blocks in the filesystem.
     */
    MO_UINT32 BlockCount;

    /**
     * @brief The littlefs version encoded as a 32-bit value. The upper 16 bits
     *        encodes the major version, which is incremented when a
     *        breaking-change is introduced in the filesystem specification. The
     *        lower 16 bits encodes the minor version, which is incremented when
     *        a backwards-compatible change is introduced.
     */
    MO_UINT32 Version;
} LITTLEFS_V1_SUPERBLOCK_ENTRY_CONTENT, *PLITTLEFS_V1_SUPERBLOCK_ENTRY_CONTENT;
MO_C_STATIC_ASSERT(sizeof(LITTLEFS_V1_SUPERBLOCK_ENTRY_CONTENT) == 20);

/**
 * @brief Directory entry content for littlefs v1. Directories are stored in
 *        entries with a pointer to the first metadata pair in the directory. A
 *        directory may be composed of multiple metadata pairs connected by the
 *        tail pointer when the highest bit in the dir size is set.
 */
typedef struct _LITTLEFS_V1_DIRECTORY_ENTRY_CONTENT
{
    /**
     * @brief Pointer to the first metadata pair in the directory.
     */
    LITTLEFS_METADATA_PAIR_POINTER Directory;
} LITTLEFS_V1_DIRECTORY_ENTRY_CONTENT, *PLITTLEFS_V1_DIRECTORY_ENTRY_CONTENT;
MO_C_STATIC_ASSERT(sizeof(LITTLEFS_V1_DIRECTORY_ENTRY_CONTENT) == 8);

/**
 * @brief File entry content for littlefs v1. Files are stored in entries with a
 *        pointer to the head of the file and the size of the file, which
 *        determines the state of the CTZ skip-list being referenced.
 */
typedef struct _LITTLEFS_V1_FILE_ENTRY_CONTENT
{
    /**
     * @brief Pointer to the block that is the head of the file's CTZ skip-list.
     */
    MO_UINT32 FileHead;

    /**
     * @brief Size of file in bytes.
     */
    MO_UINT32 FileSize;
} LITTLEFS_V1_FILE_ENTRY_CONTENT, *PLITTLEFS_V1_FILE_ENTRY_CONTENT;
MO_C_STATIC_ASSERT(sizeof(LITTLEFS_V1_FILE_ENTRY_CONTENT) == 8);

/**
 * @brief On-disk major version number for littlefs v2.
 */
#define LITTLEFS_V2_VERSION_MAJOR 2

/**
 * @brief On-disk version value for littlefs v2.0 (0x00020000).
 */
#define LITTLEFS_V2_DISK_VERSION_2_0 0x00020000U

/**
 * @brief On-disk version value for littlefs v2.1 (0x00020001).
 */
#define LITTLEFS_V2_DISK_VERSION 0x00020001U

/**
 * @brief Maximum minor version supported for littlefs v2 on-disk format.
 */
#define LITTLEFS_V2_VERSION_MINOR_MAXIMUM 1

/**
 * @brief Initial XOR seed tag value at the beginning of a littlefs v2 metadata
 *        block. Neighboring entries have their tags XORed together, starting
 *        with 0xffffffff.
 */
#define LITTLEFS_V2_INITIAL_TAG 0xFFFFFFFFU

/**
 * @brief Special 10-bit tag id (0x3ff) used for any tags that are not
 *        associated with a file, such as directory and global metadata.
 */
#define LITTLEFS_V2_NULL_ID 0x3FF

/**
 * @brief Special 10-bit tag length (0x3ff) indicating that a tag has been
 *        deleted (0 payload bytes on disk).
 */
#define LITTLEFS_V2_DELETED_LENGTH 0x3FF

/**
 * @brief Maximum file name size in bytes supported on disk by littlefs v2
 *        (<= 1022). Stored in the superblock and respected by drivers.
 */
#define LITTLEFS_V2_MAXIMUM_NAME_LENGTH 1022

/**
 * @brief Maximum custom attribute size in bytes supported on disk by
 *        littlefs v2 (<= 1022).
 */
#define LITTLEFS_V2_MAXIMUM_ATTRIBUTE_LENGTH 1022

/**
 * @brief Mask for the upper 4 bits of the 11-bit Type3 field (Type2), used to
 *        distinguish commit CRC tags (0x500) from forward-CRC tags (0x5ff).
 */
#define LITTLEFS_V2_TYPE2_MASK 0x780

/**
 * @brief Mask for the upper 3 bits of the 11-bit Type3 field (Type1), which
 *        groups tags into 8 abstract categories.
 */
#define LITTLEFS_V2_TYPE1_MASK 0x700

/**
 * @brief Lowest bit in the chunk field of a commit CRC tag, indicating the
 *        expected value of the valid bit for any tags in the next commit.
 */
#define LITTLEFS_V2_CCRC_VALID_STATE_FLAG 0x01

/**
 * @brief Lowest bit in the chunk field of a tail tag, set when the tail is a
 *        hard-tail (continuing the current directory).
 */
#define LITTLEFS_V2_TAIL_HARD_FLAG 0x01

/**
 * @brief Exhaustive list of 11-bit metadata tag types in littlefs v2.
 */
typedef enum _LITTLEFS_V2_TYPE
{
    /**
     * @brief Abstract type associating an id with a file name and file type
     *        (0x0xx).
     */
    LITTLEFS_V2_TYPE_NAME = 0x000,

    /**
     * @brief Initializes the id + name as a regular file (0x001).
     */
    LITTLEFS_V2_TYPE_REGULAR = 0x001,

    /**
     * @brief Initializes the id + name as a directory (0x002).
     */
    LITTLEFS_V2_TYPE_DIRECTORY = 0x002,

    /**
     * @brief Initializes the id as a superblock entry (0x0ff).
     */
    LITTLEFS_V2_TYPE_SUPERBLOCK = 0x0FF,

    /**
     * @brief Abstract type associating an id with an on-disk data structure
     *        (0x2xx). Any struct tag supersedes all previous structs for that
     *        id.
     */
    LITTLEFS_V2_TYPE_STRUCT = 0x200,

    /**
     * @brief Gives the id a directory data structure containing a pointer to
     *        the first metadata-pair in the directory (0x200).
     */
    LITTLEFS_V2_TYPE_DIRECTORY_STRUCTURE = 0x200,

    /**
     * @brief Gives the id an inline data structure storing small file data
     *        directly in the tag's data area (0x201).
     */
    LITTLEFS_V2_TYPE_INLINE_STRUCTURE = 0x201,

    /**
     * @brief Gives the id a CTZ skip-list data structure storing files that
     *        cannot fit in the metadata pair (0x202).
     */
    LITTLEFS_V2_TYPE_CTZ_STRUCTURE = 0x202,

    /**
     * @brief Abstract type attaching an 8-bit typed user attribute to an id
     *        (0x3xx).
     */
    LITTLEFS_V2_TYPE_USER_ATTRIBUTE = 0x300,

    /**
     * @brief Abstract type for file id array splice operations (0x4xx).
     */
    LITTLEFS_V2_TYPE_SPLICE = 0x400,

    /**
     * @brief Creates a new file with this id, shifting existing ids >= id up
     *        by one (0x401).
     */
    LITTLEFS_V2_TYPE_CREATE = 0x401,

    /**
     * @brief Deletes the file with this id, shifting existing ids > id down by
     *        one (0x4ff).
     */
    LITTLEFS_V2_TYPE_DELETE = 0x4FF,

    /**
     * @brief Abstract type for commit checksum tags (0x5xx).
     */
    LITTLEFS_V2_TYPE_CRC = 0x500,

    /**
     * @brief Marks the end of a commit and provides a 32-bit CRC checksum for
     *        all metadata since the previous CRC tag, followed by optional
     *        program-aligned padding (0x500).
     */
    LITTLEFS_V2_TYPE_CCRC = 0x500,

    /**
     * @brief Optional forward-CRC tag containing a checksum of erased bytes in
     *        the next commit region (0x5ff).
     */
    LITTLEFS_V2_TYPE_FCRC = 0x5FF,

    /**
     * @brief Abstract type providing the tail pointer for the metadata pair
     *        itself (0x6xx).
     */
    LITTLEFS_V2_TYPE_TAIL = 0x600,

    /**
     * @brief Provides a soft-tail pointer to the next metadata pair in the
     *        filesystem threaded list, not belonging to the current directory
     *        (0x600).
     */
    LITTLEFS_V2_TYPE_SOFT_TAIL = 0x600,

    /**
     * @brief Provides a hard-tail pointer to the next metadata pair belonging
     *        to the current split directory (0x601).
     */
    LITTLEFS_V2_TYPE_HARD_TAIL = 0x601,

    /**
     * @brief Abstract type providing XOR delta bits for global state entries
     *        (0x7xx).
     */
    LITTLEFS_V2_TYPE_GLOBAL_STATE = 0x700,

    /**
     * @brief Provides XOR delta bits for the global move state (0x7ff).
     */
    LITTLEFS_V2_TYPE_MOVE_STATE = 0x7FF,
} LITTLEFS_V2_TYPE, *PLITTLEFS_V2_TYPE;

/**
 * @brief Decoded 32-bit metadata tag in littlefs v2. Note that tags stored in
 *        commits on disk are stored in big-endian byte order and XORed with the
 *        previous tag, whereas the MoveTag inside LITTLEFS_V2_MOVE_STATE is
 *        stored in little-endian byte order.
 */
typedef union _LITTLEFS_V2_METADATA_TAG
{
    struct
    {
        /**
         * @brief Length of the data in bytes, or LITTLEFS_V2_DELETED_LENGTH
         *        (0x3ff) if this tag has been deleted.
         */
        MO_UINT32 Length : 10;

        /**
         * @brief File id associated with the tag, or LITTLEFS_V2_NULL_ID
         *        (0x3ff) for directory and global metadata.
         */
        MO_UINT32 Id : 10;

        /**
         * @brief 11-bit tag type (Type3), broken down into a 3-bit abstract
         *        type (Type1) and an 8-bit chunk field.
         */
        MO_UINT32 Type : 11;

        /**
         * @brief Valid bit (0 when valid after XOR decoding, 1 when invalid).
         */
        MO_UINT32 Invalid : 1;
    } Information;
    struct
    {
        MO_UINT32 Length : 10;
        MO_UINT32 Id : 10;
        MO_UINT32 Chunk : 8;
        MO_UINT32 AbstractType : 3;
        MO_UINT32 Invalid : 1;
    } ChunkInformation;
    MO_UINT32 Value;
} LITTLEFS_V2_METADATA_TAG, *PLITTLEFS_V2_METADATA_TAG;
MO_C_STATIC_ASSERT(sizeof(LITTLEFS_V2_METADATA_TAG) == 4);

/**
 * @brief Beginning of a littlefs v2 metadata block, containing the 32-bit
 *        revision count incremented every erase cycle.
 */
typedef struct _LITTLEFS_V2_METADATA_BLOCK_HEADER
{
    /**
     * @brief Incremented every erase cycle. If both blocks in a pair contain
     *        valid commits, only the block with the most recent revision count
     *        should be used (via sequence comparison).
     */
    MO_UINT32 Revision;
} LITTLEFS_V2_METADATA_BLOCK_HEADER, *PLITTLEFS_V2_METADATA_BLOCK_HEADER;
MO_C_STATIC_ASSERT(sizeof(LITTLEFS_V2_METADATA_BLOCK_HEADER) == 4);

/**
 * @brief Inline-struct payload of a littlefs v2 superblock entry, storing
 *        format-time version and configuration limits.
 */
typedef struct _LITTLEFS_V2_SUPERBLOCK_INLINE_STRUCTURE
{
    /**
     * @brief The version of littlefs at format time, with the upper 16 bits
     *        containing the major version and the lower 16 bits containing the
     *        minor version (e.g. 0x00020000 or 0x00020001).
     */
    MO_UINT32 Version;

    /**
     * @brief Size of the logical block size used by the filesystem in bytes.
     */
    MO_UINT32 BlockSize;

    /**
     * @brief Number of blocks in the filesystem.
     */
    MO_UINT32 BlockCount;

    /**
     * @brief Maximum size of file names in bytes.
     */
    MO_UINT32 MaximumNameLength;

    /**
     * @brief Maximum size of files in bytes.
     */
    MO_UINT32 MaximumFileLength;

    /**
     * @brief Maximum size of file attributes in bytes.
     */
    MO_UINT32 MaximumAttributeLength;
} LITTLEFS_V2_SUPERBLOCK_INLINE_STRUCTURE,
    *PLITTLEFS_V2_SUPERBLOCK_INLINE_STRUCTURE;
MO_C_STATIC_ASSERT(sizeof(LITTLEFS_V2_SUPERBLOCK_INLINE_STRUCTURE) == 24);

/**
 * @brief Fixed prefix of a freshly formatted littlefs v2 superblock metadata
 *        block. The superblock must always be the first entry (id 0) in the
 *        metadata pair, and the name tag must always be the first tag, placing
 *        the magic string "littlefs" at offset 8 of the superblock block.
 */
typedef struct _LITTLEFS_V2_SUPERBLOCK_HEADER
{
    /**
     * @brief Metadata block revision count in little-endian.
     */
    MO_UINT32 Revision;

    /**
     * @brief Raw big-endian XOR-encoded superblock name tag.
     */
    MO_UINT32 SuperBlockTag;

    /**
     * @brief Magic string "littlefs" (8 bytes).
     */
    MO_CHAR Magic[LITTLEFS_SUPERBLOCK_MAGIC_LENGTH];

    /**
     * @brief Raw big-endian XOR-encoded inline-struct tag.
     */
    MO_UINT32 StructureTag;

    /**
     * @brief Superblock configuration structure in little-endian.
     */
    LITTLEFS_V2_SUPERBLOCK_INLINE_STRUCTURE SuperBlock;
} LITTLEFS_V2_SUPERBLOCK_HEADER, *PLITTLEFS_V2_SUPERBLOCK_HEADER;
MO_C_STATIC_ASSERT(sizeof(LITTLEFS_V2_SUPERBLOCK_HEADER) == 44);

/**
 * @brief Payload of a LITTLEFS_V2_TYPE_DIRECTORY_STRUCTURE (0x200) tag.
 */
typedef struct _LITTLEFS_V2_DIRECTORY_STRUCTURE
{
    /**
     * @brief Pointer to the first metadata-pair in the directory.
     */
    LITTLEFS_METADATA_PAIR_POINTER Directory;
} LITTLEFS_V2_DIRECTORY_STRUCTURE, *PLITTLEFS_V2_DIRECTORY_STRUCTURE;
MO_C_STATIC_ASSERT(sizeof(LITTLEFS_V2_DIRECTORY_STRUCTURE) == 8);

/**
 * @brief Payload of a LITTLEFS_V2_TYPE_CTZ_STRUCTURE (0x202) tag.
 */
typedef struct _LITTLEFS_V2_CTZ_STRUCTURE
{
    /**
     * @brief Pointer to the block that is the head of the file's CTZ skip-list.
     */
    MO_UINT32 FileHead;

    /**
     * @brief Size of the file in bytes.
     */
    MO_UINT32 FileSize;
} LITTLEFS_V2_CTZ_STRUCTURE, *PLITTLEFS_V2_CTZ_STRUCTURE;
MO_C_STATIC_ASSERT(sizeof(LITTLEFS_V2_CTZ_STRUCTURE) == 8);

/**
 * @brief Payload of a LITTLEFS_V2_TYPE_TAIL (0x600 / 0x601) tag.
 */
typedef struct _LITTLEFS_V2_TAIL_STRUCTURE
{
    /**
     * @brief Pointer to the next metadata-pair.
     */
    LITTLEFS_METADATA_PAIR_POINTER Tail;
} LITTLEFS_V2_TAIL_STRUCTURE, *PLITTLEFS_V2_TAIL_STRUCTURE;
MO_C_STATIC_ASSERT(sizeof(LITTLEFS_V2_TAIL_STRUCTURE) == 8);

/**
 * @brief Payload of a LITTLEFS_V2_TYPE_MOVE_STATE (0x7ff) global state delta
 *        tag. Distributed across metadata pairs and combined via bitwise XOR.
 */
typedef struct _LITTLEFS_V2_MOVE_STATE
{
    /**
     * @brief Little-endian encoded tag storing the sync bit (Invalid bit), move
     *        type (0x000 or 0x4ff), and 10-bit source file id being moved.
     */
    LITTLEFS_V2_METADATA_TAG MoveTag;

    /**
     * @brief Pointer to the metadata-pair containing the source of the ongoing
     *        move.
     */
    LITTLEFS_METADATA_PAIR_POINTER Pair;
} LITTLEFS_V2_MOVE_STATE, *PLITTLEFS_V2_MOVE_STATE;
MO_C_STATIC_ASSERT(sizeof(LITTLEFS_V2_MOVE_STATE) == 12);

/**
 * @brief Payload of an optional LITTLEFS_V2_TYPE_FCRC (0x5ff) tag.
 */
typedef struct _LITTLEFS_V2_FCRC_STRUCTURE
{
    /**
     * @brief Number of bytes after this commit's CRC tag padding to include in
     *        the forward-CRC.
     */
    MO_UINT32 Size;

    /**
     * @brief CRC-32 of the erased bytes after this commit's CRC tag padding.
     */
    MO_UINT32 Crc;
} LITTLEFS_V2_FCRC_STRUCTURE, *PLITTLEFS_V2_FCRC_STRUCTURE;
MO_C_STATIC_ASSERT(sizeof(LITTLEFS_V2_FCRC_STRUCTURE) == 8);

#endif // !NANAZIP_CODECS_SPECIFICATION_LITTLEFS
