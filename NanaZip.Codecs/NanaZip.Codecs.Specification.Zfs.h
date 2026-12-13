/*
 * PROJECT:    NanaZip
 * FILE:       NanaZip.Codecs.Specification.Zfs.h
 * PURPOSE:    Definition for the ZFS file system on-disk structure
 *
 * LICENSE:    The MIT License
 *
 * MAINTAINER: MouriNaruto (Kenji.Mouri@outlook.com)
 */

// References: https://github.com/ahrens/zfsondisk (30ae2531352a)
// - ZFS On-Disk Specification (Draft, August 22, 2006, Sun Microsystems, Inc.)
//   in ondiskformatfinal.odt.
// - ZFS On-disk Format in docs/zfs_internals.md and its layout diagrams in
//   docs/Figures/src/ for the extended block pointers and ZAP keys.

#ifndef NANAZIP_CODECS_SPECIFICATION_ZFS
#define NANAZIP_CODECS_SPECIFICATION_ZFS

#include <Mile.Mobility.Portable.Types.h>

/**
 * @brief Base-2 logarithm of the standard ZFS 512-byte sector unit used by DVA
 *        offsets, block sizes, and dnode physical sector counts.
 */
#define ZFS_SECTOR_SHIFT 9

/**
 * @brief Size in bytes of a standard ZFS sector (1 << 9 = 512 bytes).
 */
#define ZFS_SECTOR_SIZE 512U

/**
 * @brief Smallest data or indirect block in the original format (Section 3.1).
 */
#define ZFS_MINIMUM_BLOCK_SIZE ZFS_SECTOR_SIZE

/**
 * @brief Maximum logical and physical block size (128 KiB) defined in the ZFS
 *        on-disk specification.
 */
#define ZFS_MAXIMUM_BLOCK_SIZE 131072U

/**
 * @brief Byte size of one block pointer, including an embedded-data pointer.
 */
#define ZFS_BLOCK_POINTER_SIZE 128U

/**
 * @brief Maximum number of block pointers in a 128 KiB indirect block.
 */
#define ZFS_INDIRECT_BLOCK_MAX_POINTERS \
    (ZFS_MAXIMUM_BLOCK_SIZE / ZFS_BLOCK_POINTER_SIZE)

/**
 * @brief Four copies of the vdev label are written to each physical vdev: L0
 *        and L1 at the front of the device, and L2 and L3 at the back of the
 *        device.
 */
#define ZFS_VDEV_LABEL_COUNT 4

/**
 * @brief First 8 KiB of a vdev label left blank to preserve VTOC disk labels.
 */
#define ZFS_VDEV_LABEL_BLANK_SIZE (8U * 1024U)

/**
 * @brief Reserved 8 KiB boot block header region inside a vdev label.
 */
#define ZFS_VDEV_LABEL_BOOT_HEADER_SIZE (8U * 1024U)

/**
 * @brief 112 KiB region inside a vdev label holding XDR-encoded name-value
 *        pairs describing the vdev and its top-level vdev subtree.
 */
#define ZFS_VDEV_LABEL_NVLIST_SIZE (112U * 1024U)

/**
 * @brief 128 KiB region inside a vdev label holding the array of uberblock
 *        structures.
 */
#define ZFS_VDEV_LABEL_UBERBLOCK_ARRAY_SIZE (128U * 1024U)

/**
 * @brief Total byte size (256 KiB) of a single physical vdev label.
 */
#define ZFS_VDEV_LABEL_SIZE (256U * 1024U)

/**
 * @brief Byte offsets from the start of each label, not from the device.
 */
#define ZFS_VDEV_LABEL_NVLIST_OFFSET \
    (ZFS_VDEV_LABEL_BLANK_SIZE + ZFS_VDEV_LABEL_BOOT_HEADER_SIZE)
#define ZFS_VDEV_LABEL_UBERBLOCK_ARRAY_OFFSET \
    (ZFS_VDEV_LABEL_NVLIST_OFFSET + ZFS_VDEV_LABEL_NVLIST_SIZE)

/**
 * @brief 3.5 MiB boot block reserved space immediately following L0 and L1.
 */
#define ZFS_BOOT_BLOCK_RESERVE_SIZE (3584U * 1024U)

/**
 * @brief Physical byte offset (4 MiB) from the start of a leaf vdev where
 *        allocatable block storage begins (after L0, L1, and the 3.5 MiB boot
 *        block). Physical address = (offset << 9) + ZFS_VDEV_DATA_OFFSET.
 */
#define ZFS_VDEV_DATA_OFFSET 0x400000ULL

/**
 * @brief Total byte size (512 KiB) reserved at the end of a physical vdev for
 *        redundant labels L2 and L3.
 */
#define ZFS_VDEV_END_LABELS_SIZE (512U * 1024U)

/**
 * @brief Minimum base-2 logarithm of an uberblock slot size (1 KiB = 1024
 *        bytes, yielding up to 128 uberblocks in the 128 KiB array).
 */
#define ZFS_UBERBLOCK_MINIMUM_SHIFT 10

/**
 * @brief Slot size and number of slots per label for the 1 KiB layout in
 *        Section 1.3. The slot stride is not sizeof(ZFS_UBERBLOCK).
 */
#define ZFS_UBERBLOCK_MINIMUM_SIZE (1U << ZFS_UBERBLOCK_MINIMUM_SHIFT)
#define ZFS_VDEV_LABEL_MAX_UBERBLOCKS \
    (ZFS_VDEV_LABEL_UBERBLOCK_ARRAY_SIZE / ZFS_UBERBLOCK_MINIMUM_SIZE)

/**
 * @brief Native-endian nvlist encoding identifier in the 4-byte nvlist header.
 */
#define ZFS_NVLIST_ENCODE_NATIVE 0

/**
 * @brief XDR nvlist encoding identifier in the 4-byte nvlist header. All vdev
 *        label and MOS configuration name-value pairs use XDR encoding.
 */
#define ZFS_NVLIST_ENCODE_XDR 1

/**
 * @brief Top-level vdev label nvlist keys (Section 1.3.3). The pool name is
 *        a string and the vdev tree is an nvlist. The other values are uint64.
 */
#define ZFS_VDEV_LABEL_VERSION_KEY "version"
#define ZFS_VDEV_LABEL_NAME_KEY "name"
#define ZFS_VDEV_LABEL_STATE_KEY "state"
#define ZFS_VDEV_LABEL_TXG_KEY "txg"
#define ZFS_VDEV_LABEL_POOL_GUID_KEY "pool_guid"
#define ZFS_VDEV_LABEL_TOP_GUID_KEY "top_guid"
#define ZFS_VDEV_LABEL_GUID_KEY "guid"
#define ZFS_VDEV_LABEL_TREE_KEY "vdev_tree"

/**
 * @brief Keys of a vdev tree node. Type, path and device ID are strings;
 *        children is an array of nvlists. The remaining fields are uint64.
 *        Not every node has every key.
 */
#define ZFS_VDEV_TREE_TYPE_KEY "type"
#define ZFS_VDEV_TREE_ID_KEY "id"
#define ZFS_VDEV_TREE_GUID_KEY "guid"
#define ZFS_VDEV_TREE_PATH_KEY "path"
#define ZFS_VDEV_TREE_DEVICE_ID_KEY "devid"
#define ZFS_VDEV_TREE_METASLAB_ARRAY_KEY "metaslab_array"
#define ZFS_VDEV_TREE_METASLAB_SHIFT_KEY "metaslab_shift"
#define ZFS_VDEV_TREE_ASHIFT_KEY "ashift"
#define ZFS_VDEV_TREE_ASIZE_KEY "asize"
#define ZFS_VDEV_TREE_CHILDREN_KEY "children"

/**
 * @brief String values for ZFS_VDEV_TREE_TYPE_KEY (Table 2).
 */
#define ZFS_VDEV_TYPE_DISK "disk"
#define ZFS_VDEV_TYPE_FILE "file"
#define ZFS_VDEV_TYPE_MIRROR "mirror"
#define ZFS_VDEV_TYPE_RAIDZ "raidz"
#define ZFS_VDEV_TYPE_REPLACING "replacing"
#define ZFS_VDEV_TYPE_ROOT "root"

/**
 * @brief 64-bit magic number (0x00bab10c, "oo-ba-block") identifying a valid
 *        uberblock in the writer's native endianness.
 */
#define ZFS_UBERBLOCK_MAGIC 0x0000000000BAB10CULL

/**
 * @brief Value read as a 64-bit word when the uberblock needs byte swapping.
 */
#define ZFS_UBERBLOCK_MAGIC_SWAPPED 0x0CB1BA0000000000ULL

/**
 * @brief Initial ZFS on-disk format version defined by the specification.
 */
#define ZFS_SPECIFICATION_VERSION 1ULL

