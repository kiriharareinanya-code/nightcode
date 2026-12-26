#pragma once

#include <windows.h>

#include <cstddef>
#include <string>
#include <vector>

#include "theme.hpp"

namespace nc::shell {

// UTF-8 / UTF-16 conversions.
std::string narrow(const std::wstring &w);
std::wstring widen(const std::string &s);
int byteToUtf16(const std::string &utf8, int byteOffset);
int utf16ToByte(const std::string &utf8, int utf16Offset);

// Line endings and file classification.
const wchar_t *eolName(int eol);
int eolScintillaMode(int eol);
int detectEol(const char *data, size_t length);
std::wstring lowerExtension(const std::wstring &path);
std::wstring lowerPathKey(const std::wstring &path);
bool isImageViewerPath(const std::wstring &path);
bool isBinaryExtension(const std::wstring &path);
bool looksBinaryBlob(const std::string &text);

// File I/O.
std::string readTextFile(const std::wstring &path);
bool readWholeFile(const std::wstring &path, std::vector<char> *out);
bool writeFileAtomic(const std::wstring &path, const std::string &content, std::wstring *error);

// Git ref formatting.
std::wstring shortCommitText(const std::wstring &hash);
std::wstring shortTimelineRef(const std::wstring &ref);

// Color helpers.
Rgba blendColor(Rgba foreground, Rgba background);
COLORREF blendTintOver(Rgba bg, int r, int g, int b, int alpha);

// Private font loading and Seti icon theme lookup.
bool loadPrivateFont(const std::wstring &path);
bool loadSetiTheme(const std::wstring &path);
std::string setiDefinitionFor(const std::wstring &name);
std::string setiFileDefinition();
std::string setiFolderDefinition();

}  // namespace nc::shell
