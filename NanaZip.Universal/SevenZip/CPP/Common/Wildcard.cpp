// Common/Wildcard.cpp

#include "StdAfx.h"

#include "Wildcard.h"

#ifdef __APPLE__
  #include <TargetConditionals.h>
#endif

extern
bool g_CaseSensitive;
bool g_CaseSensitive =
  #ifdef _WIN32
    false;
  #elif defined (__APPLE__)
    #if defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE
      true;
    #else
      false;
    #endif
  #else
    true;
  #endif


bool IsPath1PrefixedByPath2(const wchar_t *s1, const wchar_t *s2) throw()
{
  if (g_CaseSensitive)
    return IsString1PrefixedByString2(s1, s2);
  return IsString1PrefixedByString2_NoCase(s1, s2);
}

// #include <stdio.h>

/*
static int MyStringCompare_PathLinux(const wchar_t *s1, const wchar_t *s2) throw()
{
  for (;;)
  {
    wchar_t c1 = *s1++;
    wchar_t c2 = *s2++;
    if (c1 != c2)
    {
      if (c1 == 0) return -1;
      if (c2 == 0) return 1;
      if (c1 == '/') c1 = 0;
      if (c2 == '/') c2 = 0;
      if (c1 < c2) return -1;
      if (c1 > c2) return 1;
      continue;
    }
    if (c1 == 0) return 0;
  }
}
*/

static int MyStringCompare_Path(const wchar_t *s1, const wchar_t *s2) throw()
{
  for (;;)
  {
    wchar_t c1 = *s1++;
    wchar_t c2 = *s2++;
    if (c1 != c2)
    {
      if (c1 == 0) return -1;
      if (c2 == 0) return 1;
      if (IS_PATH_SEPAR(c1)) c1 = 0;
      if (IS_PATH_SEPAR(c2)) c2 = 0;
      if (c1 < c2) return -1;
      if (c1 > c2) return 1;
      continue;
    }
    if (c1 == 0) return 0;
  }
}

static int MyStringCompareNoCase_Path(const wchar_t *s1, const wchar_t *s2) throw()
{
  for (;;)
  {
    wchar_t c1 = *s1++;
    wchar_t c2 = *s2++;
    if (c1 != c2)
    {
      if (c1 == 0) return -1;
      if (c2 == 0) return 1;
      if (IS_PATH_SEPAR(c1)) c1 = 0;
      if (IS_PATH_SEPAR(c2)) c2 = 0;
      c1 = MyCharUpper(c1);
      c2 = MyCharUpper(c2);
      if (c1 < c2) return -1;
      if (c1 > c2) return 1;
      continue;
    }
    if (c1 == 0) return 0;
  }
}

bool AreEqual_FilePaths_UString(const UString &u1, const UString &u2) throw()
{
  if (u1.Len() != u2.Len())
    return false;
  const wchar_t *s1 = u1.Ptr();
  const wchar_t *s2 = u2.Ptr();

#if WCHAR_PATH_SEPARATOR == L'/'
  // Linux: '/' is path separator
  return g_CaseSensitive ?
      StringsAreEqual(s1, s2) :
      StringsAreEqualNoCase(s1, s2);
#else
  // Windows: '/' and '\\' are path separators
  if (g_CaseSensitive)
  {
    for (;;)
    {
      const wchar_t c1 = *s1++;
      const wchar_t c2 = *s2++;
      if (c1 != c2)
      {
             if (c1 == WCHAR_PATH_SEPARATOR) { if (c2 == L'/') continue; }
        else if (c2 == WCHAR_PATH_SEPARATOR) { if (c1 == L'/') continue; }
        return false;
      }
      if (c1 == 0) return true;
    }
  }
  else
  {
    for (;;)
    {
      const wchar_t c1 = *s1++;
      const wchar_t c2 = *s2++;
      if (c1 != c2)
      {
             if (c1 == WCHAR_PATH_SEPARATOR) { if (c2 == L'/') continue; }
        else if (c2 == WCHAR_PATH_SEPARATOR) { if (c1 == L'/') continue; }
        else if (MyCharUpper(c1) == MyCharUpper(c2)) continue;
        return false;
      }
      if (c1 == 0) return true;
    }
  }
#endif
}


/* AreEqual_FileNamesPure_UString() doesn't use special path
   separators checks in (u1) and (u2) strings */
