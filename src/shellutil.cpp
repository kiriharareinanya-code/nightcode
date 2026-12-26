#include "shellutil.hpp"

#include <algorithm>
#include <cctype>
#include <cwctype>
#include <map>

#include "Scintilla.h"
#include "icons.hpp"
#include "json.hpp"

namespace nc::shell {
namespace {

std::vector<std::vector<BYTE>> g_fontBuffers;
std::map<std::string, std::string> g_setiByExtension;
std::map<std::string, std::string> g_setiByFileName;
std::map<std::string, std::string> g_setiByLanguage;
std::string g_setiFileDef = "file";
std::string g_setiFolderDef = "folder";

}  // namespace

std::string narrow(const std::wstring &w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr,
                                      0, nullptr, nullptr);
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), n, nullptr,
                        nullptr);
    return out;
}

std::wstring widen(const std::string &s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr,
                                      0);
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

int byteToUtf16(const std::string &utf8, int byteOffset) {
    int units = 0;
    int bytes = 0;
    while (bytes < byteOffset && bytes < static_cast<int>(utf8.size())) {
        const unsigned char lead = static_cast<unsigned char>(utf8[static_cast<size_t>(bytes)]);
        int length = 1;
        if ((lead & 0xE0) == 0xC0) {
            length = 2;
        } else if ((lead & 0xF0) == 0xE0) {
            length = 3;
        } else if ((lead & 0xF8) == 0xF0) {
            length = 4;
        }
        units += (length == 4) ? 2 : 1;
        bytes += length;
    }
    return units;
}

int utf16ToByte(const std::string &utf8, int utf16Offset) {
    int units = 0;
    int bytes = 0;
    while (units < utf16Offset && bytes < static_cast<int>(utf8.size())) {
        const unsigned char lead = static_cast<unsigned char>(utf8[static_cast<size_t>(bytes)]);
        int length = 1;
        if ((lead & 0xE0) == 0xC0) {
            length = 2;
        } else if ((lead & 0xF0) == 0xE0) {
            length = 3;
        } else if ((lead & 0xF8) == 0xF0) {
            length = 4;
        }
        units += (length == 4) ? 2 : 1;
        bytes += length;
    }
    return bytes;
}

const wchar_t *eolName(int eol) {
    switch (eol) {
        case 1: return L"CRLF";
        case 2: return L"CR";
        default: return L"LF";
    }
}

int eolScintillaMode(int eol) {
    switch (eol) {
        case 1: return SC_EOL_CRLF;
        case 2: return SC_EOL_CR;
        default: return SC_EOL_LF;
    }
}

int detectEol(const char *data, size_t length) {
    for (size_t i = 0; i < length; ++i) {
        if (data[i] == '\n') return (i > 0 && data[i - 1] == '\r') ? 1 : 0;
        if (data[i] == '\r') return (i + 1 < length && data[i + 1] == '\n') ? 1 : 2;
    }
    return 0;
}

std::wstring lowerExtension(const std::wstring &path) {
    const size_t slash = path.find_last_of(L"\\/");
    const size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash)) return {};
    std::wstring extension = path.substr(dot + 1);
    std::transform(extension.begin(), extension.end(), extension.begin(), towlower);
    return extension;
}

std::wstring lowerPathKey(const std::wstring &path) {
    std::wstring key = path;
    for (wchar_t &c : key) {
        if (c == L'/') c = L'\\';
        else c = static_cast<wchar_t>(towlower(c));
    }
    return key;
}

bool isImageViewerPath(const std::wstring &path) {
    static const wchar_t *const kExtensions[] = {
        L"png", L"jpg", L"jpeg", L"jpe", L"gif", L"bmp", L"dib", L"ico", L"tif", L"tiff",
        L"webp"};
    const std::wstring extension = lowerExtension(path);
    for (const wchar_t *candidate : kExtensions) {
        if (extension == candidate) return true;
    }
    return false;
}

