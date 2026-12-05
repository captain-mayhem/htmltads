#include <docsearch.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <commctrl.h>
#endif

namespace fs = std::filesystem;

namespace {

/* ------------------------------------------------------------------------ */
/*
 *   Constants
 */

/* index file header; bump the version when the format or tokenizing changes */
const char kMagic[8] = {'T', 'D', 'S', 'I', 'D', 'X', '0', '1'};

/*
 *   Title words are indexed at positions from here on, so that a phrase never
 *   spans the title and the body, and so that body positions are known.
 */
const uint32_t kTitleBase = 0x80000000u;

/* a title occurrence counts this much more than a body occurrence */
const double kTitleWeight = 4.0;

/* weight of a word variant (stem match) relative to the exact word */
const double kVariantWeight = 0.7;

/* words longer than this are cut for indexing */
const size_t kMaxTermLen = 48;

/* most words a "prefix*" query expands to */
const size_t kMaxPrefixTerms = 500;

/* BM25 parameters */
const double kK1 = 1.2;
const double kB = 0.75;

/* summary size in words: before the match and in all */
const size_t kSummaryLead = 12;
const size_t kSummaryWords = 45;

/* ------------------------------------------------------------------------ */
/*
 *   Text helpers
 */

bool IsWordChar(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'
        || c >= 0x80;
}

char LowerAscii(char c) {
    return (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c;
}

std::string Lower(const std::string& s) {
    std::string r(s);
    for (char& c : r)
        c = LowerAscii(c);
    return r;
}

bool EndsWithNoCase(const std::string& s, const char* suffix) {
    size_t n = strlen(suffix);
    if (s.size() < n)
        return false;
    for (size_t i = 0; i < n; ++i) {
        if (LowerAscii(s[s.size() - n + i]) != suffix[i])
            return false;
    }
    return true;
}

struct Token {
    size_t begin;
    size_t end;
    std::string term;  // lowercase, cut to kMaxTermLen
};

/* split text into words: runs of letters, digits, '_' and non-ASCII bytes */
std::vector<Token> Tokenize(const std::string& text) {
    std::vector<Token> toks;
    size_t i = 0;
    while (i < text.size()) {
        if (!IsWordChar((unsigned char)text[i])) {
            ++i;
            continue;
        }
        size_t b = i;
        while (i < text.size() && IsWordChar((unsigned char)text[i]))
            ++i;
        Token t;
        t.begin = b;
        t.end = i;
        t.term = Lower(text.substr(b, std::min(i - b, kMaxTermLen)));
        toks.push_back(std::move(t));
    }
    return toks;
}

bool IsVowel(char c) {
    return c == 'a' || c == 'e' || c == 'i' || c == 'o' || c == 'u';
}

/*
 *   A light English stemmer: strips plural, -ed and -ing endings, so that
 *   "objects", "object" and "objected" share a stem.  Only used to find word
 *   variants in the index's dictionary, never stored.
 */
std::string Stem(const std::string& w) {
    std::string s(w);
    if (s.size() <= 3)
        return s;
    for (char c : s) {
        if ((unsigned char)c >= 0x80 || (c >= '0' && c <= '9') || c == '_')
            return s;  // identifiers and foreign words stay as they are
    }
    auto ends = [&](const char* suf) { return EndsWithNoCase(s, suf); };
    if (ends("ies") && s.size() > 4) {
        s.replace(s.size() - 3, 3, "y");
    } else if (ends("sses") || ends("shes") || ends("ches") || ends("xes") || ends("zes")) {
        s.resize(s.size() - 2);
    } else if (ends("s") && !ends("ss") && !ends("us") && !ends("is")) {
        s.resize(s.size() - 1);
    } else {
        size_t cut = 0;
        if (ends("ing") && s.size() > 5)
            cut = 3;
        else if (ends("ed") && s.size() > 4)
            cut = 2;
        if (cut != 0) {
            std::string base = s.substr(0, s.size() - cut);
            bool has_vowel = std::any_of(base.begin(), base.end(), IsVowel);
            if (has_vowel) {
                s = base;
                size_t n = s.size();
                // "stopped" -> "stop", but keep "fall", "pass"
                if (n >= 2 && s[n - 1] == s[n - 2] && !IsVowel(s[n - 1]) && s[n - 1] != 'l'
                    && s[n - 1] != 's' && s[n - 1] != 'z')
                    s.resize(n - 1);
            }
        }
    }
    // "object"/"objects" and "parse"/"parsed"/"parsing" meet at "pars"
    if (s.size() > 3 && s.back() == 'e')
        s.pop_back();
    return s;
}

/* ------------------------------------------------------------------------ */
/*
 *   HTML to text
 */

struct Entity {
    const char* name;
    const char* text;
};

const Entity kEntities[] = {
    {"amp", "&"},     {"lt", "<"},      {"gt", ">"},       {"quot", "\""},   {"apos", "'"},
    {"nbsp", " "},    {"ensp", " "},    {"emsp", " "},     {"thinsp", " "},  {"mdash", "--"},
    {"ndash", "-"},   {"minus", "-"},   {"lsquo", "'"},    {"rsquo", "'"},   {"sbquo", "'"},
    {"ldquo", "\""},  {"rdquo", "\""},  {"bdquo", "\""},   {"hellip", "..."}, {"copy", "(c)"},
    {"reg", "(R)"},   {"trade", "(TM)"}, {"times", "x"},   {"middot", " "},  {"bull", "*"},
    {"laquo", "<<"},  {"raquo", ">>"},  {"lsaquo", "<"},   {"rsaquo", ">"},  {"larr", "<-"},
    {"rarr", "->"},   {"harr", "<->"},  {"le", "<="},      {"ge", ">="},     {"ne", "!="},
};

/* decode the entity at src[i] ('&'); appends its text and returns the length used */
size_t DecodeEntity(const std::string& src, size_t i, std::string* out) {
    size_t semi = src.find(';', i);
    if (semi == std::string::npos || semi - i > 10 || semi == i + 1) {
        out->push_back('&');
        return 1;
    }
    std::string name = src.substr(i + 1, semi - i - 1);
    if (name[0] == '#') {
        long code = 0;
        if (name.size() > 1 && (name[1] == 'x' || name[1] == 'X'))
            code = strtol(name.c_str() + 2, 0, 16);
        else
            code = strtol(name.c_str() + 1, 0, 10);
        if (code > 0 && code < 128)
            out->push_back(char(code));
        else if (code == 8211 || code == 8212)
            out->append("-");
        else if (code == 8216 || code == 8217)
            out->append("'");
        else if (code == 8220 || code == 8221)
            out->append("\"");
        else if (code == 8230)
            out->append("...");
        else
            out->push_back(' ');
        return semi - i + 1;
    }
    for (const Entity& e : kEntities) {
        if (name == e.name) {
            out->append(e.text);
            return semi - i + 1;
        }
    }
    if (!std::all_of(name.begin(), name.end(), [](char c) { return isalnum((unsigned char)c); })) {
        out->push_back('&');
        return 1;
    }
    out->push_back(' ');  // some other named entity
    return semi - i + 1;
}

/* tags that don't separate words */
bool IsInlineTag(const std::string& name) {
    static const char* const kInline[] = {"a", "b", "i", "u", "s", "em", "strong", "code", "tt",
        "font", "span", "sup", "sub", "var", "small", "big", "kbd", "samp", "cite", "abbr",
        "acronym", "q", "strike", "basefont"};
    for (const char* t : kInline) {
        if (name == t)
            return true;
    }
    return false;
}

/* append text, collapsing white space */
void AppendText(std::string* out, const char* s, size_t n) {
    for (size_t k = 0; k < n; ++k) {
        char c = s[k];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f') {
            if (!out->empty() && out->back() != ' ')
                out->push_back(' ');
        } else {
            out->push_back(c);
        }
    }
}

/* find the end of the tag starting at src[i] ('<'): the index after its '>' */
size_t SkipTag(const std::string& src, size_t i) {
    char quote = 0;
    for (size_t k = i + 1; k < src.size(); ++k) {
        char c = src[k];
        if (quote != 0) {
            if (c == quote)
                quote = 0;
        } else if (c == '"' || c == '\'') {
            // quotes only count inside attribute values ("=" before them)
            size_t p = k;
            while (p > i && (src[p - 1] == ' ' || src[p - 1] == '\t'))
                --p;
            if (p > i && src[p - 1] == '=')
                quote = c;
        } else if (c == '>') {
            return k + 1;
        }
    }
    return src.size();
}

/* find "</name" (any case) from src[i]; returns its index or npos */
size_t FindCloseTag(const std::string& src, size_t i, const std::string& name) {
    std::string pat = "</" + name;
    for (size_t k = i; k + pat.size() <= src.size(); ++k) {
        if (src[k] != '<')
            continue;
        size_t j = 0;
        while (j < pat.size() && LowerAscii(src[k + j]) == pat[j])
            ++j;
        if (j == pat.size())
            return k;
    }
    return std::string::npos;
}

/* extract the title and the plain text of an HTML document */
void HtmlToText(const std::string& src, std::string* title, std::string* text) {
    title->clear();
    text->clear();
    bool in_title = false;
    size_t i = 0;
    while (i < src.size()) {
        std::string* out = in_title ? title : text;
        char c = src[i];
        if (c == '&') {
            std::string ent;
            i += DecodeEntity(src, i, &ent);
            AppendText(out, ent.data(), ent.size());
            continue;
        }
        if (c != '<') {
            size_t e = i;
            while (e < src.size() && src[e] != '<' && src[e] != '&')
                ++e;
            AppendText(out, src.data() + i, e - i);
            i = e;
            continue;
        }
        // a comment
        if (src.compare(i, 4, "<!--") == 0) {
            size_t e = src.find("-->", i + 4);
            i = (e == std::string::npos) ? src.size() : e + 3;
            AppendText(out, " ", 1);
            continue;
        }
        // a tag?  '<' must be followed by a letter, '/' or '!'
        size_t j = i + 1;
        bool closing = false;
        if (j < src.size() && src[j] == '/') {
            closing = true;
            ++j;
        }
        if (j >= src.size() || !(isalpha((unsigned char)src[j]) || src[j] == '!')) {
            AppendText(out, "<", 1);
            ++i;
            continue;
        }
        std::string name;
        while (j < src.size() && (isalnum((unsigned char)src[j]) || src[j] == '!'))
            name.push_back(LowerAscii(src[j++]));
        i = SkipTag(src, i);
        if (!closing && (name == "script" || name == "style")) {
            size_t e = FindCloseTag(src, i, name);
            i = (e == std::string::npos) ? src.size() : SkipTag(src, e);
        } else if (name == "title") {
            in_title = !closing;
        }
        if (!IsInlineTag(name))
            AppendText(in_title ? title : text, " ", 1);
    }
    // trim
    for (std::string* s : {title, text}) {
        size_t b = s->find_first_not_of(' ');
        size_t e = s->find_last_not_of(' ');
        *s = (b == std::string::npos) ? std::string() : s->substr(b, e - b + 1);
    }
}

bool IsHtmlFile(const std::string& name) {
    return EndsWithNoCase(name, ".htm") || EndsWithNoCase(name, ".html");
}

bool IsIndexedFile(const std::string& name) {
    return IsHtmlFile(name) || EndsWithNoCase(name, ".t");
}

bool ReadFile(const fs::path& p, std::string* data) {
    std::ifstream f(p, std::ios::binary);
    if (!f)
        return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    *data = ss.str();
    return true;
}

/* read a documentation file and get its title and text */
bool LoadDocText(const fs::path& p, std::string* title, std::string* text) {
    std::string data;
    if (!ReadFile(p, &data))
        return false;
    std::string name = p.filename().string();
    if (IsHtmlFile(name)) {
        HtmlToText(data, title, text);
    } else {
        *title = name;
        text->clear();
        AppendText(text, data.data(), data.size());
    }
    return true;
}

/* ------------------------------------------------------------------------ */
/*
 *   The index
 */

struct Doc {
    std::string rel;    // path relative to the root directory
    std::string title;
    uint32_t len = 0;   // body words
};

struct Index {
    uint64_t signature = 0;
    std::vector<Doc> docs;
    /*
     *   word -> postings: for each document containing it, the document's
     *   number (as the difference to the previous one), the number of
     *   positions, then the positions (each as the difference to the
     *   previous one)
     */
    std::map<std::string, std::vector<uint32_t>> terms;
    /* stem -> the words with that stem (built after loading) */
    std::unordered_map<std::string, std::vector<const std::string*>> stems;
    double avg_len = 1;

