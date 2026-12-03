// One-click installer for Injustice2Vroid.
//  * Finds Injustice 2 through Steam (registry, libraryfolders.vdf, app manifest).
//  * Copies the mod (embedded in this .exe) next to Injustice2.exe as dinput8.dll,
//    backing up any existing dinput8.dll that isn't ours.
//  * Lets the player pick their VRoid avatar (.vrm) and makes it the default.
//  * Running it again offers update / uninstall.
#include <windows.h>
#include <aclapi.h>
#include <commdlg.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "../src/core/Json.h"
#include "../src/core/SteamLocator.h"
#include "DefaultConfig.h"

using namespace i2v;

namespace {

const wchar_t* kTitle = L"Injustice2Vroid Setup";

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), &w[0], n);
    return w;
}

std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), &s[0], n, nullptr, nullptr);
    return s;
}

bool exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }
bool isDir(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

std::string readText(const std::wstring& p) {
    std::ifstream f(p.c_str(), std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

bool writeBytes(const std::wstring& p, const void* data, size_t n) {
    std::ofstream f(p.c_str(), std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(static_cast<const char*>(data), std::streamsize(n));
    return bool(f);
}

std::wstring regString(HKEY root, const wchar_t* key, const wchar_t* value, REGSAM view) {
    HKEY h;
    if (RegOpenKeyExW(root, key, 0, KEY_READ | view, &h) != ERROR_SUCCESS) return {};
    wchar_t buf[1024];
    DWORD size = sizeof buf, type = 0;
    std::wstring out;
    if (RegQueryValueExW(h, value, nullptr, &type, reinterpret_cast<BYTE*>(buf), &size) == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ))
        out.assign(buf, wcsnlen(buf, size / sizeof(wchar_t)));
    RegCloseKey(h);
    for (auto& c : out) if (c == L'/') c = L'\\';
    return out;
}

// Directory that contains Injustice2.exe, searched below `root` (depth-limited).
std::wstring findExeDir(const std::wstring& root, int depth = 3) {
    if (root.empty() || !isDir(root)) return {};
    if (exists(root + L"\\Injustice2.exe")) return root;
    if (exists(root + L"\\Binaries\\Retail\\Injustice2.exe")) return root + L"\\Binaries\\Retail";
    if (depth <= 0) return {};
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((root + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return {};
    std::wstring found;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == L'.') continue;
        found = findExeDir(root + L"\\" + fd.cFileName, depth - 1);
    } while (found.empty() && FindNextFileW(h, &fd));
    FindClose(h);
    return found;
}

std::wstring locateGame() {
    const wchar_t* uninstall = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Steam App 627270";
    for (REGSAM view : {KEY_WOW64_64KEY, KEY_WOW64_32KEY}) {
        std::wstring d = findExeDir(regString(HKEY_LOCAL_MACHINE, uninstall, L"InstallLocation", view));
        if (!d.empty()) return d;
    }
    std::vector<std::wstring> steamRoots = {
        regString(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", 0),
        regString(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Valve\\Steam", L"InstallPath", KEY_WOW64_32KEY),
        regString(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Valve\\Steam", L"InstallPath", KEY_WOW64_64KEY),
        L"C:\\Program Files (x86)\\Steam",
    };
    for (auto& root : steamRoots) {
        if (root.empty()) continue;
        std::vector<std::wstring> libs = {root};
        for (const wchar_t* vdf : {L"\\steamapps\\libraryfolders.vdf", L"\\config\\libraryfolders.vdf"})
            for (auto& l : parseLibraryFolders(readText(root + vdf))) {
                std::wstring w = widen(l);
                for (auto& c : w) if (c == L'/') c = L'\\';
                libs.push_back(w);
            }
        for (auto& lib : libs) {
            std::wstring acf = lib + L"\\steamapps\\appmanifest_627270.acf";
            std::string dir = exists(acf) ? parseAcfInstallDir(readText(acf)) : "";
            for (const std::wstring& name : {widen(dir), std::wstring(L"Injustice2"), std::wstring(L"Injustice 2")}) {
                if (name.empty()) continue;
                std::wstring d = findExeDir(lib + L"\\steamapps\\common\\" + name);
                if (!d.empty()) return d;
            }
        }
    }
    return {};
}

std::wstring pickFolder() {
    std::wstring out;
    IFileOpenDialog* dlg = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_IFileOpenDialog, reinterpret_cast<void**>(&dlg)))) {
        DWORD opts = 0;
        dlg->GetOptions(&opts);
        dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
        dlg->SetTitle(L"Select your Injustice 2 folder");
        if (SUCCEEDED(dlg->Show(nullptr))) {
            IShellItem* item = nullptr;
            if (SUCCEEDED(dlg->GetResult(&item))) {
                PWSTR p = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p))) { out = p; CoTaskMemFree(p); }
                item->Release();
            }
        }
        dlg->Release();
    }
    return out;
}

