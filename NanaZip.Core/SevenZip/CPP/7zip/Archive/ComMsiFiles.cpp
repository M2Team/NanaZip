/*
 * PROJECT:    NanaZip
 * FILE:       ComMsiFiles.cpp
 * PURPOSE:    Implementation for listing and extracting the files inside the
 *             embedded cabinets of MSI packages for the Compound File handler
 *
 * LICENSE:    The MIT License
 *
 * MAINTAINER: MouriNaruto (Kenji.Mouri@outlook.com)
 */

#include "StdAfx.h"

#include "../../../C/CpuArch.h"

#include "../../Common/MyBuffer.h"
#include "../../Common/StringConvert.h"

#include "../../Windows/PropVariant.h"

#include "../Common/StreamUtils.h"

#include "Cab/CabHandler.h"

#include "ComMsiFiles.h"

namespace
{
  const UInt32 g_InvalidId = 0xFFFFFFFF;
  const unsigned g_MaximumColumns = 32;
  const unsigned g_MaximumDirectoryDepth = 64;
  // Streams bigger than this are not treated as MSI database tables.
  const UInt64 g_MaximumTableStreamSize = 1UL << 28;

  // Bit flags and masks used by the "!_Columns" table.
  const UInt32 g_ColumnNumberBias = 0x8000;
  const UInt32 g_ColumnTypeBias = 0x8000;
  const UInt32 g_ColumnTypeStringFlag = 0x0800;
  const UInt32 g_ColumnTypeNullableFlag = 0x1000;
  const UInt32 g_ColumnTypeShortInteger = 0x0900;
  const UInt32 g_ColumnTypeSizeMask = 0x00FF;
  const UInt32 g_StringPoolLongReferencesFlag = 0x8000;

  // Column indexes of the tables we are interested in.
  const unsigned g_FileKey = 0;
  const unsigned g_FileComponent = 1;
  const unsigned g_FileName = 2;
  const unsigned g_ComponentId = 0;
  const unsigned g_ComponentDirectory = 2;
  const unsigned g_DirectoryId = 0;
  const unsigned g_DirectoryParent = 1;
  const unsigned g_DirectoryDefault = 2;
  const unsigned g_MediaCabinet = 3;
}

namespace NArchive::NCom
{
  namespace
  {
    struct CMsiTable
    {
      CByteBuffer Data;
      unsigned Widths[g_MaximumColumns];
      size_t Offsets[g_MaximumColumns];
      unsigned NumColumns = 0;
      unsigned NumRows = 0;

      UInt32 Get(
        unsigned Row,
        unsigned Column) const
      {
        const unsigned Width = this->Widths[Column];
        const Byte *Pointer = static_cast<const Byte *>(this->Data) +
          this->Offsets[Column] + static_cast<size_t>(Row) * Width;
        switch (Width)
        {
        case 3:
          return GetUi16(Pointer) |
            (static_cast<UInt32>(Pointer[2]) << 16);
        case 4:
          return GetUi32(Pointer);
        default:
          return GetUi16(Pointer);
        }
      }
    };

    struct CMsiStrings
    {
      UStringVector Strings;
      unsigned ReferenceSize = 2;

      bool Load(
        const CByteBuffer &Pool,
        const CByteBuffer &Data)
      {
        if (Pool.Size() < 4)
        {
          return false;
        }

        const Byte *Base = Pool;
        const UINT CodePage = GetUi16(Base);
        this->ReferenceSize =
          (GetUi16(Base + 2) & g_StringPoolLongReferencesFlag)
          ? 3
          : 2;

        const size_t Count = Pool.Size() / 4;
        size_t Offset = 0;
        this->Strings.Clear();
        // The string identifier zero is always empty.
        this->Strings.AddNew();
        for (size_t i = 1; i < Count;)
        {
          size_t Length = GetUi16(Base + i * 4);
          const unsigned References = GetUi16(Base + i * 4 + 2);
          if (Length == 0 && References != 0)
          {
            // The length of a long string is in the next entry.
            if (i + 1 >= Count)
            {
              return false;
            }
            Length = GetUi32(Base + i * 4 + 4);
            i += 2;
          }
          else
          {
            ++i;
          }

          if (Length > Data.Size() - Offset)
          {
            return false;
          }

          AString Text;
          if (Length != 0)
          {
            Text.SetFrom_CalcLen(
              reinterpret_cast<const char *>(
                static_cast<const Byte *>(Data) + Offset),
              static_cast<unsigned>(Length));
          }
          Offset += Length;
          this->Strings.Add(MultiByteToUnicodeString(Text, CodePage));
        }
        return true;
      }