    void Finish() {
        stems.clear();
        for (auto& t : terms)
            stems[Stem(t.first)].push_back(&t.first);
        double total = 0;
        for (const Doc& d : docs)
            total += d.len;
        avg_len = docs.empty() ? 1 : std::max(1.0, total / docs.size());
    }
};

/* a documentation file found in the directories */
struct FileEntry {
    fs::path path;
    std::string rel;
    uint64_t size;
    int64_t mtime;
};

void HashBytes(uint64_t* h, const void* p, size_t n) {
    const unsigned char* b = (const unsigned char*)p;
    for (size_t i = 0; i < n; ++i) {
        *h ^= b[i];
        *h *= 1099511628211ull;
    }
}

/*
 *   Find the documentation files, and compute the signature of the set: it
 *   changes when a file is added, removed or modified.
 */
std::vector<FileEntry> ScanFiles(const fs::path& root, const char* doc_dirs[], int doc_dir_cnt,
    uint64_t* signature) {
    std::vector<FileEntry> files;
    uint64_t h = 14695981039346656037ull;
    HashBytes(&h, kMagic, sizeof(kMagic));
    for (int d = 0; d < doc_dir_cnt; ++d) {
        if (doc_dirs[d] == 0)
            break;
        fs::path dir = root / doc_dirs[d];
        HashBytes(&h, doc_dirs[d], strlen(doc_dirs[d]) + 1);
        std::error_code ec;
        fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec);
        std::vector<FileEntry> found;
        for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            std::error_code ec2;
            if (!it->is_regular_file(ec2))
                continue;
            std::string name = it->path().filename().string();
            if (!IsIndexedFile(name))
                continue;
            FileEntry e;
            e.path = it->path();
            e.rel = it->path().lexically_relative(root).make_preferred().string();
            e.size = it->file_size(ec2);
            e.mtime = (int64_t)it->last_write_time(ec2).time_since_epoch().count();
            found.push_back(std::move(e));
        }
        // keep a stable order, whatever order the directory listing has
        std::sort(found.begin(), found.end(),
            [](const FileEntry& a, const FileEntry& b) { return a.rel < b.rel; });
        for (const FileEntry& e : found) {
            std::string key = Lower(e.rel);
            HashBytes(&h, key.c_str(), key.size() + 1);
            HashBytes(&h, &e.size, sizeof(e.size));
            HashBytes(&h, &e.mtime, sizeof(e.mtime));
        }
        files.insert(files.end(), found.begin(), found.end());
    }
    *signature = h ^ files.size();
    return files;
}