/**
 * @brief Maximum number of Data Virtual Addresses (DVAs) stored in a single
 *        block pointer (single, double, or triple wide).
 */
#define ZFS_BLOCK_POINTER_MAX_DVAS 3

/**
 * @brief Bit 39 of the host-order property word selects the embedded-data
 *        layout. Test it before interpreting the first six words as DVAs.
 */
#define ZFS_BLOCK_POINTER_EMBEDDED_MASK 0x0000008000000000ULL

/**
 * @brief Total capacity of the three discontiguous payload regions of an
 *        embedded block pointer. Only words 6 and 10 are not payload.
 */
#define ZFS_EMBEDDED_BLOCK_POINTER_PAYLOAD_SIZE 112U

/**
 * @brief Magic number (0x210da7ab10c7a11, "zio-data-bloc-tail") stored in
 *        ZFS_ZIO_BLOCK_TAIL for self-checksumming label, uberblock, gang
 *        header, and ZIL blocks.
 */
#define ZFS_ZIO_BLOCK_TAIL_MAGIC 0x00210DA7AB10C7A11ULL

/**
 * @brief Byte size (512 bytes) of a self-checksumming gang block header.
 */
#define ZFS_GANG_BLOCK_SIZE 512U

/**
 * @brief Number of block pointers stored in a 512-byte gang block header.
 */
#define ZFS_GANG_BLOCK_POINTER_COUNT 3

/**
 * @brief Number of 64-bit filler words padding ZFS_GANG_BLOCK_HEADER to 512
 *        bytes.
 */
#define ZFS_GANG_BLOCK_FILLER_WORDS 11

/**
 * @brief Value of the 1-bit Endian field in ZFS_BLOCK_POINTER_PROPERTIES when
 *        the target block is written in big-endian byte order.
 */
#define ZFS_BLOCK_ENDIAN_BIG 0

/**
 * @brief Value of the 1-bit Endian field in ZFS_BLOCK_POINTER_PROPERTIES when
 *        the target block is written in little-endian byte order.
 */
#define ZFS_BLOCK_ENDIAN_LITTLE 1

/**
 * @brief Pool states stored in the "state" uint64 element of the vdev label
 *        nvlist.
 */
typedef enum _ZFS_POOL_STATE
{
    ZFS_POOL_STATE_ACTIVE = 0,
    ZFS_POOL_STATE_EXPORTED = 1,
    ZFS_POOL_STATE_DESTROYED = 2,
} ZFS_POOL_STATE;

/**
 * @brief XDR nvpair data type identifiers used by ZFS packed nvlists in vdev
 *        labels and DMU_OT_PACKED_NVLIST objects.
 */
typedef enum _ZFS_NVPAIR_DATA_TYPE
{
    ZFS_NVPAIR_DATA_TYPE_UNKNOWN = 0,
    ZFS_NVPAIR_DATA_TYPE_BOOLEAN = 1,
    ZFS_NVPAIR_DATA_TYPE_BYTE = 2,
    ZFS_NVPAIR_DATA_TYPE_INT16 = 3,
    ZFS_NVPAIR_DATA_TYPE_UINT16 = 4,
    ZFS_NVPAIR_DATA_TYPE_INT32 = 5,
    ZFS_NVPAIR_DATA_TYPE_UINT32 = 6,
    ZFS_NVPAIR_DATA_TYPE_INT64 = 7,
    ZFS_NVPAIR_DATA_TYPE_UINT64 = 8,
    ZFS_NVPAIR_DATA_TYPE_STRING = 9,
    ZFS_NVPAIR_DATA_TYPE_BYTE_ARRAY = 10,
    ZFS_NVPAIR_DATA_TYPE_INT16_ARRAY = 11,
    ZFS_NVPAIR_DATA_TYPE_UINT16_ARRAY = 12,
    ZFS_NVPAIR_DATA_TYPE_INT32_ARRAY = 13,
    ZFS_NVPAIR_DATA_TYPE_UINT32_ARRAY = 14,
    ZFS_NVPAIR_DATA_TYPE_INT64_ARRAY = 15,
    ZFS_NVPAIR_DATA_TYPE_UINT64_ARRAY = 16,
    ZFS_NVPAIR_DATA_TYPE_STRING_ARRAY = 17,
    ZFS_NVPAIR_DATA_TYPE_HRTIME = 18,
    ZFS_NVPAIR_DATA_TYPE_NVLIST = 19,
    ZFS_NVPAIR_DATA_TYPE_NVLIST_ARRAY = 20,
    ZFS_NVPAIR_DATA_TYPE_BOOLEAN_VALUE = 21,
    ZFS_NVPAIR_DATA_TYPE_INT8 = 22,
    ZFS_NVPAIR_DATA_TYPE_UINT8 = 23,
    ZFS_NVPAIR_DATA_TYPE_BOOLEAN_ARRAY = 24,
    ZFS_NVPAIR_DATA_TYPE_INT8_ARRAY = 25,
    ZFS_NVPAIR_DATA_TYPE_UINT8_ARRAY = 26,
} ZFS_NVPAIR_DATA_TYPE;

/**
 * @brief Block checksum algorithm identifiers stored in the 8-bit Checksum
 *        field of a block pointer.
 */
typedef enum _ZFS_CHECKSUM_TYPE
{
    ZFS_CHECKSUM_INHERIT = 0,
    ZFS_CHECKSUM_ON = 1,
    ZFS_CHECKSUM_OFF = 2,
    ZFS_CHECKSUM_LABEL = 3,
    ZFS_CHECKSUM_GANG_HEADER = 4,
    ZFS_CHECKSUM_ZILOG = 5,
    ZFS_CHECKSUM_FLETCHER_2 = 6,
    ZFS_CHECKSUM_FLETCHER_4 = 7,
    ZFS_CHECKSUM_SHA256 = 8,
} ZFS_CHECKSUM_TYPE;

/**
 * @brief Block compression algorithm identifiers stored in the 8-bit
 *        Compression field of a block pointer.
 */
typedef enum _ZFS_COMPRESSION_TYPE
{
    ZFS_COMPRESSION_INHERIT = 0,
    ZFS_COMPRESSION_ON = 1,
    ZFS_COMPRESSION_OFF = 2,
    ZFS_COMPRESSION_LZJB = 3,
} ZFS_COMPRESSION_TYPE;

/**
 * @brief DMU object types stored in block pointers, dnode_phys_t::Type, and
 *        dnode_phys_t::BonusType. Note that Table 10 and Chapter 4 define
 *        value 12 as DMU_OT_DSL_DIR (dsl_dir_phys_t) and value 16 as
 *        DMU_OT_DSL_DATASET (dsl_dataset_phys_t).
 */
typedef enum _ZFS_DMU_OBJECT_TYPE
{
    ZFS_DMU_OT_NONE = 0,
    ZFS_DMU_OT_OBJECT_DIRECTORY = 1,
    ZFS_DMU_OT_OBJECT_ARRAY = 2,
    ZFS_DMU_OT_PACKED_NVLIST = 3,
    ZFS_DMU_OT_PACKED_NVLIST_SIZE = 4,
    ZFS_DMU_OT_BPLIST = 5,
    ZFS_DMU_OT_BPLIST_HDR = 6,
    ZFS_DMU_OT_SPACE_MAP_HEADER = 7,
    ZFS_DMU_OT_SPACE_MAP = 8,
    ZFS_DMU_OT_INTENT_LOG = 9,
    ZFS_DMU_OT_DNODE = 10,
    ZFS_DMU_OT_OBJSET = 11,
    ZFS_DMU_OT_DSL_DIR = 12,
    ZFS_DMU_OT_DSL_DIR_CHILD_MAP = 13,
    ZFS_DMU_OT_DSL_DS_SNAP_MAP = 14,
    ZFS_DMU_OT_DSL_PROPS = 15,
    ZFS_DMU_OT_DSL_DATASET = 16,
    ZFS_DMU_OT_ZNODE = 17,
    ZFS_DMU_OT_ACL = 18,
    ZFS_DMU_OT_PLAIN_FILE_CONTENTS = 19,
    ZFS_DMU_OT_DIRECTORY_CONTENTS = 20,
    ZFS_DMU_OT_MASTER_NODE = 21,
    ZFS_DMU_OT_DELETE_QUEUE = 22,
    ZFS_DMU_OT_ZVOL = 23,
    ZFS_DMU_OT_ZVOL_PROP = 24,
} ZFS_DMU_OBJECT_TYPE;

/**
 * @brief DMU object set types stored in objset_phys_t::ObjectSetType.
 */
typedef enum _ZFS_DMU_OBJECT_SET_TYPE
{
    ZFS_DMU_OST_NONE = 0,
    ZFS_DMU_OST_META = 1,
    ZFS_DMU_OST_ZFS = 2,
    ZFS_DMU_OST_ZVOL = 3,
} ZFS_DMU_OBJECT_SET_TYPE;

