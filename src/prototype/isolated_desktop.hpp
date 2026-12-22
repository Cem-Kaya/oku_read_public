#pragma once
#ifdef _WIN32
#include <windows.h>
#else
#include <cstdlib>
#include <cwchar>
#endif
#include <string>

namespace okuread::prototype {
#ifdef _WIN32
// Background GUI tests run the normal windows on a private desktop created by
// oku_read_desktop_host. The desktop is never switched to and never receives
// user input; GetUserObjectInformation(UOI_IO) is the documented check.
inline constexpr wchar_t isolated_desktop_prefix[]=L"OkuReadTest-";
inline std::wstring thread_desktop_name() {
    const auto desktop=GetThreadDesktop(GetCurrentThreadId());if(!desktop)return {};
    wchar_t name[256]{};DWORD needed{};
    if(!GetUserObjectInformationW(desktop,UOI_NAME,name,sizeof(name)-sizeof(wchar_t),&needed))return {};
    return name;
}
inline bool desktop_receives_input(HDESK desktop,bool& receives) {
    BOOL io=TRUE;DWORD needed{};
    if(!desktop || !GetUserObjectInformationW(desktop,UOI_IO,&io,sizeof(io),&needed))return false;
    receives=io!=FALSE;return true;
}
// Fails closed: an unknown, default or input desktop is never accepted.
inline bool on_isolated_test_desktop() {
    bool receives=true;
    if(!desktop_receives_input(GetThreadDesktop(GetCurrentThreadId()),receives) || receives)return false;
    return thread_desktop_name().starts_with(isolated_desktop_prefix);
}
// Scoped opt-in used by the reserved owner latency launcher. It grants only
// the qualified performance knobs below; fault injection stays private.
inline bool owner_latency_run() {
    wchar_t value[2]{};return GetEnvironmentVariableW(L"OKUREAD_OWNER_LATENCY_RUN",value,2)==1 && value[0]==L'1';
}
#else
// Linux has no private test desktop yet (a headless compositor is planned; see
// docs/decisions/0028-linux-build.md), so private test options fail closed.
inline constexpr wchar_t isolated_desktop_prefix[]=L"OkuReadTest-";
inline std::wstring thread_desktop_name() { return {}; }
inline bool on_isolated_test_desktop() { return false; }
inline bool owner_latency_run() {
    const char* value=std::getenv("OKUREAD_OWNER_LATENCY_RUN");
    return value && value[0]=='1' && value[1]=='\0';
}
#endif
inline bool owner_latency_option(const wchar_t* name) {
    constexpr const wchar_t* allowed[]{L"OKUREAD_TEST_TREE_BOXES",L"OKUREAD_TEST_PARALLEL_BOXES",L"OKUREAD_TEST_PARALLEL_RIBBONS",
        L"OKUREAD_TEST_CASCADE",L"OKUREAD_TEST_CASCADE_V2",L"OKUREAD_TEST_CASCADE_V3",L"OKUREAD_TEST_CASCADE_THRESHOLD",
        L"OKUREAD_TEST_CASCADE_DILATION",L"OKUREAD_TEST_CASCADE_HALO",L"OKUREAD_TEST_CASCADE_AREA",L"OKUREAD_TEST_CASCADE_TALL"};
    for(const auto option:allowed)if(wcscmp(name,option)==0)return owner_latency_run();return false;
}

}