/* receives the build's progress: the file being scanned, and how many are done */
class BuildProgress {
public:
    virtual ~BuildProgress() {}
    virtual void Scanning(const FileEntry& f, size_t done, size_t total) = 0;
};

void BuildIndex(const std::vector<FileEntry>& files, Index* idx, BuildProgress* progress) {
    // word -> (doc, positions) while building
    std::unordered_map<std::string, std::vector<std::pair<uint32_t, std::vector<uint32_t>>>> acc;
    for (size_t i = 0; i < files.size(); ++i) {
        const FileEntry& f = files[i];
        if (progress != 0)
            progress->Scanning(f, i, files.size());
        std::string title, text;
        if (!LoadDocText(f.path, &title, &text))
            continue;
        uint32_t doc = (uint32_t)idx->docs.size();
        Doc d;
        d.rel = f.rel;
        d.title = title;
        auto add = [&](const std::vector<Token>& toks, uint32_t base) {
            for (size_t k = 0; k < toks.size(); ++k) {
                auto& list = acc[toks[k].term];
                if (list.empty() || list.back().first != doc)
                    list.emplace_back(doc, std::vector<uint32_t>());
                list.back().second.push_back(base + (uint32_t)k);
            }
        };
        std::vector<Token> body = Tokenize(text);
        d.len = (uint32_t)std::min<size_t>(body.size(), kTitleBase - 1);
        if (body.size() >= kTitleBase)
            body.resize(kTitleBase - 1);
        add(body, 0);
        add(Tokenize(title), kTitleBase);
        idx->docs.push_back(std::move(d));
    }
    for (auto& t : acc) {
        std::vector<uint32_t>& out = idx->terms[t.first];
        uint32_t prev_doc = 0;
        for (auto& dp : t.second) {
            out.push_back(dp.first - prev_doc);
            prev_doc = dp.first;
            out.push_back((uint32_t)dp.second.size());
            uint32_t prev = 0;
            for (uint32_t p : dp.second) {
                out.push_back(p - prev);
                prev = p;
            }
        }
    }
    idx->Finish();
}

