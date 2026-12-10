#include "pch.h"
#include "MainWindowStatusBarPage.h"
#if __has_include("MainWindowStatusBarPage.g.cpp")
#include "MainWindowStatusBarPage.g.cpp"
#endif

#include "NanaZip.Modern.h"

#include <winrt/Windows.UI.Xaml.Hosting.h>

namespace winrt
{
    using Windows::UI::Xaml::Hosting::DesktopWindowXamlSource;
}

namespace winrt::NanaZip::Modern::implementation
{
    MainWindowStatusBarPage::MainWindowStatusBarPage(
        _In_ HWND WindowHandle) :
        m_WindowHandle(WindowHandle)
    {
    }

    void MainWindowStatusBarPage::InitializeComponent()
    {
        MainWindowStatusBarPageT::InitializeComponent();
    }

    void MainWindowStatusBarPage::UpdateStatus(
        _In_opt_ LPCWSTR StatusText1,
        _In_opt_ LPCWSTR StatusText2,
        _In_opt_ LPCWSTR StatusText3,
        _In_opt_ LPCWSTR StatusText4)
    {
        this->StatusText1TextBlock().Text(StatusText1 ? StatusText1 : L"");
        this->StatusText2TextBlock().Text(StatusText2 ? StatusText2 : L"");
        this->StatusText3TextBlock().Text(StatusText3 ? StatusText3 : L"");
        this->StatusText4TextBlock().Text(StatusText4 ? StatusText4 : L"");
    }
}

EXTERN_C LPVOID WINAPI K7ModernCreateMainWindowStatusBarPage(
    _In_ HWND ParentWindowHandle)
{
    using Interface =
        winrt::NanaZip::Modern::MainWindowStatusBarPage;
    using Implementation =
        winrt::NanaZip::Modern::implementation::MainWindowStatusBarPage;

    Interface Window = winrt::make<Implementation>(ParentWindowHandle);
    return winrt::detach_abi(Window);
}

EXTERN_C VOID WINAPI K7ModernUpdateMainWindowStatusBarStatus(
    _In_ HWND WindowHandle,
    _In_opt_ LPCWSTR StatusText1,
    _In_opt_ LPCWSTR StatusText2,
    _In_opt_ LPCWSTR StatusText3,
    _In_opt_ LPCWSTR StatusText4)
{
    if (!WindowHandle)
    {
        return;
    }

    winrt::DesktopWindowXamlSource XamlSource = nullptr;
    winrt::copy_from_abi(
        XamlSource,
        ::GetPropW(WindowHandle, L"XamlWindowSource"));
    if (!XamlSource || !XamlSource.Content())
    {
        return;
    }

    using Interface =
        winrt::NanaZip::Modern::MainWindowStatusBarPage;
    using Implementation =
        winrt::NanaZip::Modern::implementation::MainWindowStatusBarPage;
    Interface InstanceObject = XamlSource.Content().try_as<Interface>();
    if (!InstanceObject)
    {
        return;
    }
    winrt::get_self<Implementation>(InstanceObject)->UpdateStatus(
        StatusText1,
        StatusText2,
        StatusText3,
        StatusText4);
}