/**
 * @brief 4-byte encoding header prefixing a packed nvlist stream.
 */
typedef struct _ZFS_NVLIST_HEADER
{
    MO_UINT8 Encoding;
    MO_UINT8 Endian;
    MO_UINT8 Reserved1;
    MO_UINT8 Reserved2;
} ZFS_NVLIST_HEADER, *PZFS_NVLIST_HEADER;
MO_C_STATIC_ASSERT(sizeof(ZFS_NVLIST_HEADER) == 4);

/**
 * @brief DMU_OT_PACKED_NVLIST_SIZE bonus buffer (Table 10). The byte count
 *        describes the packed nvlist in the object's data blocks.
 */
typedef struct _ZFS_PACKED_NVLIST_BONUS
{
    MO_UINT64 Size;
} ZFS_PACKED_NVLIST_BONUS, *PZFS_PACKED_NVLIST_BONUS;
MO_C_STATIC_ASSERT(sizeof(ZFS_PACKED_NVLIST_BONUS) == 8);

/**
 * @brief 256-bit checksum container consisting of four 64-bit words
 *        (zio_cksum_t).
 */
typedef struct _ZFS_ZIO_CHECKSUM
{
    MO_UINT64 Words[4];
} ZFS_ZIO_CHECKSUM, *PZFS_ZIO_CHECKSUM;
MO_C_STATIC_ASSERT(sizeof(ZFS_ZIO_CHECKSUM) == 32);

/**
 * @brief 40-byte self-checksumming trailer placed at the end of label nvlists,
 *        uberblock slots, gang block headers, and ZIL blocks
 *        (zio_block_tail_t).
 */
typedef struct _ZFS_ZIO_BLOCK_TAIL
{
    MO_UINT64 Magic;
    ZFS_ZIO_CHECKSUM Checksum;
} ZFS_ZIO_BLOCK_TAIL, *PZFS_ZIO_BLOCK_TAIL;
MO_C_STATIC_ASSERT(sizeof(ZFS_ZIO_BLOCK_TAIL) == 40);

/**
 * @brief First 64-bit word of a Data Virtual Address (DVA), encoding the
 *        24-bit allocated sector count (ASIZE), 8-bit RAID-Z layout (GRID), and
 *        32-bit top-level virtual device identifier (vdev). The separate
 *        ExtendedInformation view follows zfs_blkptr.tikz, which reserves
 *        the high byte of the vdev field.
 */
typedef union _ZFS_DVA_WORD0
{
    MO_UINT64 Value;
    struct
    {
        MO_UINT64 AllocatedSize : 24;
        MO_UINT64 Grid : 8;
        MO_UINT64 Vdev : 32;
    } Information;
    struct
    {
        MO_UINT64 AllocatedSize : 24;
        MO_UINT64 Grid : 8;
        MO_UINT64 Vdev : 24;
        MO_UINT64 Padding : 8;
    } ExtendedInformation;
} ZFS_DVA_WORD0, *PZFS_DVA_WORD0;
MO_C_STATIC_ASSERT(sizeof(ZFS_DVA_WORD0) == 8);

/**
 * @brief Second 64-bit word of a Data Virtual Address (DVA), encoding the
 *        63-bit sector offset after the 4 MiB label/boot region and the 1-bit
 *        gang block indicator (G).
 */
typedef union _ZFS_DVA_WORD1
{
    MO_UINT64 Value;
    struct
    {
        MO_UINT64 Offset : 63;
        MO_UINT64 Gang : 1;
    } Information;
} ZFS_DVA_WORD1, *PZFS_DVA_WORD1;
MO_C_STATIC_ASSERT(sizeof(ZFS_DVA_WORD1) == 8);

/**
 * @brief 16-byte Data Virtual Address (dva_t) uniquely identifying a block copy
 *        by virtual device ID and 512-byte sector offset.
 */
typedef struct _ZFS_DVA
{
    ZFS_DVA_WORD0 Word0;
    ZFS_DVA_WORD1 Word1;
} ZFS_DVA, *PZFS_DVA;
MO_C_STATIC_ASSERT(sizeof(ZFS_DVA) == 16);

/**
 * @brief 64-bit block property word (word 6 of blkptr_t), encoding logical and
 *        physical sizes (in 512-byte sectors minus one), compression type,
 *        checksum type, DMU object type, indirection level, and target block
 *        endianness. EmbeddedInformation is a separate view of word 6 from
 *        zfs_embedded_blkptr.tikz. Its size fields are not sector counts;
 *        Bdx preserves the high nibble as a unit as shown in the diagram.
 */
typedef union _ZFS_BLOCK_POINTER_PROPERTIES
{
    MO_UINT64 Value;
    struct
    {
        MO_UINT64 LogicalSize : 16;
        MO_UINT64 PhysicalSize : 16;
        MO_UINT64 Compression : 8;
        MO_UINT64 Checksum : 8;
        MO_UINT64 Type : 8;
        MO_UINT64 Level : 7;
        MO_UINT64 Endian : 1;
    } Information;
    struct
    {
        MO_UINT64 LogicalSize : 25;
        MO_UINT64 PhysicalSize : 7;
        MO_UINT64 Compression : 7;
        MO_UINT64 Embedded : 1;
        MO_UINT64 EmbeddedType : 8;
        MO_UINT64 Type : 8;
        MO_UINT64 Level : 4;
        MO_UINT64 Bdx : 4;
    } EmbeddedInformation;
} ZFS_BLOCK_POINTER_PROPERTIES, *PZFS_BLOCK_POINTER_PROPERTIES;
MO_C_STATIC_ASSERT(sizeof(ZFS_BLOCK_POINTER_PROPERTIES) == 8);

/**
 * @brief 128-byte ZFS block pointer (blkptr_t) used to locate, verify, and
 *        describe blocks on disk in the original format (Illustration 8).
 */
typedef struct _ZFS_BLOCK_POINTER
{
    ZFS_DVA Dva[ZFS_BLOCK_POINTER_MAX_DVAS];
    ZFS_BLOCK_POINTER_PROPERTIES Properties;
    MO_UINT64 Padding[3];
    MO_UINT64 BirthTransactionGroup;
    MO_UINT64 FillCount;
    ZFS_ZIO_CHECKSUM Checksum;
} ZFS_BLOCK_POINTER, *PZFS_BLOCK_POINTER;
MO_C_STATIC_ASSERT(sizeof(ZFS_BLOCK_POINTER) == ZFS_BLOCK_POINTER_SIZE);

/**
 * @brief Non-embedded layout in zfs_blkptr.tikz. Use Word0.ExtendedInformation
 *        for each DVA. Word 9, previously Padding[2], records physical birth;
 *        logical birth remains at word 10.
 */
typedef struct _ZFS_EXTENDED_BLOCK_POINTER
{
    ZFS_DVA Dva[ZFS_BLOCK_POINTER_MAX_DVAS];
    ZFS_BLOCK_POINTER_PROPERTIES Properties;
    MO_UINT64 Padding[2];
    MO_UINT64 PhysicalBirthTransactionGroup;
    MO_UINT64 LogicalBirthTransactionGroup;
    MO_UINT64 FillCount;
    ZFS_ZIO_CHECKSUM Checksum;
} ZFS_EXTENDED_BLOCK_POINTER, *PZFS_EXTENDED_BLOCK_POINTER;
MO_C_STATIC_ASSERT(
    sizeof(ZFS_EXTENDED_BLOCK_POINTER) == ZFS_BLOCK_POINTER_SIZE);

/**
 * @brief Embedded-data alternative to ZFS_BLOCK_POINTER. Read the payload
 *        from words 0..5, 7..9 and 11..15 in that order. Neither DVAs nor a
 *        separate checksum are present. Use Properties.EmbeddedInformation.
 */
typedef struct _ZFS_EMBEDDED_BLOCK_POINTER
{
    MO_UINT64 Payload1[6];
    ZFS_BLOCK_POINTER_PROPERTIES Properties;
    MO_UINT64 Payload2[3];
    MO_UINT64 LogicalBirthTransactionGroup;
    MO_UINT64 Payload3[5];
} ZFS_EMBEDDED_BLOCK_POINTER, *PZFS_EMBEDDED_BLOCK_POINTER;
MO_C_STATIC_ASSERT(
    sizeof(ZFS_EMBEDDED_BLOCK_POINTER) == ZFS_BLOCK_POINTER_SIZE);
MO_C_STATIC_ASSERT(
    ZFS_EMBEDDED_BLOCK_POINTER_PAYLOAD_SIZE +
    sizeof(ZFS_BLOCK_POINTER_PROPERTIES) + sizeof(MO_UINT64) ==
    ZFS_BLOCK_POINTER_SIZE);

/**
 * @brief 512-byte self-checksumming gang block header (zio_gbh_phys_t) holding
 *        up to three child block pointers and a ZIO block tail.
 */