/* index file I/O: unsigned numbers as variable length integers */
void PutVar(std::string* out, uint64_t v) {
    while (v >= 0x80) {
        out->push_back(char((v & 0x7f) | 0x80));
        v >>= 7;
    }
    out->push_back(char(v));
}

void PutStr(std::string* out, const std::string& s) {
    PutVar(out, s.size());
    out->append(s);
}

struct Reader {
    const std::string& data;
    size_t pos = 0;
    bool ok = true;

    explicit Reader(const std::string& d) : data(d) {}

    uint64_t Var() {
        uint64_t v = 0;
        for (int shift = 0; shift < 64; shift += 7) {
            if (pos >= data.size()) {
                ok = false;
                return 0;
            }
            unsigned char b = (unsigned char)data[pos++];
            v |= uint64_t(b & 0x7f) << shift;
            if ((b & 0x80) == 0)
                return v;
        }
        ok = false;
        return 0;
    }

    std::string Str() {
        uint64_t n = Var();
        if (!ok || n > data.size() - pos) {
            ok = false;
            return std::string();
        }
        std::string s = data.substr(pos, (size_t)n);
        pos += (size_t)n;
        return s;
    }
};

bool LoadIndexFile(const char* fname, Index* idx) {
    std::string data;
    if (fname == 0 || fname[0] == '\0' || !ReadFile(fs::path(fname), &data))
        return false;
    if (data.size() < sizeof(kMagic) || memcmp(data.data(), kMagic, sizeof(kMagic)) != 0)
        return false;
    Reader r(data);
    r.pos = sizeof(kMagic);
    idx->signature = r.Var();
    uint64_t ndocs = r.Var();
    if (!r.ok || ndocs > data.size())
        return false;
    idx->docs.resize((size_t)ndocs);
    for (Doc& d : idx->docs) {
        d.rel = r.Str();
        d.title = r.Str();
        d.len = (uint32_t)r.Var();
    }
    uint64_t nterms = r.Var();
    if (!r.ok || nterms > data.size())
        return false;
    for (uint64_t t = 0; t < nterms && r.ok; ++t) {
        std::string term = r.Str();
        uint64_t n = r.Var();
        if (!r.ok || n > data.size() - r.pos)
            return false;
        std::vector<uint32_t>& v = idx->terms[term];
        v.resize((size_t)n);
        for (uint32_t& x : v)
            x = (uint32_t)r.Var();
    }
    if (!r.ok || r.pos != data.size())
        return false;
    idx->Finish();
    return true;
}

/* write the index file; returns false on failure */
bool SaveIndexFile(const char* fname, const Index& idx) {
    if (fname == 0 || fname[0] == '\0')
        return false;
    std::string out(kMagic, sizeof(kMagic));
    PutVar(&out, idx.signature);
    PutVar(&out, idx.docs.size());
    for (const Doc& d : idx.docs) {
        PutStr(&out, d.rel);
        PutStr(&out, d.title);
        PutVar(&out, d.len);
    }
    PutVar(&out, idx.terms.size());
    for (const auto& t : idx.terms) {
        PutStr(&out, t.first);
        PutVar(&out, t.second.size());
        for (uint32_t x : t.second)
            PutVar(&out, x);
    }
    // write a temporary file, then replace the index with it
    fs::path dest(fname);
    std::error_code ec;
    fs::create_directories(dest.parent_path(), ec);
    fs::path tmp = dest;
    tmp += ".tmp" + std::to_string(std::random_device()() & 0xffff);
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f)
            return false;
        f.write(out.data(), out.size());
        f.close();
        if (!f) {
            fs::remove(tmp, ec);
            return false;
        }
    }
    fs::rename(tmp, dest, ec);
    if (ec) {
        std::error_code ec2;
        fs::remove(tmp, ec2);
        return false;
    }
    return true;
}

