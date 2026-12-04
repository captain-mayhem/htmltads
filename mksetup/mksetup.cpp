/*
 *   mksetup - build a Windows installer for a TADS game.
 *
 *   A reimplementation of the original TADS mksetup (whose sources were
 *   never published), with the same options file and command line:
 *
 *     mksetup [-detached] options-file output-file
 *
 *   It builds the game's stand-alone executable with maketrx32, then writes
 *   the installer: the installer program (setupstub.dat, next to mksetup)
 *   with the game's files and setup information appended (see instdata.h).
 *   maketrx32 and setupstub.dat are looked up in mksetup's directory.
 */

#include "instdata.h"

#include <windows.h>

#include <zlib.h>

#include <cctype>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

/* ------------------------------------------------------------------------ */
/*
 *   Options
 */

struct Option {
    const char* name;
    bool required;
    bool repeatable;
    std::vector<std::string> values;
};

/* the original's options, in its order */
Option g_options[] = {
    {"GAM", true, false, {}},
    {"SAVEXT", true, false, {}},
    {"NAME", true, false, {}},
    {"EXE", false, false, {}},
    {"ICON", false, false, {}},
    {"CHARLIB", false, false, {}},
    {"LICENSE", false, false, {}},
    {"PROGDIR", false, false, {}},
    {"STARTFOLDER", false, false, {}},
    {"FILE", false, true, {}},
    {"README", false, false, {}},
    {"README_TITLE", false, false, {}},
    {"STARTMENU", false, true, {}},
    {"T3", false, false, {}},
};

Option* FindOption(const char* name, size_t len) {
    for (Option& o : g_options) {
        if (strlen(o.name) == len && _strnicmp(o.name, name, len) == 0)
            return &o;
    }
    return 0;
}

/* an option's (first) value, or null if it isn't set */
const char* Value(const char* name) {
    Option* o = FindOption(name, strlen(name));
    return o != 0 && !o->values.empty() ? o->values.front().c_str() : 0;
}

const std::vector<std::string>& Values(const char* name) {
    return FindOption(name, strlen(name))->values;
}

void PrintUsage() {
    printf("usage: mksetup options-file output-file\n"
           "\n"
           "options-file is the name of the text file containing your setup\n"
           "description (use -help for details).\n"
           "\n"
           "output-file is the name of the .EXE file that we will create -- once created,\n"
           "players can install your game simply by running the output file.\n");
}

void PrintHelp() {
    printf("The setup file must contain one option per line.\n"
           "Blank lines and lines beginning with a pound sign ('#') are ignored.\n"
           "\n"
           "Options are:\n"
           "\n"
           "NAME=display-name - the name of your game, for display purposes during\n"
           "   installation.  Required.\n"
           "GAM=game-file - the name and location of your compiled TADS game file.\n"
           "   Required.\n"
           "SAVEXT=ext - the filename suffix to use for saved games produced by your\n"
           "   game.  The 'ext' value should not contain a period, and should be\n"
           "   unique to your game (there's no good way to guarantee uniqueness, but\n"
           "   try to use something descriptive).  Required.\n");
    printf("EXE=exe-file - the name of the executable file.  If not provided, the name\n"
           "   of the game file will be used by default, with .GAM changed to .EXE.\n"
           "   Note that this program will ALWAYS build the executable, even if\n"
           "   it already exists, so this parameter should not refer to an existing\n"
           "   file.  Optional.\n"
           "ICON=ico-file - the name of an icon (.ICO) file with an icon to use as\n"
           "   the desktop icon for the game's executable file.\n"
           "CHARLIB=charlib-file - the name of the character map library file.  This\n"
           "   applies only to T3 games.  If not specified, the default library\n"
           "   (charlib.t3r) will be used.  If this is specified, the given library\n"
           "   is bundled into the game executable.\n");
    printf("LICENSE=license-file - the name and location of the text file containing\n"
           "   your license text.  The installer displays this file and will copy it\n"
           "   into the install directory on the player's computer. Optional.\n"
           "PROGDIR=prog-dir - the default program directory to use for installation.\n"
           "   Optional; if this isn't provided, the installer will use\n"
           "   Display-Name by default, using the Display-Name  value from NAME.\n"
           "STARTFOLDER=start-folder - the default Start Menu folder for your game.\n"
           "   Optional; if not provided, the installer will use the NAME setting.\n"
           "FILE=filename - add the given file to the installation file set.  The\n"
           "   file will be installed in the program directory on the player's computer.\n"
           "   Optional.  You can use FILE repeatedly to include additional files.\n"
           "   FILE=filename=install-name installs the file under another name.\n");
    printf("README=readme-file - the name and location of your readme file, if\n"
           "any.  If this file is specified, the installer will display this file\n"
           "after the installation is complete.  Optional.\n"
           "README_TITLE=title - the title to display on the \"Start\" menu for the readme file.  Optional.\n"
           "STARTMENU=\"title\" filename - add the given file to the installation file\n"
           "   set, with a \"Start\" menu item with the given title.  Optional; can be\n"
           "   used repeatedly.\n");
    printf("T3=1 - build executable with the TADS 3 Interpreter.\n"
           "   Optional.  The default is TADS 2.\n");
}