typedef struct _ZFS_GANG_BLOCK_HEADER
{
    ZFS_BLOCK_POINTER BlockPointers[ZFS_GANG_BLOCK_POINTER_COUNT];
    MO_UINT64 Filler[ZFS_GANG_BLOCK_FILLER_WORDS];
    ZFS_ZIO_BLOCK_TAIL Tail;
} ZFS_GANG_BLOCK_HEADER, *PZFS_GANG_BLOCK_HEADER;
MO_C_STATIC_ASSERT(sizeof(ZFS_GANG_BLOCK_HEADER) == 512);

/**
 * @brief View of the label's NameValuePairs region. The trailing checksum
 *        is not part of the packed XDR stream.
 */
typedef struct _ZFS_VDEV_LABEL_CONFIG
{
    MO_UINT8 Nvlist[ZFS_VDEV_LABEL_NVLIST_SIZE - sizeof(ZFS_ZIO_BLOCK_TAIL)];
    ZFS_ZIO_BLOCK_TAIL Tail;
} ZFS_VDEV_LABEL_CONFIG, *PZFS_VDEV_LABEL_CONFIG;
MO_C_STATIC_ASSERT(sizeof(ZFS_VDEV_LABEL_CONFIG) == ZFS_VDEV_LABEL_NVLIST_SIZE);

/**
 * @brief 256 KiB physical virtual device label (vdev_label_t) comprising blank
 *        space, boot header, XDR nvlist, and uberblock array.
 */
typedef struct _ZFS_VDEV_LABEL
{
    MO_UINT8 BlankSpace[ZFS_VDEV_LABEL_BLANK_SIZE];
    MO_UINT8 BootHeader[ZFS_VDEV_LABEL_BOOT_HEADER_SIZE];
    MO_UINT8 NameValuePairs[ZFS_VDEV_LABEL_NVLIST_SIZE];
    MO_UINT8 UberblockArray[ZFS_VDEV_LABEL_UBERBLOCK_ARRAY_SIZE];
} ZFS_VDEV_LABEL, *PZFS_VDEV_LABEL;
MO_C_STATIC_ASSERT(sizeof(ZFS_VDEV_LABEL) == 262144);

/**
 * @brief On-disk uberblock structure (uberblock_t) rooting the pool at the Meta
 *        Object Set (MOS). Stored in native endianness inside uberblock slots.
 */
typedef struct _ZFS_UBERBLOCK
{
    MO_UINT64 Magic;
    MO_UINT64 Version;
    MO_UINT64 TransactionGroup;
    MO_UINT64 GuidSum;
    MO_UINT64 Timestamp;
    ZFS_BLOCK_POINTER RootBlockPointer;
} ZFS_UBERBLOCK, *PZFS_UBERBLOCK;
MO_C_STATIC_ASSERT(sizeof(ZFS_UBERBLOCK) == 168);

/**
 * @brief Complete 1 KiB uberblock slot in the original label format. For
 *        larger slots the tail is relative to the actual end of the slot.
 */
typedef struct _ZFS_UBERBLOCK_SLOT_V1
{
    ZFS_UBERBLOCK Uberblock;
    MO_UINT8 Padding[ZFS_UBERBLOCK_MINIMUM_SIZE - sizeof(ZFS_UBERBLOCK) -
        sizeof(ZFS_ZIO_BLOCK_TAIL)];
    ZFS_ZIO_BLOCK_TAIL Tail;
} ZFS_UBERBLOCK_SLOT_V1, *PZFS_UBERBLOCK_SLOT_V1;
MO_C_STATIC_ASSERT(sizeof(ZFS_UBERBLOCK_SLOT_V1) == ZFS_UBERBLOCK_MINIMUM_SIZE);

/**
 * @brief Base-2 logarithm of ZFS_DNODE_SIZE (1 << 9 = 512 bytes).
 */
#define ZFS_DNODE_SHIFT 9

/**
 * @brief Byte size (512 bytes) of each dnode_phys_t structure.
 */
#define ZFS_DNODE_SIZE 512U

/**
 * @brief Fixed header byte size (64 bytes) preceding dn_blkptr in dnode_phys_t.
 */
#define ZFS_DNODE_HEADER_SIZE 64U

/**
 * @brief Minimum number of block pointers in a dnode_phys_t.
 */
#define ZFS_DNODE_MIN_BLKPTR 1

/**
 * @brief Maximum number of block pointers in a dnode_phys_t.
 */
#define ZFS_DNODE_MAX_BLKPTR 3

/**
 * @brief Maximum bonus buffer size in bytes (512 - 64 - 128 = 320 bytes) when
 *        dn_nblkptr is 1.
 */
#define ZFS_DNODE_MAX_BONUS_SIZE 320U

/**
 * @brief Byte offset from the start of a 512-byte dnode and available space
 *        for its bonus buffer. First validate BlockPointerCount (1..3), then
 *        check BonusLength against the capacity, not the maximum of 320.
 */
#define ZFS_DNODE_BONUS_OFFSET(BlockPointerCount) \
    (ZFS_DNODE_HEADER_SIZE + (BlockPointerCount) * ZFS_BLOCK_POINTER_SIZE)
#define ZFS_DNODE_BONUS_CAPACITY(BlockPointerCount) \
    (ZFS_DNODE_SIZE - ZFS_DNODE_BONUS_OFFSET(BlockPointerCount))
MO_C_STATIC_ASSERT(ZFS_DNODE_BONUS_CAPACITY(1) == ZFS_DNODE_MAX_BONUS_SIZE);
MO_C_STATIC_ASSERT(ZFS_DNODE_BONUS_CAPACITY(2) == 192);
MO_C_STATIC_ASSERT(ZFS_DNODE_BONUS_CAPACITY(3) == 64);

/**
 * @brief Maximum number of levels of indirection supported by a dnode.
 */
#define ZFS_DNODE_MAX_LEVELS 7

/**
 * @brief 512-byte DMU dnode structure (dnode_phys_t) describing an object's
 *        type, block sizing, indirection tree, and variable-length bonus
 *        buffer. Depending on BlockPointerCount (1..3), Bonus starts at
 *        Payload + (BlockPointerCount * 128).
 */
typedef struct _ZFS_DNODE_PHYS
{
    MO_UINT8 Type;
    MO_UINT8 IndirectBlockShift;
    MO_UINT8 Levels;
    MO_UINT8 BlockPointerCount;
    MO_UINT8 BonusType;
    MO_UINT8 Checksum;
    MO_UINT8 Compress;
    MO_UINT8 Padding1[1];
    MO_UINT16 DataBlockSizeSectors;
    MO_UINT16 BonusLength;
    MO_UINT8 Padding2[4];
    MO_UINT64 MaxBlockId;
    MO_UINT64 AllocatedSectors;
    MO_UINT64 Padding3[4];
    MO_UINT8 Payload[ZFS_DNODE_SIZE - ZFS_DNODE_HEADER_SIZE];
} ZFS_DNODE_PHYS, *PZFS_DNODE_PHYS;
MO_C_STATIC_ASSERT(sizeof(ZFS_DNODE_PHYS) == 512);

/**
 * @brief 192-byte ZFS Intent Log header (zil_header_t) embedded in
 *        objset_phys_t.
 */
typedef struct _ZFS_ZIL_HEADER
{
    MO_UINT64 ClaimTransactionGroup;
    MO_UINT64 ReplaySequence;
    ZFS_BLOCK_POINTER LogBlockPointer;
    MO_UINT64 ClaimBlockSequence;
    MO_UINT64 Flags;
    MO_UINT64 Padding[4];
} ZFS_ZIL_HEADER, *PZFS_ZIL_HEADER;
MO_C_STATIC_ASSERT(sizeof(ZFS_ZIL_HEADER) == 192);

/**
 * @brief Minimum byte size (1 KiB) of an on-disk objset_phys_t block.
 */
#define ZFS_OBJSET_V1_SIZE 1024U

/**
 * @brief 1 KiB DMU object set descriptor (objset_phys_t) containing the
 *        metadnode, ZIL header, and 64-bit object set type.
 */
typedef struct _ZFS_OBJSET_PHYS
{
    ZFS_DNODE_PHYS MetaDnode;
    ZFS_ZIL_HEADER ZilHeader;
    MO_UINT64 ObjectSetType;
    MO_UINT8 Padding[312];
} ZFS_OBJSET_PHYS, *PZFS_OBJSET_PHYS;
MO_C_STATIC_ASSERT(sizeof(ZFS_OBJSET_PHYS) == 1024);

/**
 * @brief Fixed object number (1) of the MOS object directory ZAP in the Meta
 *        Object Set.
 */
#define ZFS_MOS_OBJECT_DIRECTORY_ID 1ULL