bool isBinaryExtension(const std::wstring &path) {
    static const wchar_t *const kExtensions[] = {
        L"exe",  L"dll",  L"lib",  L"obj",  L"o",    L"a",     L"so",   L"class",
        L"jar",  L"pyc",  L"pdb",  L"zip",  L"7z",   L"rar",   L"gz",   L"tgz",
        L"bz2",  L"xz",   L"zst",  L"pdf",  L"bin",  L"dat",   L"db",   L"sqlite",
        L"docx", L"xlsx", L"pptx", L"ttf",  L"otf",  L"woff",  L"woff2", L"mp3",
        L"mp4",  L"mkv",  L"wav",  L"flac", L"psd",  L"blend", L"dmp",  L"rom"};
    const std::wstring extension = lowerExtension(path);
    for (const wchar_t *candidate : kExtensions) {
        if (extension == candidate) return true;
    }
    return false;
}

bool looksBinaryBlob(const std::string &text) {
    const size_t limit = std::min<size_t>(text.size(), 8192);
    for (size_t i = 0; i < limit; ++i) {
        if (text[i] == '\0') return true;
    }
    return false;
}

std::string readTextFile(const std::wstring &path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    LARGE_INTEGER size{};
    GetFileSizeEx(file, &size);
    if (size.QuadPart < 0 || size.QuadPart > (1LL << 30)) {
        CloseHandle(file);
        return {};
    }
    std::string data(static_cast<size_t>(size.QuadPart), '\0');
    DWORD read = 0;
    if (!data.empty()) ReadFile(file, data.data(), static_cast<DWORD>(data.size()), &read, nullptr);
    CloseHandle(file);
    data.resize(read);
    return data;
}

bool readWholeFile(const std::wstring &path, std::vector<char> *out) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 || size.QuadPart > (1LL << 31)) {
        CloseHandle(file);
        return false;
    }
    out->resize(static_cast<size_t>(size.QuadPart));
    DWORD read = 0;
    const BOOL ok = out->empty() ||
                    ReadFile(file, out->data(), static_cast<DWORD>(out->size()), &read, nullptr);
    CloseHandle(file);
    return ok && read == out->size();
}

bool writeFileAtomic(const std::wstring &path, const std::string &content, std::wstring *error) {
    const std::wstring temporary = path + L".nightcode-restore";
    HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        if (error) *error = L"cannot create " + path;
        return false;
    }
    DWORD written = 0;
    const bool ok = content.empty() ||
                    (WriteFile(file, content.data(), static_cast<DWORD>(content.size()), &written,
                               nullptr) &&
                     written == content.size());
    CloseHandle(file);
    if (!ok) {
        DeleteFileW(temporary.c_str());
        if (error) *error = L"cannot write " + path;
        return false;
    }
    if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(temporary.c_str());
        if (error) *error = L"cannot replace " + path;
        return false;
    }
    return true;
}

std::wstring shortCommitText(const std::wstring &hash) {
    return hash.size() > 7 ? hash.substr(0, 7) : hash;
}

std::wstring shortTimelineRef(const std::wstring &ref) {
    if (ref.size() > 8 && ref.back() == L'^') return ref.substr(0, 8) + L"^";
    return ref.size() > 8 ? ref.substr(0, 8) : ref;
}

Rgba blendColor(Rgba foreground, Rgba background) {
    const int alpha = foreground.a;
    if (alpha >= 255) return foreground;
    auto mix = [alpha](uint8_t f, uint8_t b) {
        return static_cast<uint8_t>((f * alpha + b * (255 - alpha) + 127) / 255);
    };
    return Rgba{mix(foreground.r, background.r), mix(foreground.g, background.g),
                mix(foreground.b, background.b), 255};
}

COLORREF blendTintOver(Rgba bg, int r, int g, int b, int alpha) {
    const int a = std::clamp(alpha, 0, 255);
    const auto mix = [a](int top, int bottom) {
        return static_cast<BYTE>((top * a + bottom * (255 - a) + 127) / 255);
    };
    return RGB(mix(r, bg.r), mix(g, bg.g), mix(b, bg.b));
}

