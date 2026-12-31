// RpmHandler.cpp

#include "StdAfx.h"

#include "../../../C/CpuArch.h"

#include "../../Common/ComTry.h"
#include "../../Common/Defs.h"
#include "../../Common/IntToString.h"
#include "../../Common/StringConvert.h"
#include "../../Common/UTFConvert.h"

#include "../../Windows/PropVariantUtils.h"
#include "../../Windows/TimeUtils.h"

#include "../Common/RegisterArc.h"
#include "../Common/StreamUtils.h"

#include "Common/ItemNameUtils.h"
#include "HandlerCont.h"

// #define Z7_RPM_SHOW_METADATA

using namespace NWindows;

#define Get32_unaligned(p) GetBe32(p)
#define Get16(p) GetBe16a(p)
#define Get32(p) GetBe32a(p)

namespace NArchive {
namespace NRpm {

#define RPMSIG_NONE         0  // Old signature
#define RPMSIG_PGP262_1024  1  // Old signature
#define RPMSIG_HEADERSIG    5  // New signature

enum
{
  kRpmType_Bin = 0,
  kRpmType_Src = 1
};

// There are two sets of TAGs: signature tags and header tags

// ----- Signature TAGs -----

#define RPMSIGTAG_SIZE     1000       // Header + Payload size (32bit)
#define RPMSIGTAG_LONGSIZE (256 + 14) // Header + Payload size (64bit)

// ----- Header TAGs -----

#define RPMTAG_NAME       1000
#define RPMTAG_VERSION    1001
#define RPMTAG_RELEASE    1002
#define RPMTAG_BUILDTIME  1006
#define RPMTAG_OS         1021  // string (old version used int?)
#define RPMTAG_ARCH       1022  // string (old version used int?)
#define RPMTAG_PAYLOADFORMAT      1124
#define RPMTAG_PAYLOADCOMPRESSOR  1125
// #define RPMTAG_PAYLOADFLAGS       1126

enum
{
  k_EntryType_NULL,
  k_EntryType_CHAR,
  k_EntryType_INT8,
  k_EntryType_INT16,
  k_EntryType_INT32,
  k_EntryType_INT64,
  k_EntryType_STRING,
  k_EntryType_BIN,
  k_EntryType_STRING_ARRAY,
  k_EntryType_I18NSTRING
};

static const char * const k_CPUs[] =
{
    "noarch"
  , "i386"
  , "alpha"
  , "sparc"
  , "mips"
  , "ppc"
  , "m68k"
  , "sgi"
  , "rs6000"
  , "ia64"
  , "sparc64"  // 10 ???
  , "mipsel"
  , "arm"
  , "m68kmint"
  , "s390"
  , "s390x"
  , "ppc64"
  , "sh"
  , "xtensa"
  , "aarch64"       // 19
  , "mipsr6"        // 20
  , "mips64r6"      // 21
  , "riscv64"       // 22
  , "loongarch64"   // 23
  // , "e2k" // 24
  // , "25"
  // , "loongarch64"   // 26  : why 23 and 26 for loongarch64?
  // 255 for some non specified arch
};

static const char * const k_OS[] =
{
    "0"
  , "Linux"
  , "Irix"
  , "solaris"
  , "SunOS"
  , "AmigaOS" // AIX
  , "HP-UX"
  , "osf"
  , "FreeBSD"
  , "SCO_SV"
  , "Irix64"
  , "NextStep"
  , "bsdi"
  , "machten"
  , "cygwin32-NT"
  , "cygwin32-95"
  , "MP_RAS"
  , "MiNT"
  , "OS-390"
  , "VM-ESA"
  , "Linux-390"  // "Linux/ESA"
  , "Darwin" // "MacOSX" 21
};

static const unsigned kNameSize = 66;

struct CLead
{
  UInt16 Type;
  UInt16 Cpu;
  UInt16 Os;
  UInt16 SignatureType;
  char Name[kNameSize];
  
