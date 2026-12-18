/*
 * PROJECT:    NanaZip
 * FILE:       NanaZip.Codecs.Utilities.cpp
 * PURPOSE:    Format Win16 version resources for NE and LE images
 *
 * LICENSE:    The MIT License
 *
 * MAINTAINER: MouriNaruto (Kenji.Mouri@outlook.com)
 */

#include "NanaZip.Codecs.h"

#include <Mile.Mobility.Utilities.FixedInteger.h>

#include <cstdint>
#include <cstring>
#include <vector>
#include <winver.h>

namespace
{
    struct VersionBlock
    {
        std::string Key;
        const std::uint8_t* Value = nullptr;
        std::size_t ValueSize = 0;
        std::size_t Children = 0;
        std::size_t End = 0;
    };

    // Unlike Win32, Win16 has no type word. All lengths are in bytes,
    // including those of the ANSI strings. Alignment is local to the block.
    bool ReadBlock(
        std::vector<std::uint8_t> const& Resource,
        std::size_t& Position,
        _In_ std::size_t Limit,
        VersionBlock& Block)
    {
        if (Limit > Resource.size() ||
            Position > Limit ||
            Limit - Position < 5)
        {
            return false;
        }
        const std::uint8_t* Data = Resource.data() + Position;
        std::size_t Size = ::MoMileFixedIntegerReadLittleEndian16(Data);
        std::size_t Length = ::MoMileFixedIntegerReadLittleEndian16(Data + 2);
        if (Size < 5 || Size > Limit - Position)
        {
            return false;
        }
        const char* Key = reinterpret_cast<const char*>(Data + 4);
        const char* End = static_cast<const char*>(
            std::memchr(Key, 0, Size - 4));
        if (!End || End == Key)
        {
            return false;
        }
        Block.Key.assign(Key, End);
        std::size_t Start = (Block.Key.size() + 8) & ~std::size_t(3);
        if (Start > Size || Length > Size - Start)
        {
            return false;
        }
        Block.Value = Data + Start;
        Block.ValueSize = Length;
        Start = (Start + Length + 3) & ~std::size_t(3);
        Block.Children = Position + MO_MIN(Start, Size);
        Block.End = Position + Size;
        Position = MO_MIN((Block.End + 3) & ~std::size_t(3), Limit);
        return true;
    }

    const LPCWSTR g_FileFlags[] =
    {
        L"VS_FF_DEBUG",
        L"VS_FF_PRERELEASE",
        L"VS_FF_PATCHED",
        L"VS_FF_PRIVATEBUILD",
        L"VS_FF_INFOINFERRED",
        L"VS_FF_SPECIALBUILD",
    };

    const LPCWSTR g_OperatingSystems[] =
    {
        L"VOS_UNKNOWN",
        L"VOS_DOS",
        L"VOS_OS216",
        L"VOS_OS232",
        L"VOS_NT",
        L"VOS_WINCE",
    };

    const LPCWSTR g_Environments[] =
    {
        L"VOS__BASE",
        L"VOS__WINDOWS16",
        L"VOS__PM16",
        L"VOS__PM32",
        L"VOS__WINDOWS32",
    };

    const LPCWSTR g_FileTypes[] =
    {
        L"VFT_UNKNOWN",
        L"VFT_APP",
        L"VFT_DLL",
        L"VFT_DRV",
        L"VFT_FONT",
        L"VFT_VXD",
        nullptr,
        L"VFT_STATIC_LIB",
    };

    const LPCWSTR g_DriverTypes[] =
    {
        nullptr,
        L"VFT2_DRV_PRINTER",
        L"VFT2_DRV_KEYBOARD",
        L"VFT2_DRV_LANGUAGE",
        L"VFT2_DRV_DISPLAY",
        L"VFT2_DRV_MOUSE",
        L"VFT2_DRV_NETWORK",
        L"VFT2_DRV_SYSTEM",
        L"VFT2_DRV_INSTALLABLE",
        L"VFT2_DRV_SOUND",
        L"VFT2_DRV_COMM",
        L"VFT2_DRV_INPUTMETHOD",
        L"VFT2_DRV_VERSIONED_PRINTER",
    };

    const LPCWSTR g_FontTypes[] =
    {
        nullptr,
        L"VFT2_FONT_RASTER",
        L"VFT2_FONT_VECTOR",
        L"VFT2_FONT_TRUETYPE",
    };

