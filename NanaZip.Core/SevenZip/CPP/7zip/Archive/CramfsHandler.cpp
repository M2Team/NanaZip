// CramfsHandler.cpp

#include "StdAfx.h"

#include "../../../C/7zCrc.h"
#include "../../../C/Alloc.h"
#include "../../../C/CpuArch.h"
#include "../../../C/LzmaDec.h"

#include "../../Common/ComTry.h"
#include "../../Common/MyBuffer2.h"
#include "../../Common/MyLinux.h"
#include "../../Common/UTFConvert.h"

#include "../../Windows/PropVariantUtils.h"

#include "../Common/ProgressUtils.h"
#include "../Common/RegisterArc.h"
#include "../Common/StreamObjects.h"
#include "../Common/StreamUtils.h"

#include "../Compress/CopyCoder.h"
#include "../Compress/ZlibDecoder.h"

#include "Common/ItemNameUtils.h"

namespace NArchive {
namespace NCramfs {

static const Byte kSignature[] =
  { 'C','o','m','p','r','e','s','s','e','d',' ','R','O','M','F','S' };

static const UInt32 kArcSizeMax = (256 + 16 + 1) << 20;
static const UInt32 kNumFilesMax = 1 << 19;
static const unsigned kNumDirLevelsMax = 1 << 8;

static const unsigned kHeaderSize = 0x40;
static const unsigned kHeaderNameSize = 16;
static const unsigned kNodeSize = 12;

static const UInt32 kFlag_FsVer2 = 1 << 0;

static const unsigned k_Flags_BlockSize_Shift = 11;
static const unsigned k_Flags_BlockSize_Mask = 7;
static const unsigned k_Flags_Method_Shift = 14;
static const unsigned k_Flags_Method_Mask = 3;

/*
  There is possible collision in flags:
    - Original CramFS writes 0 in method field. But it uses ZLIB.
    - Modified CramFS writes 0 in method field for "NONE" compression?
  How to solve that collision?
*/

#define k_Flags_Method_NONE 0
#define k_Flags_Method_ZLIB 1
#define k_Flags_Method_LZMA 2

static const char * const k_Methods[] =
{
    "Copy"
  , "ZLIB"
  , "LZMA"
  , "Unknown"
};

static const CUInt32PCharPair k_Flags[] =
{
  { 0, "Ver2" },
  { 1, "SortedDirs" },
  { 8, "Holes" },
  { 9, "WrongSignature" },
  { 10, "ShiftedRootOffset" }
};

static const unsigned kBlockSizeLog = 12;

/*
struct CNode
{
  UInt16 mode;
  UInt16 uid;
  UInt32 size:24, gid:8;
  UInt32 nameLen:6, offset:26;
};
*/
#define Get32(p) (be ? GetBe32a(p) : GetUi32a(p))
#define Get16(p) (be ? GetBe16a(p) : GetUi16a(p))

static UInt32 GetMode(const Byte *p, bool be) { return Get16(p); }
static bool IsDir(const Byte *p, bool be) { return MY_LIN_S_ISDIR(GetMode(p, be)); }

static unsigned GetNameLen(const Byte *p, bool be)
{
  if (be)
    return p[8] & 0xFC;
  else
    return ((unsigned)p[8] & 0x3F) << 2;
}

static UInt32 GetOffset(const Byte *p, bool be)
{
  return (be ? (GetBe32a(p + 8) & 0x03FFFFFF) : GetUi32a(p + 8) >> 6) << 2;
}

static UInt32 GetSize(const Byte *p, bool be)
{
  if (be)
    return GetBe32a(p + 4) >> 8;
  else
    return GetUi32a(p + 4) & 0xFFFFFF;
}

static UInt32 GetSize_Smart(const Byte *p, bool be)
{
  // CNode::Size field can contain device Major/Minor in 16 bits.
  if ((be ? (GetBe32a(p + 8) & 0x03FFFFFF) : GetUi32a(p + 8) >> 6) == 0)
    return 0;
  return GetSize(p, be);
}

struct CItem
{
  UInt32 Offset;
  int Parent;
};

struct CHeader
{
  bool be;
  UInt32 ArcSize;
  UInt32 Flags;
  // UInt32 Future;
  UInt32 Crc;
  // UInt32 Edition;
  UInt32 NumBlocks;
  UInt32 NumFiles; // num files and directories including root directory
  char Name[kHeaderNameSize];