std::wstring pickVrm() {
    wchar_t file[MAX_PATH * 2] = {};
    OPENFILENAMEW ofn{sizeof(ofn)};
    ofn.lpstrFilter = L"VRM avatar (*.vrm)\0*.vrm\0All files\0*.*\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH * 2;
    ofn.lpstrTitle = L"Choose your VRoid avatar (.vrm)";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    return GetOpenFileNameW(&ofn) ? std::wstring(file) : std::wstring();
}

bool payload(const void*& data, size_t& size) {
    HRSRC r = FindResourceW(nullptr, L"I2V_PAYLOAD", MAKEINTRESOURCEW(10) /*RT_RCDATA*/);
    if (!r) return false;
    HGLOBAL g = LoadResource(nullptr, r);
    if (!g) return false;
    data = LockResource(g);
    size = SizeofResource(nullptr, r);
    return data && size;
}

int message(const std::wstring& text, UINT flags = MB_OK | MB_ICONINFORMATION) { return MessageBoxW(nullptr, text.c_str(), kTitle, flags); }

bool uninstall(const std::wstring& exeDir) {
    std::wstring dll = exeDir + L"\\dinput8.dll", backup = exeDir + L"\\dinput8.dll.i2v-backup";
    if (exists(dll) && !DeleteFileW(dll.c_str())) {
        message(L"Could not remove dinput8.dll. Close Injustice 2 and try again.", MB_OK | MB_ICONERROR);
        return false;
    }
    if (exists(backup)) MoveFileW(backup.c_str(), dll.c_str());
    DeleteFileW((exeDir + L"\\Injustice2Vroid\\installed.json").c_str());
    message(L"Injustice2Vroid has been removed.\n\nYour avatars and settings were kept in:\n" + exeDir + L"\\Injustice2Vroid");
    return true;
}

}  // namespace