/* ------------------------------------------------------------------------ */
/*
 *   User interface while building the index, as in the original
 *   docsearch.dll: before the first build, ask whether to build it; while
 *   building, show a window with the file being scanned; report a failed
 *   build.  The original's messages are kept word for word.
 */

#ifdef _WIN32

const char kUiCaption[] = "TADS Doc Search";

const char kAskBuildText[] =
    "Before the search engine can perform your query, it must perform a one-time scan of the "
    "documentation to build an index.  This could take a few minutes, and the index file will "
    "consume a few megabytes on your hard disk. Is it okay to proceed with this?";

const char kBuildErrorText[] =
    "The search engine ran into a problem building the index. This probably indicates either an "
    "installation problem, or a bug in the search engine. You might try re-installing; if that "
    "doesn't help, you might need to report this as a bug.\r\n\r\n"
    "(Details from search engine: ";

/* ask whether to build the index; returns true for yes */
bool AskBuild() {
    return MessageBoxA(0, kAskBuildText, kUiCaption, MB_YESNO | MB_ICONQUESTION | MB_TASKMODAL)
        == IDYES;
}

void ShowBuildError(const std::string& details) {
    std::string msg = kBuildErrorText + details + ")";
    MessageBoxA(0, msg.c_str(), kUiCaption, MB_OK | MB_ICONERROR | MB_TASKMODAL);
}

/*
 *   The "Building Index" window.  It runs its own thread, since the build
 *   runs on the caller's thread without processing messages.  It has no
 *   owner window: the dialog would disable its owner, which means sending
 *   messages to the caller's thread, which is busy building (a deadlock when
 *   the build ends and waits for the window to close).
 */
class ProgressWindow : public BuildProgress {
public:
    explicit ProgressWindow(size_t total) {
        mState.total = total;
        BuildTemplate();
        mThread = std::thread([this]() {
            INITCOMMONCONTROLSEX icc = {sizeof(icc), ICC_PROGRESS_CLASS};
            InitCommonControlsEx(&icc);
            HMODULE mod = 0;
            GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
                    | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                (LPCSTR)&DialogProc, &mod);
            DialogBoxIndirectParamA(mod, (LPCDLGTEMPLATEA)mTemplate.data(), 0, DialogProc,
                (LPARAM)&mState);
        });
    }

    ~ProgressWindow() {
        {
            std::lock_guard<std::mutex> lock(mState.mutex);
            mState.close = true;
        }
        mThread.join();
    }

    void Scanning(const FileEntry& f, size_t done, size_t total) override {
        std::lock_guard<std::mutex> lock(mState.mutex);
        mState.file = fs::path(f.path).make_preferred().string();
        mState.done = done;
        mState.total = total;
        mState.changed = true;
    }

private:
    static const int kIdFile = 102;
    static const int kIdBar = 103;
    static const UINT_PTR kTimer = 1;

    /* shared between the building thread and the window's thread */
    struct State {
        std::mutex mutex;
        std::string file;
        size_t done = 0;
        size_t total = 0;
        bool changed = false;
        bool close = false;
    };

    /* the window polls the state, so the building thread never waits for it */
    static INT_PTR CALLBACK DialogProc(HWND dlg, UINT msg, WPARAM wparam, LPARAM lparam) {
        State* st = (State*)GetWindowLongPtrA(dlg, DWLP_USER);
        switch (msg) {
        case WM_INITDIALOG:
            SetWindowLongPtrA(dlg, DWLP_USER, lparam);
            st = (State*)lparam;
            {
                std::lock_guard<std::mutex> lock(st->mutex);
                SendDlgItemMessageA(dlg, kIdBar, PBM_SETRANGE32, 0, (LPARAM)st->total);
            }
            SetTimer(dlg, kTimer, 50, 0);
            SetForegroundWindow(dlg);
            return TRUE;
        case WM_TIMER:
            if (wparam == kTimer && st != 0) {
                std::string file;
                size_t done = 0;
                size_t total = 0;
                bool changed = false;
                {
                    std::lock_guard<std::mutex> lock(st->mutex);
                    if (st->close) {
                        KillTimer(dlg, kTimer);
                        EndDialog(dlg, 0);
                        return TRUE;
                    }
                    if (st->changed) {
                        file = st->file;
                        done = st->done;
                        total = st->total;
                        changed = true;
                        st->changed = false;
                    }
                }
                if (changed) {
                    SetDlgItemTextA(dlg, kIdFile, file.c_str());
                    SendDlgItemMessageA(dlg, kIdBar, PBM_SETRANGE32, 0, (LPARAM)total);
                    SendDlgItemMessageA(dlg, kIdBar, PBM_SETPOS, (WPARAM)done, 0);
                }
            }
            return TRUE;
        case WM_CLOSE:
            // the build can't be cancelled
            return TRUE;
        }
        return FALSE;
    }

    /* the dialog template, in memory (the DLL has no resources) */
    void Put(WORD w) { mTemplate.push_back(w); }
    void PutDword(DWORD d) {
        Put(LOWORD(d));
        Put(HIWORD(d));
    }
    void PutStr(const char* s) {
        for (; *s != '\0'; ++s)
            Put((WORD)(unsigned char)*s);
        Put(0);
    }
    void PutItem(DWORD style, short x, short y, short cx, short cy, WORD id, const char* cls,
        WORD atom, const char* text) {
        if (mTemplate.size() % 2 != 0)
            Put(0);  // DWORD alignment
        PutDword(style | WS_CHILD | WS_VISIBLE);
        PutDword(0);
        Put((WORD)x);
        Put((WORD)y);
        Put((WORD)cx);
        Put((WORD)cy);
        Put(id);
        if (cls != 0) {
            PutStr(cls);
        } else {
            Put(0xFFFF);
            Put(atom);
        }
        PutStr(text);
        Put(0);  // no creation data
    }
    void BuildTemplate() {
        // the original's layout, with a progress bar in place of its animation
        PutDword(WS_POPUP | WS_CAPTION | DS_MODALFRAME | DS_CENTER | DS_SETFONT);
        PutDword(0);
        Put(3);  // controls
        Put(0);
        Put(0);
        Put(300);
        Put(62);
        Put(0);  // no menu
        Put(0);  // default class
        PutStr("Building Index");
        Put(8);
        PutStr("MS Shell Dlg");
        const WORD kStatic = 0x0082;
        PutItem(SS_LEFT, 10, 10, 280, 10, 0xFFFF, 0, kStatic, "Scanning File:");
        PutItem(SS_LEFT | SS_NOPREFIX | SS_PATHELLIPSIS, 10, 22, 280, 10, kIdFile, 0, kStatic,
            "Initializing");
        PutItem(0, 10, 40, 280, 10, kIdBar, PROGRESS_CLASSA, 0, "");
    }

    State mState;
    std::vector<WORD> mTemplate;
    std::thread mThread;
};

