/*
 *   The installer for TADS games built by mksetup (a reimplementation of
 *   the original TADS setup, whose sources were never published).
 *
 *   One program has three roles:
 *
 *   - With the installer data appended (see instdata.h), it's the game's
 *     installer: a wizard that asks for the program directory and Start Menu
 *     folder, then copies the files, adds the Start Menu items (and a desktop
 *     icon), associates the game's saved game extension with it, and saves
 *     the uninstall information (the Add/Remove Programs entry, a copy of
 *     this program without the data as TADSUINS.EXE, and the list of
 *     everything it created in UnInstXXXX.inf).
 *   - As TADSUINS.EXE "<inf file>", it's the uninstaller: after asking, it
 *     copies itself to the temporary directory and runs the copy with /T.
 *   - With /T "<inf file>", it removes what the inf file lists.
 */

#include "instdata.h"
#include "setupres.h"

#include <windows.h>
#include <commctrl.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <zlib.h>

#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

HINSTANCE g_inst;

const wchar_t kUninstallKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\";
const wchar_t kClassesKey[] = L"Software\\Classes\\";
const wchar_t kUninstaller[] = L"TADSUINS.EXE";

/* ------------------------------------------------------------------------ */
/*
 *   Strings and paths
 */

std::wstring Widen(const std::string& s, UINT cp = CP_UTF8) {
    if (s.empty())
        return std::wstring();
    int n = MultiByteToWideChar(cp, 0, s.data(), (int)s.size(), 0, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(cp, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}

std::string Utf8(const std::wstring& w) {
    if (w.empty())
        return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), 0, 0, 0, 0);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, 0, 0);
    return s;
}

bool IsUtf8(const std::string& s) {
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(), 0, 0) != 0
        || s.empty();
}

std::wstring Join(const std::wstring& dir, const std::wstring& name) {
    if (dir.empty() || dir.back() == L'\\')
        return dir + name;
    return dir + L"\\" + name;
}

std::wstring DirOf(const std::wstring& path) {
    size_t p = path.find_last_of(L"\\/");
    return p == std::wstring::npos ? std::wstring() : path.substr(0, p);
}

std::wstring NameOf(const std::wstring& path) {
    size_t p = path.find_last_of(L"\\/:");
    return p == std::wstring::npos ? path : path.substr(p + 1);
}

/* a name without its extension */
std::wstring StemOf(const std::wstring& path) {
    std::wstring n = NameOf(path);
    size_t dot = n.rfind(L'.');
    return dot == std::wstring::npos ? n : n.substr(0, dot);
}

/* make a name usable as a file name (shortcuts, registry key names) */
std::wstring SafeName(std::wstring n) {
    for (wchar_t& c : n) {
        if (wcschr(L"\\/:*?\"<>|", c) != 0 || c < 32)
            c = L' ';
    }
    return n;
}

std::wstring ModulePath() {
    wchar_t buf[MAX_PATH * 4];
    DWORD n = GetModuleFileNameW(0, buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
    return std::wstring(buf, n);
}

std::wstring KnownFolder(REFKNOWNFOLDERID id) {
    PWSTR p = 0;
    std::wstring r;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, 0, &p)))
        r = p;
    CoTaskMemFree(p);
    return r;
}

std::wstring ErrorText(DWORD err) {
    wchar_t* buf = 0;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM
            | FORMAT_MESSAGE_IGNORE_INSERTS,
        0, err, 0, (LPWSTR)&buf, 0, 0);
    std::wstring s = buf != 0 ? buf : L"";
    LocalFree(buf);
    while (!s.empty() && (s.back() == L'\n' || s.back() == L'\r' || s.back() == L' '))
        s.pop_back();
    return s;
}

/* ------------------------------------------------------------------------ */
/*
 *   The installer data
 */

struct Entry {
    std::wstring name;
    uint64_t offset;
    uint64_t size;
    uint64_t csize;
};

struct Payload {
    uint64_t stub_size = 0;
    std::string info;
    std::vector<Entry> files;
};

uint64_t Get(const unsigned char* p, int n) {
    uint64_t v = 0;
    for (int i = n - 1; i >= 0; --i)
        v = (v << 8) | p[i];
    return v;
}

/* read the installer data appended to 'exe'; false if there's none */
bool ReadPayload(const std::wstring& exe, Payload* pl) {
    FILE* fp = _wfopen(exe.c_str(), L"rb");
    if (fp == 0)
        return false;
    bool ok = false;
    unsigned char tr[kInstTrailerSize];
    if (_fseeki64(fp, 0, SEEK_END) == 0) {
        int64_t len = _ftelli64(fp);
        if (len >= (int64_t)kInstTrailerSize && _fseeki64(fp, len - kInstTrailerSize, SEEK_SET) == 0
            && fread(tr, 1, sizeof(tr), fp) == sizeof(tr)
            && memcmp(tr + 16, kInstMagic, sizeof(kInstMagic)) == 0) {
            uint64_t index = Get(tr, 8);
            pl->stub_size = Get(tr + 8, 8);
            uint64_t index_len = (uint64_t)len - kInstTrailerSize - index;
            if (index < (uint64_t)len && index_len < (64u << 20)) {
                std::vector<unsigned char> b((size_t)index_len);
                if (_fseeki64(fp, (int64_t)index, SEEK_SET) == 0
                    && fread(b.data(), 1, b.size(), fp) == b.size()) {
                    size_t p = 0;
                    auto need = [&](size_t n) { return p + n <= b.size(); };
                    ok = need(4);
                    if (ok) {
                        size_t n = (size_t)Get(&b[p], 4);
                        p += 4;
                        ok = need(n);
                        if (ok) {
                            pl->info.assign((const char*)&b[p], n);
                            p += n;
                        }
                    }
                    if (ok && (ok = need(4))) {
                        size_t cnt = (size_t)Get(&b[p], 4);
                        p += 4;
                        for (size_t i = 0; ok && i < cnt; ++i) {
                            ok = need(2);
                            if (!ok)
                                break;
                            size_t n = (size_t)Get(&b[p], 2);
                            p += 2;
                            ok = need(n + 24);
                            if (!ok)
                                break;
                            Entry e;
                            e.name = Widen(std::string((const char*)&b[p], n));
                            p += n;
                            e.offset = Get(&b[p], 8);
                            e.size = Get(&b[p + 8], 8);
                            e.csize = Get(&b[p + 16], 8);
                            p += 24;
                            pl->files.push_back(e);
                        }
                    }
                }
            }
        }
    }
    fclose(fp);
    return ok;
}

/*
 *   Decompress one file of the installer data, passing its contents to
 *   'out' in pieces.  Returns false if the data is damaged or 'out' fails.
 */
