/*
 * PROJECT:    NanaZip
 * FILE:       ComMsiFiles.h
 * PURPOSE:    Definition for listing and extracting the files inside the
 *             embedded cabinets of MSI packages for the Compound File handler
 *
 * LICENSE:    The MIT License
 *
 * MAINTAINER: MouriNaruto (Kenji.Mouri@outlook.com)
 */

#ifndef NANAZIP_COM_MSI_FILES
#define NANAZIP_COM_MSI_FILES

#include "../../Common/MyString.h"
#include "../../Common/MyVector.h"

#include "../IStream.h"

#include "IArchive.h"

namespace NArchive {
namespace NCom {

struct CMsiFile
{
  UString Path;
  UInt64 Size;
  FILETIME MTime;
  UInt32 CabReference;
  UInt32 CabIndex;
};

class IMsiStreamSource
{
public:

  virtual ~IMsiStreamSource()
  {
  }

  // Returns the reference of the root stream, or -1 if not found.
  virtual int FindRootStream(
    const UString &Name) = 0;

  virtual UInt64 GetStreamSize(
    UInt32 Reference) = 0;

  virtual HRESULT OpenStream(
    UInt32 Reference,
    ISequentialInStream **Stream) = 0;
};

// Returns S_FALSE if the package does not use the embedded cabinets.
HRESULT LoadMsiFiles(
  IMsiStreamSource &Source,
  CObjectVector<CMsiFile> &Files);

HRESULT ExtractMsiFiles(
  IMsiStreamSource &Source,
  const CObjectVector<CMsiFile> &Files,
  const UInt32 *Indices,
  UInt32 NumItems,
  Int32 TestMode,
  IArchiveExtractCallback *ExtractCallback);

}}

#endif