bool IsSpace(char c) {
    return isspace((unsigned char)c) != 0;
}

/* read the options file; returns false on errors (which it reports) */
bool ReadOptions(const char* fname) {
    FILE* fp = fopen(fname, "r");
    if (fp == 0) {
        printf("error: unable to open options file \"%s\"\n", fname);
        return false;
    }
    bool ok = true;
    char buf[4096];
    for (int line = 1; fgets(buf, sizeof(buf), fp) != 0; ++line) {
        size_t len = strlen(buf);
        while (len > 0 && IsSpace(buf[len - 1]))
            buf[--len] = '\0';
        char* p = buf;
        while (IsSpace(*p))
            ++p;
        if (*p == '\0' || *p == '#')
            continue;
        char* eq = strchr(p, '=');
        if (eq == 0) {
            printf("%s: line %d: syntax error - '=' not found\n", fname, line);
            ok = false;
            continue;
        }
        char* kwend = eq;
        while (kwend > p && IsSpace(kwend[-1]))
            --kwend;
        char* val = eq + 1;
        while (IsSpace(*val))
            ++val;
        Option* o = FindOption(p, kwend - p);
        if (o == 0) {
            printf("%s: line %d: unrecognized option '%.*s'\n", fname, line, (int)(kwend - p), p);
            ok = false;
        } else if (!o->values.empty() && !o->repeatable) {
            printf("%s: line %d: redundant option '%.*s'\n", fname, line, (int)(kwend - p), p);
            ok = false;
        } else {
            o->values.push_back(val);
        }
    }
    fclose(fp);
    for (const Option& o : g_options) {
        if (o.required && o.values.empty()) {
            printf("required option '%s' is not specified in options file\n", o.name);
            ok = false;
        }
    }
    return ok;
}

/* ------------------------------------------------------------------------ */
/*
 *   Helpers
 */

/* the name part of a path */
const char* RootName(const char* path) {
    const char* r = path;
    for (const char* p = path; *p != '\0'; ++p) {
        if (*p == '\\' || *p == '/' || *p == ':')
            r = p + 1;
    }
    return r;
}

/* the directory part of a path, with its trailing separator */
std::string DirName(const char* path) {
    return std::string(path, RootName(path) - path);
}

/*
 *   A file's name in the installed file set, from a FILE= style value:
 *   "src=dest" installs src as dest; an absolute path or one starting with
 *   ".." installs the file under its name in the program directory; a
 *   relative path keeps its directories.
 */
std::string InstallName(const std::string& spec, std::string* src) {
    size_t eq = spec.find('=');
    if (eq != std::string::npos) {
        *src = spec.substr(0, eq);
        return spec.substr(eq + 1);
    }
    *src = spec;
    if (spec[0] == '\\' || spec[0] == '/' || (spec.size() > 1 && spec[1] == ':')
        || spec.compare(0, 3, "..\\") == 0 || spec.compare(0, 3, "../") == 0)
        return RootName(spec.c_str());
    std::string name = spec;
    for (char& c : name) {
        if (c == '/')
            c = '\\';
    }
    while (name.compare(0, 2, ".\\") == 0)
        name.erase(0, 2);
    return name;
}

