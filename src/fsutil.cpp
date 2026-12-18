#include "fsutil.h"

#include <windows.h>

namespace ps {

bool readFile(const std::wstring& path, std::string& out, size_t maxBytes) {
  out.clear();
  HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  LARGE_INTEGER size;
  bool ok = GetFileSizeEx(h, &size) && size.QuadPart >= 0 &&
            static_cast<uint64_t>(size.QuadPart) <= maxBytes;
  if (ok && size.QuadPart > 0) {
    out.resize(static_cast<size_t>(size.QuadPart));
    size_t done = 0;
    while (ok && done < out.size()) {
      DWORD want = static_cast<DWORD>(out.size() - done > (1u << 30) ? (1u << 30) : out.size() - done);
      DWORD got = 0;
      ok = ReadFile(h, &out[done], want, &got, nullptr) && got > 0;
      done += got;
    }
  }
  CloseHandle(h);
  if (!ok) out.clear();
  return ok;
}

bool writeFileAtomic(const std::wstring& path, const std::string& data) {
  std::wstring tmp = path + L".tmp";
  HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                         nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  bool ok = true;
  size_t done = 0;
  while (ok && done < data.size()) {
    DWORD want = static_cast<DWORD>(data.size() - done > (1u << 30) ? (1u << 30) : data.size() - done);
    DWORD wrote = 0;
    ok = WriteFile(h, data.data() + done, want, &wrote, nullptr) && wrote == want;
    done += wrote;
  }
  ok = CloseHandle(h) && ok;
  if (ok) ok = MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
  if (!ok) DeleteFileW(tmp.c_str());
  return ok;
}

bool appendFile(const std::wstring& path, const std::string& data) {
  HANDLE h = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  DWORD wrote = 0;
  bool ok = WriteFile(h, data.data(), static_cast<DWORD>(data.size()), &wrote, nullptr) &&
            wrote == data.size();
  CloseHandle(h);
  return ok;
}

bool dirExists(const std::wstring& path) {
  DWORD a = GetFileAttributesW(path.c_str());
  return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

bool fileExists(const std::wstring& path) {
  DWORD a = GetFileAttributesW(path.c_str());
  return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

bool ensureDir(const std::wstring& dir) {
  if (dirExists(dir)) return true;
  for (size_t i = 3; i <= dir.size(); ++i) {
    if (i == dir.size() || dir[i] == L'\\' || dir[i] == L'/') {
      std::wstring prefix = dir.substr(0, i);
      if (!dirExists(prefix)) CreateDirectoryW(prefix.c_str(), nullptr);
    }
  }
  return dirExists(dir);
}

int64_t wallClockMs() {
  FILETIME ft;
  GetSystemTimeAsFileTime(&ft);
  ULARGE_INTEGER u;
  u.LowPart = ft.dwLowDateTime;
  u.HighPart = ft.dwHighDateTime;
  return static_cast<int64_t>((u.QuadPart - 116444736000000000ull) / 10000);
}

int64_t fileAgeMs(const std::wstring& path) {
  WIN32_FILE_ATTRIBUTE_DATA d;
  if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &d)) return -1;
  ULARGE_INTEGER w;
  w.LowPart = d.ftLastWriteTime.dwLowDateTime;
  w.HighPart = d.ftLastWriteTime.dwHighDateTime;
  FILETIME now;
  GetSystemTimeAsFileTime(&now);
  ULARGE_INTEGER n;
  n.LowPart = now.dwLowDateTime;
  n.HighPart = now.dwHighDateTime;
  if (n.QuadPart < w.QuadPart) return 0;
  return static_cast<int64_t>((n.QuadPart - w.QuadPart) / 10000);
}

std::wstring parentDir(const std::wstring& path) {
  size_t i = path.find_last_of(L"\\/");
  return i == std::wstring::npos ? std::wstring() : path.substr(0, i);
}

std::wstring leafName(const std::wstring& path) {
  size_t i = path.find_last_of(L"\\/");
  return i == std::wstring::npos ? path : path.substr(i + 1);
}

}  // namespace ps
