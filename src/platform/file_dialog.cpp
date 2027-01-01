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

std::vector<std::wstring> PickImageFiles(HWND owner) {
    static const COMDLG_FILTERSPEC kSpecs[] = {
        {L"图片 (*.jpg;*.jpeg;*.png;*.bmp;*.gif;*.tif;*.tiff)", L"*.jpg;*.jpeg;*.png;*.bmp;*.gif;*.tif;*.tiff"},
        {L"所有文件 (*.*)", L"*.*"},
    };
    std::vector<std::wstring> result;
    IFileOpenDialog* dialog = nullptr;
    HRESULT hr = CoCreateInstance(__uuidof(FileOpenDialog), nullptr, CLSCTX_INPROC_SERVER, __uuidof(IFileOpenDialog),
                                  reinterpret_cast<void**>(&dialog));
    if (FAILED(hr) || !dialog) {
        log::Line(L"FileDialog: create failed: 0x%08X", static_cast<unsigned>(hr));
        return result;
    }
    DWORD options = 0;
    if (SUCCEEDED(dialog->GetOptions(&options))) {
        dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST | FOS_ALLOWMULTISELECT);
    }
    dialog->SetFileTypes(ARRAYSIZE(kSpecs), kSpecs);
    hr = dialog->Show(owner);
    if (SUCCEEDED(hr)) {
        IShellItemArray* items = nullptr;
        if (SUCCEEDED(dialog->GetResults(&items)) && items) {
            DWORD count = 0;
            if (SUCCEEDED(items->GetCount(&count))) {
                for (DWORD i = 0; i < count; ++i) {
                    IShellItem* item = nullptr;
                    if (FAILED(items->GetItemAt(i, &item)) || !item) continue;
                    PWSTR raw = nullptr;
                    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &raw)) && raw) {
                        result.emplace_back(raw);
                        CoTaskMemFree(raw);
                    }
                    item->Release();
                }
            }
            items->Release();
        }
    } else if (hr != HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
        log::Line(L"FileDialog: show failed: 0x%08X", static_cast<unsigned>(hr));
    }
    dialog->Release();
    return result;
}

std::optional<std::wstring> PickAppFile(HWND owner) {
    static const COMDLG_FILTERSPEC kSpecs[] = {
        {L"应用或快捷方式 (*.exe;*.lnk;*.bat;*.cmd)", L"*.exe;*.lnk;*.bat;*.cmd"},
        {L"所有文件 (*.*)", L"*.*"},
    };
    return PickFile(owner, kSpecs, ARRAYSIZE(kSpecs));
}

}  // namespace xs