template <class Out>
bool Inflate(FILE* fp, const Entry& e, Out out) {
    if (_fseeki64(fp, (int64_t)e.offset, SEEK_SET) != 0)
        return false;
    z_stream z;
    memset(&z, 0, sizeof(z));
    if (inflateInit(&z) != Z_OK)
        return false;
    std::vector<unsigned char> ibuf(256 * 1024), obuf(256 * 1024);
    uint64_t left = e.csize;
    uint64_t total = 0;
    int rc = Z_OK;
    bool ok = true;
    while (ok && rc != Z_STREAM_END) {
        if (z.avail_in == 0) {
            size_t n = (size_t)(left < ibuf.size() ? left : ibuf.size());
            if (n == 0 || fread(ibuf.data(), 1, n, fp) != n) {
                ok = false;
                break;
            }
            left -= n;
            z.next_in = ibuf.data();
            z.avail_in = (uInt)n;
        }
        z.next_out = obuf.data();
        z.avail_out = (uInt)obuf.size();
        rc = inflate(&z, Z_NO_FLUSH);
        if (rc != Z_OK && rc != Z_STREAM_END) {
            ok = false;
            break;
        }
        size_t got = obuf.size() - z.avail_out;
        total += got;
        if (got != 0 && !out(obuf.data(), got))
            ok = false;
    }
    inflateEnd(&z);
    return ok && total == e.size;
}

/* ------------------------------------------------------------------------ */
/*
 *   The setup information
 */

struct SetupInfo {
    std::wstring appname;
    std::wstring progdir;
    std::wstring startfolder;
    std::wstring mainexe;
    std::wstring savesuffix;
    std::wstring license;
    std::wstring readme;
    std::wstring readme_title;
    std::vector<std::pair<std::wstring, std::wstring>> startmenu;  // title, file
};

void ParseInfo(const std::string& text, SetupInfo* si) {
    std::wstring w = Widen(text);
    size_t pos = 0;
    while (pos < w.size()) {
        size_t end = w.find(L'\n', pos);
        if (end == std::wstring::npos)
            end = w.size();
        std::wstring line = w.substr(pos, end - pos);
        pos = end + 1;
        if (!line.empty() && line.back() == L'\r')
            line.pop_back();
        size_t eq = line.find(L'=');
        std::wstring key = line.substr(0, eq);
        std::wstring val = eq == std::wstring::npos ? std::wstring() : line.substr(eq + 1);
        if (key == L"appname")
            si->appname = val;
        else if (key == L"progdir")
            si->progdir = val;
        else if (key == L"startfolder")
            si->startfolder = val;
        else if (key == L"mainexe")
            si->mainexe = val;
        else if (key == L"savesuffix")
            si->savesuffix = val;
        else if (key == L"license")
            si->license = val;
        else if (key == L"readme")
            si->readme = val;
        else if (key == L"readme_title")
            si->readme_title = val;
        else if (key == L"startmenu") {
            std::wstring title, file = val;
            if (!val.empty() && val[0] == L'"') {
                size_t close = val.find(L'"', 1);
                if (close != std::wstring::npos) {
                    title = val.substr(1, close - 1);
                    file = val.substr(close + 1);
                }
            }
            if (title.empty())
                title = StemOf(file);
            si->startmenu.emplace_back(title, file);
        }
    }
    if (si->readme_title.empty() && !si->readme.empty())
        si->readme_title = StemOf(si->readme);
    if (si->startfolder.empty())
        si->startfolder = si->appname;
    if (si->progdir.empty())
        si->progdir = si->appname;
}

/* ------------------------------------------------------------------------ */
/*
 *   The uninstall information: what the setup created, in creation order
 */

enum Kind { kFile, kDir, kLink, kLinkDir, kRegKey, kKindCount };

const char* const kKindNames[kKindCount] = {"file", "dir", "link", "linkdir", "regkey"};

/*
 *   The order of removal: the files and shortcuts go before the directories
 *   that hold them (the program directory has a shortcut to the uninstaller)
 */
const Kind kRemoveOrder[kKindCount] = {kFile, kLink, kDir, kLinkDir, kRegKey};

struct LogEntry {
    Kind kind;
    std::wstring value;
};

struct UninstallLog {
    std::wstring appname;
    std::vector<LogEntry> entries;

    void Add(Kind k, const std::wstring& v) { entries.push_back({k, v}); }
};

bool WriteLog(const std::wstring& fname, const UninstallLog& log) {
    std::string out = "TADS uninstall 1\r\napp " + Utf8(log.appname) + "\r\n";
    for (const LogEntry& e : log.entries)
        out += std::string(kKindNames[e.kind]) + " " + Utf8(e.value) + "\r\n";
    FILE* fp = _wfopen(fname.c_str(), L"wb");
    if (fp == 0)
        return false;
    bool ok = fwrite(out.data(), 1, out.size(), fp) == out.size();
    return fclose(fp) == 0 && ok;
}

bool ReadLog(const std::wstring& fname, UninstallLog* log) {
    FILE* fp = _wfopen(fname.c_str(), L"rb");
    if (fp == 0)
        return false;
    std::string data;
    char buf[8192];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), fp)) != 0)
        data.append(buf, n);
    fclose(fp);
    if (data.compare(0, 16, "TADS uninstall 1") != 0)
        return false;
    size_t pos = 0;
    while (pos < data.size()) {
        size_t end = data.find('\n', pos);
        if (end == std::string::npos)
            end = data.size();
        std::string line = data.substr(pos, end - pos);
        pos = end + 1;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        size_t sp = line.find(' ');
        if (sp == std::string::npos)
            continue;
        std::string key = line.substr(0, sp);
        std::wstring val = Widen(line.substr(sp + 1));
        if (key == "app") {
            log->appname = val;
            continue;
        }
        for (int k = 0; k < kKindCount; ++k) {
            if (key == kKindNames[k])
                log->Add((Kind)k, val);
        }
    }
    return true;
}

