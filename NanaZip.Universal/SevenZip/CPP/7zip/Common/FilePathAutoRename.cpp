// FilePathAutoRename.cpp

#include "StdAfx.h"

/*
#include "../../../C/Sort.h"
#include "../../Common/StringToInt.h"
#include "../../Common/Wildcard.h"
*/

#include "../../Windows/FileFind.h"

#include "FilePathAutoRename.h"

using namespace NWindows;

static bool MakeAutoName(FString &temp,
    unsigned extraPos, const FString &extension, UInt32 value)
{
  temp.DeleteFrom(extraPos);
  temp.Add_UInt32(value);
  temp += extension;
  return NFile::NFind::DoesFileOrDirExist(temp);
}

bool AutoRenamePath(FString &path)
{
  FString temp = path;
  FString extension;
  {
    const int slashPos_plus1 = path.ReverseFind_PathSepar() + 1;
    const int dotPos = temp.ReverseFind_Dot();
    if (dotPos > slashPos_plus1)
    {
      extension = temp.Ptr((unsigned)dotPos);
      temp.DeleteFrom(dotPos);
    }
  }
  temp.Add_Char('_');
  const unsigned extraPos = temp.Len();
  
  for (unsigned i = 1;; i++)
  {
    // if (i > 100) return false;
    if (!MakeAutoName(temp, extraPos, extension, i))
      break;
    const unsigned numSequentialChecks = 10;
    if (i == numSequentialChecks)
    {
/*
      temp.DeleteFrom(extraPos);
      FString name (temp.Ptr(slashPos_plus1));
      NFile::NFind::CEnumerator enumerator;
      enumerator.SetDirPrefix(temp.Left(slashPos_plus1));
      NFile::NFind::CDirEntry fi;
      CUIntVector vec;
      for (;;)
      {
        bool found = false;
        if (!enumerator.Next(fi, found) || !found)
          break;
        if (fi.Name.Len() <= extension.Len() + name.Len())
          continue;
        const unsigned extensionPos = fi.Name.Len() - extension.Len();
        if (CompareFileNames(extension, fi.Name.Ptr(extensionPos)) != 0)
          continue;
        fi.Name.DeleteFrom(extensionPos);

        const FChar *end;
        const UInt32 val = ConvertStringToUInt32(fi.Name.Ptr(name.Len()), &end);
        if (*end || fi.Name[name.Len()] == '0')
          continue;

        fi.Name.DeleteFrom(name.Len());
        if (CompareFileNames(name, fi.Name) != 0)
          continue;
        vec.Add(val);
        if (vec.Size() >= (1u << 20))
          break;
      }
      {
        HeapSort(vec.NonConstData(), vec.Size());
        UInt32 right = 1;
        FOR_VECTOR (k, vec)
        {
          const UInt32 val = vec[k];
          if (val > right)
            break;
          right = val + 1;
        }
        if (!MakeAutoName(temp, extraPos, extension, right))
          break;
      }
*/
      {
        UInt32 left = 1, right = (UInt32)1 << 30;
        while (left < right)
        {
          const UInt32 mid = (left + right) / 2;
          if (MakeAutoName(temp, extraPos, extension, mid))
            left = mid + 1;
          else
            right = mid;
        }
        if (!MakeAutoName(temp, extraPos, extension, right))
          break;
      }
      return false;
    }
  }
  path = temp;
  return true;
}
