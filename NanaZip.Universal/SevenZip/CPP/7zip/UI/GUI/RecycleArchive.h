/*
 * PROJECT:    NanaZip
 * FILE:       RecycleArchive.h
 * PURPOSE:    Recycle an archive after a complete Extract on open operation
 *
 * LICENSE:    The MIT License
 */

#pragma once

#include <Windows.h>

struct IShellItem;

namespace NanaZip
{
    class RecycleArchive final
    {
    private:
        HANDLE m_File = INVALID_HANDLE_VALUE;
        IShellItem* m_Item = nullptr;

        void Close();

    public:
        RecycleArchive() = default;
        RecycleArchive(RecycleArchive const&) = delete;
        RecycleArchive& operator=(RecycleArchive const&) = delete;
        ~RecycleArchive();

        void Prepare(
            _In_ LPCWSTR Path);

        bool Commit();
    };
}