#if WCHAR_PATH_SEPARATOR == L'/'
#define AreEqual_FileNamesPure_UString  AreEqual_FilePaths_UString
#else
Z7_FORCE_INLINE
bool AreEqual_FileNamesPure_UString(const UString &u1, const UString &u2) throw()
{
  if (u1.Len() != u2.Len())
    return false;
  const wchar_t *s1 = u1.Ptr();
  const wchar_t *s2 = u2.Ptr();
  return g_CaseSensitive ?
      StringsAreEqual(s1, s2) :
      StringsAreEqualNoCase(s1, s2);
}
#endif


int CompareFileNames(const wchar_t *s1, const wchar_t *s2) throw() // STRING_UNICODE_THROW
{
  /*
  printf("\nCompareFileNames");
  printf("\n S1: %ls", s1);
  printf("\n S2: %ls", s2);
  printf("\n");
  */
  // 21.07 : we parse PATH_SEPARATOR so: 0 < PATH_SEPARATOR < 1
  if (g_CaseSensitive)
    return MyStringCompare_Path(s1, s2);
  return MyStringCompareNoCase_Path(s1, s2);
}

#ifndef USE_UNICODE_FSTRING
bool AreEqual_FilePaths_AString(const AString &s1, const AString &s2)
{
  const UString u1 = fs2us(s1);
  const UString u2 = fs2us(s2);
  return AreEqual_FilePaths_UString(u1, u2);
}
#endif

/*
  '?' : any character
  '*' : any sequence of characters; an empty sequence is permitted
*/
static bool EnhancedMaskTest(const wchar_t *mask, const wchar_t *name) throw()
{
  const wchar_t *starMask = NULL;
  const wchar_t *starName = NULL;
  const bool sensetive = g_CaseSensitive;

  while (*name)
  {
    if (*mask == '*')
    {
      // Skip consecutive asterisks (*** -> *)
      do
        ++mask;
      while (*mask == '*');
      if (*mask == 0)
        return true; // Trailing '*' matches the rest of the string
      starMask = mask;
      starName = name;
    }
    if (*mask == '?' || *mask == *name
        || (!sensetive && MyCharUpper(*mask) == MyCharUpper(*name)))
    {
      ++mask;
      ++name;
    }
    else if (starMask)
    {
      mask = starMask;
      name = ++starName;
    }
    else
      return false;
  }

  // Skip trailing asterisks
  while (*mask == '*')
    ++mask;
  return *mask == 0;
}

// --------------------------------------------------
// Splits path to strings

void SplitPathToParts(const UString &path, UStringVector &pathParts)
{
  pathParts.Clear();
  unsigned len = path.Len();
  if (len == 0)
    return;
  UString name;
  const wchar_t *p = path.Ptr();
  size_t i = 0;
  do
    if (IsPathSepar(p[i++]))
    {
      name.SetFrom(p, (unsigned)(i - 1));
      pathParts.Add(name);
      p += i;
      i = 0;
    }
  while (--len);
  name.SetFrom(p, (unsigned)i);
  pathParts.Add(name);
}

void SplitPathToParts_2(const UString &path, UString &dirPrefix, UString &name)
{
  const wchar_t *start = path;
  const wchar_t *p = start + path.Len();
  for (; p != start; p--)
    if (IsPathSepar(*(p - 1)))
      break;
  dirPrefix.SetFrom(path, (unsigned)(p - start));
  name = p;
}

// it allows trailing slash in name: "path1/path2/name/" -> "path1/path2/" and "name/"
void SplitPathToParts_Smart(const UString &path, UString &dirPrefix, UString &name)
{
  const wchar_t *start = path;
  const wchar_t *p = start + path.Len();
  if (p != start)
  {
    if (IsPathSepar(*(p - 1)))
      p--;
    for (; p != start; p--)
      if (IsPathSepar(*(p - 1)))
        break;
  }
  dirPrefix.SetFrom(path, (unsigned)(p - start));
  name = p;
}

/*
UString ExtractDirPrefixFromPath(const UString &path)
{
  return path.Left(path.ReverseFind_PathSepar() + 1));
}
*/

UString ExtractFileNameFromPath(const UString &path)
{
  return UString(path.Ptr((unsigned)(path.ReverseFind_PathSepar() + 1)));
}