      // Prepares the table layout from the "!_Columns" table.
      bool InitializeTable(
        const CByteBuffer &Columns,
        const char *TableName,
        CMsiTable &Table) const
      {
        const unsigned Ref = this->ReferenceSize;
        const size_t Count = Columns.Size() / (Ref * 2 + 4);
        const Byte *Base = Columns;
        unsigned Types[g_MaximumColumns] = {};
        bool Present[g_MaximumColumns] = {};

        Table.NumColumns = 0;
        for (size_t i = 0; i < Count; ++i)
        {
          const Byte *Pointer = Base + i * Ref;
          UInt32 Id = GetUi16(Pointer);
          if (Ref == 3)
          {
            Id |= static_cast<UInt32>(Pointer[2]) << 16;
          }
          if (Id >= this->Strings.Size() ||
            !this->Strings[Id].IsEqualTo(TableName))
          {
            continue;
          }

          const unsigned Number = static_cast<unsigned>(
            GetUi16(Base + Count * Ref + i * 2) ^
            g_ColumnNumberBias);
          if (Number == 0 || Number > g_MaximumColumns)
          {
            return false;
          }
          Types[Number - 1] = static_cast<unsigned>(
            GetUi16(Base + Count * (Ref * 2 + 2) + i * 2) ^
            g_ColumnTypeBias);
          Present[Number - 1] = true;
          if (Table.NumColumns < Number)
          {
            Table.NumColumns = Number;
          }
        }
        if (Table.NumColumns == 0)
        {
          return false;
        }

        size_t RowSize = 0;
        for (unsigned i = 0; i < Table.NumColumns; ++i)
        {
          if (!Present[i])
          {
            return false;
          }

          const unsigned Type = Types[i];
          unsigned Width;
          if ((Type & ~g_ColumnTypeNullableFlag) ==
            g_ColumnTypeShortInteger)
          {
            Width = 2;
          }
          else if (Type & g_ColumnTypeStringFlag)
          {
            Width = Ref;
          }
          else
          {
            Width = ((Type & g_ColumnTypeSizeMask) <= 2) ? 2 : 4;
          }
          Table.Widths[i] = Width;
          RowSize += Width;
        }
        if (RowSize == 0)
        {
          return false;
        }

        // The table data is stored column by column.
        Table.NumRows = static_cast<unsigned>(Table.Data.Size() / RowSize);
        size_t Offset = 0;
        for (unsigned i = 0; i < Table.NumColumns; ++i)
        {
          Table.Offsets[i] = Offset;
          Offset += static_cast<size_t>(Table.Widths[i]) *
            Table.NumRows;
        }
        return true;
      }
    };

    struct CMsiKey
    {
      UString Key;
      UString Path;
    };

    struct CMsiExtractItem
    {
      UInt32 CabIndex;
      UInt32 OurIndex;
    };

    int CompareMsiKeys(
      const unsigned *Left,
      const unsigned *Right,
      void *Parameter)
    {
      const CObjectVector<CMsiKey> &Keys =
        *static_cast<const CObjectVector<CMsiKey> *>(Parameter);
      return MyStringCompare(Keys[*Left].Key, Keys[*Right].Key);
    }

    int CompareMsiExtractItems(
      const CMsiExtractItem *Left,
      const CMsiExtractItem *Right,
      void *)
    {
      if (Left->CabIndex < Right->CabIndex)
      {
        return -1;
      }
      return (Left->CabIndex > Right->CabIndex) ? 1 : 0;
    }

    // Keeps the long name of the "short|long" file name format and drops
    // the source part of the "target:source" directory name format.
    UString GetMsiLongName(
      const UString &Name)
    {
      UString Result = Name;
      int Position = Result.Find(L':');
      if (Position >= 0)
      {
        Result.DeleteFrom(static_cast<unsigned>(Position));
      }
      Position = Result.Find(L'|');
      if (Position >= 0)
      {
        Result.DeleteFrontal(static_cast<unsigned>(Position) + 1);
      }
      return Result;
    }