/**
 * @brief Attribute name in the MOS object directory referencing the root DSL
 *        directory object (DMU_OT_DSL_DIR).
 */
#define ZFS_MOS_ROOT_DATASET_KEY "root_dataset"

/**
 * @brief Attribute name in the MOS object directory referencing the pool
 *        configuration packed nvlist object (DMU_OT_PACKED_NVLIST).
 */
#define ZFS_MOS_CONFIG_KEY "config"

/**
 * @brief Attribute name in the MOS object directory referencing the deferred
 *        free block pointer list.
 */
#define ZFS_MOS_SYNC_BPLIST_KEY "sync_bplist"

/**
 * @brief Additional MOS directory key and root DSL child map names in the
 *        on-disk walk. Their object numbers are pool-specific.
 */
#define ZFS_MOS_FREE_BPOBJ_KEY "free_bpobj"
#define ZFS_DSL_CHILD_MOS_KEY "$MOS"
#define ZFS_DSL_CHILD_FREE_KEY "$FREE"
#define ZFS_DSL_CHILD_ORIGIN_KEY "$ORIGIN"

/**
 * @brief Value of the dataset Flags word (ds_restoring in Section 4.3)
 *        while restoring a dataset in the original format.
 */
#define ZFS_DSL_DATASET_V1_RESTORING 1ULL

/**
 * @brief Bonus buffer structure (dsl_dataset_phys_t) for DMU_OT_DSL_DATASET
 *        objects, tracking snapshots, space accounting, and the dataset's
 *        objset_phys_t block pointer.
 */
typedef struct _ZFS_DSL_DATASET_PHYS
{
    MO_UINT64 DirectoryObject;
    MO_UINT64 PreviousSnapshotObject;
    MO_UINT64 PreviousSnapshotTransactionGroup;
    MO_UINT64 NextSnapshotObject;
    MO_UINT64 SnapshotNamesZapObject;
    MO_UINT64 NumChildren;
    MO_UINT64 CreationTime;
    MO_UINT64 CreationTransactionGroup;
    MO_UINT64 DeadlistObject;
    MO_UINT64 UsedBytes;
    MO_UINT64 CompressedBytes;
    MO_UINT64 UncompressedBytes;
    MO_UINT64 UniqueBytes;
    MO_UINT64 FsidGuid;
    MO_UINT64 Guid;
    MO_UINT64 Flags;
    ZFS_BLOCK_POINTER BlockPointer;
} ZFS_DSL_DATASET_PHYS, *PZFS_DSL_DATASET_PHYS;
MO_C_STATIC_ASSERT(sizeof(ZFS_DSL_DATASET_PHYS) == 256);

/**
 * @brief Bonus buffer structure (dsl_dir_phys_t) for DMU_OT_DSL_DIR objects,
 *        linking the active head dataset, parent DSL directory, clone origin,
 *        child DSL directory map ZAP, and dataset properties ZAP.
 */
typedef struct _ZFS_DSL_DIR_PHYS
{
    MO_UINT64 CreationTime;
    MO_UINT64 HeadDatasetObject;
    MO_UINT64 ParentObject;
    MO_UINT64 CloneParentObject;
    MO_UINT64 ChildDirectoryZapObject;
    MO_UINT64 UsedBytes;
    MO_UINT64 CompressedBytes;
    MO_UINT64 UncompressedBytes;
    MO_UINT64 Quota;
    MO_UINT64 Reserved;
    MO_UINT64 PropertiesZapObject;
} ZFS_DSL_DIR_PHYS, *PZFS_DSL_DIR_PHYS;
MO_C_STATIC_ASSERT(sizeof(ZFS_DSL_DIR_PHYS) == 88);

/**
 * @brief Locally set properties in the DSL directory's PropertiesZapObject
 *        (Table 12). An absent key is not an explicit zero value.
 */
#define ZFS_DSL_PROPERTY_ACL_INHERIT_KEY "aclinherit"
#define ZFS_DSL_PROPERTY_ACL_MODE_KEY "aclmode"
#define ZFS_DSL_PROPERTY_ATIME_KEY "atime"
#define ZFS_DSL_PROPERTY_CHECKSUM_KEY "checksum"
#define ZFS_DSL_PROPERTY_COMPRESSION_KEY "compression"
#define ZFS_DSL_PROPERTY_DEVICES_KEY "devices"
#define ZFS_DSL_PROPERTY_EXEC_KEY "exec"
#define ZFS_DSL_PROPERTY_MOUNT_POINT_KEY "mountpoint"
#define ZFS_DSL_PROPERTY_QUOTA_KEY "quota"
#define ZFS_DSL_PROPERTY_READ_ONLY_KEY "readonly"
#define ZFS_DSL_PROPERTY_RECORD_SIZE_KEY "recordsize"
#define ZFS_DSL_PROPERTY_RESERVATION_KEY "reservation"
#define ZFS_DSL_PROPERTY_SET_UID_KEY "setuid"
#define ZFS_DSL_PROPERTY_SHARE_NFS_KEY "sharenfs"
#define ZFS_DSL_PROPERTY_SNAP_DIR_KEY "snapdir"
#define ZFS_DSL_PROPERTY_VOL_BLOCK_SIZE_KEY "volblocksize"
#define ZFS_DSL_PROPERTY_VOL_SIZE_KEY "volsize"
#define ZFS_DSL_PROPERTY_ZONED_KEY "zoned"

/**
 * @brief Numeric values of the aclinherit property in the 2006 specification.
 */
typedef enum _ZFS_DSL_ACL_INHERIT
{
    ZFS_DSL_ACL_INHERIT_DISCARD = 0,
    ZFS_DSL_ACL_INHERIT_NO_ALLOW = 1,
    ZFS_DSL_ACL_INHERIT_PASSTHROUGH = 3,
    ZFS_DSL_ACL_INHERIT_SECURE = 4,
} ZFS_DSL_ACL_INHERIT;

/**
 * @brief Numeric values of the aclmode property in the 2006 specification.
 */
typedef enum _ZFS_DSL_ACL_MODE
{
    ZFS_DSL_ACL_MODE_DISCARD = 0,
    ZFS_DSL_ACL_MODE_GROUP_MASK = 2,
    ZFS_DSL_ACL_MODE_PASSTHROUGH = 3,
} ZFS_DSL_ACL_MODE;

/**
 * @brief Visibility of the snapshot directory (snapdir property).
 */
#define ZFS_DSL_SNAP_DIR_HIDDEN 0ULL
#define ZFS_DSL_SNAP_DIR_VISIBLE 1ULL

/**
 * @brief Maximum ZAP attribute name length in bytes (including terminating
 *        NUL).
 */
#define ZFS_ZAP_MAX_NAME_LENGTH 256U

/**
 * @brief First 64-bit word (ZBT_LEAF) of every FatZAP leaf block (all blocks of
 *        a FatZAP object other than block 0 and external pointer tables).
 */
#define ZFS_ZAP_BLOCK_TYPE_LEAF 0x8000000000000000ULL

/**
 * @brief First 64-bit word (ZBT_HEADER) of block 0 (zap_phys_t) of a FatZAP
 *        object.
 */
#define ZFS_ZAP_BLOCK_TYPE_HEADER 0x8000000000000001ULL

/**
 * @brief First 64-bit word (ZBT_MICRO) of a single-block MicroZAP object.
 */
#define ZFS_ZAP_BLOCK_TYPE_MICRO 0x8000000000000003ULL

/**
 * @brief Byte size (64 bytes) of both the MicroZAP block header prefix and each
 *        mzap_ent_phys_t entry.
 */
#define ZFS_MICRO_ZAP_ENTRY_SIZE 64U

/**
 * @brief Maximum entry count in a 128 KiB MicroZAP after its header slot.
 */
#define ZFS_MICRO_ZAP_MAX_ENTRIES \
    (ZFS_MAXIMUM_BLOCK_SIZE / ZFS_MICRO_ZAP_ENTRY_SIZE - 1U)

/**
 * @brief Maximum NUL-terminated name buffer length (50 bytes) in a MicroZAP
 *        entry.
 */
#define ZFS_MICRO_ZAP_MAX_NAME_LENGTH 50U

/**
 * @brief 64-byte header at the start of a MicroZAP block, followed immediately
 *        at byte 64 by an array of ZFS_MICRO_ZAP_ENTRY structures filling the
 *        remainder of the block.
 */
typedef struct _ZFS_MICRO_ZAP_HEADER
{
    MO_UINT64 BlockType;
    MO_UINT64 Salt;
    MO_UINT64 Padding[6];
} ZFS_MICRO_ZAP_HEADER, *PZFS_MICRO_ZAP_HEADER;
MO_C_STATIC_ASSERT(sizeof(ZFS_MICRO_ZAP_HEADER) == 64);

/**
 * @brief 64-byte MicroZAP attribute entry (mzap_ent_phys_t) mapping a short
 *        NUL-terminated name to a 64-bit integer value.
 */
