#include "platform/file_dialog.h"

#include <windows.h>

#include <shobjidl.h>

#include "platform/log.h"

namespace xs {
namespace {

std::optional<std::wstring> PickFile(HWND owner, const COMDLG_FILTERSPEC* specs, UINT specCount) {
    IFileOpenDialog* dialog = nullptr;
    HRESULT hr = CoCreateInstance(__uuidof(FileOpenDialog), nullptr, CLSCTX_INPROC_SERVER, __uuidof(IFileOpenDialog),
                                  reinterpret_cast<void**>(&dialog));
    if (FAILED(hr) || !dialog) {
        log::Line(L"FileDialog: create failed: 0x%08X", static_cast<unsigned>(hr));
        return std::nullopt;
    }

    DWORD options = 0;
    if (SUCCEEDED(dialog->GetOptions(&options))) {
        dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST);
    }
    if (specs && specCount > 0) dialog->SetFileTypes(specCount, specs);

    std::optional<std::wstring> result;
    hr = dialog->Show(owner);
    if (SUCCEEDED(hr)) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dialog->GetResult(&item)) && item) {
            PWSTR raw = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &raw)) && raw) {
                result = std::wstring(raw);
                CoTaskMemFree(raw);
            }
            item->Release();
        }
    } else if (hr != HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
        log::Line(L"FileDialog: show failed: 0x%08X", static_cast<unsigned>(hr));
    }
    dialog->Release();
    return result;
}

}  // namespace

std::optional<std::wstring> PickImageFile(HWND owner) {
    static const COMDLG_FILTERSPEC kSpecs[] = {
        {L"图片 (*.jpg;*.jpeg;*.png;*.bmp;*.gif;*.tif;*.tiff)", L"*.jpg;*.jpeg;*.png;*.bmp;*.gif;*.tif;*.tiff"},
        {L"所有文件 (*.*)", L"*.*"},
    };
    return PickFile(owner, kSpecs, ARRAYSIZE(kSpecs));
}

std::optional<std::wstring> PickAppFile(HWND owner) {
    static const COMDLG_FILTERSPEC kSpecs[] = {
        {L"应用或快捷方式 (*.exe;*.lnk;*.bat;*.cmd)", L"*.exe;*.lnk;*.bat;*.cmd"},
        {L"所有文件 (*.*)", L"*.*"},
    };
    return PickFile(owner, kSpecs, ARRAYSIZE(kSpecs));
}

}  // namespace xs