    std::wstring FormatSystem(_In_ std::uint32_t System)
    {
        switch (System)
        {
        case VOS_DOS_WINDOWS16:
            return L"VOS_DOS_WINDOWS16";
        case VOS_DOS_WINDOWS32:
            return L"VOS_DOS_WINDOWS32";
        case VOS_OS216_PM16:
            return L"VOS_OS216_PM16";
        case VOS_OS232_PM32:
            return L"VOS_OS232_PM32";
        case VOS_NT_WINDOWS32:
            return L"VOS_NT_WINDOWS32";
        }
        std::uint32_t High = System >> 16;
        std::uint32_t Low = System & UINT16_MAX;
        std::wstring Result = High < ARRAYSIZE(g_OperatingSystems)
            ? g_OperatingSystems[High]
            : Mile::FormatWideString(L"0x%X", High << 16);
        if (Low)
        {
            Result += L" | ";
            Result += Low < ARRAYSIZE(g_Environments)
                ? g_Environments[Low]
                : Mile::FormatWideString(L"0x%X", Low);
        }
        return Result;
    }

    std::wstring FormatFixedInfo(VS_FIXEDFILEINFO const& Info)
    {
        std::uint32_t FileMS = ::MoMileFixedIntegerReadLittleEndian32(
            &Info.dwFileVersionMS);
        std::uint32_t FileLS = ::MoMileFixedIntegerReadLittleEndian32(
            &Info.dwFileVersionLS);
        std::uint32_t ProductMS = ::MoMileFixedIntegerReadLittleEndian32(
            &Info.dwProductVersionMS);
        std::uint32_t ProductLS = ::MoMileFixedIntegerReadLittleEndian32(
            &Info.dwProductVersionLS);
        std::uint32_t Flags = ::MoMileFixedIntegerReadLittleEndian32(
            &Info.dwFileFlags);
        std::uint32_t Type = ::MoMileFixedIntegerReadLittleEndian32(
            &Info.dwFileType);
        std::uint32_t Subtype = ::MoMileFixedIntegerReadLittleEndian32(
            &Info.dwFileSubtype);
        std::wstring Text = Mile::FormatWideString(
            L"FILEVERSION    %u,%u,%u,%u\r\n"
            L"PRODUCTVERSION %u,%u,%u,%u\r\n"
            L"FILEFLAGSMASK  0x%X\r\n"
            L"FILEFLAGS      ",
            FileMS >> 16,
            FileMS & UINT16_MAX,
            FileLS >> 16,
            FileLS & UINT16_MAX,
            ProductMS >> 16,
            ProductMS & UINT16_MAX,
            ProductLS >> 16,
            ProductLS & UINT16_MAX,
            ::MoMileFixedIntegerReadLittleEndian32(&Info.dwFileFlagsMask));
        if (!Flags)
        {
            Text += L"0x0";
        }
        for (std::uint32_t I = 0; I < ARRAYSIZE(g_FileFlags); ++I)
        {
            std::uint32_t Bit = 1U << I;
            if (Flags & Bit)
            {
                Text += g_FileFlags[I];
                Flags &= ~Bit;
                if (Flags)
                {
                    Text += L" | ";
                }
            }
        }
        if (Flags)
        {
            Text += Mile::FormatWideString(L"0x%X", Flags);
        }
        Text += L"\r\nFILEOS         ";
        Text += ::FormatSystem(
            ::MoMileFixedIntegerReadLittleEndian32(&Info.dwFileOS));
        Text += L"\r\nFILETYPE       ";
        Text += Type < ARRAYSIZE(g_FileTypes) && g_FileTypes[Type]
            ? g_FileTypes[Type] : Mile::FormatWideString(L"0x%X", Type);
        Text += L"\r\nFILESUBTYPE    ";
        if (VFT_DRV == Type && Subtype && Subtype < ARRAYSIZE(g_DriverTypes))
        {
            Text += g_DriverTypes[Subtype];
        }
        else if (VFT_FONT == Type &&
            Subtype &&
            Subtype < ARRAYSIZE(g_FontTypes))
        {
            Text += g_FontTypes[Subtype];
        }
        else
        {
            Text += Mile::FormatWideString(L"0x%X", Subtype);
        }
        Text += L"\r\n{\r\n";
        return Text;
    }

