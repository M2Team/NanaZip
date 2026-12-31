// EnumDirItems.h

#ifndef ZIP7_INC_ENUM_DIR_ITEMS_H
#define ZIP7_INC_ENUM_DIR_ITEMS_H

#include "../../../Common/Wildcard.h"

#include "DirItem.h"


HRESULT EnumerateItems(
    const NWildcard::CCensor &censor,
    NWildcard::ECensorPathMode pathMode,
    const UString &addPathPrefix,
    CDirItems &dirItems);


struct CMessagePathException
{
  UString Message;
  UString Path;

  CMessagePathException(const char *message, const wchar_t *path = NULL);
  CMessagePathException(const wchar_t *message, const wchar_t *path = NULL);
};


HRESULT EnumerateDirItemsAndSort(
    NWildcard::CCensor &censor,
    NWildcard::ECensorPathMode pathMode,
    const UString &addPathPrefix,
    UStringVector &sortedPaths,
    UStringVector &sortedFullPaths,
    CDirItemsStat &st,
    IDirItemsCallback *callback);

#ifdef _WIN32
void ConvertToLongNames(NWildcard::CCensor &censor);
#endif

#endif
