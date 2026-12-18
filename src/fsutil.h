// Small Win32 file helpers shared by the plugin, the engine and the tests.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace ps {

bool readFile(const std::wstring& path, std::string& out, size_t maxBytes);
// Writes path + ".tmp", then renames it over path, so readers never see a
// half-written file. Creates no folders.
bool writeFileAtomic(const std::wstring& path, const std::string& data);
bool appendFile(const std::wstring& path, const std::string& data);
bool ensureDir(const std::wstring& dir);
bool fileExists(const std::wstring& path);
bool dirExists(const std::wstring& path);
// Milliseconds since the file was last written, by the wall clock; -1 if unknown.
int64_t fileAgeMs(const std::wstring& path);
// Unix time in milliseconds.
int64_t wallClockMs();
std::wstring parentDir(const std::wstring& path);
std::wstring leafName(const std::wstring& path);

}  // namespace ps