std::unique_ptr<BuildProgress> ShowProgress(size_t total) {
    return std::unique_ptr<BuildProgress>(new ProgressWindow(total));
}

#else

bool AskBuild() {
    return true;
}

void ShowBuildError(const std::string&) {}

std::unique_ptr<BuildProgress> ShowProgress(size_t) {
    return std::unique_ptr<BuildProgress>();
}

#endif

/* ------------------------------------------------------------------------ */
/*
 *   The index in use, kept between searches
 */

std::mutex g_mutex;
std::shared_ptr<Index> g_index;
std::string g_index_root;

/*
 *   Get the index for the documentation, loading or building it as needed.
 *   Returns null when there's no index: no documentation, the user declined
 *   to build it, or the build failed.
 */
std::shared_ptr<Index> GetIndex(const char* indexfile, const fs::path& root, const char* doc_dirs[],
    int doc_dir_cnt) {
    uint64_t sig = 0;
    std::vector<FileEntry> files = ScanFiles(root, doc_dirs, doc_dir_cnt, &sig);
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_index && g_index->signature == sig && g_index_root == root.string())
        return g_index;
    auto idx = std::make_shared<Index>();
    if (!LoadIndexFile(indexfile, idx.get()) || idx->signature != sig) {
        if (files.empty())
            return std::shared_ptr<Index>();
        // the first build takes a while, so ask first (as the original did);
        // a rebuild for changed documentation just goes ahead
        std::error_code ec;
        bool have_file = indexfile != 0 && indexfile[0] != '\0' && fs::exists(indexfile, ec);
        if (!have_file && !AskBuild())
            return std::shared_ptr<Index>();
        idx = std::make_shared<Index>();
        idx->signature = sig;
        std::string error;
        {
            std::unique_ptr<BuildProgress> progress = ShowProgress(files.size());
            try {
                BuildIndex(files, idx.get(), progress.get());
            } catch (const std::exception& e) {
                error = e.what();
            } catch (...) {
                error = "unknown error";
            }
        }
        if (!error.empty()) {
            ShowBuildError(error);
            return std::shared_ptr<Index>();
        }
        // without the file, the index still serves this session's searches
        if (!SaveIndexFile(indexfile, *idx))
            ShowBuildError("error writing index file");
    }
    g_index = idx;
    g_index_root = root.string();
    return idx;
}

/* ------------------------------------------------------------------------ */
/*
 *   Queries
 */

struct QueryWord {
    std::string text;  // lowercase
    bool prefix = false;
};

struct Clause {
    std::vector<QueryWord> words;  // more than one: a phrase
    bool exact = false;            // no word variants
    bool exclude = false;
};

bool IsStopWord(const std::string& w) {
    static const char* const kStop[] = {"a", "an", "and", "are", "as", "at", "be", "by", "for",
        "from", "in", "is", "it", "of", "on", "or", "the", "to", "with"};
    for (const char* s : kStop) {
        if (w == s)
            return true;
    }
    return false;
}