/* delete a file, waiting a bit if it's still in use (the uninstaller's first stage) */
bool DeleteWithRetry(const std::wstring& f) {
    for (int i = 0; i < 30; ++i) {
        if (DeleteFileW(f.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND
            || GetLastError() == ERROR_PATH_NOT_FOUND)
            return true;
        Sleep(100);
    }
    return false;
}

bool DirIsEmpty(const std::wstring& dir) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(Join(dir, L"*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE)
        return true;
    bool empty = true;
    do {
        if (wcscmp(fd.cFileName, L".") != 0 && wcscmp(fd.cFileName, L"..") != 0)
            empty = false;
    } while (empty && FindNextFileW(h, &fd));
    FindClose(h);
    return empty;
}

/*
 *   The names in 'dir' that the log doesn't list (files someone else put
 *   there), separated by commas; empty if there are none
 */
std::wstring ForeignEntries(const UninstallLog& log, const std::wstring& dir) {
    std::wstring r;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(Join(dir, L"*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE)
        return r;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0)
            continue;
        std::wstring path = Join(dir, fd.cFileName);
        bool ours = false;
        for (const LogEntry& e : log.entries) {
            if (_wcsicmp(e.value.c_str(), path.c_str()) == 0)
                ours = true;
        }
        if (!ours)
            r += (r.empty() ? L"" : L", ") + std::wstring(fd.cFileName);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return r;
}

bool SplitRegKey(const std::wstring& key, HKEY* root, std::wstring* sub) {
    size_t bs = key.find(L'\\');
    std::wstring r = key.substr(0, bs);
    if (r == L"HKLM")
        *root = HKEY_LOCAL_MACHINE;
    else if (r == L"HKCU")
        *root = HKEY_CURRENT_USER;
    else
        return false;
    *sub = bs == std::wstring::npos ? std::wstring() : key.substr(bs + 1);
    return !sub->empty();
}

/*
 *   Remove the log's entries of one kind (files, directories, Start Menu
 *   icons, Start Menu folders, registry keys), newest first.  Problems are
 *   added to 'notes'.
 */
void RemoveKind(const UninstallLog& log, Kind kind, std::vector<std::wstring>* notes) {
    for (auto it = log.entries.rbegin(); it != log.entries.rend(); ++it) {
        if (it->kind != kind)
            continue;
        const std::wstring& v = it->value;
        switch (kind) {
        case kFile:
        case kLink:
            if (!DeleteWithRetry(v))
                notes->push_back(L"Error deleting file: " + v);
            break;
        case kDir:
        case kLinkDir:
            if (GetFileAttributesW(v.c_str()) == INVALID_FILE_ATTRIBUTES)
                break;
            // a file just deleted stays listed while another program (a
            // virus scanner, Explorer) still has it open
            for (int i = 0; i < 30 && !DirIsEmpty(v); ++i)
                Sleep(100);
            if (!DirIsEmpty(v)) {
                std::wstring others = ForeignEntries(log, v);
                if (others.empty()) {
                    // only our deleted files, still held open: the directory
                    // goes when Windows restarts
                    MoveFileExW(v.c_str(), 0, MOVEFILE_DELAY_UNTIL_REBOOT);
                } else {
                    notes->push_back(L"Directory " + v
                        + L" is not empty, so uninstall did not delete it.  It contains: " + others);
                }
            } else if (!RemoveDirectoryW(v.c_str()))
                notes->push_back(L"Error removing directory: " + v);
            break;
        case kRegKey: {
            HKEY root;
            std::wstring sub;
            if (!SplitRegKey(v, &root, &sub))
                break;
            LSTATUS rc = RegDeleteTreeW(root, sub.c_str());
            if (rc == ERROR_SUCCESS || rc == ERROR_FILE_NOT_FOUND)
                rc = RegDeleteKeyW(root, sub.c_str());
            if (rc != ERROR_SUCCESS && rc != ERROR_FILE_NOT_FOUND)
                notes->push_back(L"Error deleting registry key: " + v);
            break;
        }
        default:
            break;
        }
    }
}

/* ------------------------------------------------------------------------ */
/*
 *   Install helpers
 */

bool SetRegValue(HKEY root, const std::wstring& key, const wchar_t* name, const std::wstring& val) {
    HKEY h;
    if (RegCreateKeyExW(root, key.c_str(), 0, 0, 0, KEY_SET_VALUE, 0, &h, 0) != ERROR_SUCCESS)
        return false;
    LSTATUS rc = RegSetValueExW(h, name, 0, REG_SZ, (const BYTE*)val.c_str(),
        (DWORD)((val.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(h);
    return rc == ERROR_SUCCESS;
}

/* create a directory and its parents, logging the ones created */
bool CreateDirs(const std::wstring& path, Kind kind, UninstallLog* log) {
    if (path.empty() || GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES)
        return true;
    std::wstring parent = DirOf(path);
    if (!parent.empty() && parent != path && parent.back() != L':' && !CreateDirs(parent, kind, log))
        return false;
    if (!CreateDirectoryW(path.c_str(), 0) && GetLastError() != ERROR_ALREADY_EXISTS)
        return false;
    log->Add(kind, path);
    return true;
}

HRESULT CreateLink(const std::wstring& link, const std::wstring& target, const std::wstring& args,
    const std::wstring& desc) {
    IShellLinkW* sl = 0;
    HRESULT hr = CoCreateInstance(CLSID_ShellLink, 0, CLSCTX_INPROC_SERVER, IID_IShellLinkW,
        (void**)&sl);
    if (FAILED(hr))
        return hr;
    sl->SetPath(target.c_str());
    sl->SetArguments(args.c_str());
    sl->SetWorkingDirectory(DirOf(target).c_str());
    sl->SetDescription(desc.c_str());
    IPersistFile* pf = 0;
    hr = sl->QueryInterface(IID_IPersistFile, (void**)&pf);
    if (SUCCEEDED(hr)) {
        hr = pf->Save(link.c_str(), TRUE);
        pf->Release();
    }
    sl->Release();
    return hr;
}

/* ------------------------------------------------------------------------ */
/*
 *   The installation (on a worker thread)
 */

const UINT WM_APP_STEP = WM_APP + 1;      // wparam: step index
const UINT WM_APP_PROGRESS = WM_APP + 2;  // wparam: per mille done
const UINT WM_APP_STATUS = WM_APP + 3;    // lparam: const wchar_t* text
const UINT WM_APP_DONE = WM_APP + 4;      // wparam: success

struct Install {
    // the input
    std::wstring exe;  // this program, with the installer data
    Payload payload;
    SetupInfo info;
    std::wstring progdir;
    std::wstring folder;  // the Start Menu folder, relative to Programs
    bool desktop = true;

    // the outcome
    UninstallLog log;
    std::wstring error;     // why it failed
    std::wstring warnings;  // problems that didn't stop it

    HWND page = 0;

    void Step(int n) { SendMessageW(page, WM_APP_STEP, n, 0); }
    void Status(const std::wstring& s) { SendMessageW(page, WM_APP_STATUS, 0, (LPARAM)s.c_str()); }

    bool Fail(const std::wstring& what) {
        error = what;
        return false;
    }
    void Warn(const std::wstring& what) { warnings += what + L"\r\n\r\n"; }

    bool CopyFiles();
    void AddStartMenu();
    void AddAssociations();
    void SaveUninstallInfo();
    bool Run();
};

bool Install::CopyFiles() {
    if (!CreateDirs(progdir, kDir, &log)) {
        return Fail(L"An error occurred creating the directory " + progdir + L" ("
            + ErrorText(GetLastError()) + L").");
    }
    FILE* src = _wfopen(exe.c_str(), L"rb");
    if (src == 0)
        return Fail(L"An error occurred reading installation files.  You should obtain a new copy of the Setup files.");
    uint64_t total = 0, done = 0;
    for (const Entry& e : payload.files)
        total += e.size;
    bool ok = true;
    for (const Entry& e : payload.files) {
        std::wstring dest = Join(progdir, e.name);
        Status(dest);
        if (!CreateDirs(DirOf(dest), kDir, &log)) {
            ok = Fail(L"An error occurred creating the directory " + DirOf(dest) + L" ("
                + ErrorText(GetLastError()) + L").");
            break;
        }
        HANDLE h = CreateFileW(dest.c_str(), GENERIC_WRITE, 0, 0, CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL, 0);
        if (h == INVALID_HANDLE_VALUE) {
            DWORD err = GetLastError();
            if (err == ERROR_SHARING_VIOLATION)
                ok = Fail(L"Setup was unable to install a file onto your disk, because the file is being used by a running application. Please close all other applications first, then run Setup again.\r\n\r\n" + dest);
            else
                ok = Fail(L"An error occurred copying files to your system.\r\n\r\n" + dest + L": "
                    + ErrorText(err));
            break;
        }
        log.Add(kFile, dest);
        bool write_ok = true;
        bool data_ok = Inflate(src, e, [&](const unsigned char* p, size_t n) {
            DWORD written = 0;
            if (!WriteFile(h, p, (DWORD)n, &written, 0) || written != n) {
                write_ok = false;
                return false;
            }
            done += n;
            SendMessageW(page, WM_APP_PROGRESS, total == 0 ? 1000 : (WPARAM)(done * 1000 / total), 0);
            return true;
        });
        CloseHandle(h);
        if (!write_ok) {
            ok = Fail(L"An error occurred writing to your hard disk.  You may be running low on space.  You might want to delete some files you are no longer using, then run Setup again.");
            break;
        }
        if (!data_ok) {
            ok = Fail(L"An error occurred reading installation files.  You should obtain a new copy of the Setup files.");
            break;
        }
    }
    fclose(src);
    Status(L"");
    return ok;
}

void Install::AddStartMenu() {
    // the items: the game, the readme, the extra Start Menu items
    std::vector<std::pair<std::wstring, std::wstring>> items;  // title, file
    items.emplace_back(info.appname, info.mainexe);
    if (!info.readme.empty())
        items.emplace_back(info.readme_title, info.readme);
    for (const auto& s : info.startmenu)
        items.push_back(s);

    std::wstring programs = KnownFolder(FOLDERID_Programs);
    std::wstring dir = Join(programs, folder);
    if (!CreateDirs(dir, kLinkDir, &log)) {
        Warn(L"An error occurred creating the directory " + dir + L" (" + ErrorText(GetLastError())
            + L"). You might need to re-run this setup using an Administrator account.");
        return;
    }
    for (const auto& it : items) {
        std::wstring link = Join(dir, SafeName(it.first) + L".lnk");
        HRESULT hr = CreateLink(link, Join(progdir, it.second), L"", it.first);
        if (SUCCEEDED(hr))
            log.Add(kLink, link);
        else
            Warn(L"An error occurred creating the shortcut file " + link + L" (" + ErrorText(hr)
                + L"). You might need to re-run this setup using an Administrator account.");
    }
    if (desktop) {
        std::wstring link = Join(KnownFolder(FOLDERID_Desktop), SafeName(info.appname) + L".lnk");
        HRESULT hr = CreateLink(link, Join(progdir, info.mainexe), L"", info.appname);
        if (SUCCEEDED(hr))
            log.Add(kLink, link);
        else
            Warn(L"An error occurred creating the shortcut file " + link + L" (" + ErrorText(hr) + L").");
    }
}

void Install::AddAssociations() {
    if (info.savesuffix.empty())
        return;
    // saved games open in the game: .<ext> -> "<name>.Save"
    std::wstring ext = info.savesuffix;
    if (ext[0] != L'.')
        ext = L"." + ext;
    std::wstring progid = SafeName(info.appname) + L".Save";
    std::wstring game = Join(progdir, info.mainexe);
    std::wstring ext_key = kClassesKey + ext;
    std::wstring prog_key = kClassesKey + progid;
    bool ok = SetRegValue(HKEY_LOCAL_MACHINE, ext_key, 0, progid);
    if (ok)
        log.Add(kRegKey, L"HKLM\\" + ext_key);
    ok = SetRegValue(HKEY_LOCAL_MACHINE, prog_key, 0, info.appname + L" Saved Game") && ok;
    log.Add(kRegKey, L"HKLM\\" + prog_key);
    ok = SetRegValue(HKEY_LOCAL_MACHINE, prog_key + L"\\shell\\open\\command", 0,
        L"\"" + game + L"\" -r \"%1\"") && ok;
    ok = SetRegValue(HKEY_LOCAL_MACHINE, prog_key + L"\\DefaultIcon", 0, game + L",2") && ok;
    if (!ok)
        Warn(L"An error occurred creating the file type association for " + ext + L" files.");
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, 0, 0);
}

void Install::SaveUninstallInfo() {
    // a free name for the uninstall information file
    std::wstring inf;
    srand(GetTickCount());
    for (int i = 0; i < 100; ++i) {
        wchar_t name[32];
        swprintf(name, 32, L"UnInst%04X.inf", rand() & 0xffff);
        inf = Join(progdir, name);
        if (GetFileAttributesW(inf.c_str()) == INVALID_FILE_ATTRIBUTES)
            break;
    }

    // the uninstaller: this program without the installer data
    std::wstring uninst = Join(progdir, kUninstaller);
    bool copied = false;
    if (FILE* in = _wfopen(exe.c_str(), L"rb")) {
        if (FILE* out = _wfopen(uninst.c_str(), L"wb")) {
            log.Add(kFile, uninst);
            std::vector<char> buf(256 * 1024);
            uint64_t left = payload.stub_size;
            copied = true;
            while (copied && left > 0) {
                size_t n = (size_t)(left < buf.size() ? left : buf.size());
                copied = fread(buf.data(), 1, n, in) == n && fwrite(buf.data(), 1, n, out) == n;
                left -= n;
            }
            copied = fclose(out) == 0 && copied;
        }
        fclose(in);
    }
    if (!copied) {
        Warn(L"Error copying file: TADSUINS.EXE.  You may be low on disk space.");
        return;
    }

    // "Uninstall <name>" in the program directory and the Start Menu folder
    std::wstring title = L"Uninstall " + info.appname;
    std::wstring args = L"\"" + inf + L"\"";
    std::wstring links[] = {
        Join(progdir, SafeName(title) + L".lnk"),
        Join(Join(KnownFolder(FOLDERID_Programs), folder), SafeName(title) + L".lnk")};
    for (const std::wstring& link : links) {
        if (SUCCEEDED(CreateLink(link, uninst, args, title)))
            log.Add(kLink, link);
    }

    // the Add/Remove Programs entry
    std::wstring key = kUninstallKey + SafeName(info.appname);
    time_t now = time(0);
    tm lt;
    localtime_s(&lt, &now);
    wchar_t date[16];
    swprintf(date, 16, L"%d%02d%02d", lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday);
    bool ok = SetRegValue(HKEY_LOCAL_MACHINE, key, L"DisplayName", info.appname);
    log.Add(kRegKey, L"HKLM\\" + key);
    ok = SetRegValue(HKEY_LOCAL_MACHINE, key, L"UninstallString", L"\"" + uninst + L"\" " + args)
        && ok;
    ok = SetRegValue(HKEY_LOCAL_MACHINE, key, L"DisplayIcon", Join(progdir, info.mainexe)) && ok;
    ok = SetRegValue(HKEY_LOCAL_MACHINE, key, L"InstallDate", date) && ok;

    // the list of what to remove, which includes itself
    log.Add(kFile, inf);
    if (!ok || !WriteLog(inf, log))
        Warn(L"Error saving uninstall information.  You may be low on disk space.  The uninstaller will not be able to remove all application files.");
}

bool Install::Run() {
    log.appname = info.appname;
    Step(0);
    if (!CopyFiles())
        return false;
    Step(1);
    AddStartMenu();
    Step(2);
    AddAssociations();
    Step(3);
    SaveUninstallInfo();
    Step(4);
    return true;
}

/* ------------------------------------------------------------------------ */
/*
 *   The setup wizard
 */

struct Wizard {
    Install job;
    bool busy = false;
    bool finished = false;  // the install ran (successfully or not)
    bool success = false;
    std::wstring license_text;
    HFONT title_font = 0;
} g_wiz;

/* the step markers: the arrow at the current step, a check mark at the steps done */
HBITMAP g_arrow;
HBITMAP g_check;

void LoadMarks() {
    // their gray background becomes the dialog's background color
    g_arrow = (HBITMAP)LoadImageW(g_inst, MAKEINTRESOURCEW(IDB_ARROW), IMAGE_BITMAP, 0, 0,
        LR_LOADMAP3DCOLORS);
    g_check = (HBITMAP)LoadImageW(g_inst, MAKEINTRESOURCEW(IDB_CHECK), IMAGE_BITMAP, 0, 0,
        LR_LOADMAP3DCOLORS);
}

HFONT DeriveFont(HWND dlg, const wchar_t* face, int weight, int percent) {
    LOGFONTW lf;
    GetObjectW((HFONT)SendMessageW(dlg, WM_GETFONT, 0, 0), sizeof(lf), &lf);
    if (face != 0)
        wcscpy_s(lf.lfFaceName, face);
    lf.lfWeight = weight;
    lf.lfHeight = lf.lfHeight * percent / 100;
    return CreateFontIndirectW(&lf);
}

void SetResult(HWND dlg, LONG_PTR r) {
    SetWindowLongPtrW(dlg, DWLP_MSGRESULT, r);
}

INT_PTR CALLBACK ExitProc(HWND dlg, UINT msg, WPARAM wparam, LPARAM) {
    if (msg == WM_INITDIALOG)
        return TRUE;
    if (msg == WM_COMMAND && (LOWORD(wparam) == IDC_EXIT || LOWORD(wparam) == IDC_RESUME
                                 || LOWORD(wparam) == IDCANCEL)) {
        EndDialog(dlg, LOWORD(wparam) == IDC_EXIT);
        return TRUE;
    }
    return FALSE;
}

/* notifications all pages handle; returns true if handled */
bool CommonNotify(HWND dlg, NMHDR* nm) {
    if (nm->code == PSN_QUERYCANCEL) {
        BOOL keep = FALSE;
        if (g_wiz.busy)
            keep = TRUE;
        else if (!g_wiz.finished)
            keep = !DialogBoxW(g_inst, MAKEINTRESOURCEW(IDD_EXIT), GetParent(dlg), ExitProc);
        SetResult(dlg, keep);
        return true;
    }
    return false;
}

INT_PTR CALLBACK WelcomeProc(HWND dlg, UINT msg, WPARAM, LPARAM lparam) {
    if (msg == WM_INITDIALOG) {
        const std::wstring& name = g_wiz.job.info.appname;
        g_wiz.title_font = DeriveFont(dlg, 0, FW_BOLD, 120);
        SendDlgItemMessageW(dlg, IDC_TITLE, WM_SETFONT, (WPARAM)g_wiz.title_font, TRUE);
        SetDlgItemTextW(dlg, IDC_TITLE, (L"Welcome to " + name + L" Setup!").c_str());
        SetDlgItemTextW(dlg, IDC_INTRO,
            (L"This program will install " + name
                + L" on your computer.  You should exit all other applications before running this Setup program.")
                .c_str());
        SetWindowTextW(GetParent(dlg), (name + L" Setup").c_str());
        return TRUE;
    }
    if (msg == WM_NOTIFY) {
        NMHDR* nm = (NMHDR*)lparam;
        if (nm->code == PSN_SETACTIVE) {
            PropSheet_SetWizButtons(GetParent(dlg), PSWIZB_NEXT);
            return TRUE;
        }
        return CommonNotify(dlg, nm);
    }
    return FALSE;
}

INT_PTR CALLBACK LicenseProc(HWND dlg, UINT msg, WPARAM, LPARAM lparam) {
    if (msg == WM_INITDIALOG) {
        SetDlgItemTextW(dlg, IDC_TEXT, g_wiz.license_text.c_str());
        return TRUE;
    }
    if (msg == WM_NOTIFY) {
        NMHDR* nm = (NMHDR*)lparam;
        if (nm->code == PSN_SETACTIVE) {
            PropSheet_SetWizButtons(GetParent(dlg), PSWIZB_BACK | PSWIZB_NEXT);
            return TRUE;
        }
        return CommonNotify(dlg, nm);
    }
    return FALSE;
}

std::wstring GetItemText(HWND dlg, int id) {
    HWND h = GetDlgItem(dlg, id);
    std::wstring s(GetWindowTextLengthW(h) + 1, L'\0');
    s.resize(GetWindowTextW(h, &s[0], (int)s.size()));
    size_t a = s.find_first_not_of(L" \t");
    size_t b = s.find_last_not_of(L" \t");
    return a == std::wstring::npos ? std::wstring() : s.substr(a, b - a + 1);
}

std::wstring BrowseFolder(HWND owner, const std::wstring& start) {
    std::wstring r;
    IFileOpenDialog* fd = 0;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, 0, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&fd))))
        return r;
    DWORD opts = 0;
    fd->GetOptions(&opts);
    fd->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    fd->SetTitle(L"Select Installation Directory");
    // start in the nearest existing parent of the current setting
    std::wstring dir = start;
    while (!dir.empty() && GetFileAttributesW(dir.c_str()) == INVALID_FILE_ATTRIBUTES)
        dir = DirOf(dir);
    IShellItem* si = 0;
    if (!dir.empty() && SUCCEEDED(SHCreateItemFromParsingName(dir.c_str(), 0, IID_PPV_ARGS(&si)))) {
        fd->SetFolder(si);
        si->Release();
    }
    if (SUCCEEDED(fd->Show(owner)) && SUCCEEDED(fd->GetResult(&si))) {
        PWSTR p = 0;
        if (SUCCEEDED(si->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
            r = p;
            CoTaskMemFree(p);
        }
        si->Release();
    }
    fd->Release();
    return r;
}

INT_PTR CALLBACK ProgDirProc(HWND dlg, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (msg == WM_INITDIALOG) {
        SetDlgItemTextW(dlg, IDC_DIR, g_wiz.job.progdir.c_str());
        return TRUE;
    }
    if (msg == WM_COMMAND && LOWORD(wparam) == IDC_BROWSE) {
        std::wstring cur = GetItemText(dlg, IDC_DIR);
        std::wstring sel = BrowseFolder(GetParent(dlg), cur);
        if (!sel.empty()) {
            // installing into an existing folder: keep the game's own subfolder
            // name, unless the folder chosen already is it
            std::wstring sub = NameOf(g_wiz.job.progdir);
            if (_wcsicmp(NameOf(sel).c_str(), sub.c_str()) != 0 && !sub.empty())
                sel = Join(sel, sub);
            SetDlgItemTextW(dlg, IDC_DIR, sel.c_str());
        }
        return TRUE;
    }
    if (msg == WM_NOTIFY) {
        NMHDR* nm = (NMHDR*)lparam;
        if (nm->code == PSN_SETACTIVE) {
            PropSheet_SetWizButtons(GetParent(dlg), PSWIZB_BACK | PSWIZB_NEXT);
            return TRUE;
        }
        if (nm->code == PSN_WIZNEXT) {
            std::wstring dir = GetItemText(dlg, IDC_DIR);
            while (dir.size() > 3 && (dir.back() == L'\\' || dir.back() == L'/'))
                dir.pop_back();
            bool abs = (dir.size() >= 3 && dir[1] == L':' && (dir[2] == L'\\' || dir[2] == L'/'))
                || dir.compare(0, 2, L"\\\\") == 0;
            if (!abs || dir.find_first_of(L"*?\"<>|", 0) != std::wstring::npos
                || dir.find(L':', 2) != std::wstring::npos) {
                MessageBoxW(GetParent(dlg),
                    L"Please enter the full path of the folder to install the files in, such as C:\\Games\\My Game.",
                    L"Setup", MB_OK | MB_ICONEXCLAMATION);
                SetResult(dlg, -1);
                return TRUE;
            }
            g_wiz.job.progdir = dir;
            return TRUE;
        }
        return CommonNotify(dlg, nm);
    }
    return FALSE;
}

INT_PTR CALLBACK StartMenuProc(HWND dlg, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (msg == WM_INITDIALOG) {
        SetDlgItemTextW(dlg, IDC_FOLDER, g_wiz.job.folder.c_str());
        CheckDlgButton(dlg, IDC_DESKTOP, g_wiz.job.desktop ? BST_CHECKED : BST_UNCHECKED);
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(Join(KnownFolder(FOLDERID_Programs), L"*").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && fd.cFileName[0] != L'.'
                    && !(fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN))
                    SendDlgItemMessageW(dlg, IDC_FOLDERS, LB_ADDSTRING, 0, (LPARAM)fd.cFileName);
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        return TRUE;
    }
    if (msg == WM_COMMAND && LOWORD(wparam) == IDC_FOLDERS && HIWORD(wparam) == LBN_SELCHANGE) {
        HWND lb = GetDlgItem(dlg, IDC_FOLDERS);
        int sel = (int)SendMessageW(lb, LB_GETCURSEL, 0, 0);
        if (sel >= 0) {
            std::wstring s(SendMessageW(lb, LB_GETTEXTLEN, sel, 0) + 1, L'\0');
            s.resize(SendMessageW(lb, LB_GETTEXT, sel, (LPARAM)&s[0]));
            SetDlgItemTextW(dlg, IDC_FOLDER, s.c_str());
        }
        return TRUE;
    }
    if (msg == WM_NOTIFY) {
        NMHDR* nm = (NMHDR*)lparam;
        if (nm->code == PSN_SETACTIVE) {
            PropSheet_SetWizButtons(GetParent(dlg), PSWIZB_BACK | PSWIZB_NEXT);
            return TRUE;
        }
        if (nm->code == PSN_WIZNEXT) {
            std::wstring f = GetItemText(dlg, IDC_FOLDER);
            while (!f.empty() && (f.back() == L'\\' || f.back() == L'/'))
                f.pop_back();
            while (!f.empty() && (f[0] == L'\\' || f[0] == L'/'))
                f.erase(0, 1);
            if (f.empty() || f.find_first_of(L":*?\"<>|") != std::wstring::npos
                || f.find(L"..") != std::wstring::npos) {
                MessageBoxW(GetParent(dlg),
                    L"Please enter a name for the Start Menu folder.  The name can't contain any of these characters:  : * ? \" < > |",
                    L"Setup", MB_OK | MB_ICONEXCLAMATION);
                SetResult(dlg, -1);
                return TRUE;
            }
            g_wiz.job.folder = f;
            g_wiz.job.desktop = IsDlgButtonChecked(dlg, IDC_DESKTOP) == BST_CHECKED;
            return TRUE;
        }
        return CommonNotify(dlg, nm);
    }
    return FALSE;
}

INT_PTR CALLBACK ReadyProc(HWND dlg, UINT msg, WPARAM, LPARAM lparam) {
    if (msg == WM_NOTIFY) {
        NMHDR* nm = (NMHDR*)lparam;
        if (nm->code == PSN_SETACTIVE) {
            std::wstring s = L"Program Directory:\r\n    " + g_wiz.job.progdir
                + L"\r\n\r\nStart Menu Folder:\r\n    " + g_wiz.job.folder
                + L"\r\n\r\nDesktop Icon:\r\n    " + (g_wiz.job.desktop ? L"Yes" : L"No");
            SetDlgItemTextW(dlg, IDC_TEXT, s.c_str());
            PropSheet_SetWizButtons(GetParent(dlg), PSWIZB_BACK | PSWIZB_NEXT);
            return TRUE;
        }
        return CommonNotify(dlg, nm);
    }
    return FALSE;
}

void SetMarks(HWND dlg, int current, int count) {
    for (int i = 0; i < count; ++i) {
        HWND h = GetDlgItem(dlg, IDC_STEP1 + i);
        HBITMAP bmp = i < current ? g_check : i == current ? g_arrow : 0;
        if (bmp != 0)
            SendMessageW(h, STM_SETIMAGE, IMAGE_BITMAP, (LPARAM)bmp);
        ShowWindow(h, bmp != 0 ? SW_SHOW : SW_HIDE);
    }
}

INT_PTR CALLBACK ProgressProc(HWND dlg, UINT msg, WPARAM wparam, LPARAM lparam) {
    const int kSteps = 4;
    switch (msg) {
    case WM_INITDIALOG:
        SendDlgItemMessageW(dlg, IDC_PROGRESS, PBM_SETRANGE32, 0, 1000);
        return TRUE;
    case WM_APP_STEP:
        SetMarks(dlg, (int)wparam, kSteps);
        return TRUE;
    case WM_APP_PROGRESS:
        SendDlgItemMessageW(dlg, IDC_PROGRESS, PBM_SETPOS, wparam, 0);
        return TRUE;
    case WM_APP_STATUS:
        SetDlgItemTextW(dlg, IDC_STATUS, (const wchar_t*)lparam);
        return TRUE;
    case WM_APP_DONE: {
        g_wiz.busy = false;
        g_wiz.finished = true;
        g_wiz.success = wparam != 0;
        HWND sheet = GetParent(dlg);
        if (!g_wiz.job.warnings.empty())
            MessageBoxW(sheet, g_wiz.job.warnings.c_str(), L"Setup", MB_OK | MB_ICONEXCLAMATION);
        if (g_wiz.success) {
            SendDlgItemMessageW(dlg, IDC_PROGRESS, PBM_SETPOS, 1000, 0);
        } else {
            MessageBoxW(sheet,
                (g_wiz.job.error + L"\r\n\r\nAn error occurred.  Setup was not completed.").c_str(),
                L"Setup Error", MB_OK | MB_ICONERROR);
            SetDlgItemTextW(dlg, IDC_DONE, L"Setup was not completed.  Click Finish to exit Setup.");
        }
        ShowWindow(GetDlgItem(dlg, IDC_DONE), SW_SHOW);
        PropSheet_SetWizButtons(sheet, PSWIZB_FINISH);
        EnableWindow(GetDlgItem(sheet, IDCANCEL), FALSE);
        return TRUE;
    }
    case WM_NOTIFY: {
        NMHDR* nm = (NMHDR*)lparam;
        if (nm->code == PSN_SETACTIVE) {
            PropSheet_SetWizButtons(GetParent(dlg), 0);
            if (!g_wiz.busy && !g_wiz.finished) {
                g_wiz.busy = true;
                g_wiz.job.page = dlg;
                std::thread([]() {
                    CoInitializeEx(0, COINIT_APARTMENTTHREADED);
                    Install& job = g_wiz.job;
                    bool ok = false;
                    try {
                        ok = job.Run();
                    } catch (...) {
                        job.error = L"An error occurred starting the installation procedure.  Your system may be low on memory.";
                    }
                    if (!ok) {
                        // take back what was done so far
                        std::vector<std::wstring> notes;
                        for (Kind k : kRemoveOrder)
                            RemoveKind(job.log, k, &notes);
                    }
                    CoUninitialize();
                    PostMessageW(job.page, WM_APP_DONE, ok, 0);
                }).detach();
            }
            return TRUE;
        }
        return CommonNotify(dlg, nm);
    }
    }
    return FALSE;
}

/* the license file's text, from the installer data, ready for an edit control */
bool LoadLicense(const Install& job, std::wstring* text) {
    const Entry* lic = 0;
    for (const Entry& e : job.payload.files) {
        if (_wcsicmp(e.name.c_str(), job.info.license.c_str()) == 0)
            lic = &e;
    }
    if (lic == 0)
        return false;
    FILE* fp = _wfopen(job.exe.c_str(), L"rb");
    if (fp == 0)
        return false;
    std::string data;
    bool ok = Inflate(fp, *lic, [&](const unsigned char* p, size_t n) {
        data.append((const char*)p, n);
        return true;
    });
    fclose(fp);
    if (!ok)
        return false;
    if (data.compare(0, 3, "\xEF\xBB\xBF") == 0)
        data.erase(0, 3);
    std::wstring w = Widen(data, IsUtf8(data) ? CP_UTF8 : CP_ACP);
    text->clear();
    for (size_t i = 0; i < w.size(); ++i) {
        if (w[i] == L'\n' && (i == 0 || w[i - 1] != L'\r'))
            text->push_back(L'\r');
        text->push_back(w[i]);
    }
    return true;
}

int RunSetup(const std::wstring& exe, const Payload& payload) {
    Install& job = g_wiz.job;
    job.exe = exe;
    job.payload = payload;
    ParseInfo(payload.info, &job.info);
    job.folder = job.info.startfolder;
    // a relative program directory goes into Program Files
    const std::wstring& pd = job.info.progdir;
    bool abs = (pd.size() >= 2 && pd[1] == L':') || pd.compare(0, 2, L"\\\\") == 0;
    job.progdir = abs ? pd : Join(KnownFolder(FOLDERID_ProgramFiles), pd);

    bool license = !job.info.license.empty() && LoadLicense(job, &g_wiz.license_text);
    if (!job.info.license.empty() && !license) {
        MessageBoxW(0,
            L"License file not found.  Your copy of this installation set may be corrupted - you may need to obtain a new copy of the installation set.",
            L"Setup Error", MB_OK | MB_ICONERROR);
        return 1;
    }

    struct PageDef {
        int id;
        DLGPROC proc;
    };
    std::vector<PageDef> defs = {{IDD_WELCOME, WelcomeProc}};
    if (license)
        defs.push_back({IDD_LICENSE, LicenseProc});
    defs.push_back({IDD_PROGDIR, ProgDirProc});
    defs.push_back({IDD_STARTMENU, StartMenuProc});
    defs.push_back({IDD_READY, ReadyProc});
    defs.push_back({IDD_PROGRESS, ProgressProc});
    std::vector<HPROPSHEETPAGE> pages;
    for (const PageDef& d : defs) {
        PROPSHEETPAGEW p;
        memset(&p, 0, sizeof(p));
        p.dwSize = sizeof(p);
        p.hInstance = g_inst;
        p.pszTemplate = MAKEINTRESOURCEW(d.id);
        p.pfnDlgProc = d.proc;
        pages.push_back(CreatePropertySheetPageW(&p));
    }
    PROPSHEETHEADERW h;
    memset(&h, 0, sizeof(h));
    h.dwSize = sizeof(h);
    h.dwFlags = PSH_WIZARD | PSH_NOAPPLYNOW;
    h.hInstance = g_inst;
    h.nPages = (UINT)pages.size();
    h.phpage = pages.data();
    PropertySheetW(&h);

    if (g_wiz.success && !job.info.readme.empty())
        ShellExecuteW(0, L"open", Join(job.progdir, job.info.readme).c_str(), 0,
            job.progdir.c_str(), SW_SHOWNORMAL);
    if (g_wiz.title_font != 0)
        DeleteObject(g_wiz.title_font);
    return g_wiz.success ? 0 : 1;
}

/* ------------------------------------------------------------------------ */
/*
 *   The uninstaller
 */

struct Uninstall {
    UninstallLog log;
    std::vector<std::wstring> notes;
    HWND dlg = 0;
} g_uninst;

INT_PTR CALLBACK UninstallProc(HWND dlg, UINT msg, WPARAM wparam, LPARAM) {
    const int kSteps = 5;
    switch (msg) {
    case WM_INITDIALOG:
        g_uninst.dlg = dlg;
        SetWindowTextW(dlg, (L"Remove " + g_uninst.log.appname).c_str());
        SetDlgItemTextW(dlg, IDC_INTRO,
            (L"Uninstall is now removing the following components of " + g_uninst.log.appname
                + L" from your computer:")
                .c_str());
        std::thread([]() {
            for (int k = 0; k < kKindCount; ++k) {
                PostMessageW(g_uninst.dlg, WM_APP_STEP, k, 0);
                RemoveKind(g_uninst.log, kRemoveOrder[k], &g_uninst.notes);
            }
            SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, 0, 0);
            PostMessageW(g_uninst.dlg, WM_APP_DONE, 0, 0);
        }).detach();
        return TRUE;
    case WM_APP_STEP:
        SetMarks(dlg, (int)wparam, kSteps);
        return TRUE;
    case WM_APP_DONE: {
        SetMarks(dlg, kSteps, kSteps);
        SetDlgItemTextW(dlg, IDC_DONE,
            (g_uninst.log.appname + L" has been successfully removed from your computer.").c_str());
        if (!g_uninst.notes.empty()) {
            std::wstring s;
            for (const std::wstring& n : g_uninst.notes)
                s += n + L"\r\n";
            MessageBoxW(dlg, s.c_str(), L"Uninstall", MB_OK | MB_ICONEXCLAMATION);
        }
        EnableWindow(GetDlgItem(dlg, IDOK), TRUE);
        SetFocus(GetDlgItem(dlg, IDOK));
        return TRUE;
    }
    case WM_COMMAND:
        if ((LOWORD(wparam) == IDOK || LOWORD(wparam) == IDCANCEL)
            && IsWindowEnabled(GetDlgItem(dlg, IDOK)))
            EndDialog(dlg, 0);
        return TRUE;
    }
    return FALSE;
}

/* the second stage: run from a temporary copy, remove everything */
int RunUninstall(const std::wstring& inf) {
    if (!ReadLog(inf, &g_uninst.log)) {
        MessageBoxW(0,
            L"Unable to open uninstall information file.  This application cannot be automatically uninstalled.  If you want to remove this application, you must delete its files manually.",
            L"Uninstall", MB_OK | MB_ICONERROR);
        return 1;
    }
    DialogBoxW(g_inst, MAKEINTRESOURCEW(IDD_UNINSTALL), 0, UninstallProc);
    // this temporary copy goes when Windows restarts
    MoveFileExW(ModulePath().c_str(), 0, MOVEFILE_DELAY_UNTIL_REBOOT);
    return 0;
}

/* the first stage: ask, then run a temporary copy, which can delete this file */
int StartUninstall(const std::wstring& inf) {
    UninstallLog log;
    if (!ReadLog(inf, &log)) {
        MessageBoxW(0,
            L"Unable to open uninstall information file.  This application cannot be automatically uninstalled.  If you want to remove this application, you must delete its files manually.",
            L"Uninstall", MB_OK | MB_ICONERROR);
        return 1;
    }
    if (MessageBoxW(0,
            L"This will delete all of the files, components, and settings of this application from your computer.  Do you really want to remove this application?",
            (L"Remove " + log.appname).c_str(), MB_YESNO | MB_ICONQUESTION) != IDYES)
        return 0;
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    wchar_t name[64];
    swprintf(name, 64, L"TADSUINS-%08X.exe", GetTickCount() ^ GetCurrentProcessId());
    std::wstring copy = Join(tmp, name);
    STARTUPINFOW si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    std::wstring cmd = L"\"" + copy + L"\" /T \"" + inf + L"\"";
    if (!CopyFileW(ModulePath().c_str(), copy.c_str(), FALSE)
        || !CreateProcessW(copy.c_str(), &cmd[0], 0, 0, FALSE, 0, 0, tmp, &si, &pi)) {
        MessageBoxW(0,
            L"An error occurred preparing the uninstall program to run. Check that your hard disk isn't full.",
            L"Uninstall", MB_OK | MB_ICONERROR);
        return 1;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 0;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    g_inst = inst;
    INITCOMMONCONTROLSEX icc = {sizeof(icc), ICC_WIN95_CLASSES | ICC_PROGRESS_CLASS};
    InitCommonControlsEx(&icc);
    CoInitializeEx(0, COINIT_APARTMENTTHREADED);
    LoadMarks();

    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    int rc = 0;
    Payload payload;
    std::wstring self = ModulePath();
    if (ReadPayload(self, &payload)) {
        rc = RunSetup(self, payload);
    } else if (argc >= 3 && _wcsicmp(argv[1], L"/T") == 0) {
        rc = RunUninstall(argv[2]);
    } else if (argc >= 2) {
        rc = StartUninstall(argv[1]);
    } else {
        MessageBoxW(0,
            L"This program is part of an application uninstaller. If you want to remove an application, please use the Add/Remove Programs tool in the system Control Panel.",
            L"Uninstall", MB_OK | MB_ICONINFORMATION);
    }
    LocalFree(argv);
    CoUninitialize();
    return rc;
}