bool loadPrivateFont(const std::wstring &path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;

    LARGE_INTEGER size{};
    GetFileSizeEx(file, &size);
    if (size.QuadPart <= 0) {
        CloseHandle(file);
        return false;
    }

    std::vector<BYTE> data(static_cast<size_t>(size.QuadPart));
    DWORD read = 0;
    const BOOL ok = ReadFile(file, data.data(), static_cast<DWORD>(data.size()), &read, nullptr);
    CloseHandle(file);
    if (!ok || read != data.size()) return false;

    DWORD installed = 0;
    if (!AddFontMemResourceEx(data.data(), static_cast<DWORD>(data.size()), nullptr, &installed)) {
        return false;
    }
    g_fontBuffers.push_back(std::move(data));
    return true;
}

bool loadSetiTheme(const std::wstring &path) {
    const std::string text = readTextFile(path);
    if (text.empty()) return false;

    std::string error;
    const Json root = Json::parse(text, &error);
    if (!root.isObject()) return false;

    const Json *extensions = root.find("fileExtensions");
    if (extensions && extensions->isObject()) {
        for (const auto &entry : extensions->objectValue) {
            if (entry.second.isString()) {
                g_setiByExtension[entry.first] = entry.second.stringValue;
            }
        }
    }
    const Json *names = root.find("fileNames");
    if (names && names->isObject()) {
        for (const auto &entry : names->objectValue) {
            if (entry.second.isString()) {
                g_setiByFileName[entry.first] = entry.second.stringValue;
            }
        }
    }
    const Json *languages = root.find("languageIds");
    if (languages && languages->isObject()) {
        for (const auto &entry : languages->objectValue) {
            if (entry.second.isString()) {
                g_setiByLanguage[entry.first] = entry.second.stringValue;
            }
        }
    }
    const Json *file = root.find("file");
    if (file && file->isString()) g_setiFileDef = file->stringValue;
    const Json *folder = root.find("folder");
    if (folder && folder->isString()) g_setiFolderDef = folder->stringValue;
    loadSetiGlyphs(path);
    return true;
}

std::string setiDefinitionFor(const std::wstring &name) {
    const std::string utf8 = narrow(name);
    auto byName = g_setiByFileName.find(utf8);
    if (byName != g_setiByFileName.end()) return byName->second;

    const size_t dot = utf8.find_last_of('.');
    if (dot != std::string::npos) {
        std::string ext = utf8.substr(dot + 1);
        std::transform(ext.begin(), ext.end(), ext.begin(),
                       [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        auto it = g_setiByExtension.find(ext);
        if (it != g_setiByExtension.end()) return it->second;

        static const std::map<std::string, std::string> kLanguageByExtension = {
            {"c", "c"},           {"h", "c"},            {"cpp", "cpp"},
            {"cc", "cpp"},        {"cxx", "cpp"},        {"hpp", "cpp"},
            {"hh", "cpp"},        {"hxx", "cpp"},        {"js", "javascript"},
            {"jsx", "javascriptreact"}, {"ts", "typescript"}, {"tsx", "typescriptreact"},
            {"py", "python"},     {"json", "json"},      {"md", "markdown"},
            {"html", "html"},     {"css", "css"},        {"xml", "xml"},
            {"sh", "shellscript"},{"ps1", "powershell"}, {"yml", "yaml"},
            {"yaml", "yaml"},     {"rs", "rust"},        {"go", "go"},
            {"java", "java"},     {"cs", "csharp"},      {"vb", "vb"},
            {"sql", "sql"},       {"php", "php"},        {"rb", "ruby"},
            {"lua", "lua"},       {"pl", "perl"},        {"pm", "perl"},
            {"tex", "latex"},     {"dart", "dart"},      {"toml", "toml"},
            {"ini", "ini"},       {"cfg", "ini"},        {"diff", "diff"},
        };
        auto language = kLanguageByExtension.find(ext);
        if (language != kLanguageByExtension.end()) {
            auto icon = g_setiByLanguage.find(language->second);
            if (icon != g_setiByLanguage.end()) return icon->second;
        }
    }
    return g_setiFileDef;
}

std::string setiFileDefinition() { return g_setiFileDef; }
std::string setiFolderDefinition() { return g_setiFolderDef; }

}  // namespace nc::shell