/* a STARTMENU value: "title" file, or just file */
void ParseStartMenu(const std::string& v, std::string* title, std::string* spec) {
    title->clear();
    *spec = v;
    if (v.empty() || v[0] != '"')
        return;
    size_t close = v.find('"', 1);
    if (close == std::string::npos)
        return;
    *title = v.substr(1, close - 1);
    // a title is a file name in the Start Menu
    for (char& c : *title) {
        if (strchr("\\/:*?\"<>|", c) != 0)
            c = ' ';
    }
    size_t p = close + 1;
    while (p < v.size() && IsSpace(v[p]))
        ++p;
    *spec = v.substr(p);
}

/* the options file's text is in the ANSI code page; the installer's in UTF-8 */
std::string AnsiToUtf8(const std::string& s) {
    if (s.empty())
        return s;
    int n = MultiByteToWideChar(CP_ACP, 0, s.data(), (int)s.size(), 0, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_ACP, 0, s.data(), (int)s.size(), &w[0], n);
    int m = WideCharToMultiByte(CP_UTF8, 0, w.data(), n, 0, 0, 0, 0);
    std::string out(m, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), n, &out[0], m, 0, 0);
    return out;
}

/* run a program and wait for it; returns its exit code (2 if it can't run) */
DWORD Run(const std::string& exe, std::string cmdline, bool detached) {
    STARTUPINFOA si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION pi;
    fflush(stdout);
    fflush(stderr);
    if (!CreateProcessA(exe.c_str(), &cmdline[0], 0, 0, TRUE, detached ? CREATE_NO_WINDOW : 0,
            0, 0, &si, &pi)) {
        printf("error: unable to run %s\n", exe.c_str());
        return 2;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 2;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return code;
}

void Put32(std::string* out, uint32_t v) {
    for (int i = 0; i < 4; ++i)
        out->push_back(char((v >> (8 * i)) & 0xff));
}

void Put64(std::string* out, uint64_t v) {
    for (int i = 0; i < 8; ++i)
        out->push_back(char((v >> (8 * i)) & 0xff));
}

/* ------------------------------------------------------------------------ */
/*
 *   Writing the installer
 */

struct InstFile {
    std::string src;   // where it is now
    std::string name;  // its name in the installed file set
};

class Writer {
public:
    explicit Writer(FILE* fp) : mFp(fp) {}

    bool Write(const void* p, size_t n) {
        if (n != 0 && fwrite(p, 1, n, mFp) != n)
            return false;
        mPos += n;
        return true;
    }
    uint64_t Pos() const { return mPos; }

    /* append a file, compressed; returns false on errors (which it reports) */
    bool AddFile(const InstFile& f, uint64_t* size, uint64_t* csize) {
        FILE* in = fopen(f.src.c_str(), "rb");
        if (in == 0) {
            printf("error: unable to open %s\n", f.src.c_str());
            return false;
        }
        z_stream z;
        memset(&z, 0, sizeof(z));
        deflateInit(&z, Z_BEST_COMPRESSION);
        std::vector<unsigned char> ibuf(256 * 1024), obuf(256 * 1024);
        uint64_t start = mPos;
        *size = 0;
        bool ok = true;
        int flush = Z_NO_FLUSH;
        do {
            size_t n = fread(ibuf.data(), 1, ibuf.size(), in);
            if (ferror(in)) {
                printf("error: unable to read %s\n", f.src.c_str());
                ok = false;
                break;
            }
            *size += n;
            flush = feof(in) ? Z_FINISH : Z_NO_FLUSH;
            z.next_in = ibuf.data();
            z.avail_in = (uInt)n;
            do {
                z.next_out = obuf.data();
                z.avail_out = (uInt)obuf.size();
                deflate(&z, flush);
                if (!Write(obuf.data(), obuf.size() - z.avail_out)) {
                    printf("error: unable to write the installer\n");
                    ok = false;
                    break;
                }
            } while (z.avail_out == 0);
        } while (ok && flush != Z_FINISH);
        deflateEnd(&z);
        fclose(in);
        *csize = mPos - start;
        return ok;
    }

private:
    FILE* mFp;
    uint64_t mPos = 0;
};

bool ReadWholeFile(const std::string& fname, std::string* data) {
    FILE* fp = fopen(fname.c_str(), "rb");
    if (fp == 0)
        return false;
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), fp)) != 0)
        data->append(buf, n);
    bool ok = !ferror(fp);
    fclose(fp);
    return ok;
}

