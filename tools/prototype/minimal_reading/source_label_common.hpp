#pragma once
#include "isolated_desktop.hpp"
#include "source_line.hpp"
#include "private_window_checks.hpp"
#include <windows.h>
#include <commctrl.h>
#include <tlhelp32.h>
#include <ole2.h>
#include <UIAutomation.h>
#include <winrt/base.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cwctype>
#include <string>
#include <string_view>
#include <vector>
namespace {
using okuread::reading_fixture::SourceLine;
using winrt::com_ptr;
constexpr wchar_t class_name[]=L"OkuReadSingleReadingOverlay-v1";
constexpr wchar_t source_close_label[]=L"&Close test (screenshots allowed)";
constexpr wchar_t visual_class[]=L"OkuReadSourceVisualPlane-v1";
constexpr wchar_t targets_label[]=L"&Read text (holds clicks on words)";
constexpr unsigned text_id=1001,close_id=1002,targets_id=1003,present_message=WM_APP+53;
void require(bool okay,const char* reason){if(!okay)throw std::runtime_error(reason);}
struct Handle{HANDLE value{};~Handle(){if(value && value!=INVALID_HANDLE_VALUE)CloseHandle(value);}};
struct Bstr{BSTR value{};~Bstr(){SysFreeString(value);}};
std::wstring normalized(std::wstring value){std::wstring result;for(size_t i=0;i<value.size();++i){if(value[i]==L'\r'){result+=L'\n';if(i+1<value.size() && value[i+1]==L'\n')++i;}else result+=value[i];}while(!result.empty() && iswspace(result.back()))result.pop_back();return result;}
struct Options{bool check{},fixture{},reserved{},source_stdin{},private_inspect{},inventory{};unsigned source_case{};DWORD inspect{};};
Options options(int argc,wchar_t** argv){Options result;for(int i=1;i<argc;++i){const std::wstring_view flag(argv[i]);if(flag==L"--private-check")result.check=true;else if(flag==L"--private-fixture")result.fixture=true;else if(flag==L"--desktop-reserved")result.reserved=true;else if(flag==L"--source-line-stdin")result.source_stdin=true;else if(flag==L"--private-inspect")result.private_inspect=true;else if(flag==L"--overlay" || flag==L"--transparent"){}else if(flag==L"--points" && i+1<argc){++i;}else if(flag==L"--source-case" && i+1<argc){size_t used{};const std::wstring value(argv[++i]);result.source_case=std::stoul(value,&used);require(used==value.size() && result.source_case>=1 && result.source_case<=4,"Invalid source fixture.");}else if((flag==L"--inspect-pid" || flag==L"--private-inventory-pid") && i+1<argc){result.inventory=flag==L"--private-inventory-pid";size_t used{};const std::wstring value(argv[++i]);result.inspect=std::stoul(value,&used);require(used==value.size() && result.inspect,"Invalid own PID.");}else throw std::runtime_error("Unknown source label argument.");}require(static_cast<int>(result.check)+result.fixture+result.reserved+(result.inspect!=0)==1,"Choose one source label mode.");return result;}
SourceLine generated_source(unsigned scenario) {
    MONITORINFO monitor{sizeof(monitor)};require(GetMonitorInfoW(MonitorFromPoint({0,0},MONITOR_DEFAULTTOPRIMARY),&monitor)!=FALSE,"Source fixture monitor is unavailable.");
    SourceLine result;const auto m=monitor.rcWork;result.monitor={m.left,m.top,m.right-m.left,m.bottom-m.top};
    const auto dc=GetDC(nullptr);const auto font=CreateFontW(-static_cast<int>(scenario==1?18:scenario==2?30:22),0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,0,0,ANTIALIASED_QUALITY,DEFAULT_PITCH,L"Segoe UI");require(dc && font,"Source fixture metrics failed.");
    const auto previous=SelectObject(dc,font);TEXTMETRICW metrics{};GetTextMetricsW(dc,&metrics);
    LONG x=m.left+std::max<LONG>(8,(m.right-m.left)/5),y=scenario==3?m.bottom-metrics.tmHeight-4:m.top+std::max<LONG>(8,(m.bottom-m.top)/3);
    const auto words=scenario==4?std::array<std::wstring,5>{L"Türkçe",L"İstanbul",L"café",L"Αλφα",L"漢字"}:std::array<std::wstring,5>{L"Please",L"try",L"to",L"read",L"this"};
    for(const auto& word:words) { SIZE size{};GetTextExtentPoint32W(dc,word.data(),static_cast<int>(word.size()),&size);result.words.push_back({{x,y,size.cx+2,metrics.tmHeight+2},word});x+=size.cx+2+(scenario==2?metrics.tmHeight:8); }
    SelectObject(dc,previous);DeleteObject(font);ReleaseDC(nullptr,dc);result.validate();return result;
}
HWND find(DWORD pid,unsigned& visible,unsigned& extra) {
    struct Sample { DWORD pid;HWND found{};unsigned visible{},extra{}; } sample{pid};
    EnumWindows([](HWND window,LPARAM data)->BOOL { auto& s=*reinterpret_cast<Sample*>(data);DWORD owner{};GetWindowThreadProcessId(window,&owner);if(owner!=s.pid || !IsWindowVisible(window))return TRUE;
        wchar_t name[128]{};GetClassNameW(window,name,128);
        // Match the existing desktop driver's module-qualified Windows input
        // helper classification, on the private desktop only. A class-name
        // lookalike from this EXE must still fail inventory.
        const bool system_indicator=okuread::reading_fixture::private_input_helper(window,s.pid);
        if(system_indicator) { std::printf("{\"event\":\"single_private_system_indicator\",\"class\":\"%ls\",\"system_module_verified\":true}\n",name);return TRUE; }
        if(std::wstring_view(name)==visual_class) {const auto owner_window=GetWindow(window,GW_OWNER);wchar_t owner_class[128]{};GetClassNameW(owner_window,owner_class,128);DWORD owner_pid{};GetWindowThreadProcessId(owner_window,&owner_pid);if(owner_pid==s.pid && std::wstring_view(owner_class)==class_name && GetPropW(owner_window,L"OkuReadSingle.VisualPlane")==window)return TRUE;}
        ++s.visible;if(std::wstring_view(name)==class_name)s.found=window;else {
            ++s.extra;RECT area{};GetWindowRect(window,&area);
            std::printf("{\"event\":\"single_extra_root\",\"class\":\"%ls\",\"style\":%llu,\"exstyle\":%llu,\"width\":%ld,\"height\":%ld,\"title_characters\":%d}\n",name,static_cast<unsigned long long>(GetWindowLongPtrW(window,GWL_STYLE)),static_cast<unsigned long long>(GetWindowLongPtrW(window,GWL_EXSTYLE)),area.right-area.left,area.bottom-area.top,GetWindowTextLengthW(window));
        }return TRUE;
    },reinterpret_cast<LPARAM>(&sample));visible=sample.visible;extra=sample.extra;return sample.found;
}
com_ptr<IUIAutomation> automation() { com_ptr<IUIAutomation> result;winrt::check_hresult(CoCreateInstance(__uuidof(CUIAutomation),nullptr,CLSCTX_INPROC_SERVER,__uuidof(IUIAutomation),result.put_void()));return result; }
com_ptr<IUIAutomationElement> element(IUIAutomation* client,HWND window) { com_ptr<IUIAutomationElement> result;winrt::check_hresult(client->ElementFromHandle(window,result.put()));return result; }
SourceLine input_source() {
    std::vector<std::byte> bytes;std::array<std::byte,4096> chunk{};DWORD got{};
    while(ReadFile(GetStdHandle(STD_INPUT_HANDLE),chunk.data(),static_cast<DWORD>(chunk.size()),&got,nullptr) && got) {
        require(bytes.size()+got<=16384,"Native source line exceeds its memory bound.");bytes.insert(bytes.end(),chunk.begin(),chunk.begin()+got);
    }
    return okuread::reading_fixture::decode_source_line(bytes);
}
}