  Z7_FORCE_INLINE
  bool Parse(const Byte *p)
  {
    if (p[4] != 3 || p[5] != 0) // Major == 3 && Minor == 0
      return false;
    Type = Get16(p + 6);
    if (Type > 1)
      return false;
    Cpu = Get16(p + 8);
    Os = Get16(p + 10 + kNameSize);
    SignatureType = Get16(p + 10 + kNameSize + 2);
    memcpy(Name, p + 10, kNameSize);
    return true;
  }
};

struct CEntry
{
  UInt32 Tag;
  UInt32 Type;
  UInt32 Offset;
  UInt32 Count;
  
  Z7_FORCE_INLINE
  void Parse(const Byte *p)
  {
    Tag = Get32(p + 0);
    Type = Get32(p + 4);
    Offset = Get32(p + 8);
    Count = Get32(p + 12);
  }
};


#ifdef Z7_RPM_SHOW_METADATA
struct CMetaFile
{
  UInt32 Tag;
  UInt32 Offset;
  UInt32 Size;
};
#endif

Z7_class_CHandler_final: public CHandlerCont
{
  Z7_IFACE_COM7_IMP(IInArchive_Cont)

  UInt64 _headersSize; // is equal to start offset of payload data
  // UInt64 _payloadSize;
  UInt64 _size;
    // _size = _payloadSize, if (_payloadSize_Defined)
    // _size = (fileSize - _headersSize), if (!_payloadSize_Defined)
  UInt64 _phySize; // _headersSize + _payloadSize, if (_phySize_Defined)
  UInt64 _headerPlusPayload_Size;
  UInt32 _buildTime;
  
  Byte _payloadSig[6]; // start data of payload

  bool _phySize_Defined;
  // bool _payloadSize_Defined;
  // bool _headerPlusPayload_Size_Defined;
  // bool _time_Defined;

  AString _name;    // p7zip  / 7zip
  AString _version; // 9.20.1 / 26.05
  AString _release; // 8.1.1  / 1.fc46
  AString _arch;    // x86_64
  AString _os;      // linux
  AString _format;  // cpio
  AString _compressor;  // xz, gzip, bzip2, lzma, zstd

  CLead _lead;

  #ifdef Z7_RPM_SHOW_METADATA
  AString _metadata;
  CRecordVector<CMetaFile> _metaFiles;
  #endif

  void SetTime(NCOM::CPropVariant &prop) const
  {
    if (/* _time_Defined && */ _buildTime != 0)
      PropVariant_SetFrom_UnixTime(prop, _buildTime);
  }

  void SetStringProp(const AString &s, NCOM::CPropVariant &prop) const;
  void AddCPU(AString &s) const;
  AString GetBaseName() const;
  void AddSubFileExtension(AString &res) const;

  HRESULT ReadHeader(IInStream *stream, bool isMainHeader);
  HRESULT Open2(IInStream *stream);

  virtual int GetItem_ExtractInfo(UInt32 /* index */, UInt64 &pos, UInt64 &size) const Z7_override
  {
    pos = _headersSize;
    size = _size;
    return NExtract::NOperationResult::kOK;
  }
};

static const Byte kArcProps[] =
{
  kpidHeadersSize,
  kpidCpu,
  kpidHostOS,
  kpidCTime
  #ifdef Z7_RPM_SHOW_METADATA
  , kpidComment
  #endif
};

static const Byte kProps[] =
{
  kpidPath,
  kpidSize,
  kpidCTime
};

IMP_IInArchive_Props
IMP_IInArchive_ArcProps

void CHandler::SetStringProp(const AString &s, NCOM::CPropVariant &prop) const
{
  UString us;
  if (!ConvertUTF8ToUnicode(s, us))
    MultiByteToUnicodeString2(us, s);
  if (!us.IsEmpty())
  {
    NItemName::NormalizeSlashes_in_FileName_for_OsPath(us);
    prop = us;
  }
}

void CHandler::AddCPU(AString &s) const
{
  if (!_arch.IsEmpty())
    s += _arch;
  else
  {
    if (_lead.Type == kRpmType_Bin)
    {
      const unsigned cpu = _lead.Cpu;
      // if (cpu == 0xff00) cpu = 0; // "noarch";
      if (cpu < Z7_ARRAY_SIZE(k_CPUs))
        s += k_CPUs[cpu];
      else
      {
        s += "cpu";
        s.Add_UInt32(cpu);
      }
    }
  }
}

AString CHandler::GetBaseName() const
{
  AString s (_name);
  if (!s.IsEmpty())
  {
    if (!_version.IsEmpty())
    {
      s.Add_Minus();
      s += _version;
    }
    if (!_release.IsEmpty())
    {
      s.Add_Minus();
      s += _release;
    }
  }
  else
    s.SetFrom_CalcLen(_lead.Name, kNameSize);

  s.Add_Dot();
  if (_lead.Type != kRpmType_Bin) // (_lead.Type == kRpmType_Src)
    s += "src";
  else
    AddCPU(s);
  return s;
}

void CHandler::AddSubFileExtension(AString &res) const
{
  const char *s = "cpio";
  if (!_format.IsEmpty())
    s = _format;
  res += s;
  res.Add_Dot();
  
  if (!_compressor.IsEmpty())
  {
    s = _compressor;
    if (_compressor.IsEqualTo("bzip2"))
      s = "bz2";
    else if (_compressor.IsEqualTo("gzip"))
      s = "gz";
    else if (_compressor.IsEqualTo("zstd"))
      s = "zst";
  }
  else
  {
    const Byte *p = _payloadSig;
    if (p[0] == 0x1F && p[1] == 0x8B && p[2] == 8)
      s = "gz";
    else if (p[0] == 0xFD && p[1] == '7' && p[2] == 'z' && p[3] == 'X' && p[4] == 'Z' && p[5] == 0)
      s = "xz";
    else if (p[0] == 'B' && p[1] == 'Z' && p[2] == 'h' && p[3] >= '1' && p[3] <= '9')
      s = "bz2";
    else if (p[0] == 0x28 && p[1] == 0xb5 && p[2] == 0x2f && p[3] == 0xfd)
      s = "zst";
    else
      s = "lzma";
  }
  res += s;
}

Z7_COM7F_IMF(CHandler::GetArchiveProperty(PROPID propID, PROPVARIANT *value))
{
  COM_TRY_BEGIN
  NCOM::CPropVariant prop;
  switch (propID)
  {
    case kpidMainSubfile: prop = (UInt32)0; break;
    case kpidHeadersSize: prop = _headersSize; break;
    case kpidPhySize: if (_phySize_Defined) prop = _phySize; break;
    case kpidPhySizeCantBeDetected: if (!_phySize_Defined) prop = true; break;
    
    case kpidMTime:
    case kpidCTime:
      SetTime(prop);
      break;

    case kpidCpu:
      {
        AString s;
        AddCPU(s);
        // if (_lead.Type == kRpmType_Src) s = "src";
        SetStringProp(s, prop);
        break;
      }

    case kpidHostOS:
      {
        if (!_os.IsEmpty())
          SetStringProp(_os, prop);
        else
        {
          TYPE_TO_PROP(k_OS, _lead.Os, prop);
        }
        break;
      }

    #ifdef Z7_RPM_SHOW_METADATA
    // case kpidComment: SetStringProp(_metadata, prop); break;
    #endif

    case kpidName:
    {
      SetStringProp(GetBaseName() + ".rpm", prop);
      break;
    }
  }
  prop.Detach(value);
  return S_OK;
  COM_TRY_END
}


Z7_COM7F_IMF(CHandler::GetProperty(UInt32 index, PROPID propID, PROPVARIANT *value))
{
  NCOM::CPropVariant prop;
  if (index == 0)
  switch (propID)
  {
    case kpidSize:
    case kpidPackSize:
      prop = _size;
      break;

    case kpidMTime:
    case kpidCTime:
      SetTime(prop);
      break;

    case kpidPath:
    {
      AString s (GetBaseName());
      s.Add_Dot();
      AddSubFileExtension(s);
      SetStringProp(s, prop);
      break;
    }
    /*
    case kpidExtension:
    {
      prop = GetSubFileExtension();
      break;
    }
    */
  }
  #ifdef Z7_RPM_SHOW_METADATA
  else
  {
    const CMetaFile &meta = _metaFiles[index - 1];
    switch (propID)
    {
      case kpidSize:
      case kpidPackSize:
        prop = meta.Size;
        break;
      
      case kpidMTime:
      case kpidCTime:
        SetTime(prop);
        break;
      
      case kpidPath:
      {
        AString s ("[META]");
        s.Add_PathSepar();
        s.Add_UInt32(meta.Tag);
        prop = s;
        break;
      }
    }
  }
  #endif

  prop.Detach(value);
  return S_OK;
}


HRESULT CHandler::ReadHeader(IInStream *stream, bool isMainHeader)
{
  const unsigned k_HeaderSig_Size = 16;
  UInt32 buf32[k_HeaderSig_Size / 4];
  RINOK(ReadStream_FALSE(stream, buf32, k_HeaderSig_Size))
  if (buf32[0] != Z7_CONV_BE_TO_NATIVE_CONST32(0x8EADE801))
    return S_FALSE;
  if (buf32[1]) // reserved
    return S_FALSE;
  const UInt32 numEntries = Get32(buf32 + 2);
  const UInt32 dataLen = Get32(buf32 + 3);
  if (numEntries >= 1 << 12 // usually < 200
      || dataLen >= 1u << 28)
    return S_FALSE;
  const unsigned k_Entry_Size = 16;
  const size_t indexSize = (size_t)numEntries * k_Entry_Size;
  const size_t headerSize = indexSize + dataLen;
  if (headerSize < dataLen)
    return S_FALSE;

  const size_t headerSize2 = headerSize + k_HeaderSig_Size;
  _headersSize += headerSize2;
  if (isMainHeader && _headerPlusPayload_Size)
  {
    if (_headerPlusPayload_Size < headerSize2)
      return S_FALSE;
    const UInt64 _payloadSize = _headerPlusPayload_Size - headerSize2;
    _size = _payloadSize;
    _phySize = _headersSize + _payloadSize;
    // _payloadSize_Defined = true;
    _phySize_Defined = true;
  }

  if (dataLen >= 1u << 23)
  {
    /* We don't parse big header, and we just skip header data.
       If non-main header is not parsed, then we will have (_phySize_Defined == false).
       if     main header is not parsed, then (_buildTime), (_cpu) and another strings will not be filled. */
    return stream->Seek((Int64)headerSize, STREAM_SEEK_CUR, NULL);
  }

  CByteArr buffer(headerSize);
  RINOK(ReadStream_FALSE(stream, buffer, headerSize))
  
  for (UInt32 i = 0; i < numEntries; i++)
  {
    CEntry entry;

    entry.Parse(buffer + (size_t)i * k_Entry_Size);
    if (entry.Offset > dataLen)
      return S_FALSE;

    const size_t rem = dataLen - entry.Offset;

    if (entry.Type == k_EntryType_INT32)
    {
      // RPM files probably have aligned records for k_EntryType_INT32
      // but we still use unaligned reads
      // if (entry.Offset & 3) return S_FALSE; // strict alignment check
      if (rem / 4 < entry.Count)
        return S_FALSE;
    }

    const Byte *p = buffer + indexSize + entry.Offset;
    
    if (!isMainHeader)
    {
      if (entry.Tag == RPMSIGTAG_SIZE &&
          entry.Type == k_EntryType_INT32)
      {
        if (entry.Count != 1)
          return S_FALSE;
        _headerPlusPayload_Size = Get32_unaligned(p);
        if (_headerPlusPayload_Size == 0)
          return S_FALSE;
        // _headerPlusPayload_Size_Defined = true;
      }
      if (entry.Tag == RPMSIGTAG_LONGSIZE &&
          entry.Type == k_EntryType_INT64)
      {
        if (entry.Count != 1 || rem < 8)
          return S_FALSE;
        _headerPlusPayload_Size = GetBe64(p);
        if (_headerPlusPayload_Size == 0
            || _headerPlusPayload_Size >= (UInt64)1 << 48)
          return S_FALSE;
        // _headerPlusPayload_Size_Defined = true;
      }
    }
    else
    {
      #ifdef Z7_RPM_SHOW_METADATA
      {
        _metadata.Add_UInt32(entry.Tag);
        _metadata += ": ";
      }
      #endif

      if (entry.Type == k_EntryType_STRING)
      {
        if (entry.Count != 1)
          return S_FALSE;
        AString *s = NULL;
        switch (entry.Tag)
        {
          case RPMTAG_NAME: s = &_name; break;
          case RPMTAG_VERSION: s = &_version; break;
          case RPMTAG_RELEASE: s = &_release; break;
          case RPMTAG_ARCH: s = &_arch; break;
          case RPMTAG_OS: s = &_os; break;
          case RPMTAG_PAYLOADFORMAT: s = &_format; break;
          case RPMTAG_PAYLOADCOMPRESSOR: s = &_compressor; break;
        }
        if (s && s->IsEmpty())
        {
          const size_t k_StringLen_Max = 1 << 9;
          const size_t rem2 = MyMin(rem, k_StringLen_Max);
          for (size_t k = 0; p[k]; k++)
            if (k == rem2)
              return S_FALSE;
          *s = (const char *)p;
        }
        #ifdef Z7_RPM_SHOW_METADATA
        _metadata += (const char *)p;
        #endif
      }
      else if (entry.Type == k_EntryType_INT32)
      {
        if (entry.Tag == RPMTAG_BUILDTIME)
        {
          if (entry.Count != 1)
            return S_FALSE;
          _buildTime = Get32_unaligned(p);
          // _time_Defined = true;
        }
        
        #ifdef Z7_RPM_SHOW_METADATA
        for (UInt32 t = 0; t < entry.Count; t++)
        {
          if (t != 0)
            _metadata.Add_Space();
          _metadata.Add_UInt32(Get32_unaligned(p + t * 4));
        }
        #endif
      }

      #ifdef Z7_RPM_SHOW_METADATA

      else if (
          entry.Type == k_EntryType_STRING_ARRAY ||
          entry.Type == k_EntryType_I18NSTRING)
      {
        const Byte *p2 = p;
        size_t rem2 = rem;
        for (UInt32 t = 0; t < entry.Count; t++)
        {
          if (rem2 == 0)
            return S_FALSE;
          if (t != 0)
            _metadata.Add_LF();
          size_t j;
          for (j = 0; j < rem2 && p2[j] != 0; j++);
          if (j == rem2)
            return S_FALSE;
          _metadata += (const char *)p2;
          j++;
          p2 += j;
          rem2 -= j;
        }
      }
      else if (entry.Type == k_EntryType_INT16)
      {
        // if (entry.Offset & 1) return S_FALSE;
        if (rem / 2 < entry.Count)
          return S_FALSE;
        for (UInt32 t = 0; t < entry.Count; t++)
        {
          if (t != 0)
            _metadata.Add_Space();
          _metadata.Add_UInt32(GetBe16(p + t * 2));
        }
      }
      else if (entry.Type == k_EntryType_BIN)
      {
        if (rem < entry.Count)
          return S_FALSE;
        for (UInt32 t = 0; t < entry.Count; t++)
        {
          const unsigned b = p[t];
          _metadata += GET_HEX_CHAR_UPPER(b >> 4);
          _metadata += GET_HEX_CHAR_UPPER(b & 0xF);
        }
      }
      else
      {
        // p = p;
      }

      _metadata.Add_LF();
      #endif
    }
    
    #ifdef Z7_RPM_SHOW_METADATA
    CMetaFile meta;
    meta.Offset = entry.Offset;
    meta.Tag = entry.Tag;
    meta.Size = entry.Count;
    _metaFiles.Add(meta);
    #endif
  }

  return S_OK;
}

HRESULT CHandler::Open2(IInStream *stream)
{
  {
    const unsigned kLeadSize = kNameSize + 30; // 96
    UInt32 buf32[(kLeadSize + 3) / 4];
    RINOK(ReadStream_FALSE(stream, buf32, kLeadSize))
    if (buf32[0] != Z7_CONV_BE_TO_NATIVE_CONST32(0xEDABEEDB))
      return S_FALSE;
    if (!_lead.Parse((const Byte *)(const void *)buf32))
      return S_FALSE;
    _headersSize = kLeadSize;
  }
  if (_lead.SignatureType != RPMSIG_NONE)
  {
    unsigned skip;
    Byte temp[256];
    if (_lead.SignatureType == RPMSIG_PGP262_1024)
      skip = sizeof(temp); // 256
    else if (_lead.SignatureType == RPMSIG_HEADERSIG)
    {
      RINOK(ReadHeader(stream, false)) // isMainHeader == false
      skip = (0 - (unsigned)_headersSize) & 7;
    }
    else
      return S_FALSE;
    if (skip)
    {
      _headersSize += skip;
      RINOK(ReadStream_FALSE(stream, temp, skip))
    }
  }
  return ReadHeader(stream, true); // isMainHeader == true
}


Z7_COM7F_IMF(CHandler::Open(IInStream *inStream, const UInt64 *, IArchiveOpenCallback *))
{
  COM_TRY_BEGIN
  Close();
  RINOK(Open2(inStream))
  // start of payload is allowed to be unaligned
  RINOK(ReadStream_FALSE(inStream, _payloadSig, sizeof(_payloadSig)))
  if (!_phySize_Defined) // if (!_payloadSize_Defined)
  {
    UInt64 endPos;
    RINOK(InStream_GetSize_SeekToEnd(inStream, endPos))
    if (endPos >= _headersSize) // == true
      _size = endPos - _headersSize;
  }
  _stream = inStream;
  return S_OK;
  COM_TRY_END
}

Z7_COM7F_IMF(CHandler::Close())
{
  _headersSize = 0;
  // _payloadSize = 0;
  _size = 0;
  _phySize = 0;
  _headerPlusPayload_Size = 0;
  _buildTime = 0;

  _phySize_Defined = false;
  // _payloadSize_Defined = false;
  // _headerPlusPayload_Size_Defined = false;
  // _time_Defined = false;

  _name.Empty();
  _version.Empty();
  _release.Empty();
  _arch.Empty();
  _os.Empty();
  _format.Empty();
  _compressor.Empty();

  #ifdef Z7_RPM_SHOW_METADATA
  _metadata.Empty();
  _metaFiles.Size();
  #endif

  _stream.Release();
  return S_OK;
}

Z7_COM7F_IMF(CHandler::GetNumberOfItems(UInt32 *numItems))
{
  *numItems = 1
  #ifdef Z7_RPM_SHOW_METADATA
    + _metaFiles.Size()
  #endif
  ;
  return S_OK;
}

static const Byte k_Signature[] = { 0xED, 0xAB, 0xEE, 0xDB, 3, 0, 0 };

REGISTER_ARC_I(
  "Rpm", "rpm", NULL, 0xEB,
  k_Signature,
  0,
  0,
  NULL)

}}
