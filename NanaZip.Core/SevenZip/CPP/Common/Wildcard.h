// Common/Wildcard.h

#ifndef ZIP7_INC_COMMON_WILDCARD_H
#define ZIP7_INC_COMMON_WILDCARD_H

#include "MyString.h"

int CompareFileNames(const wchar_t *s1, const wchar_t *s2) throw();
bool AreEqual_FilePaths_UString(const UString &u1, const UString &u2) throw();
#ifdef USE_UNICODE_FSTRING
  #define AreEqual_FilePaths_FString   AreEqual_FilePaths_UString
#else
  #define AreEqual_FilePaths_FString   AreEqual_FilePaths_AString
  bool AreEqual_FilePaths_AString(const AString &s1, const AString &s2);
#endif

bool IsPath1PrefixedByPath2(const wchar_t *s1, const wchar_t *s2) throw();

void SplitPathToParts(const UString &path, UStringVector &pathParts);
void SplitPathToParts_2(const UString &path, UString &dirPrefix, UString &name);
void SplitPathToParts_Smart(const UString &path, UString &dirPrefix, UString &name); // ignores dir delimiter at the end of (path)

UString ExtractDirPrefixFromPath(const UString &path);
UString ExtractFileNameFromPath(const UString &path);

bool DoesNameContainWildcard(const UString &path) throw();
bool DoesWildcardMatchName(const UString &mask, const UString &name) throw();

namespace NWildcard {

#ifdef _WIN32
// returns true, if name is like "a:", "c:", ...
bool IsDriveColonName(const wchar_t *s) throw();
unsigned GetNumPrefixParts_if_DrivePath(UStringVector &pathParts) throw();
#endif

struct CItem
{
  UStringVector PathParts;
  bool Recursive;
  bool ForFile;
  bool ForDir;
  bool WildcardMatching;
  
  #ifdef _WIN32
  bool IsDriveItem() const
  {
    return PathParts.Size() == 1 && !ForFile && ForDir && IsDriveColonName(PathParts[0]);
  }
  #endif

  // CItem(): WildcardMatching(true) {}

  bool AreAllAllowed() const throw();
  bool CheckPath(const UStringVector &pathParts, unsigned numSkips, bool isFile) const throw();
};



const Byte kMark_FileOrDir = 0;
const Byte kMark_StrictFile = 1;
const Byte kMark_StrictFile_IfWildcard = 2;

struct CCensorPathProps
{
  bool Recursive;
  bool WildcardMatching;
  Byte MarkMode;
  
  CCensorPathProps():
      Recursive(false),
      WildcardMatching(true),
      MarkMode(kMark_FileOrDir)
      {}
};


class CCensorNode  MY_UNCOPYABLE
{
  CCensorNode *Parent;
  
  bool CheckPathCurrent(bool include,
      const UStringVector &pathParts, unsigned numSkips, bool isFile) const throw();
public:
  void AddItemSimple(bool include, CItem &item);
  // bool ExcludeDirItems;
  UString Name; // WIN32 doesn't support wildcards in file names
  CObjectVector<CCensorNode> SubNodes;
  CObjectVector<CItem> IncludeItems;
  CObjectVector<CItem> ExcludeItems;

  CCensorNode():
      Parent(NULL)
      // , ExcludeDirItems(false)
      {}

  CCensorNode(const UString &name, CCensorNode *parent Z7_lifetimebound):
      Parent(parent)
      // , ExcludeDirItems(false)
      , Name(name)
      {}

  bool AreAllAllowed() const throw();

  int FindSubNode(const UString &path) const;
  CCensorNode& Find_SubNode_Or_Add_New(const UString &name);

  void Add_Wildcard()
  {
    CItem item;
    item.PathParts.Add(L"*");
    item.Recursive = false;
    item.ForFile = true;
    item.ForDir = true;
    item.WildcardMatching = true;
    AddItemSimple(
        true // include
        , item);
  }

  // NeedCheckSubDirs() returns true, if there are IncludeItems rules that affect items in subdirs
  bool NeedCheckSubDirs() const throw();
  bool AreThereIncludeItems() const throw();

  /*
  CheckPathVect() doesn't check path in Parent CCensorNode
  so use CheckPathVect() for root CCensorNode
  OUT:
    returns (true) && (include = false) - file in exlude list
    returns (true) && (include = true)  - file in include list and is not in exlude list
    returns (false)  - file is not in (include/exlude) list
  */
  bool CheckPathVect(const UStringVector &pathParts, unsigned numSkips, bool isFile, bool &include) const throw();
  bool CheckPathVect(const UStringVector &pathParts, bool isFile, bool &include) const throw()
  {
    const unsigned numSkips = 0;
    return CheckPathVect(pathParts, numSkips, isFile, include);
  }

  // bool CheckPath2(bool isAltStream, const UString &path, bool isFile, bool &include) const;
  // bool CheckPath(bool isAltStream, const UString &path, bool isFile) const;

  // CheckPathToRoot_Change() changes pathParts !!!
  bool CheckPathToRoot_Change(bool include, UStringVector &pathParts, bool isFile) const;
  bool CheckPathToRoot(bool include, const UStringVector &pathParts, bool isFile) const;

  // bool CheckPathToRoot(const UString &path, bool isFile, bool include) const;
  void ExtendExclude(const CCensorNode &fromNodes);
};


struct CPair  MY_UNCOPYABLE
{
  UString Prefix;
  CCensorNode Head;
};


enum ECensorPathMode
{
  k_RelatPath,  // absolute prefix as Prefix, remain path in Tree
  k_FullPath,   // drive prefix as Prefix, remain path in Tree
  k_AbsPath     // full path in Tree
};


struct CCensorPath
{
  UString Path;
  bool Include;
  CCensorPathProps Props;

  CCensorPath():
      Include(true)
      {}
};


class CCensor  MY_UNCOPYABLE
{
  void AddItem(ECensorPathMode pathMode, bool include, const UString &path, const CCensorPathProps &props);
public:
  CObjectVector<CPair> Pairs;
  bool ExcludeDirItems;
  bool ExcludeFileItems;
  bool RemoveDuplicateSeparators;
  CObjectVector<CCensorPath> CensorPaths;

  CCensor():
      ExcludeDirItems(false),
      ExcludeFileItems(false),
      RemoveDuplicateSeparators(false)
      {}

  bool AllAreRelative() const
    { return Pairs.Size() == 1 && Pairs.Front().Prefix.IsEmpty(); }
  
  void ExtendExclude();
  void AddPathsToCensor(ECensorPathMode censorPathMode);
  void AddPreItem(bool include, const UString &path, const CCensorPathProps &props);

  void AddPreItem_NoWildcard(const UString &path)
  {
    CCensorPathProps props;
    props.WildcardMatching = false;
    AddPreItem(
        true,  // include
        path, props);
  }
  void AddPreItem_Wildcard()
  {
    CCensorPathProps props;
    // props.WildcardMatching = true;
    AddPreItem(
        true,  // include
        UString("*"), props);
  }
};

}

#endif