typedef struct _ZFS_MICRO_ZAP_ENTRY
{
    MO_UINT64 Value;
    MO_UINT32 CollisionDifferentiator;
    MO_UINT16 Padding;
    MO_CHAR Name[ZFS_MICRO_ZAP_MAX_NAME_LENGTH];
} ZFS_MICRO_ZAP_ENTRY, *PZFS_MICRO_ZAP_ENTRY;
MO_C_STATIC_ASSERT(sizeof(ZFS_MICRO_ZAP_ENTRY) == 64);

/**
 * @brief The 128-byte mzap_phys_t prefix in Section 5.1 already includes
 *        entry zero. Subsequent entries follow at 64-byte intervals.
 */
typedef struct _ZFS_MICRO_ZAP_PHYS
{
    ZFS_MICRO_ZAP_HEADER Header;
    ZFS_MICRO_ZAP_ENTRY FirstEntry;
} ZFS_MICRO_ZAP_PHYS, *PZFS_MICRO_ZAP_PHYS;
MO_C_STATIC_ASSERT(sizeof(ZFS_MICRO_ZAP_PHYS) == 128);

/**
 * @brief 64-bit magic number (0x2F52AB2AB, "zfs-zap-zap") in zap_phys_t::Magic.
 */
#define ZFS_FAT_ZAP_MAGIC 0x00000002F52AB2ABULL

/**
 * @brief 32-bit magic number (0x2AB1EAF, "zap-leaf") in
 *        zap_leaf_header::Magic.
 */
#define ZFS_ZAP_LEAF_MAGIC 0x02AB1EAFU

/**
 * @brief Sentinel index (0xFFFF, CHAIN_END) terminating hash bucket chains and
 *        chunk linked lists inside a FatZAP leaf block.
 */
#define ZFS_ZAP_LEAF_CHAIN_END 0xFFFFU

/**
 * @brief Byte size (24 bytes) of each zap_leaf_chunk slot in a FatZAP leaf.
 */
#define ZFS_ZAP_LEAF_CHUNK_SIZE 24U

/**
 * @brief Number of payload bytes (21 bytes) stored per zap_leaf_array chunk.
 */
#define ZFS_ZAP_LEAF_ARRAY_BYTES 21U

/**
 * @brief FatZAP leaf chunk type identifiers stored in the first byte of each
 *        24-byte chunk.
 */
typedef enum _ZFS_ZAP_LEAF_CHUNK_TYPE
{
    ZFS_ZAP_LEAF_CHUNK_ARRAY = 251,
    ZFS_ZAP_LEAF_CHUNK_ENTRY = 252,
    ZFS_ZAP_LEAF_CHUNK_FREE = 253,
} ZFS_ZAP_LEAF_CHUNK_TYPE;

/**
 * @brief Pointer table descriptor (zap_table_phys_t) embedded in zap_phys_t.
 */
typedef struct _ZFS_FAT_ZAP_TABLE_PHYS
{
    MO_UINT64 Block;
    MO_UINT64 NumBlocks;
    MO_UINT64 Shift;
    MO_UINT64 NextBlock;
    MO_UINT64 BlocksCopied;
} ZFS_FAT_ZAP_TABLE_PHYS, *PZFS_FAT_ZAP_TABLE_PHYS;
MO_C_STATIC_ASSERT(sizeof(ZFS_FAT_ZAP_TABLE_PHYS) == 40);

/**
 * @brief Core header fields at byte 0 of block 0 (zap_phys_t) of a FatZAP
 *        object. When PointerTable.Block is 0, the embedded pointer table of
 *        64-bit leaf block IDs starts at byte offset (DataBlockSize / 2).
 */
typedef struct _ZFS_FAT_ZAP_HEADER
{
    MO_UINT64 BlockType;
    MO_UINT64 Magic;
    ZFS_FAT_ZAP_TABLE_PHYS PointerTable;
    MO_UINT64 FreeBlock;
    MO_UINT64 NumLeafs;
    MO_UINT64 NumEntries;
    MO_UINT64 Salt;
} ZFS_FAT_ZAP_HEADER, *PZFS_FAT_ZAP_HEADER;
MO_C_STATIC_ASSERT(sizeof(ZFS_FAT_ZAP_HEADER) == 88);

/**
 * @brief 48-byte header (zap_leaf_header, occupying two 24-byte chunk units)
 *        at byte 0 of a FatZAP leaf block, followed by the 16-bit leaf hash
 *        table of byte size (DataBlockSize / 16) and the array of 24-byte
 *        ZFS_ZAP_LEAF_CHUNK elements.
 */
typedef struct _ZFS_ZAP_LEAF_HEADER
{
    MO_UINT64 BlockType;
    MO_UINT64 NextLeafBlock;
    MO_UINT64 Prefix;
    MO_UINT32 Magic;
    MO_UINT16 NumFreeChunks;
    MO_UINT16 NumEntries;
    MO_UINT16 PrefixLength;
    MO_UINT16 FreeListChunk;
    MO_UINT8 Padding[12];
} ZFS_ZAP_LEAF_HEADER, *PZFS_ZAP_LEAF_HEADER;
MO_C_STATIC_ASSERT(sizeof(ZFS_ZAP_LEAF_HEADER) == 48);

/**
 * @brief 24-byte FatZAP leaf attribute entry chunk (zap_leaf_entry).
 */
typedef struct _ZFS_ZAP_LEAF_ENTRY
{
    MO_UINT8 Type;
    MO_UINT8 IntegerSize;
    MO_UINT16 NextEntryChunk;
    MO_UINT16 NameChunk;
    MO_UINT16 NameLength;
    MO_UINT16 ValueChunk;
    MO_UINT16 ValueLength;
    MO_UINT16 CollisionDifferentiator;
    MO_UINT8 Padding[2];
    MO_UINT64 Hash;
} ZFS_ZAP_LEAF_ENTRY, *PZFS_ZAP_LEAF_ENTRY;
MO_C_STATIC_ASSERT(sizeof(ZFS_ZAP_LEAF_ENTRY) == 24);

/**
 * @brief 24-byte FatZAP leaf data array chunk (zap_leaf_array). Integer values
 *        stored in Array are always big-endian regardless of block endianness.
 */
typedef struct _ZFS_ZAP_LEAF_ARRAY
{
    MO_UINT8 Type;
    MO_UINT8 Array[ZFS_ZAP_LEAF_ARRAY_BYTES];
    MO_UINT16 NextChunk;
} ZFS_ZAP_LEAF_ARRAY, *PZFS_ZAP_LEAF_ARRAY;
MO_C_STATIC_ASSERT(sizeof(ZFS_ZAP_LEAF_ARRAY) == 24);

/**
 * @brief 24-byte FatZAP leaf free list chunk (zap_leaf_free).
 */
typedef struct _ZFS_ZAP_LEAF_FREE
{
    MO_UINT8 Type;
    MO_UINT8 Padding[ZFS_ZAP_LEAF_ARRAY_BYTES];
    MO_UINT16 NextChunk;
} ZFS_ZAP_LEAF_FREE, *PZFS_ZAP_LEAF_FREE;
MO_C_STATIC_ASSERT(sizeof(ZFS_ZAP_LEAF_FREE) == 24);

/**
 * @brief 24-byte FatZAP leaf chunk union (zap_leaf_chunk).
 */
typedef union _ZFS_ZAP_LEAF_CHUNK
{
    ZFS_ZAP_LEAF_ENTRY Entry;
    ZFS_ZAP_LEAF_ARRAY Array;
    ZFS_ZAP_LEAF_FREE Free;
} ZFS_ZAP_LEAF_CHUNK, *PZFS_ZAP_LEAF_CHUNK;
MO_C_STATIC_ASSERT(sizeof(ZFS_ZAP_LEAF_CHUNK) == 24);

/**
 * @brief Geometry of the 128 KiB FatZAP blocks in Sections 5.2.1-5.2.3.
 *        The embedded table uses the high 13 hash bits. A leaf uses the
 *        next 12 bits after its own PrefixLength, which may be less than 13.
 */
#define ZFS_FAT_ZAP_128K_TABLE_SHIFT 13
#define ZFS_FAT_ZAP_128K_TABLE_ENTRIES (1U << ZFS_FAT_ZAP_128K_TABLE_SHIFT)
#define ZFS_ZAP_LEAF_128K_HASH_SHIFT 12
#define ZFS_ZAP_LEAF_128K_HASH_ENTRIES (1U << ZFS_ZAP_LEAF_128K_HASH_SHIFT)

/**
 * @brief The 48-byte header and 8 KiB hash table leave 5118 chunk slots.
 */