/* ------------------------------------------------------------------------ */
/*
 *   The build
 */

int Build(const char* outfile, const std::string& tmpdir, bool detached) {
    // the name of the game's .exe
    std::string exe;
    if (const char* v = Value("EXE")) {
        exe = v;
        if (exe.find_first_of("\\/:") != std::string::npos) {
            printf("error: EXE filename must not contain a path\n");
            return 4;
        }
    } else {
        exe = RootName(Value("GAM"));
        size_t dot = exe.rfind('.');
        if (dot != std::string::npos)
            exe.erase(dot);
        exe += ".EXE";
    }

    // our tools live next to us
    char self[MAX_PATH];
    GetModuleFileNameA(0, self, sizeof(self));
    std::string bindir = DirName(self);

    // build the game's executable
    std::string maketrx = bindir + "MAKETRX32.EXE";
    std::string cmd = "\"" + maketrx + "\" -nologo -html" + (Value("T3") != 0 ? " -t3" : "");
    if (const char* v = Value("ICON"))
        cmd += std::string(" -icon \"") + v + "\"";
    std::string savext = Value("SAVEXT");
    if (!savext.empty() && savext[0] == '.')
        savext.erase(0, 1);
    cmd += " -savext \"" + savext + "\"";
    if (const char* v = Value("CHARLIB"))
        cmd += std::string(" -clib \"") + v + "\"";
    cmd += std::string(" \"") + Value("GAM") + "\"";
    std::string gameexe = tmpdir + "\\" + exe;
    cmd += " \"" + gameexe + "\"";
    printf("[Building stand-alone executable for your game...]\n");
    DWORD rc = Run(maketrx, cmd, detached);
    if (rc != 0)
        return (int)rc;

    // the installed file set: the game, the license, the readme, the Start
    // Menu items' files and the other files
    printf("[Creating install set...]\n");
    std::vector<InstFile> files;
    auto add = [&](const std::string& spec) -> std::string {
        InstFile f;
        f.name = InstallName(spec, &f.src);
        for (const InstFile& g : files) {
            if (_stricmp(g.name.c_str(), f.name.c_str()) == 0)
                return f.name;
        }
        if (GetFileAttributesA(f.src.c_str()) == INVALID_FILE_ATTRIBUTES) {
            // the Workbench always adds the interpreter's help file, which
            // may be missing - don't let that stop the build
            printf("warning: file %s not found - it will not be installed\n", f.src.c_str());
            return f.name;
        }
        files.push_back(f);
        return f.name;
    };
    files.push_back({gameexe, exe});
    std::string license, readme;
    if (const char* v = Value("LICENSE"))
        license = add(v);
    if (const char* v = Value("README"))
        readme = add(v);
    std::vector<std::pair<std::string, std::string>> startmenu;
    for (const std::string& v : Values("STARTMENU")) {
        std::string title, spec;
        ParseStartMenu(v, &title, &spec);
        startmenu.emplace_back(title, add(spec));
    }
    for (const std::string& v : Values("FILE"))
        add(v);

    // the setup information
    std::string info;
    info += std::string("appname=") + Value("NAME") + "\n";
    info += "game\n";
    info += std::string("progdir=") + (Value("PROGDIR") != 0 ? Value("PROGDIR") : Value("NAME"))
        + "\n";
    info += std::string("startfolder=")
        + (Value("STARTFOLDER") != 0 ? Value("STARTFOLDER") : Value("NAME")) + "\n";
    info += "mainexe=" + exe + "\n";
    info += "savesuffix=" + savext + "\n";
    if (license.empty())
        info += "nolicense\n";
    else
        info += "license=" + license + "\n";
    if (!readme.empty())
        info += "readme=" + readme + "\n";
    if (const char* v = Value("README_TITLE"))
        info += std::string("readme_title=") + v + "\n";
    for (const auto& s : startmenu) {
        if (s.first.empty())
            info += "startmenu=" + s.second + "\n";
        else
            info += "startmenu=\"" + s.first + "\"" + s.second + "\n";
    }
    info = AnsiToUtf8(info);

    // the installer: the installer program, then the files
    printf("[Creating installation program...]\n");
    std::string stub;
    std::string stubname = bindir + "setupstub.dat";
    if (!ReadWholeFile(stubname, &stub)) {
        printf("error: unable to read the installer program %s\n", stubname.c_str());
        return 3;
    }
    FILE* fp = fopen(outfile, "wb");
    if (fp == 0) {
        printf("error: unable to create %s\n", outfile);
        return 3;
    }
    Writer w(fp);
    bool ok = w.Write(stub.data(), stub.size());
    std::string index;
    Put32(&index, (uint32_t)info.size());
    index += info;
    Put32(&index, (uint32_t)files.size());
    for (size_t i = 0; ok && i < files.size(); ++i) {
        uint64_t off = w.Pos(), size = 0, csize = 0;
        printf("  %s\n", files[i].name.c_str());
        ok = w.AddFile(files[i], &size, &csize);
        std::string name = AnsiToUtf8(files[i].name);
        index.push_back(char(name.size() & 0xff));
        index.push_back(char(name.size() >> 8));
        index += name;
        Put64(&index, off);
        Put64(&index, size);
        Put64(&index, csize);
    }
    uint64_t index_off = w.Pos();
    std::string trailer;
    Put64(&trailer, index_off);
    Put64(&trailer, stub.size());
    trailer.append(kInstMagic, sizeof(kInstMagic));
    ok = ok && w.Write(index.data(), index.size()) && w.Write(trailer.data(), trailer.size());
    if (fclose(fp) != 0)
        ok = false;
    if (!ok) {
        printf("error: unable to write %s\n", outfile);
        DeleteFileA(outfile);
        return 3;
    }
    printf("[Created %s]\n", outfile);
    return 0;
}