std::vector<Clause> ParseQuery(const std::string& q) {
    std::vector<Clause> clauses;
    size_t i = 0;
    while (i < q.size()) {
        if (q[i] == ' ' || q[i] == '\t') {
            ++i;
            continue;
        }
        Clause c;
        if (q[i] == '-' && i + 1 < q.size() && q[i + 1] != ' ') {
            c.exclude = true;
            ++i;
        }
        std::string part;
        if (q[i] == '"') {
            size_t e = q.find('"', i + 1);
            if (e == std::string::npos)
                e = q.size();
            part = q.substr(i + 1, e - i - 1);
            i = e + 1;
            c.exact = true;
        } else {
            size_t e = i;
            while (e < q.size() && q[e] != ' ' && q[e] != '\t')
                ++e;
            part = q.substr(i, e - i);
            i = e;
        }
        std::vector<Token> toks = Tokenize(part);
        for (const Token& t : toks) {
            QueryWord w;
            w.text = t.term;
            w.prefix = t.end < part.size() && part[t.end] == '*';
            c.words.push_back(w);
        }
        if (!c.words.empty())
            clauses.push_back(c);
    }
    // drop single stop words, unless that's all there is
    auto is_stop = [](const Clause& c) {
        return !c.exclude && c.words.size() == 1 && !c.words[0].prefix
            && IsStopWord(c.words[0].text);
    };
    bool any_other = std::any_of(clauses.begin(), clauses.end(),
        [&](const Clause& c) { return !c.exclude && !is_stop(c); });
    if (any_other)
        clauses.erase(std::remove_if(clauses.begin(), clauses.end(), is_stop), clauses.end());
    return clauses;
}

/* a dictionary word a query word matches, with its weight */
struct Expansion {
    const std::string* term;
    const std::vector<uint32_t>* postings;
    double weight;
};

std::vector<Expansion> Expand(const Index& idx, const QueryWord& w, bool exact) {
    std::vector<Expansion> out;
    if (w.prefix) {
        for (auto it = idx.terms.lower_bound(w.text);
             it != idx.terms.end() && it->first.compare(0, w.text.size(), w.text) == 0
             && out.size() < kMaxPrefixTerms;
             ++it)
            out.push_back({&it->first, &it->second, 1.0});
        return out;
    }
    auto it = idx.terms.find(w.text);
    if (it != idx.terms.end())
        out.push_back({&it->first, &it->second, 1.0});
    if (!exact) {
        auto st = idx.stems.find(Stem(w.text));
        if (st != idx.stems.end()) {
            for (const std::string* t : st->second) {
                if (*t != w.text) {
                    auto ti = idx.terms.find(*t);
                    out.push_back({&ti->first, &ti->second, kVariantWeight});
                }
            }
        }
    }
    return out;
}

/* a clause's matches in one document */
struct Hits {
    std::vector<uint32_t> pos;  // sorted; start positions for a phrase
    double tf = 0;              // weighted occurrence count
};

typedef std::unordered_map<uint32_t, Hits> DocHits;

double PositionWeight(uint32_t p) {
    return p >= kTitleBase ? kTitleWeight : 1.0;
}

DocHits WordHits(const std::vector<Expansion>& exps) {
    DocHits hits;
    for (const Expansion& e : exps) {
        const std::vector<uint32_t>& v = *e.postings;
        uint32_t doc = 0;
        size_t k = 0;
        while (k + 1 < v.size()) {
            doc += v[k];
            uint32_t n = v[k + 1];
            k += 2;
            Hits& h = hits[doc];
            uint32_t p = 0;
            for (uint32_t j = 0; j < n && k < v.size(); ++j, ++k) {
                p += v[k];
                h.pos.push_back(p);
                h.tf += e.weight * PositionWeight(p);
            }
        }
    }
    for (auto& h : hits) {
        std::sort(h.second.pos.begin(), h.second.pos.end());
        h.second.pos.erase(std::unique(h.second.pos.begin(), h.second.pos.end()), h.second.pos.end());
    }
    return hits;
}

DocHits ClauseHits(const Index& idx, const Clause& c, std::set<std::string>* highlight) {
    std::vector<DocHits> words;
    for (const QueryWord& w : c.words) {
        std::vector<Expansion> exps = Expand(idx, w, c.exact || c.words.size() > 1);
        if (highlight != 0) {
            for (const Expansion& e : exps)
                highlight->insert(*e.term);
        }
        words.push_back(WordHits(exps));
    }
    if (words.size() == 1)
        return std::move(words[0]);
    // a phrase: the words at consecutive positions
    DocHits out;
    for (auto& first : words[0]) {
        Hits h;
        for (uint32_t p : first.second.pos) {
            bool all = true;
            for (size_t i = 1; i < words.size() && all; ++i) {
                auto it = words[i].find(first.first);
                all = it != words[i].end()
                    && std::binary_search(it->second.pos.begin(), it->second.pos.end(), p + (uint32_t)i);
            }
            if (all) {
                h.pos.push_back(p);
                h.tf += PositionWeight(p);
            }
        }
        if (!h.pos.empty())
            out[first.first] = std::move(h);
    }
    return out;
}

/* ------------------------------------------------------------------------ */
/*
 *   Results
 */

struct Result {
    uint32_t doc;
    double score;
    uint32_t pos;     // body position for the summary
    double pos_idf;   // idf of the clause 'pos' comes from
    bool details_done = false;
    std::string fname;
    std::string title;
    std::string summary;
};

void HtmlEncode(std::string* out, const char* s, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        switch (s[i]) {
            case '&': out->append("&amp;"); break;
            case '<': out->append("&lt;"); break;
            case '>': out->append("&gt;"); break;
            case '"': out->append("&quot;"); break;
            default: out->push_back(s[i]); break;
        }
    }
}