// Adds an inheritable "Modify" entry for the local Users group to a folder.
static bool grantUsersModify(const std::wstring& dir) {
    PSID users = nullptr;
    SID_IDENTIFIER_AUTHORITY nt = SECURITY_NT_AUTHORITY;
    if (!AllocateAndInitializeSid(&nt, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_USERS, 0, 0, 0, 0, 0, 0, &users)) return false;
    PACL oldDacl = nullptr, newDacl = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    bool ok = false;
    if (GetNamedSecurityInfoW(dir.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &oldDacl, nullptr, &sd) == ERROR_SUCCESS) {
        EXPLICIT_ACCESSW ea{};
        ea.grfAccessPermissions = FILE_GENERIC_READ | FILE_GENERIC_WRITE | FILE_GENERIC_EXECUTE | DELETE;
        ea.grfAccessMode = GRANT_ACCESS;
        ea.grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
        ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        ea.Trustee.TrusteeType = TRUSTEE_IS_GROUP;
        ea.Trustee.ptstrName = reinterpret_cast<LPWSTR>(users);
        if (SetEntriesInAclW(1, &ea, oldDacl, &newDacl) == ERROR_SUCCESS) {
            // Also propagates the inheritable entry to existing files and subfolders.
            ok = SetNamedSecurityInfoW(const_cast<LPWSTR>(dir.c_str()), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr,
                                       newDacl, nullptr) == ERROR_SUCCESS;
            LocalFree(newDacl);
        }
        LocalFree(sd);
    }
    FreeSid(users);
    return ok;
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR cmdLine, int) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    bool quietUninstall = cmdLine && wcsstr(cmdLine, L"/uninstall");

    std::wstring exeDir = locateGame();
    if (exeDir.empty()) {
        if (message(L"Injustice 2 (Steam) was not found automatically.\n\nPlease select the folder where Injustice 2 is installed.",
                    MB_OKCANCEL | MB_ICONQUESTION) != IDOK)
            return 1;
        exeDir = findExeDir(pickFolder());
        if (exeDir.empty()) {
            message(L"Injustice2.exe was not found in that folder.", MB_OK | MB_ICONERROR);
            return 1;
        }
    }
    std::wstring modDir = exeDir + L"\\Injustice2Vroid";
    std::wstring dll = exeDir + L"\\dinput8.dll";
    bool installed = exists(modDir + L"\\installed.json");

    if (quietUninstall) return uninstall(exeDir) ? 0 : 1;
    if (installed) {
        int r = message(L"Injustice2Vroid is already installed in\n" + exeDir +
                            L"\n\nYes = update / reinstall\nNo = uninstall\nCancel = do nothing",
                        MB_YESNOCANCEL | MB_ICONQUESTION);
        if (r == IDCANCEL) return 0;
        if (r == IDNO) return uninstall(exeDir) ? 0 : 1;
    } else if (message(L"Install Injustice2Vroid into:\n" + exeDir + L"\n\nContinue?", MB_OKCANCEL | MB_ICONQUESTION) != IDOK) {
        return 0;
    }

    const void* data = nullptr;
    size_t size = 0;
    if (!payload(data, size)) {
        message(L"Installer is damaged (payload missing).", MB_OK | MB_ICONERROR);
        return 1;
    }
    CreateDirectoryW(modDir.c_str(), nullptr);
    CreateDirectoryW((modDir + L"\\avatars").c_str(), nullptr);
    if (exists(dll) && !installed && !exists(exeDir + L"\\dinput8.dll.i2v-backup")) {
        // Another mod's dinput8.dll: keep it so uninstalling restores it.
        MoveFileW(dll.c_str(), (exeDir + L"\\dinput8.dll.i2v-backup").c_str());
    }
    if (!writeBytes(dll, data, size)) {
        message(L"Could not write dinput8.dll. Close Injustice 2 (and Steam's file verification) and try again.", MB_OK | MB_ICONERROR);
        return 1;
    }
    // Also provide an .asi copy for players who use an ASI loader instead.
    writeBytes(modDir + L"\\Injustice2Vroid.asi", data, size);

    Json config;
    std::wstring cfgPath = modDir + L"\\config.json";
    try {
        config = exists(cfgPath) ? Json::parse(readText(cfgPath)) : Json::parse(kDefaultConfig);
    } catch (...) {
        config = Json::parse(kDefaultConfig);
    }

    if (message(L"Choose your VRoid avatar (.vrm file) now?\n\nYou can add more avatars later by copying .vrm files into\n" + modDir +
                    L"\\avatars\nand picking them in-game with F8.",
                MB_YESNO | MB_ICONQUESTION) == IDYES) {
        std::wstring vrm = pickVrm();
        if (!vrm.empty()) {
            std::wstring name = vrm.substr(vrm.find_last_of(L"\\/") + 1);
            std::wstring dst = modDir + L"\\avatars\\" + name;
            if (_wcsicmp(vrm.c_str(), dst.c_str()) == 0 || CopyFileW(vrm.c_str(), dst.c_str(), FALSE)) {
                config.set("defaultAvatar", "avatars\\" + narrow(name));
            } else {
                message(L"Could not copy the avatar file.", MB_OK | MB_ICONWARNING);
            }
        }
    }
    std::string cfgText = config.dump(2) + "\n";
    writeBytes(cfgPath, cfgText.data(), cfgText.size());

    Json marker = Json::object();
    marker.set("version", "1.0.0");
    marker.set("dll", narrow(dll));
    std::string mtext = marker.dump(2);
    writeBytes(modDir + L"\\installed.json", mtext.data(), mtext.size());

    // The game runs without admin rights; let it write its log, settings and profiles here
    // (Steam libraries are often under Program Files).
    if (!grantUsersModify(modDir))
        message(L"Warning: could not give the game write access to\n" + modDir +
                    L"\nSettings may not be saved. The log is written to %LOCALAPPDATA%\\Injustice2Vroid instead.",
                MB_OK | MB_ICONWARNING);

    message(L"Done!\n\nStart Injustice 2 from Steam. Press F8 in-game to open the avatar editor "
            L"(choose avatars, adjust materials, define clothing that can be lost).\n\n"
            L"Run this installer again to update or uninstall.");
    return 0;
}