    bool AppendStrings(
        std::vector<std::uint8_t> const& Resource,
        VersionBlock const& Table,
        std::wstring& Text)
    {
        if (8 != Table.Key.size() || Table.ValueSize)
        {
            return false;
        }
        // The last four hexadecimal digits specify this table's code page.
        std::uint32_t Identifier = 0;
        for (char Digit : Table.Key)
        {
            Identifier <<= 4;
            if (Digit >= '0' && Digit <= '9')
            {
                Identifier |= Digit - '0';
            }
            else if (Digit >= 'a' && Digit <= 'f')
            {
                Identifier |= Digit - 'a' + 10;
            }
            else if (Digit >= 'A' && Digit <= 'F')
            {
                Identifier |= Digit - 'A' + 10;
            }
            else
            {
                return false;
            }
        }
        std::uint32_t CodePage = Identifier & UINT16_MAX;
        if (!::IsValidCodePage(CodePage))
        {
            return false;
        }
        Text += L"    BLOCK \"";
        Text += Mile::ToWideString(CP_UTF8, Table.Key);
        Text += L"\"\r\n    {\r\n";
        std::size_t Position = Table.Children;
        while (Position < Table.End)
        {
            VersionBlock Entry = {};
            if (!::ReadBlock(Resource, Position, Table.End, Entry) ||
                Entry.Children != Entry.End)
            {
                return false;
            }
            std::wstring Key = Mile::ToWideString(CodePage, Entry.Key);
            if (Key.empty())
            {
                return false;
            }
            Text += L"      VALUE \"";
            Text += Key;
            Text += L'"';
            if (Entry.ValueSize)
            {
                // Some compilers include more than one trailing NUL, while
                // others do not include a terminator in the value length.
                std::size_t Length = Entry.ValueSize;
                while (Length && !Entry.Value[Length - 1])
                {
                    --Length;
                }
                if (std::memchr(Entry.Value, 0, Length))
                {
                    return false;
                }
                std::string Value(
                    reinterpret_cast<const char*>(Entry.Value),
                    Length);
                Text += L',';
                Text.append(18 - MO_MIN(17U, Key.size()), L' ');
                Text += L'"';
                Text += Mile::ToWideString(CodePage, Value);
                Text += L'"';
            }
            Text += L"\r\n";
        }
        Text += L"    }\r\n";
        return true;
    }
}

std::wstring NanaZip::Codecs::Utilities::FormatWin16Version(
    std::vector<std::uint8_t> const& Resource)
{
    std::size_t Position = 0;
    VersionBlock Root = {};
    if (!::ReadBlock(Resource, Position, Resource.size(), Root) ||
        "VS_VERSION_INFO" != Root.Key ||
        sizeof(VS_FIXEDFILEINFO) != Root.ValueSize)
    {
        return {};
    }
    VS_FIXEDFILEINFO Info = {};
    std::memcpy(&Info, Root.Value, sizeof(Info));
    if (VS_FFI_SIGNATURE != ::MoMileFixedIntegerReadLittleEndian32(
        &Info.dwSignature))
    {
        return {};
    }
    std::wstring Text = ::FormatFixedInfo(Info);
    Position = Root.Children;
    while (Position < Root.End)
    {
        VersionBlock Group = {};
        if (!::ReadBlock(Resource, Position, Root.End, Group) ||
            Group.ValueSize)
        {
            return {};
        }
        bool Strings = "StringFileInfo" == Group.Key;
        if (!Strings && "VarFileInfo" != Group.Key)
        {
            return {};
        }
        Text += Strings ? L"  BLOCK \"StringFileInfo\"\r\n" :
            L"  BLOCK \"VarFileInfo\"\r\n";
        Text += L"  {\r\n";
        std::size_t Offset = Group.Children;
        while (Offset < Group.End)
        {
            VersionBlock Table = {};
            if (!::ReadBlock(Resource, Offset, Group.End, Table))
            {
                return {};
            }
            if (Strings)
            {
                if (!::AppendStrings(Resource, Table, Text))
                {
                    return {};
                }
                continue;
            }
            if ("Translation" != Table.Key ||
                Table.ValueSize % 4 ||
                Table.Children != Table.End)
            {
                return {};
            }
            Text += L"    VALUE \"Translation\"";
            for (std::size_t I = 0; I < Table.ValueSize; I += 4)
            {
                std::uint32_t Pair = ::MoMileFixedIntegerReadLittleEndian32(
                    Table.Value + I);
                Text += Mile::FormatWideString(
                    L", 0x%X, %u",
                    Pair & UINT16_MAX,
                    Pair >> 16);
            }
            Text += L"\r\n";
        }
        Text += L"  }\r\n";
    }
    Text += L"}\r\n";
    return Text;
}