/* an HTML excerpt of the text around word 'pos', with the query's words in bold */
std::string MakeSummary(const std::string& text, uint32_t pos, const std::set<std::string>& highlight) {
    std::vector<Token> toks = Tokenize(text);
    if (toks.empty())
        return std::string();
    size_t first = pos >= toks.size() ? 0 : pos;
    first = first > kSummaryLead ? first - kSummaryLead : 0;
    size_t last = std::min(toks.size(), first + kSummaryWords);
    size_t b = first == 0 ? 0 : toks[first].begin;
    size_t e = last == toks.size() ? text.size() : toks[last - 1].end;
    std::string out;
    if (first > 0)
        out.append("... ");
    size_t at = b;
    for (size_t k = first; k < last; ++k) {
        const Token& t = toks[k];
        if (highlight.count(t.term) == 0)
            continue;
        HtmlEncode(&out, text.data() + at, t.begin - at);
        out.append("<b>");
        HtmlEncode(&out, text.data() + t.begin, t.end - t.begin);
        out.append("</b>");
        at = t.end;
    }
    HtmlEncode(&out, text.data() + at, e - at);
    if (last < toks.size())
        out.append(" ...");
    return out;
}

}  // namespace

struct docsearch_result_list_t {
    std::shared_ptr<Index> index;
    std::string root;
    std::vector<Result> results;
    std::set<std::string> highlight;
};

int docsearch_available() {
    return 1;
}

docsearch_result_list docsearch_execute(int flags, const char* query, int* count, const char* indexfile,
    const char* dir, const char* doc_dirs[], int doc_dir_cnt) {
    (void)flags;
    if (count != 0)
        *count = 0;
    if (query == 0 || dir == 0 || doc_dirs == 0)
        return 0;
    try {
        std::vector<Clause> clauses = ParseQuery(query);
        if (std::none_of(clauses.begin(), clauses.end(), [](const Clause& c) { return !c.exclude; }))
            return 0;

        fs::path root(dir);
        std::unique_ptr<docsearch_result_list_t> lst(new docsearch_result_list_t);
        lst->index = GetIndex(indexfile, root, doc_dirs, doc_dir_cnt);
        if (!lst->index)
            return 0;
        lst->root = dir;
        const Index& idx = *lst->index;
        double ndocs = (double)idx.docs.size();

        // documents matching every clause, with their scores
        std::unordered_map<uint32_t, Result> found;
        std::unordered_set<uint32_t> excluded;
        bool first = true;
        for (const Clause& c : clauses) {
            DocHits hits = ClauseHits(idx, c, c.exclude ? 0 : &lst->highlight);
            if (c.exclude) {
                for (auto& h : hits)
                    excluded.insert(h.first);
                continue;
            }
            double df = (double)hits.size();
            double idf = std::log(1.0 + (ndocs - df + 0.5) / (df + 0.5));
            std::unordered_map<uint32_t, Result> next;
            for (auto& h : hits) {
                Result r;
                if (first) {
                    r.doc = h.first;
                    r.score = 0;
                    r.pos = 0;
                    r.pos_idf = -1;
                } else {
                    auto it = found.find(h.first);
                    if (it == found.end())
                        continue;
                    r = it->second;
                }
                double len = idx.docs[h.first].len;
                double tf = h.second.tf;
                r.score += idf * tf * (kK1 + 1) / (tf + kK1 * (1 - kB + kB * len / idx.avg_len));
                // the summary shows the rarest clause's first body match
                if (idf > r.pos_idf && h.second.pos.front() < kTitleBase) {
                    r.pos = h.second.pos.front();
                    r.pos_idf = idf;
                }
                next.emplace(h.first, r);
            }
            found.swap(next);
            first = false;
        }

        for (auto& f : found) {
            if (excluded.count(f.first) == 0)
                lst->results.push_back(f.second);
        }
        std::sort(lst->results.begin(), lst->results.end(), [&](const Result& a, const Result& b) {
            if (a.score != b.score)
                return a.score > b.score;
            return idx.docs[a.doc].rel < idx.docs[b.doc].rel;
        });
        if (count != 0)
            *count = (int)lst->results.size();
        return lst.release();
    } catch (...) {
        if (count != 0)
            *count = 0;
        return 0;
    }
}

int docsearch_get_details(docsearch_result_list lst, int i, docsearch_details* d) {
    if (lst == 0 || d == 0 || i < 0 || (size_t)i >= lst->results.size())
        return 0;
    try {
        Result& r = lst->results[i];
        if (!r.details_done) {
            const Doc& doc = lst->index->docs[r.doc];
            fs::path p = fs::path(lst->root) / doc.rel;
            r.fname = p.make_preferred().string();
            r.title.clear();
            HtmlEncode(&r.title, doc.title.data(), doc.title.size());
            std::string title, text;
            if (LoadDocText(p, &title, &text))
                r.summary = MakeSummary(text, r.pos, lst->highlight);
            r.details_done = true;
        }
        d->fname = r.fname.c_str();
        d->title = r.title.c_str();
        d->summary = r.summary.c_str();
        return 1;
    } catch (...) {
        return 0;
    }
}

void docsearch_free_list(docsearch_result_list lst) {
    delete lst;
}