#define ZFS_ZAP_LEAF_128K_CHUNK_COUNT \
    ((128U * 1024U - sizeof(ZFS_ZAP_LEAF_HEADER) - \
        ZFS_ZAP_LEAF_128K_HASH_ENTRIES * sizeof(MO_UINT16)) / \
        ZFS_ZAP_LEAF_CHUNK_SIZE)

/**
 * @brief Full 128 KiB FatZAP block zero. LeafBlockIds starts at 64 KiB and
 *        is unused when Header.PointerTable.Block selects an external table.
 */
typedef struct _ZFS_FAT_ZAP_PHYS_128K
{
    ZFS_FAT_ZAP_HEADER Header;
    MO_UINT8 Padding[64U * 1024U - sizeof(ZFS_FAT_ZAP_HEADER)];
    MO_UINT64 LeafBlockIds[ZFS_FAT_ZAP_128K_TABLE_ENTRIES];
} ZFS_FAT_ZAP_PHYS_128K, *PZFS_FAT_ZAP_PHYS_128K;
MO_C_STATIC_ASSERT(sizeof(ZFS_FAT_ZAP_PHYS_128K) == 128U * 1024U);

/**
 * @brief Full 128 KiB FatZAP leaf. Hash buckets hold chunk indices, not byte
 *        offsets. For other block sizes use the variable layout described
 *        by ZFS_ZAP_LEAF_HEADER instead.
 */
typedef struct _ZFS_ZAP_LEAF_PHYS_128K
{
    ZFS_ZAP_LEAF_HEADER Header;
    MO_UINT16 Hash[ZFS_ZAP_LEAF_128K_HASH_ENTRIES];
    ZFS_ZAP_LEAF_CHUNK Chunks[ZFS_ZAP_LEAF_128K_CHUNK_COUNT];
} ZFS_ZAP_LEAF_PHYS_128K, *PZFS_ZAP_LEAF_PHYS_128K;
MO_C_STATIC_ASSERT(sizeof(ZFS_ZAP_LEAF_PHYS_128K) == 128U * 1024U);

/**
 * @brief Fixed object number (1) of the ZPL master node ZAP in a DMU_OST_ZFS
 *        object set.
 */
#define ZFS_ZPL_MASTER_NODE_OBJECT_ID 1ULL

/**
 * @brief Attribute name in the ZPL master node storing the ZPL layout version.
 */
#define ZFS_ZPL_VERSION_KEY "VERSION"

/**
 * @brief Initial ZPL layout version (Section 6.1), distinct from pool version.
 */
#define ZFS_ZPL_INITIAL_VERSION 1ULL

/**
 * @brief Additional master node key shown in the ZPL version 5 example in
 *        zfs_fs.tikz. Its value is an object number, not a fixed object ID.
 */
#define ZFS_ZPL_SA_ATTRS_KEY "SA_ATTRS"

/**
 * @brief Attribute name in the ZPL master node storing the root directory
 *        object number.
 */
#define ZFS_ZPL_ROOT_KEY "ROOT"

/**
 * @brief Attribute name in the ZPL master node storing the delete queue ZAP
 *        object number.
 */
#define ZFS_ZPL_DELETE_QUEUE_KEY "DELETE_QUEUE"

/**
 * @brief Low 48-bit mask extracting the target object number from a 64-bit ZPL
 *        directory ZAP entry value (the upper bits may carry a file type hint).
 */
#define ZFS_DIRECTORY_ENTRY_OBJECT_MASK 0x0000FFFFFFFFFFFFULL

/**
 * @brief Mask extracting the POSIX file type field (bits 12..15) from
 *        znode_phys_t::Mode.
 */
#define ZFS_MODE_TYPE_MASK 0xF000U

/**
 * @brief POSIX file type values in bits 12..15 of znode_phys_t::Mode
 *        (Table 15).
 */
#define ZFS_MODE_FIFO 0x1000U
#define ZFS_MODE_CHAR_DEVICE 0x2000U
#define ZFS_MODE_DIRECTORY 0x4000U
#define ZFS_MODE_BLOCK_DEVICE 0x6000U
#define ZFS_MODE_REGULAR_FILE 0x8000U
#define ZFS_MODE_SYMBOLIC_LINK 0xA000U
#define ZFS_MODE_SOCKET 0xC000U
#define ZFS_MODE_DOOR 0xD000U
#define ZFS_MODE_EVENT_PORT 0xE000U

/**
 * @brief Persistent flags stored in znode_phys_t::Flags (Table 16).
 */
#define ZFS_ZNODE_FLAG_XATTR 0x1ULL
#define ZFS_ZNODE_FLAG_INHERIT_ACE 0x2ULL

/**
 * @brief Number of inline Access Control Entries stored inside zfs_znode_acl_t.
 */
#define ZFS_ZNODE_ACE_SLOT_COUNT 6

/**
 * @brief 32-bit ACE access mask bit flags (Table 17).
 */
#define ZFS_ACE_READ_DATA 0x00000001U
#define ZFS_ACE_LIST_DIRECTORY 0x00000001U
#define ZFS_ACE_WRITE_DATA 0x00000002U
#define ZFS_ACE_ADD_FILE 0x00000002U
#define ZFS_ACE_APPEND_DATA 0x00000004U
#define ZFS_ACE_ADD_SUBDIRECTORY 0x00000004U
#define ZFS_ACE_READ_NAMED_ATTRS 0x00000008U
#define ZFS_ACE_WRITE_NAMED_ATTRS 0x00000010U
#define ZFS_ACE_EXECUTE 0x00000020U
#define ZFS_ACE_DELETE_CHILD 0x00000040U
#define ZFS_ACE_READ_ATTRIBUTES 0x00000080U
#define ZFS_ACE_WRITE_ATTRIBUTES 0x00000100U
#define ZFS_ACE_DELETE 0x00010000U
#define ZFS_ACE_READ_ACL 0x00020000U
#define ZFS_ACE_WRITE_ACL 0x00040000U
#define ZFS_ACE_WRITE_OWNER 0x00080000U
#define ZFS_ACE_SYNCHRONIZE 0x00100000U

/**
 * @brief 16-bit ACE entry type and inheritance flags (Table 18).
 */
#define ZFS_ACE_FILE_INHERIT_ACE 0x0001U
#define ZFS_ACE_DIRECTORY_INHERIT_ACE 0x0002U
#define ZFS_ACE_NO_PROPAGATE_INHERIT_ACE 0x0004U
#define ZFS_ACE_INHERIT_ONLY_ACE 0x0008U
#define ZFS_ACE_SUCCESSFUL_ACCESS_ACE_FLAG 0x0010U
#define ZFS_ACE_FAILED_ACCESS_ACE_FLAG 0x0020U
#define ZFS_ACE_IDENTIFIER_GROUP 0x0040U
#define ZFS_ACE_OWNER 0x1000U
#define ZFS_ACE_GROUP 0x2000U
#define ZFS_ACE_EVERYONE 0x4000U

/**
 * @brief 16-bit ACE types (Table 19).
 */
typedef enum _ZFS_ACE_TYPE
{
    ZFS_ACE_ACCESS_ALLOWED_ACE_TYPE = 0x0000,
    ZFS_ACE_ACCESS_DENIED_ACE_TYPE = 0x0001,
    ZFS_ACE_SYSTEM_AUDIT_ACE_TYPE = 0x0002,
    ZFS_ACE_SYSTEM_ALARM_ACE_TYPE = 0x0003,
} ZFS_ACE_TYPE;

/**
 * @brief 12-byte ZFS Access Control Entry (ace_t).
 */
typedef struct _ZFS_ACE
{
    MO_UINT32 Who;
    MO_UINT32 AccessMask;
    MO_UINT16 Flags;
    MO_UINT16 Type;
} ZFS_ACE, *PZFS_ACE;
MO_C_STATIC_ASSERT(sizeof(ZFS_ACE) == 12);

/**
 * @brief 88-byte inline ACL container (zfs_znode_acl_t) embedded at the end of
 *        znode_phys_t.
 */
typedef struct _ZFS_ZNODE_ACL
{
    MO_UINT64 ExternalObject;
    MO_UINT32 Count;
    MO_UINT16 Version;
    MO_UINT16 Padding;
    ZFS_ACE AceData[ZFS_ZNODE_ACE_SLOT_COUNT];
} ZFS_ZNODE_ACL, *PZFS_ZNODE_ACL;
MO_C_STATIC_ASSERT(sizeof(ZFS_ZNODE_ACL) == 88);

/**
 * @brief 264-byte ZPL metadata structure (znode_phys_t) stored in the bonus
 *        buffer of DMU_OT_ZNODE objects. Short symbolic link targets may
 *        immediately follow this structure inside the remaining bonus buffer.
 */
