#pragma once
// Diagnostic executables only. Never persist source strings, HWND titles or pixels.
#include <windows.h>
#include <cstdio>
#include <source_location>

namespace okuread::reading_fixture::native
{
struct FailureContext
{
    unsigned stage{1}, line{}, word{}, block{}, check_line{}, win32_error{};
};
inline thread_local FailureContext failure_context;
inline void diagnostic_stage(unsigned stage)
{
    failure_context.stage = stage;
    failure_context.line = failure_context.word = failure_context.block = failure_context.check_line = 0;
    failure_context.win32_error = 0;
}
inline void checked_failure(std::source_location where)
{
    failure_context.check_line = where.line();
    failure_context.win32_error = GetLastError();
}
inline void report_failure(unsigned hresult = 0) noexcept
{
    const auto &f = failure_context;
    std::fprintf(stderr,
                 "{\"event\":\"native_reading_failure\",\"stage\":%u,\"source_line\":%u,"
                 "\"source_word\":%u,\"block\":%u,\"check_line\":%u,\"win32_error\":%u,\"hresult\":%u}\n",
                 f.stage, f.line, f.word, f.block, f.check_line, f.win32_error, hresult);
    std::fflush(stderr);
}
} // namespace okuread::reading_fixture::native
