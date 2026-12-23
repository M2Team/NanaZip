/*
 * PROJECT:    NanaZip
 * FILE:       RecycleArchive.cpp
 * PURPOSE:    Recycle an archive after a complete Extract on open operation
 *
 * LICENSE:    The MIT License
 */

#include "RecycleArchive.h"

#include <ShlObj.h>
#include <Shlwapi.h>
#include <wrl/client.h>

namespace NanaZip
{
    void RecycleArchive::Close()
    {
        if (this->m_File != INVALID_HANDLE_VALUE)
        {
            ::CloseHandle(this->m_File);
            this->m_File = INVALID_HANDLE_VALUE;
        }
    }

    RecycleArchive::~RecycleArchive()
    {
        this->Close();
        if (this->m_Item)
        {
            this->m_Item->Release();
        }
    }

    void RecycleArchive::Prepare(
        _In_ LPCWSTR Path)
    {
        if (!Path || ::PathGetDriveNumberW(Path) == -1 ||
            ::PathIsNetworkPathW(Path))
        {
            return;
        }

        WCHAR Root[] = L"C:\\";
        Root[0] = Path[0];
        if (::GetDriveTypeW(Root) != DRIVE_FIXED)
        {
            return;
        }

        SHQUERYRBINFO Info = {};
        Info.cbSize = sizeof(Info);
        if (FAILED(::SHQueryRecycleBinW(Root, &Info)))
        {
            return;
        }

        // Keep the source from being replaced while the extractor reads it.
        this->m_File = ::CreateFileW(
            Path,
            GENERIC_READ,
            FILE_SHARE_READ,
            nullptr,
            OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT,
            nullptr);

        BY_HANDLE_FILE_INFORMATION FileInfo = {};
        if (this->m_File == INVALID_HANDLE_VALUE ||
            !::GetFileInformationByHandle(this->m_File, &FileInfo) ||
            (FileInfo.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY |
                FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_READONLY)) ||
            FAILED(::SHCreateItemFromParsingName(
                Path,
                nullptr,
                IID_PPV_ARGS(&this->m_Item))))
        {
            this->Close();
        }
    }

    bool RecycleArchive::Commit()
    {
        if (this->m_File == INVALID_HANDLE_VALUE)
        {
            return true;
        }

        Microsoft::WRL::ComPtr<IFileOperation> Operation;
        if (FAILED(::CoCreateInstance(
            CLSID_FileOperation,
            nullptr,
            CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(&Operation))))
        {
            return false;
        }

        if (FAILED(Operation->SetOperationFlags(
            FOFX_RECYCLEONDELETE | FOF_ALLOWUNDO | FOF_WANTNUKEWARNING |
            FOF_NO_CONNECTED_ELEMENTS | FOF_SILENT | FOF_NOERRORUI |
            FOFX_EARLYFAILURE)) ||
            FAILED(Operation->DeleteItem(this->m_Item, nullptr)))
        {
            return false;
        }

        this->Close();
        BOOL Aborted = TRUE;
        return SUCCEEDED(Operation->PerformOperations()) &&
            SUCCEEDED(Operation->GetAnyOperationsAborted(&Aborted)) &&
            !Aborted;
    }
}