typedef struct _ZFS_ZNODE_PHYS
{
    MO_UINT64 AccessTime[2];
    MO_UINT64 ModifiedTime[2];
    MO_UINT64 ChangeTime[2];
    MO_UINT64 CreationTime[2];
    MO_UINT64 Generation;
    MO_UINT64 Mode;
    MO_UINT64 Size;
    MO_UINT64 ParentObject;
    MO_UINT64 Links;
    MO_UINT64 ExtendedAttributesObject;
    MO_UINT64 DeviceId;
    MO_UINT64 Flags;
    MO_UINT64 UserId;
    MO_UINT64 GroupId;
    MO_UINT64 Padding[4];
    ZFS_ZNODE_ACL Acl;
} ZFS_ZNODE_PHYS, *PZFS_ZNODE_PHYS;
MO_C_STATIC_ASSERT(sizeof(ZFS_ZNODE_PHYS) == 264);

/**
 * @brief ZIL transaction record types stored in lr_t::TransactionType.
 */
typedef enum _ZFS_ZIL_TRANSACTION_TYPE
{
    ZFS_ZIL_TX_CREATE = 1,
    ZFS_ZIL_TX_MKDIR = 2,
    ZFS_ZIL_TX_MKXATTR = 3,
    ZFS_ZIL_TX_SYMLINK = 4,
    ZFS_ZIL_TX_REMOVE = 5,
    ZFS_ZIL_TX_RMDIR = 6,
    ZFS_ZIL_TX_LINK = 7,
    ZFS_ZIL_TX_RENAME = 8,
    ZFS_ZIL_TX_WRITE = 9,
    ZFS_ZIL_TX_TRUNCATE = 10,
    ZFS_ZIL_TX_SETATTR = 11,
    ZFS_ZIL_TX_ACL = 12,
} ZFS_ZIL_TRANSACTION_TYPE;

/**
 * @brief 176-byte ZIL block trailer (zil_trailer_t) placed at the end of each
 *        ZIL log block.
 */
typedef struct _ZFS_ZIL_TRAILER
{
    ZFS_BLOCK_POINTER NextBlockPointer;
    MO_UINT64 BytesUsed;
    ZFS_ZIO_BLOCK_TAIL BlockTail;
} ZFS_ZIL_TRAILER, *PZFS_ZIL_TRAILER;
MO_C_STATIC_ASSERT(sizeof(ZFS_ZIL_TRAILER) == 176);

/**
 * @brief 32-byte common header (lr_t) prefixing every ZIL transaction record.
 */
typedef struct _ZFS_ZIL_RECORD_COMMON
{
    MO_UINT64 TransactionType;
    MO_UINT64 RecordLength;
    MO_UINT64 TransactionGroup;
    MO_UINT64 SequenceNumber;
} ZFS_ZIL_RECORD_COMMON, *PZFS_ZIL_RECORD_COMMON;
MO_C_STATIC_ASSERT(sizeof(ZFS_ZIL_RECORD_COMMON) == 32);

/**
 * @brief ZIL record (lr_create_t) for TX_CREATE, TX_MKDIR, TX_MKXATTR, and
 *        TX_SYMLINK, followed by object name (and link target for symlinks).
 */
typedef struct _ZFS_ZIL_RECORD_CREATE
{
    ZFS_ZIL_RECORD_COMMON Common;
    MO_UINT64 DirectoryObject;
    MO_UINT64 FileObject;
    MO_UINT64 Mode;
    MO_UINT64 UserId;
    MO_UINT64 GroupId;
    MO_UINT64 Generation;
    MO_UINT64 CreationTime[2];
    MO_UINT64 DeviceId;
} ZFS_ZIL_RECORD_CREATE, *PZFS_ZIL_RECORD_CREATE;
MO_C_STATIC_ASSERT(sizeof(ZFS_ZIL_RECORD_CREATE) == 104);

/**
 * @brief ZIL record (lr_remove_t) for TX_REMOVE and TX_RMDIR, followed by the
 *        name of the object to remove.
 */
typedef struct _ZFS_ZIL_RECORD_REMOVE
{
    ZFS_ZIL_RECORD_COMMON Common;
    MO_UINT64 DirectoryObject;
} ZFS_ZIL_RECORD_REMOVE, *PZFS_ZIL_RECORD_REMOVE;
MO_C_STATIC_ASSERT(sizeof(ZFS_ZIL_RECORD_REMOVE) == 40);

/**
 * @brief ZIL record (lr_link_t) for TX_LINK, followed by the link name.
 */
typedef struct _ZFS_ZIL_RECORD_LINK
{
    ZFS_ZIL_RECORD_COMMON Common;
    MO_UINT64 DirectoryObject;
    MO_UINT64 LinkObject;
} ZFS_ZIL_RECORD_LINK, *PZFS_ZIL_RECORD_LINK;
MO_C_STATIC_ASSERT(sizeof(ZFS_ZIL_RECORD_LINK) == 48);

/**
 * @brief ZIL record (lr_rename_t) for TX_RENAME, followed by source and target
 *        entry names.
 */
typedef struct _ZFS_ZIL_RECORD_RENAME
{
    ZFS_ZIL_RECORD_COMMON Common;
    MO_UINT64 SourceDirectoryObject;
    MO_UINT64 TargetDirectoryObject;
} ZFS_ZIL_RECORD_RENAME, *PZFS_ZIL_RECORD_RENAME;
MO_C_STATIC_ASSERT(sizeof(ZFS_ZIL_RECORD_RENAME) == 48);

/**
 * @brief ZIL record (lr_write_t) for TX_WRITE, optionally followed by inline
 *        write data for small synchronous writes.
 */
typedef struct _ZFS_ZIL_RECORD_WRITE
{
    ZFS_ZIL_RECORD_COMMON Common;
    MO_UINT64 FileObject;
    MO_UINT64 Offset;
    MO_UINT64 Length;
    MO_UINT64 BlockOffset;
    ZFS_BLOCK_POINTER BlockPointer;
} ZFS_ZIL_RECORD_WRITE, *PZFS_ZIL_RECORD_WRITE;
MO_C_STATIC_ASSERT(sizeof(ZFS_ZIL_RECORD_WRITE) == 192);

/**
 * @brief ZIL record (lr_truncate_t) for TX_TRUNCATE.
 */
typedef struct _ZFS_ZIL_RECORD_TRUNCATE
{
    ZFS_ZIL_RECORD_COMMON Common;
    MO_UINT64 FileObject;
    MO_UINT64 Offset;
    MO_UINT64 Length;
} ZFS_ZIL_RECORD_TRUNCATE, *PZFS_ZIL_RECORD_TRUNCATE;
MO_C_STATIC_ASSERT(sizeof(ZFS_ZIL_RECORD_TRUNCATE) == 56);

/**
 * @brief ZIL record (lr_setattr_t) for TX_SETATTR.
 */
typedef struct _ZFS_ZIL_RECORD_SETATTR
{
    ZFS_ZIL_RECORD_COMMON Common;
    MO_UINT64 FileObject;
    MO_UINT64 Mask;
    MO_UINT64 Mode;
    MO_UINT64 UserId;
    MO_UINT64 GroupId;
    MO_UINT64 Size;
    MO_UINT64 AccessTime[2];
    MO_UINT64 ModifiedTime[2];
} ZFS_ZIL_RECORD_SETATTR, *PZFS_ZIL_RECORD_SETATTR;
MO_C_STATIC_ASSERT(sizeof(ZFS_ZIL_RECORD_SETATTR) == 112);

/**
 * @brief ZIL record (lr_acl_t) for TX_ACL, followed by AclCount ZFS_ACE items.
 */
typedef struct _ZFS_ZIL_RECORD_ACL
{
    ZFS_ZIL_RECORD_COMMON Common;
    MO_UINT64 FileObject;
    MO_UINT64 AclCount;
} ZFS_ZIL_RECORD_ACL, *PZFS_ZIL_RECORD_ACL;
MO_C_STATIC_ASSERT(sizeof(ZFS_ZIL_RECORD_ACL) == 48);

/**
 * @brief Fixed object number (1) of the volume data object (DMU_OT_ZVOL) in a
 *        DMU_OST_ZVOL object set.
 */
#define ZFS_ZVOL_DATA_OBJECT_ID 1ULL

/**
 * @brief Fixed object number (2) of the volume properties ZAP object
 *        (DMU_OT_ZVOL_PROP) in a DMU_OST_ZVOL object set.
 */
#define ZFS_ZVOL_PROPERTIES_OBJECT_ID 2ULL

/**
 * @brief Attribute name in the ZVOL properties ZAP storing the volume size in
 *        bytes.
 */
#define ZFS_ZVOL_SIZE_KEY "volsize"

/**
 * @brief Default volblocksize in bytes (Table 12). The original format
 *        allows powers of two from 512 bytes through 128 KiB.
 */
#define ZFS_ZVOL_DEFAULT_BLOCK_SIZE (8U * 1024U)

#endif // !NANAZIP_CODECS_SPECIFICATION_ZFS