    HRESULT ReadMsiStream(
      IMsiStreamSource &Source,
      const char *Name,
      CByteBuffer &Buffer)
    {
      const int Reference = Source.FindRootStream(UString(Name));
      if (Reference < 0)
      {
        return S_FALSE;
      }

      const UInt64 Size = Source.GetStreamSize(
        static_cast<UInt32>(Reference));
      if (Size > g_MaximumTableStreamSize)
      {
        return S_FALSE;
      }

      CMyComPtr<ISequentialInStream> Stream;
      RINOK(Source.OpenStream(static_cast<UInt32>(Reference), &Stream))
      if (!Stream)
      {
        return S_FALSE;
      }

      Buffer.Alloc(static_cast<size_t>(Size));
      return ReadStream_FALSE(
        Stream,
        Buffer,
        static_cast<size_t>(Size));
    }

    HRESULT OpenCabinet(
      IMsiStreamSource &Source,
      UInt32 Reference,
      CMyComPtr<IInArchive> &Cabinet)
    {
      CMyComPtr<ISequentialInStream> SequentialStream;
      RINOK(Source.OpenStream(Reference, &SequentialStream))
      if (!SequentialStream)
      {
        return S_FALSE;
      }

      CMyComPtr<IInStream> Stream;
      SequentialStream.QueryInterface(IID_IInStream, &Stream);
      if (!Stream)
      {
        return S_FALSE;
      }

      Cabinet = new NCab::CHandler;
      return Cabinet->Open(Stream, NULL, NULL);
    }

    // Forwards the requested cabinet items to the real callback and
    // skips everything else.
    class CMsiCabCallback Z7_final :
      public IArchiveExtractCallback,
      public CMyUnknownImp
    {
      Z7_COM_UNKNOWN_IMP_1(IArchiveExtractCallback)
      Z7_IFACE_COM7_IMP(IProgress)
      Z7_IFACE_COM7_IMP(IArchiveExtractCallback)

      bool m_Skip = true;

    public:

      CMyComPtr<IArchiveExtractCallback> Callback;
      // Both vectors are sorted by the cabinet item index.
      CRecordVector<UInt32> CabIndices;
      CRecordVector<UInt32> OurIndices;
      UInt64 Base = 0;
    };

    Z7_COM7F_IMF(CMsiCabCallback::SetTotal(UInt64))
    {
      return S_OK;
    }

    Z7_COM7F_IMF(CMsiCabCallback::SetCompleted(const UInt64 *Value))
    {
      const UInt64 Completed = this->Base + (Value ? *Value : 0);
      return this->Callback->SetCompleted(&Completed);
    }

    Z7_COM7F_IMF(CMsiCabCallback::GetStream(
      UInt32 Index,
      ISequentialOutStream **OutStream,
      Int32 AskMode))
    {
      *OutStream = NULL;

      unsigned Left = 0;
      unsigned Right = this->CabIndices.Size();
      while (Left < Right)
      {
        const unsigned Middle = (Left + Right) / 2;
        if (this->CabIndices[Middle] < Index)
        {
          Left = Middle + 1;
        }
        else
        {
          Right = Middle;
        }
      }

      this->m_Skip = (Left >= this->CabIndices.Size() ||
        this->CabIndices[Left] != Index);
      if (this->m_Skip)
      {
        return S_OK;
      }
      return this->Callback->GetStream(
        this->OurIndices[Left],
        OutStream,
        AskMode);
    }

    Z7_COM7F_IMF(CMsiCabCallback::PrepareOperation(Int32 AskMode))
    {
      return this->m_Skip
        ? S_OK
        : this->Callback->PrepareOperation(AskMode);
    }

    Z7_COM7F_IMF(CMsiCabCallback::SetOperationResult(Int32 OperationResult))
    {
      return this->m_Skip
        ? S_OK
        : this->Callback->SetOperationResult(OperationResult);
    }
  }