  bool Parse(const Byte *p)
  {
    if (memcmp(p + 16, kSignature, Z7_ARRAY_SIZE(kSignature)) != 0)
      return false;
    switch (GetUi32a(p))
    {
      case 0x28CD3D45: be = false; break;
      case 0x453DCD28: be = true; break;
      default: return false;
    }
    ArcSize = Get32(p + 4);
    Flags = Get32(p + 8);
    // Future = Get32(p + 0xC);
    Crc = Get32(p + 0x20);
    // Edition = Get32(p + 0x24);
    NumBlocks = Get32(p + 0x28);
    NumFiles = Get32(p + 0x2C);
    memcpy(Name, p + 0x30, kHeaderNameSize);
    return true;
  }

  bool IsVer2() const { return (Flags & kFlag_FsVer2) != 0; }
  unsigned GetBlockSizeShift() const { return (unsigned)(Flags >> k_Flags_BlockSize_Shift) & k_Flags_BlockSize_Mask; }
  unsigned GetMethod() const { return (unsigned)(Flags >> k_Flags_Method_Shift) & k_Flags_Method_Mask; }
};



Z7_CLASS_IMP_CHandler_IInArchive_1(
  IInArchiveGetStream
)
  CRecordVector<CItem> _items;
  CMyComPtr<IInStream> _stream;
  Byte *_data;
  UInt32 _size; // size of data in (_data) buffer
  UInt32 _headersSize;

  UInt32 _errorFlags;
  bool _isArc;

  CHeader _h;
  UInt32 _phySize; // size of archive payload
  unsigned _method;
  unsigned _blockSizeLog;

  // Current file
  CMyComPtr2<ICompressCoder, NCompress::NZlib::CDecoder> _zlibDecoder;
  CMyComPtr2<ISequentialInStream, CBufInStream> _inStream;
  CMyComPtr2<ISequentialOutStream, CBufPtrSeqOutStream> _outStream;

  UInt32 _curBlocksOffset;
  UInt32 _curNumBlocks;

  HRESULT OpenDir(int parent, UInt32 baseOffsetBase, unsigned level);
  HRESULT Open2(IInStream *inStream);
  void GetPath(unsigned index, NWindows::NCOM::CPropVariant &path) const;
  bool GetPackSize(unsigned index, UInt32 &res) const;
  int PrepareBlockUnpacking(UInt32 offset, UInt32 size);

  void Free();

  UInt32 GetNumBlocks(UInt32 size) const
  {
    return (size + ((UInt32)1 << _blockSizeLog) - 1) >> _blockSizeLog;
  }