/* remove our temporary directory and what's in it */
void RemoveTempDir(const std::string& dir) {
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((dir + "\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            std::string name = fd.cFileName;
            if (name == "." || name == "..")
                continue;
            std::string path = dir + "\\" + name;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                RemoveTempDir(path);
            else
                DeleteFileA(path.c_str());
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryA(dir.c_str());
}

}  // namespace

int main(int argc, char** argv) {
    printf("TADS MkSetup - builds a Windows installer for a TADS game.\n");
    bool detached = false;
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; ++i) {
        if (_stricmp(argv[i], "-help") == 0) {
            PrintHelp();
            return 0;
        }
        if (_stricmp(argv[i], "-detached") == 0)
            detached = true;
        else
            break;
    }
    if (i + 2 != argc) {
        PrintUsage();
        return 1;
    }
    if (!ReadOptions(argv[i])) {
        printf("Errors occurred parsing the options file - terminating.\n");
        return 2;
    }

    // build in a temporary directory
    char tmp[MAX_PATH];
    GetTempPathA(sizeof(tmp), tmp);
    std::string tmpdir;
    for (unsigned n = GetTickCount();; ++n) {
        char name[MAX_PATH];
        sprintf(name, "%sINST%04X.tmp", tmp, n & 0xffff);
        if (CreateDirectoryA(name, 0)) {
            tmpdir = name;
            break;
        }
        if (GetLastError() != ERROR_ALREADY_EXISTS) {
            printf("error: unable to create temporary directory\n");
            return 1;
        }
    }
    int rc = Build(argv[i + 1], tmpdir, detached);
    RemoveTempDir(tmpdir);
    return rc;
}