  HRESULT LoadMsiFiles(
    IMsiStreamSource &Source,
    CObjectVector<CMsiFile> &Files)
  {
    CByteBuffer Pool;
    CByteBuffer Data;
    CByteBuffer Columns;
    CMsiTable FileTable;
    CMsiTable ComponentTable;
    CMsiTable DirectoryTable;
    CMsiTable MediaTable;
    RINOK(ReadMsiStream(Source, "!_StringPool", Pool))
    RINOK(ReadMsiStream(Source, "!_StringData", Data))
    RINOK(ReadMsiStream(Source, "!_Columns", Columns))
    RINOK(ReadMsiStream(Source, "!File", FileTable.Data))
    RINOK(ReadMsiStream(Source, "!Component", ComponentTable.Data))
    RINOK(ReadMsiStream(Source, "!Directory", DirectoryTable.Data))
    RINOK(ReadMsiStream(Source, "!Media", MediaTable.Data))

    CMsiStrings Strings;
    if (!Strings.Load(Pool, Data) ||
      !Strings.InitializeTable(Columns, "File", FileTable) ||
      FileTable.NumColumns < 3 ||
      !Strings.InitializeTable(Columns, "Component", ComponentTable) ||
      ComponentTable.NumColumns < 3 ||
      !Strings.InitializeTable(Columns, "Directory", DirectoryTable) ||
      DirectoryTable.NumColumns < 3 ||
      !Strings.InitializeTable(Columns, "Media", MediaTable) ||
      MediaTable.NumColumns < 4)
    {
      return S_FALSE;
    }

    const unsigned NumStrings = Strings.Strings.Size();
    CObjArray<UInt32> DirectoryRows(NumStrings);
    CObjArray<UInt32> ComponentRows(NumStrings);
    for (unsigned i = 0; i < NumStrings; ++i)
    {
      DirectoryRows[i] = g_InvalidId;
      ComponentRows[i] = g_InvalidId;
    }
    for (unsigned i = 0; i < DirectoryTable.NumRows; ++i)
    {
      const UInt32 Id = DirectoryTable.Get(i, g_DirectoryId);
      if (Id < NumStrings)
      {
        DirectoryRows[Id] = i;
      }
    }
    for (unsigned i = 0; i < ComponentTable.NumRows; ++i)
    {
      const UInt32 Id = ComponentTable.Get(i, g_ComponentId);
      if (Id < NumStrings)
      {
        ComponentRows[Id] = i;
      }
    }

    // Resolve the full path of every file in the "File" table.
    CObjectVector<CMsiKey> Keys;
    CRecordVector<unsigned> SortedKeys;
    for (unsigned i = 0; i < FileTable.NumRows; ++i)
    {
      const UInt32 Key = FileTable.Get(i, g_FileKey);
      const UInt32 Component = FileTable.Get(i, g_FileComponent);
      const UInt32 Name = FileTable.Get(i, g_FileName);
      if (Key >= NumStrings ||
        Component >= NumStrings ||
        Name >= NumStrings)
      {
        return S_FALSE;
      }

      CMsiKey &Item = Keys.AddNew();
      Item.Key = Strings.Strings[Key];
      Item.Path = GetMsiLongName(Strings.Strings[Name]);

      UInt32 Directory = (ComponentRows[Component] == g_InvalidId)
        ? 0
        : ComponentTable.Get(
          ComponentRows[Component],
          g_ComponentDirectory);
      for (unsigned Level = 0; Level < g_MaximumDirectoryDepth; ++Level)
      {
        if (Directory == 0 ||
          Directory >= NumStrings ||
          DirectoryRows[Directory] == g_InvalidId)
        {
          break;
        }

        const UInt32 Row = DirectoryRows[Directory];
        const UInt32 Parent = DirectoryTable.Get(
          Row,
          g_DirectoryParent);
        const UInt32 Default = DirectoryTable.Get(
          Row,
          g_DirectoryDefault);
        if (Parent == 0 || Parent == Directory || Default >= NumStrings)
        {
          break;
        }

        const UString Segment = GetMsiLongName(
          Strings.Strings[Default]);
        if (!Segment.IsEmpty() && !Segment.IsEqualTo("."))
        {
          UString Path = Segment;
          Path += WCHAR_PATH_SEPARATOR;
          Path += Item.Path;
          Item.Path = Path;
        }
        Directory = Parent;
      }
      SortedKeys.Add(i);
    }
    SortedKeys.Sort(CompareMsiKeys, static_cast<void *>(&Keys));

    // Match the items of the embedded cabinets with the file keys.
    for (unsigned i = 0; i < MediaTable.NumRows; ++i)
    {
      const UInt32 Id = MediaTable.Get(i, g_MediaCabinet);
      if (Id == 0 || Id >= NumStrings)
      {
        continue;
      }

      // The embedded cabinets start with the hash character.
      UString CabinetName = Strings.Strings[Id];
      if (CabinetName.IsEmpty() || CabinetName[0] != L'#')
      {
        continue;
      }
      CabinetName.DeleteFrontal(1);

      const int Reference = Source.FindRootStream(CabinetName);
      if (Reference < 0)
      {
        continue;
      }

      CMyComPtr<IInArchive> Cabinet;
      if (OpenCabinet(
        Source,
        static_cast<UInt32>(Reference),
        Cabinet) != S_OK)
      {
        continue;
      }

      UInt32 NumItems = 0;
      RINOK(Cabinet->GetNumberOfItems(&NumItems))
      for (UInt32 Index = 0; Index < NumItems; ++Index)
      {
        NWindows::NCOM::CPropVariant Path;
        NWindows::NCOM::CPropVariant Size;
        NWindows::NCOM::CPropVariant MTime;
        RINOK(Cabinet->GetProperty(Index, kpidPath, &Path))
        RINOK(Cabinet->GetProperty(Index, kpidSize, &Size))
        RINOK(Cabinet->GetProperty(Index, kpidMTime, &MTime))
        if (Path.vt != VT_BSTR)
        {
          continue;
        }

        unsigned Left = 0;
        unsigned Right = SortedKeys.Size();
        while (Left < Right)
        {
          const unsigned Middle = (Left + Right) / 2;
          const CMsiKey &Candidate = Keys[SortedKeys[Middle]];
          const int Result = MyStringCompare(
            Candidate.Key,
            Path.bstrVal);
          if (Result == 0)
          {
            CMsiFile &File = Files.AddNew();
            File.Path = Candidate.Path;
            File.Size = (Size.vt == VT_UI8)
              ? Size.uhVal.QuadPart
              : ((Size.vt == VT_UI4) ? Size.ulVal : 0);
            File.MTime.dwLowDateTime = 0;
            File.MTime.dwHighDateTime = 0;
            if (MTime.vt == VT_FILETIME)
            {
              File.MTime = MTime.filetime;
            }
            File.CabReference = static_cast<UInt32>(Reference);
            File.CabIndex = Index;
            break;
          }
          if (Result < 0)
          {
            Left = Middle + 1;
          }
          else
          {
            Right = Middle;
          }
        }
      }
    }
    return S_OK;
  }

