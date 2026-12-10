#pragma once

#include "MainWindowStatusBarPage.g.h"

#include <Windows.h>

namespace winrt::NanaZip::Modern::implementation
{
    struct MainWindowStatusBarPage :
        MainWindowStatusBarPageT<MainWindowStatusBarPage>
    {
    public:

        MainWindowStatusBarPage(
            _In_ HWND WindowHandle = nullptr);

        void InitializeComponent();

        void UpdateStatus(
            _In_opt_ LPCWSTR StatusText1,
            _In_opt_ LPCWSTR StatusText2,
            _In_opt_ LPCWSTR StatusText3,
            _In_opt_ LPCWSTR StatusText4);

    private:

        HWND m_WindowHandle;
    };
}

namespace winrt::NanaZip::Modern::factory_implementation
{
    struct MainWindowStatusBarPage : MainWindowStatusBarPageT<
        MainWindowStatusBarPage,
        implementation::MainWindowStatusBarPage>
    {
    };
}
