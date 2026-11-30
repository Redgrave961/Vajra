#pragma once

#include <cmath>
#include <codecvt>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <locale>
#include <mutex>
#include <new>

#ifndef _WIN32

#define _countof(a) (sizeof(a) / sizeof((a)[0]))
#define sprintf_s(buffer, size, ...) std::snprintf((buffer), (size), __VA_ARGS__)

inline int wcscpy_s(wchar_t* dst, size_t size, const wchar_t* src)
{
    std::wcsncpy(dst, src, size - 1);
    dst[size - 1] = L'\0';
    return 0;
}

template <size_t N> int wcscpy_s(wchar_t (&dst)[N], const wchar_t* src)
{
    return wcscpy_s(dst, N, src);
}

inline int strcpy_s(char* dst, size_t size, const char* src)
{
    std::strncpy(dst, src, size - 1);
    dst[size - 1] = '\0';
    return 0;
}

inline int wcstombs_s(size_t* converted, char* dst, size_t size, const wchar_t* src, size_t count)
{
    size_t n = std::wcstombs(dst, src, count < size ? count : size - 1);
    if (n == static_cast<size_t>(-1)) n = 0;
    dst[n] = '\0';
    if (converted) *converted = n + 1;
    return 0;
}

#endif
