// Common/StdOutStream.cpp

#include "StdAfx.h"

#ifdef _WIN32
#include <tchar.h>
#endif

#include "IntToString.h"
#include "StdOutStream.h"
#include "StringConvert.h"
#include "UTFConvert.h"

CStdOutStream g_StdOut(stdout);
CStdOutStream g_StdErr(stderr);

/*
// #define kFileOpenMode "wt"

bool CStdOutStream::Open(const char *fileName) throw()
{
  Close();
  _stream = fopen(fileName, kFileOpenMode);
  _streamIsOpen = (_stream != 0);
  return _streamIsOpen;
}

bool CStdOutStream::Close() throw()
{
  if (!_streamIsOpen)
    return true;
  if (fclose(_stream) != 0)
    return false;
  _stream = 0;
  _streamIsOpen = false;
  return true;
}
*/

bool CStdOutStream::Flush() throw()
{
  return (fflush(_stream) == 0);
}

CStdOutStream & endl(CStdOutStream & outStream) throw()
{
  return outStream << '\n';
}

CStdOutStream & CStdOutStream::operator<<(const wchar_t *s)
{
  UString s2(s);
  return operator<<(s2);
}

CStdOutStream & CStdOutStream::operator<<(const UString &s)
{
  AString tempA;
  Print_UString(s, tempA);
  return *this;
}

void CStdOutStream::Print_UString(const UString &s, AString &tempA)
{
  const bool needNormalize_AString = false;
  Convert_UString_to_AString_Spec(s, tempA, needNormalize_AString);
  *this << (const char *)tempA;
}

void CStdOutStream::Convert_UString_to_AString_Spec(
    const UString &src, AString &dest, bool needNormalize_AString)
{
  int codePage = CodePage;
  if (codePage == -1)
    codePage = CP_OEMCP;
  if ((unsigned)codePage == CP_UTF8)
    ConvertUnicodeToUTF8(src, dest);
  else
  {
    UnicodeStringToMultiByte2(dest, src, (UINT)(unsigned)codePage);
#ifndef _WIN32
    if (!g_ForceToUTF8)
      needNormalize_AString = false;
#endif
  }
  if (needNormalize_AString && IsTerminalMode)
    Utf8_NormalizeLine_for_Console(dest);
}


void CStdOutStream::Convert_UString_Path_to_AString_Normalize_inPlace(
    UString &src, AString &dest)
{
  Normalize_UString_Path_Slashes(src);
  Normalize_UString(src);
  const bool needNormalize_AString = true;
  Convert_UString_to_AString_Spec(src, dest, needNormalize_AString);
}


static const wchar_t kReplaceChar = '_';

static inline bool IsDangerousTerminalChar(wchar_t c)
{
#if 0 && defined(WCHAR_MIN) && WCHAR_MIN < 0
  // wchar_t is signed type in posix usually.
  // but negative numbers are not expected in wchar_t strings.
  // if we want to show negative characters, use the following check:
  if (c < 0) return false; // it's not expected case
#endif
  if (c < 0x20) return true;
  if (c < 0x7F) return false;
  if (c < 0x9F + 1) return true;
  // Unicode Bidirectional (BiDi) control characters:
  if (c < 0x202A) return false;
  if (c < 0x202E + 1) return true;
  if (c < 0x2066) return false;
  if (c < 0x2069 + 1) return true;
  return false;
}

void CStdOutStream::Normalize_UString(UString &s)
{
  const unsigned len = s.Len();
  wchar_t *d = s.GetBuf();

  if (IsTerminalMode)
    for (unsigned i = 0; i < len; i++)
    {
      if (IsDangerousTerminalChar(d[i]))
        d[i] = kReplaceChar;
    }
  else
    for (unsigned i = 0; i < len; i++)
    {
      const wchar_t c = d[i];
      if (c == '\n'
#ifdef _WIN32
        || c == '\r'
#endif
        )
        d[i] = kReplaceChar;
    }
}