  void UpdatePhySize(UInt32 s)
  {
    if (_phySize < s)
      _phySize = s;
  }

public:
  CHandler(): _data(NULL) {}
  ~CHandler() { Free(); }
  HRESULT ReadBlock(UInt32 blockIndex, Byte *dest, size_t blockSize);
};

static const Byte kProps[] =
{
  kpidPath,
  kpidIsDir,
  kpidSize,
  kpidPackSize,
  kpidPosixAttrib,
  kpidUserId,
  kpidGroupId
  // kpidOffset
};

static const Byte kArcProps[] =
{
  kpidVolumeName,
  kpidBigEndian,
  kpidCharacts,
  kpidClusterSize,
  kpidMethod,
  kpidHeadersSize,
  kpidNumSubFiles,
  kpidNumBlocks
};

IMP_IInArchive_Props
IMP_IInArchive_ArcProps

// we support block sizes detection from 1 KB to 64 KB:
static const unsigned k_BlockSizeLog_Min = 10; //  <= 12
static const unsigned k_BlockSizeLog_Max = 16; //  >= 12
static const unsigned k_CacheSizeLog = 21; // > k_BlockSizeLog_Max

HRESULT CHandler::OpenDir(const int parent, const UInt32 baseOffset, const unsigned level)
{
  const Byte * const p = _data + baseOffset;
  const bool be = _h.be;
  if (!IsDir(p, be))
    return S_OK;
  UInt32 offset = GetOffset(p, be);
  UInt32 size = GetSize(p, be);
  // name of root folder is empty. We don't parse it.
  if (offset == 0 && size == 0)
    return S_OK;
  const UInt32 end = offset + size;
  if (offset < kHeaderSize || end > _size || level >= kNumDirLevelsMax)
    return S_FALSE;
  if (!_h.IsVer2())
    UpdatePhySize(end);
  if (end > _headersSize)
    _headersSize = end;

  const unsigned startIndex = _items.Size();
  
  while (size)
  {
    if (size < kNodeSize || _items.Size() >= kNumFilesMax)
      return S_FALSE;
    CItem item;
    item.Parent = parent;
    item.Offset = offset;
    _items.Add(item);
    const unsigned nodeLen = kNodeSize + GetNameLen(_data + offset, be);
    if (size < nodeLen)
      return S_FALSE;
    offset += nodeLen;
    size -= nodeLen;
  }

  const unsigned endIndex = _items.Size();
  for (unsigned i = startIndex; i < endIndex; i++)
    RINOK(OpenDir((int)i, _items[i].Offset, level + 1))
  return S_OK;
}

HRESULT CHandler::Open2(IInStream *inStream)
{
  UInt32 buf32[kHeaderSize / 4];
  RINOK(ReadStream_FALSE(inStream, buf32, kHeaderSize))
  if (!_h.Parse((const Byte *)(const void *)buf32))
    return S_FALSE;
  _method = k_Flags_Method_ZLIB;
  _blockSizeLog = kBlockSizeLog;
  _phySize = kHeaderSize;
  if (_h.IsVer2())
  {
    _method = _h.GetMethod();
    // FIT IT. Now we don't know correct way to work with collision in method field.
    if (_method == k_Flags_Method_NONE)
      _method = k_Flags_Method_ZLIB;
    _blockSizeLog = kBlockSizeLog + _h.GetBlockSizeShift();
    if (_h.ArcSize > kArcSizeMax || _h.NumFiles > kNumFilesMax)
      return S_FALSE;
    _phySize = _h.ArcSize;
  }
  else
  {
    UInt64 size;
    RINOK(InStream_GetSize_SeekToEnd(inStream, size))
    _h.ArcSize = (size > kArcSizeMax ? kArcSizeMax : (UInt32)size);
    RINOK(InStream_SeekSet(inStream, kHeaderSize))
  }
  if (_h.ArcSize < kHeaderSize)
    return S_FALSE;
  _data = (Byte *)MidAlloc(_h.ArcSize);
  if (!_data)
    return E_OUTOFMEMORY;
  memcpy(_data, buf32, kHeaderSize);
  {
    size_t processed = _h.ArcSize - kHeaderSize;
    RINOK(ReadStream(inStream, _data + kHeaderSize, &processed))
    if (processed < kNodeSize)
      return S_FALSE;
    _size = kHeaderSize + (UInt32)processed;
#if 0 // 1 : for debug to reduce memory array
    if (_size != _h.ArcSize)
    {
      Byte *temp = (Byte *)MidAlloc(_size);
      if (temp)
      {
        memcpy(temp, _data, _size);
        MidFree(_data);
        _data = temp;
      }
    }
#endif
  }
  
  if (_h.IsVer2())
  {
    if (_size != _h.ArcSize)
      _errorFlags = kpv_ErrorFlags_UnexpectedEnd;
    else
    {
      *(UInt32 *)(void *)(_data + 0x20) = 0;
      if (CrcCalc(_data, _size) != _h.Crc)
      {
        _errorFlags = kpv_ErrorFlags_HeadersError;
        // _errorMessage = "CRC error";
      }
    }
    if (_h.NumFiles >= 1)
      _items.ClearAndReserve(_h.NumFiles - 1);
  }
  
  RINOK(OpenDir(-1, kHeaderSize, 0))
  
  if (!_h.IsVer2())
  {
    FOR_VECTOR (i, _items)
    {
      const Byte * const p = _data + _items[i].Offset;
      const bool be = _h.be;
      if (IsDir(p, be))
        continue;
      const UInt32 offset = GetOffset(p, be);
      if (offset < kHeaderSize)
        continue;
      const UInt32 numBlocks = GetNumBlocks(GetSize(p, be));
      if (numBlocks == 0)
        continue;
      const UInt32 start = offset + numBlocks * 4;
      UpdatePhySize(start);
      if (start > _size)
        continue;
      const UInt32 end = Get32(_data + start - 4);
      if (end < start
          || end >= start + (1 << 24) + (1 << 20))
        continue;
      UpdatePhySize(end);
    }

    // Read tailing zeros. Most cramfs archives use 4096-bytes aligned zeros
    const UInt32 kTailSize_MAX = 1 << 12;
    UInt32 endPos = (_phySize + kTailSize_MAX - 1) & ~(kTailSize_MAX - 1);
    if (endPos > _size)
        endPos = _size;
    UInt32 pos;
    for (pos = _phySize; pos < endPos && _data[pos] == 0; pos++);
    if (pos == endPos)
      _phySize = endPos;
  }
  else if (_blockSizeLog == kBlockSizeLog)
  {
    /* mkfs.cramfs can create cramfs with *block_size != 4KB),
       and CHeader::Flags doesn't contain block_size field.
       Here we try to detect block size:
    */
    unsigned maxIndex = 0;
    UInt32 maxSize = 0;
    {
      FOR_VECTOR (i, _items)
      {
        const Byte * const p = _data + _items[i].Offset;
        const bool be = _h.be;
        if (IsDir(p, be))
          continue;
        const UInt32 offset = GetOffset(p, be);
        if (offset < kHeaderSize || offset >= _size)
          continue;
        const UInt32 size = GetSize(p, be);
        if (size > maxSize)
        {
          maxSize = size;
          maxIndex = i;
        }
      }
    }
    
    if (maxSize > (1u << k_BlockSizeLog_Min))
    {
      const Byte * const p = _data + _items[maxIndex].Offset;
      const bool be = _h.be;
      const UInt32 offset = GetOffset(p, be);
      int step = 1; // forward step
      for (;; _blockSizeLog = (unsigned)((int)_blockSizeLog + step))
      {
        if (_blockSizeLog < k_BlockSizeLog_Min)
        {
          _blockSizeLog = kBlockSizeLog;
          break;
        }
        if (_blockSizeLog > k_BlockSizeLog_Max)
        {
          step = -1; // backward step
          _blockSizeLog = kBlockSizeLog;
          continue;
        }
        
        const int blockIndex = PrepareBlockUnpacking(offset, maxSize);
        if (blockIndex < 0)
          continue;
        UInt32 blockSize = 1u << _blockSizeLog;
        const UInt32 rem = maxSize - ((UInt32)(unsigned)blockIndex << _blockSizeLog);
        if (blockSize > rem)
            blockSize = rem;
        CAlignedBuffer1 buf(blockSize);
        if (ReadBlock((unsigned)blockIndex, buf, blockSize) == S_OK)
          break;
      }
    }
  }

  return S_OK;
}

void CHandler::GetPath(unsigned index, NWindows::NCOM::CPropVariant &path) const
{
  unsigned len = 0;
  const unsigned indexMem = index;
  for (;;)
  {
    const CItem &item = _items[index];
    const Byte *p = _data + item.Offset;
    const size_t size = GetNameLen(p, _h.be);
    p += kNodeSize;
    size_t i;
    for (i = 0; i < size && p[i]; i++)
    {}
    const size_t destLen = Convert_UTF8_Buf_To_Unicode_Buf((const char *)p, i, NULL);
    len += (unsigned)destLen + 1;
    index = (unsigned)item.Parent;
    if (item.Parent < 0)
      break;
  }
  len--;
  if (len == 0)
  {
    path = "_";
    return;
  }
  wchar_t *dest = path.AllocBstr(len) + len;
  dest[0] = 0;
  index = indexMem;
  for (;;)
  {
    const CItem &item = _items[index];
    const Byte *p = _data + item.Offset;
    const size_t size = GetNameLen(p, _h.be);
    p += kNodeSize;
    size_t i;
    for (i = 0; i < size && p[i]; i++)
    {}
    const size_t destLen = Convert_UTF8_Buf_To_Unicode_Buf((const char *)p, i, NULL);
    dest -= destLen;
    Convert_UTF8_Buf_To_Unicode_Buf((const char *)p, i, dest);
    NItemName::NormalizeSlashes_in_FileName_for_OsPath(dest, (unsigned)destLen);
    index = (unsigned)item.Parent;
    if (item.Parent < 0)
      break;
    *(--dest) = WCHAR_PATH_SEPARATOR;
  }
}

bool CHandler::GetPackSize(unsigned index, UInt32 &res) const
{
  res = 0;
  const Byte * const p = _data + _items[index].Offset;
  const bool be = _h.be;
  const UInt32 offset = GetOffset(p, be);
  if (offset < kHeaderSize)
    return false;
  const UInt32 numBlocks = GetNumBlocks(GetSize(p, be));
  if (numBlocks == 0)
    return true;
  const UInt32 start = offset + numBlocks * 4;
  if (start > _size)
    return false;
  const UInt32 end = Get32(_data + start - 4);
  if (end < start)
    return false;
  res = end - start;
  return true;
}


/*
in:
  (size != 0)
  (size) and (offset) are values from CNode structure.
out:
  sets _curNumBlocks and _curBlocksOffset
return:
  -1 : if there is error with (offset) or error in table.
  blockIndex >= 0 : index if first block that can be used for testing.
*/
int CHandler::PrepareBlockUnpacking(const UInt32 offset, const UInt32 size)
{
  if (offset < kHeaderSize)
    return -1;
  const UInt32 numBlocks = GetNumBlocks(size);
  _curBlocksOffset = offset;
  _curNumBlocks = numBlocks;
  UInt32 prev = offset + numBlocks * 4;
  if (prev > _size)
    return -1;
  int blockIndex = -1;
  const bool be = _h.be;
  for (UInt32 i = 0; i < numBlocks; i++)
  {
    const UInt32 next = Get32(_data + offset + i * 4);
    if (next < prev)
      return -1;
    if (next > _phySize)  // we use _phySize instead of _size to support partial unpacking
      return -1;
    if (blockIndex < 0 && next > prev)
      blockIndex = (int)i;
    prev = next;
  }
  if (blockIndex < 0)
      blockIndex = 0; // we must show that table is correct.
  return blockIndex;
}

Z7_COM7F_IMF(CHandler::Open(IInStream *stream, const UInt64 *, IArchiveOpenCallback * /* callback */))
{
  COM_TRY_BEGIN
  {
    Close();
    RINOK(Open2(stream))
    _isArc = true;
    _stream = stream;
  }
  return S_OK;
  COM_TRY_END
}

void CHandler::Free()
{
  MidFree(_data);
  _data = NULL;
}

Z7_COM7F_IMF(CHandler::Close())
{
  _isArc = false;
  _phySize = 0;
  _errorFlags = 0;
  _headersSize = 0;
  _method = 0;
  _blockSizeLog = 0;
  _items.Clear();
  _stream.Release();
  Free();
  return S_OK;
}

Z7_COM7F_IMF(CHandler::GetNumberOfItems(UInt32 *numItems))
{
  *numItems = _items.Size();
  return S_OK;
}

Z7_COM7F_IMF(CHandler::GetArchiveProperty(PROPID propID, PROPVARIANT *value))
{
  COM_TRY_BEGIN
  NWindows::NCOM::CPropVariant prop;
  switch (propID)
  {
    case kpidVolumeName:
    {
      /*
      char dest[kHeaderNameSize + 4];
      memcpy(dest, _h.Name, kHeaderNameSize);
      dest[kHeaderNameSize] = 0;
      */
      wchar_t dest[kHeaderNameSize + 1];
      const size_t destLen = Convert_UTF8_Buf_To_Unicode_Buf(_h.Name, kHeaderNameSize, dest);
      dest[destLen] = 0;
      prop = dest;
      break;
    }
    case kpidBigEndian: prop = _h.be; break;
    case kpidCharacts: FLAGS_TO_PROP(k_Flags, _h.Flags, prop); break;
    case kpidMethod: prop = k_Methods[_method]; break;
    case kpidClusterSize: prop = (UInt32)1 << _blockSizeLog; break;
    case kpidNumBlocks: if (_h.IsVer2()) prop = _h.NumBlocks; break;
    case kpidNumSubFiles: if (_h.IsVer2() && _h.NumFiles) prop = _h.NumFiles - 1; break;
    case kpidPhySize: prop = _phySize; break;
    case kpidHeadersSize: prop = _headersSize; break;
    case kpidErrorFlags:
    {
      UInt32 v = _errorFlags;
      if (!_isArc)
        v |= kpv_ErrorFlags_IsNotArc;
      prop = v;
      break;
    }
  }
  prop.Detach(value);
  return S_OK;
  COM_TRY_END
}

Z7_COM7F_IMF(CHandler::GetProperty(UInt32 index, PROPID propID, PROPVARIANT *value))
{
  COM_TRY_BEGIN
  NWindows::NCOM::CPropVariant prop;
  const Byte * const p = _data + _items[index].Offset;
  const bool be = _h.be;
  const bool isDir = IsDir(p, be);
  switch (propID)
  {
    case kpidPath: GetPath(index, prop); break;
    case kpidIsDir: prop = isDir; break;
    // case kpidOffset: prop = (UInt32)GetOffset(p, be); break;
    case kpidSize: if (!isDir) prop = GetSize_Smart(p, be); break;
    case kpidPackSize:
      if (!isDir)
      {
        UInt32 size;
        if (GetPackSize(index, size))
          prop = size;
      }
      break;
    case kpidPosixAttrib: prop = (UInt32)GetMode(p, be); break;
    case kpidUserId: prop = (UInt32)Get16(p + 2); break;
    case kpidGroupId: prop = (UInt32)p[7]; break;
  }
  prop.Detach(value);
  return S_OK;
  COM_TRY_END
}


class CCramfsInStream: public CCachedInStream
{
  HRESULT ReadBlock(UInt64 blockIndex, Byte *dest, size_t blockSize) Z7_override
    { return Handler->ReadBlock((UInt32)blockIndex, dest, blockSize); }
public:
  CHandler *Handler;
};

HRESULT CHandler::ReadBlock(const UInt32 blockIndex, Byte * const dest, const size_t blockSize)
{
  const UInt32 offs = _curBlocksOffset + blockIndex * 4;
  // We are permitted to read table values without checking against (_size).
  if (offs + 4 > _size) // optional check
    return E_FAIL; // unexpected code failure
  const bool be = _h.be;
  const Byte *p2 = _data + offs;
  const UInt32 start = (blockIndex == 0 ? _curBlocksOffset + _curNumBlocks * 4: Get32(p2 - 4));
  const UInt32 end = Get32(p2);
  // we check that the data of current block is available in (_data) buffer:
  if (end < start || end > _size)
    return S_FALSE;
  UInt32 inSize = end - start;
  if (inSize == 0)
  {
    // hole
    memset(dest, 0, blockSize);
    return S_OK;
  }

  if (_method == k_Flags_Method_LZMA)
  {
    const unsigned kLzmaHeaderSize = LZMA_PROPS_SIZE + 4;
    if (inSize < kLzmaHeaderSize)
      return S_FALSE;
    inSize -= kLzmaHeaderSize;
    const Byte * const p = _data + start;
    const UInt32 destSize32 = GetUi32(p + LZMA_PROPS_SIZE);
    if (destSize32 != blockSize)
      return S_FALSE;
    SizeT destLen = destSize32;
    SizeT srcLen = inSize;
    ELzmaStatus status;
    const SRes res = LzmaDecode(dest, &destLen, p + kLzmaHeaderSize, &srcLen,
        p, LZMA_PROPS_SIZE, LZMA_FINISH_END, &status, &g_Alloc);
    if (res != SZ_OK
        || (status != LZMA_STATUS_FINISHED_WITH_MARK &&
            status != LZMA_STATUS_MAYBE_FINISHED_WITHOUT_MARK)
        || destLen != destSize32
        || srcLen != inSize)
      return S_FALSE;
    return S_OK;
  }

  if (_method != k_Flags_Method_ZLIB)
    return E_NOTIMPL; // probably we must support no-compression archives here.
  _zlibDecoder.Create_if_Empty();
  _inStream.Create_if_Empty();
  _inStream->Init(_data + start, inSize);
  _outStream.Create_if_Empty();
  _outStream->Init(dest, blockSize);
  const UInt64 outSize = blockSize;
  RINOK(_zlibDecoder.Interface()->Code(_inStream, _outStream, NULL, &outSize, NULL))
  if (inSize != _zlibDecoder->GetInputProcessedSize()
      || _outStream->GetPos() != blockSize)
    return S_FALSE;
  return S_OK;
}


Z7_COM7F_IMF(CHandler::Extract(const UInt32 * const indices, UInt32 numItems,
    const Int32 testMode, IArchiveExtractCallback * const extractCallback))
{
  COM_TRY_BEGIN
  const bool allFilesMode = (numItems == (UInt32)(Int32)-1);
  if (allFilesMode)
    numItems = _items.Size();
  if (numItems == 0)
    return S_OK;
  const bool be = _h.be;
  UInt64 totalSize = 0;
  UInt32 i;
  for (i = 0; i < numItems; i++)
  {
    const Byte * const p = _data + _items[allFilesMode ? i : indices[i]].Offset;
    if (!IsDir(p, be))
      totalSize += GetSize_Smart(p, be);
  }
  RINOK(extractCallback->SetTotal(totalSize))

#if 1
  const UInt32 blockSize = 1u << _blockSizeLog;
  CAlignedBuffer1 buf(blockSize);
#else
  NCompress::CCopyCoderBase copyCoder;
#endif

  CMyComPtr2_Create<ICompressProgressInfo, CLocalProgress> lps;
  lps->Init(extractCallback, false);

  UInt64 totalPackSize;
  totalSize = totalPackSize = 0;
  
  for (i = 0;; i++)
  {
    CLocalProgress *lps2 = lps.ClsPtr();
    lps2->InSize = totalPackSize;
    lps2->OutSize = totalSize;
    RINOK(lps2->SetCur())
    if (i >= numItems)
      break;
    int res;
    {
      CMyComPtr<ISequentialOutStream> outStream;
      const Int32 askMode = testMode ?
          NExtract::NAskMode::kTest :
          NExtract::NAskMode::kExtract;
      const UInt32 index = allFilesMode ? i : indices[i];
      RINOK(extractCallback->GetStream(index, &outStream, askMode))
      
      const Byte * const p = _data + _items[index].Offset;
      if (IsDir(p, be))
      {
        RINOK(extractCallback->PrepareOperation(askMode))
        RINOK(extractCallback->SetOperationResult(NExtract::NOperationResult::kOK))
        continue;
      }
      const UInt32 curSize = GetSize_Smart(p, be);
      totalSize += curSize;
      {
        UInt32 packSize;
        if (GetPackSize(index, packSize))
          totalPackSize += packSize;
      }
      if (!testMode && !outStream)
        continue;
      RINOK(extractCallback->PrepareOperation(askMode))
        
      res = NExtract::NOperationResult::kUnavailable;
      const UInt32 offset = GetOffset(p, be);
      if (offset <= _size)
      {
#if 1
        res = NExtract::NOperationResult::kOK;
        if (curSize == 0 || offset == 0)
        {
        }
        else if (PrepareBlockUnpacking(offset, curSize) < 0)
          res = NExtract::NOperationResult::kUnsupportedMethod;
        else
        {
          UInt32 rem = curSize;
          unsigned blockIndex = 0;
          do
          {
            const UInt32 cur = MyMin(rem, blockSize);
            const HRESULT hres = ReadBlock(blockIndex++, buf, cur);
            if (hres == S_FALSE)
            {
              res = NExtract::NOperationResult::kDataError;
              break;
            }
            RINOK(hres)
            if (outStream)
              RINOK(WriteStream(outStream, buf, cur))
            rem -= cur;
          }
          while (rem);
        }
#else
        CMyComPtr<ISequentialInStream> inSeqStream;
        HRESULT hres = GetStream(index, &inSeqStream);
        if (hres == E_OUTOFMEMORY)
          return hres;
        if (hres == S_FALSE || !inSeqStream)
          res = NExtract::NOperationResult::kUnsupportedMethod;
        else
        {
          RINOK(hres)
          hres = copyCoder.Code(inSeqStream, outStream, NULL, lps);
          res = NExtract::NOperationResult::kDataError;
          if (hres == S_OK)
          {
            if (copyCoder.TotalSize == curSize)
              res = NExtract::NOperationResult::kOK;
          }
          else if (hres == E_NOTIMPL)
            res = NExtract::NOperationResult::kUnsupportedMethod;
          else if (hres != S_FALSE)
            return hres;
        }
#endif
      }
    }
    RINOK(extractCallback->SetOperationResult(res))
  }

  return S_OK;
  COM_TRY_END
}

Z7_COM7F_IMF(CHandler::GetStream(UInt32 index, ISequentialInStream **stream))
{
  COM_TRY_BEGIN
  const Byte * const p = _data + _items[index].Offset;
  const bool be = _h.be;
  if (IsDir(p, be))
    return S_FALSE;

  const UInt32 size = GetSize(p, be);
  const UInt32 offset = GetOffset(p, be);
  if (size == 0 || offset == 0)
  {
    /* images can contain BLK/CHR "dev\" items with (size != 0 && offset == 0)
       CNode::Size field encodes device Major/Minor in 16 bits.
       We extract such files as empty files. */
    if (offset > _size)
      return S_FALSE;
    if (offset && offset < kHeaderSize)
      return S_FALSE;
    CBufInStream *streamSpec = new CBufInStream;
    CMyComPtr<IInStream> streamTemp = streamSpec;
    streamSpec->Init(NULL, 0);
    *stream = streamTemp.Detach();
    return S_OK;
  }

  // size != 0
  if (PrepareBlockUnpacking(offset, size) < 0)
    return S_FALSE;

  CCramfsInStream *streamSpec = new CCramfsInStream;
  CMyComPtr<IInStream> streamTemp = streamSpec;
  streamSpec->Handler = this;
  if (!streamSpec->Alloc(_blockSizeLog, k_CacheSizeLog - _blockSizeLog))
    return E_OUTOFMEMORY;
  streamSpec->Init(size);
  *stream = streamTemp.Detach();
  return S_OK;
  COM_TRY_END
}

REGISTER_ARC_I(
  "CramFS", "cramfs", NULL, 0xD3,
  kSignature,
  16,
  0,
  NULL)

}}
