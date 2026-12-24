#pragma once
#include <cstddef>
#ifdef _WIN32
#include <windows.h>
#endif

namespace okuread::prototype {
// The optional private-desktop experiments are Windows-only.
inline unsigned long experiment_value(const wchar_t* name,wchar_t* buffer,unsigned long count) {
#ifdef _WIN32
    return GetEnvironmentVariableW(name,buffer,count);
#else
    (void)name;(void)buffer;(void)count;
    return 0;
#endif
}
inline unsigned long experiment_value(const char* name,char* buffer,unsigned long count) {
#ifdef _WIN32
    return GetEnvironmentVariableA(name,buffer,count);
#else
    (void)name;(void)buffer;(void)count;
    return 0;
#endif
}
}