bool DoesWildcardMatchName(const UString &mask, const UString &name) throw()
{
  return EnhancedMaskTest(mask, name);
}

bool DoesNameContainWildcard(const UString &path) throw()
{
  const wchar_t *p = path.Ptr();
  unsigned len = path.Len();
  if (len == 0)
    return false;
  do
  {
    const wchar_t c = *p++;
    if (c == '*' || c == '?')
      return true;
  }
  while (--len);
  return false;
}



namespace NWildcard {

/*
M = MaskParts.Size();
N = TestNameParts.Size();

                           File                          Dir
ForFile     rec   M<=N  [N-M, N)                          -
!ForDir  nonrec   M=N   [0, M)                            -
 
ForDir      rec   M<N   [0, M) ... [N-M-1, N-1)  same as ForBoth-File
!ForFile nonrec         [0, M)                   same as ForBoth-File

ForFile     rec   m<=N  [0, M) ... [N-M, N)      same as ForBoth-File
ForDir   nonrec         [0, M)                   same as ForBoth-File
*/

bool CItem::AreAllAllowed() const throw()
{
  return ForFile && ForDir && WildcardMatching
      && PathParts.Size() == 1 && PathParts.Front().IsEqualTo("*");
}

bool CItem::CheckPath(const UStringVector &pathParts, const unsigned numSkips, const bool isFile) const throw()
{
  if (!isFile && !ForDir)
    return false;
  /*
  if (PathParts.IsEmpty())
  {
    // PathParts.IsEmpty() means all items (universal wildcard)
    if (!isFile)
      return true;
    if (pathParts.Size() <= 1)
      return ForFile;
    return (ForDir || Recursive && ForFile);
  }
  */

  const int delta = (int)pathParts.Size() - (int)numSkips - (int)PathParts.Size();
  if (delta < 0)
    return false;
  int start = 0, finish = 0;
  
  if (isFile)
  {
    if (!ForDir)
    {
      if (Recursive)
        start = delta;
      else if (delta != 0)
        return false;
    }
    if (!ForFile && delta == 0)
      return false;
  }
  
  if (Recursive)
  {
    finish = delta;
    if (isFile && !ForFile)
      finish = delta - 1;
  }
  
  for (int d = start; d <= finish; d++)
  {
    for (unsigned i = 0;; i++)
    {
      if (i == PathParts.Size())
        return true;
      if (!(WildcardMatching ?
          DoesWildcardMatchName         (PathParts[i], pathParts[i + numSkips + (unsigned)d]):
          AreEqual_FileNamesPure_UString(PathParts[i], pathParts[i + numSkips + (unsigned)d])))
        break;
    }
  }
  return false;
}

bool CCensorNode::AreAllAllowed() const throw()
{
  if (!Name.IsEmpty() ||
      !SubNodes.IsEmpty() ||
      !ExcludeItems.IsEmpty() ||
      IncludeItems.Size() != 1)
    return false;
  return IncludeItems.Front().AreAllAllowed();
}

int CCensorNode::FindSubNode(const UString &name) const
{
  unsigned i = SubNodes.Size();
  while (i)
  {
    --i;
    if (AreEqual_FileNamesPure_UString
        // AreEqual_FilePaths_UString
        (name, SubNodes[i].Name))
      return (int)i;
  }
  return -1;
}

CCensorNode& CCensorNode::Find_SubNode_Or_Add_New(const UString &name)
{
  const int i = FindSubNode(name);
  if (i >= 0)
    return SubNodes[(unsigned)i];
  // return SubNodes.Add(CCensorNode(name, this));
  CCensorNode &node = SubNodes.AddNew();
  node.Parent = this;
  node.Name = name;
  return node;
}

void CCensorNode::AddItemSimple(bool include, CItem &item)
{
  (include ? IncludeItems : ExcludeItems).Add(item);
}

static void AddItem_to_Node(CCensorNode *node, bool include, CItem &item, int ignoreWildcardIndex)
{
  for (;;)
  {
    if (item.PathParts.Size() <= 1)
    {
      if (item.PathParts.Size() != 0
          && item.WildcardMatching
          && !DoesNameContainWildcard(item.PathParts.Front()))
        item.WildcardMatching = false;
      break;
    }
    {
      const UString &front = item.PathParts.Front();
      /*
      WIN32 doesn't support wildcards in file names
      if (ignoreWildcardIndex == 0)
        then we must ignore wildcard in PathParts[0].
        It's used to ignore "?" in "\\?\" prefix in WIN32 paths.
      */
      if (item.WildcardMatching
          && ignoreWildcardIndex != 0
          && DoesNameContainWildcard(front))
        break;
      node = &node->Find_SubNode_Or_Add_New(front);
    }
    item.PathParts.Delete(0);
    ignoreWildcardIndex--;
  }
  node->AddItemSimple(include, item);
}

/*
void CCensorNode::AddItem(bool include, const UString &path, const CCensorPathProps &props)
{
  CItem item;
  SplitPathToParts(path, item.PathParts);
  item.Recursive = props.Recursive;
  item.ForFile = props.ForFile;
  item.ForDir = props.ForDir;
  item.WildcardMatching = props.WildcardMatching;
  AddItem(include, item);
}
*/

bool CCensorNode::NeedCheckSubDirs() const throw()
{
  FOR_VECTOR (i, IncludeItems)
  {
    const CItem &item = IncludeItems[i];
    if (item.Recursive || item.PathParts.Size() > 1)
      return true;
  }
  return false;
}

bool CCensorNode::AreThereIncludeItems() const throw()
{
  if (IncludeItems.Size())
    return true;
  FOR_VECTOR (i, SubNodes)
    if (SubNodes[i].AreThereIncludeItems())
      return true;
  return false;
}

bool CCensorNode::CheckPathCurrent(const bool include,
    const UStringVector &pathParts, const unsigned numSkips, const bool isFile) const throw()
{
  const CObjectVector<CItem> &items = include ? IncludeItems : ExcludeItems;
  FOR_VECTOR (i, items)
    if (items[i].CheckPath(pathParts, numSkips, isFile))
      return true;
  return false;
}

bool CCensorNode::CheckPathVect(const UStringVector &pathParts,
    const unsigned numSkips, const bool isFile, bool &include) const throw()
{
  if (CheckPathCurrent(false, pathParts, numSkips, isFile))
  {
    include = false;
    return true;
  }
  if (pathParts.Size() - numSkips > 1)
  {
    const int index = FindSubNode(pathParts[numSkips]);
    if (index >= 0)
      if (SubNodes[(unsigned)index].CheckPathVect(pathParts, numSkips + 1, isFile, include))
        return true;
  }
  const bool finded = CheckPathCurrent(true, pathParts, numSkips, isFile);
  include = finded; // if (!finded), then (true) is allowed also
  return finded;
}

/*
bool CCensorNode::CheckPath2(bool isAltStream, const UString &path, bool isFile, bool &include) const
{
  UStringVector pathParts;
  SplitPathToParts(path, pathParts);
  if (CheckPathVect(pathParts, isFile, include))
  {
    if (!include || !isAltStream)
      return true;
  }
  if (isAltStream && !pathParts.IsEmpty())
  {
    UString &back = pathParts.Back();
    int pos = back.Find(L':');
    if (pos > 0)
    {
      back.DeleteFrom(pos);
      return CheckPathVect(pathParts, isFile, include);
    }
  }
  return false;
}

bool CCensorNode::CheckPath(bool isAltStream, const UString &path, bool isFile) const
{
  bool include;
  if (CheckPath2(isAltStream, path, isFile, include))
    return include;
  return false;
}
*/

bool CCensorNode::CheckPathToRoot_Change(const bool include,
    UStringVector &pathParts, const bool isFile) const
{
  const unsigned numSkips = 0;
  if (CheckPathCurrent(include, pathParts, numSkips, isFile))
    return true;
  if (!Parent)
    return false;
  pathParts.Insert(0, Name);
  return Parent->CheckPathToRoot_Change(include, pathParts, isFile);
}

bool CCensorNode::CheckPathToRoot(const bool include,
    const UStringVector &pathParts, const bool isFile) const
{
  const unsigned numSkips = 0;
  if (CheckPathCurrent(include, pathParts, numSkips, isFile))
    return true;
  if (!Parent)
    return false;
  UStringVector pathParts2;
  pathParts2.Add(Name);
  pathParts2 += pathParts;
  return Parent->CheckPathToRoot_Change(include, pathParts2, isFile);
}

/*
bool CCensorNode::CheckPathToRoot(bool include, const UString &path, bool isFile) const
{
  UStringVector pathParts;
  SplitPathToParts(path, pathParts);
  return CheckPathToRoot(include, pathParts, isFile);
}
*/

void CCensorNode::ExtendExclude(const CCensorNode &fromNodes)
{
  ExcludeItems += fromNodes.ExcludeItems;
  FOR_VECTOR (i, fromNodes.SubNodes)
  {
    const CCensorNode &node = fromNodes.SubNodes[i];
    Find_SubNode_Or_Add_New(node.Name).ExtendExclude(node);
  }
}

#ifdef _WIN32

bool IsDriveColonName(const wchar_t *s) throw()
{
  unsigned c = s[0];
  c |= 0x20;
  c -= 'a';
  return c <= (unsigned)('z' - 'a') && s[1] == ':' && s[2] == 0;
}

unsigned GetNumPrefixParts_if_DrivePath(UStringVector &pathParts) throw()
{
  if (pathParts.IsEmpty())
    return 0;
  
  unsigned testIndex = 0;
  if (pathParts[0].IsEmpty())
  {
    if (pathParts.Size() < 4
        || !pathParts[1].IsEmpty()
        || !pathParts[2].IsEqualTo("?"))
      return 0;
    testIndex = 3;
  }
  if (NWildcard::IsDriveColonName(pathParts[testIndex]))
    return testIndex + 1;
  return 0;
}

#endif

static unsigned GetNumPrefixParts(const UStringVector &pathParts) throw()
{
  if (pathParts.IsEmpty())
    return 0;

  /* empty last part could be removed already from (pathParts),
     if there was tail path separator (slash) in original full path string. */
  
  #ifdef _WIN32

  if (IsDriveColonName(pathParts[0]))
    return 1;
  if (!pathParts[0].IsEmpty())
    return 0;

  if (pathParts.Size() == 1)
    return 1;
  if (!pathParts[1].IsEmpty())
    return 1;
  if (pathParts.Size() == 2)
    return 2;
  if (pathParts[2].IsEqualTo("."))
    return 3;

  unsigned networkParts = 2;
  if (pathParts[2].IsEqualTo("?"))
  {
    if (pathParts.Size() == 3)
      return 3;
    if (IsDriveColonName(pathParts[3]))
      return 4;
    if (!pathParts[3].IsEqualTo_Ascii_NoCase("UNC"))
      return 3;
    networkParts = 4;
  }

  networkParts +=
      // 2; // server/share
      1; // server
  if (pathParts.Size() <= networkParts)
    return pathParts.Size();
  return networkParts;

  #else
  
  return pathParts[0].IsEmpty() ? 1 : 0;
 
  #endif
}


void CCensor::AddItem(const ECensorPathMode pathMode, const bool include,
    const UString &path, const CCensorPathProps &props)
{
  if (path.IsEmpty())
    throw "Empty file path";

  CItem item;
  item.ForDir = true;
  item.ForFile = true;
  item.Recursive = props.Recursive;
  item.WildcardMatching = props.WildcardMatching;
  UStringVector &pathParts = item.PathParts;
  SplitPathToParts(path, pathParts);
  {
    const UString &back = pathParts.Back();
    if (back.IsEmpty())
    {
      // we have tail path separator. So it's directory.
      // we delete tail path separator here even for "\" and "c:\"
      item.ForFile = false;
      pathParts.DeleteBack();
    }
    else
    {
      if (props.MarkMode == kMark_StrictFile
        || (props.MarkMode == kMark_StrictFile_IfWildcard
            && DoesNameContainWildcard(back)))
        item.ForDir = false;
    }
  }
  UString prefix;

  if (pathMode != k_AbsPath)
  {
    // detection of the number of Skip Parts for prefix
    const unsigned numPrefixParts = GetNumPrefixParts(pathParts);
    unsigned numSkipParts = numPrefixParts;

    if (pathMode != k_FullPath)
    {
      // if absolute path, then all parts before last part will be in prefix
      if (numPrefixParts != 0 && pathParts.Size() > numPrefixParts)
        numSkipParts = pathParts.Size() - 1;
    }
    {
      unsigned i = pathParts.Size();
      while (i > numPrefixParts)
      {
        const UString &part = pathParts[--i];
        if (part.Len() <= 2 && part[0] == '.'
            && (part[1] == 0 || part[1] == '.'))
        {
          numSkipParts = pathParts.Size() - 1;
          if (i == numSkipParts)
            numSkipParts = pathParts.Size();
          break;
        }
      }
    }

    // we split (pathParts) to (prefix) and (pathParts).
    for (unsigned i = 0; i < numSkipParts; i++)
    {
      {
        const UString &front = pathParts.Front();
        // WIN32 doesn't support wildcards in file names
        if (props.WildcardMatching
            && i >= numPrefixParts
            && DoesNameContainWildcard(front))
          break;
        prefix += front;
        prefix.Add_PathSepar();
      }
      pathParts.Delete(0);
    }
  }

  // Find Prefix
  unsigned index = Pairs.Size();
  do
    if (index == 0)
    {
      index = Pairs.Size();
      Pairs.AddNew().Prefix = prefix;
      break;
    }
  while (!AreEqual_FilePaths_UString(prefix, Pairs[--index].Prefix));

  int ignoreWildcardIndex = -1;

  if (pathMode == k_AbsPath)
  {
    // #ifdef _WIN32
    // we ignore "?" wildcard in "\\?\" prefix.
    if (pathParts.Size() >= 3
        && pathParts[0].IsEmpty()
        && pathParts[1].IsEmpty()
        && pathParts[2].IsEqualTo("?"))
      ignoreWildcardIndex = 2;
    // #endif
  }
  else
  {
    if (pathParts.IsEmpty() || (pathParts.Size() == 1 && pathParts[0].IsEmpty()))
    {
      // we create universal item, if we skip all parts as prefix (like \ or L:\ )
      pathParts.Clear();
      pathParts.Add(UString("*"));
      item.ForFile = true;
      item.ForDir = true;
      item.WildcardMatching = true;
      item.Recursive = false;
    }
  }
  /*
  // not possible now
  if (!forDir && !forFile)
  {
    UString s ("file path was blocked for files and directories: ");
    s += path;
    throw s;
    // return; // for debug : ignore item (don't create Item)
  }
  */
  AddItem_to_Node(&Pairs[index].Head, include, item, ignoreWildcardIndex);
}

/*
bool CCensor::CheckPath(bool isAltStream, const UString &path, bool isFile) const
{
  bool finded = false;
  FOR_VECTOR (i, Pairs)
  {
    bool include;
    if (Pairs[i].Head.CheckPath2(isAltStream, path, isFile, include))
    {
      if (!include)
        return false;
      finded = true;
    }
  }
  return finded;
}
*/

void CCensor::ExtendExclude()
{
  FOR_VECTOR (i, Pairs)
  {
    const CPair &pair = Pairs[i];
    if (pair.Prefix.IsEmpty())
    {
      FOR_VECTOR (k, Pairs)
      {
        if (k != i)
          Pairs[k].Head.ExtendExclude(pair.Head);
      }
      return;
    }
  }
}

void CCensor::AddPathsToCensor(const ECensorPathMode censorPathMode)
{
  FOR_VECTOR (i, CensorPaths)
  {
    const CCensorPath &cp = CensorPaths[i];
    AddItem(censorPathMode, cp.Include, cp.Path, cp.Props);
  }
  CensorPaths.Clear();
}

void CCensor::AddPreItem(const bool include, const UString &path, const CCensorPathProps &props)
{
  CCensorPath &cp = CensorPaths.AddNew();
  cp.Path = path;

  if (RemoveDuplicateSeparators)
  {
    // we remove duplicated path separators
    UString &s = cp.Path;
    wchar_t *src = s.GetBuf();
    // #ifdef _WIN32
    // we skip "\\" prefix:
    if ( IS_PATH_SEPAR(src[0]) &&
         IS_PATH_SEPAR(src[1]) &&
        !IS_PATH_SEPAR(src[2]))
      src += 2;
    // #endif
    wchar_t *dest = src;
    for (;;)
    {
      wchar_t c = *src++;
      if (c == 0)
        break;
      if (IS_PATH_SEPAR(c) && IS_PATH_SEPAR(*src))
        continue;
      *dest++ = c;
    }
    s.ReleaseBuf_SetEnd((unsigned)(size_t)(dest - s.GetBuf()));
  }
  cp.Include = include;
  cp.Props = props;
}

}