  HRESULT ExtractMsiFiles(
    IMsiStreamSource &Source,
    const CObjectVector<CMsiFile> &Files,
    const UInt32 *Indices,
    UInt32 NumItems,
    Int32 TestMode,
    IArchiveExtractCallback *ExtractCallback)
  {
    const bool AllFilesMode = (NumItems == static_cast<UInt32>(-1));
    if (AllFilesMode)
    {
      NumItems = Files.Size();
    }

    UInt64 Total = 0;
    for (UInt32 i = 0; i < NumItems; ++i)
    {
      Total += Files[AllFilesMode ? i : Indices[i]].Size;
    }
    RINOK(ExtractCallback->SetTotal(Total))

    UInt64 Done = 0;
    for (UInt32 i = 0; i < NumItems;)
    {
      // Handle the consecutive items of the same cabinet together.
      const UInt32 CabReference =
        Files[AllFilesMode ? i : Indices[i]].CabReference;
      CRecordVector<CMsiExtractItem> Items;
      UInt64 Base = Done;
      for (; i < NumItems; ++i)
      {
        const UInt32 Index = AllFilesMode ? i : Indices[i];
        const CMsiFile &File = Files[Index];
        if (File.CabReference != CabReference)
        {
          break;
        }
        CMsiExtractItem Item;
        Item.CabIndex = File.CabIndex;
        Item.OurIndex = Index;
        Items.Add(Item);
        Done += File.Size;
      }

      // The cabinet handler requires the sorted item indices, but the
      // caller does not guarantee that.
      Items.Sort(CompareMsiExtractItems, NULL);

      CMsiCabCallback *CallbackSpec = new CMsiCabCallback;
      CMyComPtr<IArchiveExtractCallback> Callback = CallbackSpec;
      CallbackSpec->Callback = ExtractCallback;
      CallbackSpec->Base = Base;
      for (unsigned j = 0; j < Items.Size(); ++j)
      {
        CallbackSpec->CabIndices.Add(Items[j].CabIndex);
        CallbackSpec->OurIndices.Add(Items[j].OurIndex);
      }

      CMyComPtr<IInArchive> Cabinet;
      if (OpenCabinet(Source, CabReference, Cabinet) != S_OK)
      {
        return E_FAIL;
      }
      RINOK(Cabinet->Extract(
        &CallbackSpec->CabIndices[0],
        CallbackSpec->CabIndices.Size(),
        TestMode,
        Callback))
    }
    return S_OK;
  }
}
