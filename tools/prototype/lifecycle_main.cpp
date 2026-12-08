// Opt-in, text-free observer for our own build's window lifetime. Never reads
// titles, pixels, accessibility text or another application's UI.
#include <windows.h>
#include <cstdio>
#include <cwchar>
#include <string>
#include "lifecycle_log.hpp"

namespace {
constexpr unsigned maximum_rows=8192;
unsigned rows{};
okuread::prototype::LifecycleLog output;
struct Sample { DWORD pid;unsigned roots{},visible{},unresponsive{}; };
BOOL CALLBACK inspect(HWND window,LPARAM context) {
    auto& sample=*reinterpret_cast<Sample*>(context);DWORD pid{};GetWindowThreadProcessId(window,&pid);if(pid!=sample.pid)return TRUE;
    if(rows>=maximum_rows)return FALSE;++rows;
    RECT bounds{};GetWindowRect(window,&bounds);wchar_t name[256]{};GetClassNameW(window,name,256);
    // Window classes are our own implementation identifiers, never titles.
    std::string type;for(const auto character:std::wstring(name)) { if(character=='"' || character=='\\')type+='\\';type+=character>=32 && character<127?char(character):'?'; }
    const auto property=[&](const wchar_t* key) { return static_cast<unsigned long long>(reinterpret_cast<UINT_PTR>(GetPropW(window,key))); };
    DWORD_PTR ignored{};const bool responsive=SendMessageTimeoutW(window,WM_NULL,0,0,SMTO_ABORTIFHUNG|SMTO_BLOCK,100,&ignored)!=0;
    ++sample.roots;sample.visible+=IsWindowVisible(window)!=FALSE;sample.unresponsive+=!responsive;
    std::fprintf(output.stream(),"{\"event\":\"own_window\",\"tick_ms\":%llu,\"handle\":%llu,\"class\":\"%s\",\"owner\":%llu,\"kind\":%llu,\"visible\":%s,\"responsive\":%s,\"left\":%ld,\"top\":%ld,\"width\":%ld,\"height\":%ld,\"style\":%llu,\"ex_style\":%llu,\"phase\":%llu,\"heartbeat_ms\":%llu,\"worker_pid\":%llu,\"snapshot\":%llu,\"check_state\":%llu}\n",
        GetTickCount64(),static_cast<unsigned long long>(reinterpret_cast<UINT_PTR>(window)),type.c_str(),static_cast<unsigned long long>(reinterpret_cast<UINT_PTR>(GetWindow(window,GW_OWNER))),property(L"OkuReadPrototype.Kind"),IsWindowVisible(window)?"true":"false",responsive?"true":"false",bounds.left,bounds.top,bounds.right-bounds.left,bounds.bottom-bounds.top,static_cast<unsigned long long>(GetWindowLongPtrW(window,GWL_STYLE)),static_cast<unsigned long long>(GetWindowLongPtrW(window,GWL_EXSTYLE)),property(L"OkuReadPrototype.Phase"),property(L"OkuReadPrototype.Heartbeat"),property(L"OkuReadPrototype.Worker"),property(L"OkuReadPrototype.Snapshot"),property(L"OkuReadPrototype.CheckState"));
    if(property(L"OkuReadPrototype.Kind")==1)std::fprintf(output.stream(),"{\"event\":\"own_components\",\"tick_ms\":%llu,\"stream_us\":%llu,\"format_us\":%llu,\"paint_us\":%llu,\"publish_us\":%llu,\"close_hide_us\":%llu,\"accessibility_us\":%llu}\n",GetTickCount64(),property(L"OkuReadPrototype.StreamUs"),property(L"OkuReadPrototype.FormatUs"),property(L"OkuReadPrototype.PaintUs"),property(L"OkuReadPrototype.PublishUs"),property(L"OkuReadPrototype.CloseHideUs"),property(L"OkuReadPrototype.AccessibilityUs"));
    if(property(L"OkuReadPrototype.Kind")==1)std::fprintf(output.stream(),"{\"event\":\"own_document_state\",\"tick_ms\":%llu,\"verify_us\":%llu,\"native_characters\":%llu,\"document_verified\":%llu,\"verification_failures\":%llu,\"paint_events\":%llu}\n",GetTickCount64(),property(L"OkuReadPrototype.VerifyUs"),property(L"OkuReadPrototype.NativeCharacters"),property(L"OkuReadPrototype.DocumentVerified"),property(L"OkuReadPrototype.VerificationFailures"),property(L"OkuReadPrototype.PaintEvents"));
    if(property(L"OkuReadPrototype.Kind")==1)std::fprintf(output.stream(),"{\"event\":\"own_result_state\",\"tick_ms\":%llu,\"protocol_failures\":%llu,\"publication_failures\":%llu,\"accepted_results\":%llu,\"result_words\":%llu,\"drawable_words\":%llu,\"failure_stage\":%llu,\"failure_code\":%llu,\"failure_offset\":%llu,\"failure_bytes\":%llu}\n",
        GetTickCount64(),property(L"OkuReadPrototype.ProtocolFailures"),property(L"OkuReadPrototype.PublicationFailures"),property(L"OkuReadPrototype.AcceptedResults"),property(L"OkuReadPrototype.ResultWords"),property(L"OkuReadPrototype.DrawableWords"),property(L"OkuReadPrototype.FailureStage"),property(L"OkuReadPrototype.FailureCode"),property(L"OkuReadPrototype.FailureOffset"),property(L"OkuReadPrototype.FailureBytes"));
    if(property(L"OkuReadPrototype.Kind")==1)std::fprintf(output.stream(),"{\"event\":\"own_overlay_state\",\"tick_ms\":%llu,\"planned_words\":%llu,\"spatial_words\":%llu,\"visible_plate_candidates\":%llu,\"paint_events\":%llu,\"masked_monitors\":%llu,\"cluster_windows\":%llu,\"cluster_omitted_words\":%llu}\n",GetTickCount64(),property(L"OkuReadPrototype.PlannedWords"),property(L"OkuReadPrototype.SpatialWords"),property(L"OkuReadPrototype.VisiblePlateCandidates"),property(L"OkuReadPrototype.OverlayPaintEvents"),property(L"OkuReadPrototype.MaskedMonitors"),property(L"OkuReadPrototype.ClusterWindows"),property(L"OkuReadPrototype.ClusterOmittedWords"));
    return TRUE;
}
}
int wmain(int argc,wchar_t** argv) {
    try {
        if(argc!=3 && argc!=4)return 77;size_t used{};const auto pid=std::stoul(argv[1],&used);if(!pid || used!=wcslen(argv[1]))return 77;
        const auto duration=std::stoul(argv[2],&used);if(used!=wcslen(argv[2]) || duration<200 || duration>120000)return 77;
        const auto process=OpenProcess(SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);if(!process)return 1;
        wchar_t target[MAX_PATH]{},self[MAX_PATH]{};DWORD size=MAX_PATH;const bool queried=QueryFullProcessImageNameW(process,0,target,&size)!=FALSE;GetModuleFileNameW(nullptr,self,MAX_PATH);
        std::wstring path(target),own(self);const auto separator=path.find_last_of(L"\\/"),own_separator=own.find_last_of(L"\\/");
        if(!queried || separator==std::wstring::npos || own_separator==std::wstring::npos || _wcsicmp(path.substr(0,separator).c_str(),own.substr(0,own_separator).c_str()) || (path.substr(separator+1)!=L"oku_read.exe" && path.substr(separator+1)!=L"oku_read_gui_probe.exe" && path.substr(separator+1)!=L"oku_read_review_tests.exe")) { CloseHandle(process);return 77; }
        if(argc==4) {
            const std::wstring file(argv[3]);constexpr wchar_t root[]=L"Z:\\Projects\\OkuRead\\local-work-data\\evidence\\";
            if(file.find(L"..")!=std::wstring::npos || _wcsnicmp(file.c_str(),root,wcslen(root)) || !output.open(file.c_str())) { CloseHandle(process);return 77; }
        }
        const auto deadline=GetTickCount64()+duration;unsigned samples{},unresponsive{};bool exited=false;
        do { Sample sample{pid};EnumWindows(inspect,reinterpret_cast<LPARAM>(&sample));unresponsive+=sample.unresponsive;++samples;std::fflush(output.stream());if(WaitForSingleObject(process,250)==WAIT_OBJECT_0) { exited=true;break; } }while(GetTickCount64()<deadline && rows<maximum_rows);
        CloseHandle(process);std::fprintf(output.stream(),"{\"event\":\"own_lifecycle_result\",\"samples\":%u,\"unresponsive_samples\":%u,\"process_exited\":%s,\"row_limit_reached\":%s,\"text_saved\":false,\"images_saved\":false,\"input_sent\":false}\n",samples,unresponsive,exited?"true":"false",rows>=maximum_rows?"true":"false");return exited?0:124;
    }catch(...) { return 1; }
}