void CStdOutStream::Normalize_UString_Path_Slashes(UString &s)
{
  if (ListPathSeparatorSlash.Def)
  {
#ifdef _WIN32
    if (ListPathSeparatorSlash.Val)
      s.Replace(L'\\', L'/');
    // else s.Replace(L'/', L'\\');
#else
    if (!ListPathSeparatorSlash.Val)
      s.Replace(L'/', L'\\');
#endif
  }
}

/*
void CStdOutStream::Normalize_UString(UString &src)
{
  const wchar_t *s = src.Ptr();
  const unsigned len = src.Len();
  unsigned i;
  for (i = 0; i < len; i++)
  {
    const wchar_t c = s[i];
#if 0 && !defined(_WIN32)
    if (c == '\\') // IsTerminalMode &&
      break;
#endif
    if ((unsigned)c < 0x20)
      break;
  }
  if (i == len)
    return;

  UString temp;
  for (i = 0; i < len; i++)
  {
    wchar_t c = s[i];
#if 0 && !defined(_WIN32)
    if (c == '\\')
      temp += (wchar_t)L'\\';
    else
#endif
    if ((unsigned)c < 0x20)
    {
      if (c == '\n'
        || (IsTerminalMode && (c == 0x1b || (c <= 13 && c >= 7))))
      {
#if 1 || defined(_WIN32)
        c = (wchar_t)kReplaceChar;
#else
        temp += (wchar_t)L'\\';
             if (c == '\n') c = L'n';
        else if (c == '\r') c = L'r';
        else if (c == '\a') c = L'a';
        else if (c == '\b') c = L'b';
        else if (c == '\t') c = L't';
        else if (c == '\v') c = L'v';
        else if (c == '\f') c = L'f';
        else
        {
          temp += (wchar_t)(L'0' + (unsigned)c / 64);
          temp += (wchar_t)(L'0' + (unsigned)c / 8 % 8);
          c     = (wchar_t)(L'0' + (unsigned)c % 8);
        }
#endif
      }
    }
    temp += c;
  }
  src = temp;
}
*/

void CStdOutStream::Print_UString_Normalize_inPlace(
    UString &s, AString &tempA)
{
  Normalize_UString(s);
  const bool needNormalize_AString = true;
  Convert_UString_to_AString_Spec(s, tempA, needNormalize_AString);
  *this << (const char *)tempA;
}

void CStdOutStream::Print_UString_Path_Normalize_inPlace(
    UString &s, AString &tempA)
{
  Normalize_UString_Path_Slashes(s);
  Print_UString_Normalize_inPlace(s, tempA);
}

void CStdOutStream::Print_UString_Normalize_inPlace(UString &s)
{
  AString tempA;
  Print_UString_Normalize_inPlace(s, tempA);
}

void CStdOutStream::NormalizePrint_UString_Path(const UString &s, UString &tempU, AString &tempA)
{
  tempU = s;
  Normalize_UString_Path_Slashes(tempU);
  Print_UString_Normalize_inPlace(tempU, tempA);
}

void CStdOutStream::NormalizePrint_UString_Path(const UString &s)
{
  UString tempU;
  AString tempA;
  NormalizePrint_UString_Path(s, tempU, tempA);
}

void CStdOutStream::NormalizePrint_wstr_Path(const wchar_t *s)
{
  UString tempU = s;
  Normalize_UString_Path_Slashes(tempU);
  AString tempA;
  Print_UString_Normalize_inPlace(tempU, tempA);
}

void CStdOutStream::NormalizePrint_UString(const UString &s)
{
  UString tempU = s;
  Print_UString_Normalize_inPlace(tempU);
}


CStdOutStream & CStdOutStream::operator<<(Int32 number) throw()
{
  char s[32];
  ConvertInt64ToString(number, s);
  return operator<<(s);
}

CStdOutStream & CStdOutStream::operator<<(Int64 number) throw()
{
  char s[32];
  ConvertInt64ToString(number, s);
  return operator<<(s);
}

CStdOutStream & CStdOutStream::operator<<(UInt32 number) throw()
{
  char s[16];
  ConvertUInt32ToString(number, s);
  return operator<<(s);
}

CStdOutStream & CStdOutStream::operator<<(UInt64 number) throw()
{
  char s[32];
  ConvertUInt64ToString(number, s);
  return operator<<(s);
}
