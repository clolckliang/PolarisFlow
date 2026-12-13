#pragma once
#include <windows.h>

#include <objbase.h>
#include <strsafe.h>
namespace pfreg {
// Refuse to overwrite or uninstall another copy. S_FALSE indicates a free class ID.
inline HRESULT checkOwner(HMODULE module, REFCLSID cls) {
    wchar_t key[80] = L"CLSID\\";
    if (!StringFromGUID2(cls, key + 6, 40))
        return E_FAIL;
    HKEY h = nullptr;
    LONG code = RegOpenKeyExW(HKEY_CLASSES_ROOT, key, 0, KEY_READ, &h);
    if (code == ERROR_FILE_NOT_FOUND)
        return S_FALSE;
    if (code != ERROR_SUCCESS)
        return HRESULT_FROM_WIN32(code);
    wchar_t existing[MAX_PATH]{}, current[MAX_PATH]{};
    DWORD bytes = sizeof(existing);
    code = RegGetValueW(h, L"InprocServer32", nullptr, RRF_RT_REG_SZ, nullptr, existing, &bytes);
    RegCloseKey(h);
    DWORD count = GetModuleFileNameW(module, current, MAX_PATH);
    if (code != ERROR_SUCCESS || !count || count >= MAX_PATH ||
        CompareStringOrdinal(existing, -1, current, -1, TRUE) != CSTR_EQUAL)
        return HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);
    return S_OK;
}
inline HRESULT registerClass(HMODULE module, REFCLSID cls, bool install) {
    wchar_t key[80] = L"CLSID\\";
    if (!StringFromGUID2(cls, key + 6, 40))
        return E_FAIL;
    if (!install) {
        LONG code = RegDeleteTreeW(HKEY_CLASSES_ROOT, key);
        return code == ERROR_FILE_NOT_FOUND ? S_OK : HRESULT_FROM_WIN32(code);
    }
    wchar_t path[MAX_PATH];
    DWORD count = GetModuleFileNameW(module, path, MAX_PATH);
    if (!count || count >= MAX_PATH)
        return HRESULT_FROM_WIN32(ERROR_BAD_PATHNAME);
    auto pathValue = reinterpret_cast<const BYTE *>(path);
    StringCchCatW(key, 80, L"\\InprocServer32");
    HKEY h = nullptr;
    LONG code =
        RegCreateKeyExW(HKEY_CLASSES_ROOT, key, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &h, nullptr);
    if (code != ERROR_SUCCESS)
        return HRESULT_FROM_WIN32(code);
    code = RegSetValueExW(h, nullptr, 0, REG_SZ, pathValue, (count + 1) * sizeof(wchar_t));
    if (code == ERROR_SUCCESS)
        code = RegSetValueExW(h, L"ThreadingModel", 0, REG_SZ,
                              reinterpret_cast<const BYTE *>(L"Both"), sizeof(L"Both"));
    RegCloseKey(h);
    return HRESULT_FROM_WIN32(code);
}
} // namespace pfreg
