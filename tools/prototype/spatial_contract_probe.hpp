#pragma once
#include <windows.h>
#include <oleacc.h>
#include <UIAutomation.h>
#include <winrt/base.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

namespace okuread::prototype::test {
struct Array { SAFEARRAY* value{};~Array() { if(value)SafeArrayDestroy(value); } };
struct String { BSTR value{};~String() { SysFreeString(value); }std::wstring str() const { return value?std::wstring(value,SysStringLen(value)):std::wstring{}; } };
inline void check(bool okay) { if(!okay)winrt::throw_hresult(E_UNEXPECTED); }
inline std::wstring text(IUIAutomationTextRange* range) { String value;winrt::check_hresult(range->GetText(-1,&value.value));return value.str(); }
struct Events:winrt::implements<Events,IUIAutomationEventHandler> {
    std::atomic<unsigned> count{};
    HRESULT __stdcall HandleAutomationEvent(IUIAutomationElement*,EVENTID) noexcept override { ++count;return S_OK; }
};
inline int spatial_contract_probe(const std::vector<HWND>& windows,DWORD pid,DWORD source_pid,bool cross,bool revoke,bool load) {
    unsigned stage{},documents{},points{},visible{},discovered{},passed_through{},revoked{},live_queries{},events_seen{};unsigned long error{};bool inside=true;POINT last{};
    std::vector<winrt::com_ptr<IUIAutomationTextRange>> retained;
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);winrt::com_ptr<IUIAutomation> automation;
        winrt::check_hresult(CoCreateInstance(__uuidof(CUIAutomation),nullptr,CLSCTX_INPROC_SERVER,__uuidof(IUIAutomation),automation.put_void()));
        const auto events=winrt::make_self<Events>();const wchar_t* expected[]={L"Alpha Beta",L"Gamma Delta",L"Epsilon Zeta"};const wchar_t* first_words[]={L"Alpha",L"Gamma",L"Epsilon"};
        for(const auto window:windows) {
            const bool shown=IsWindowVisible(window)!=FALSE;visible+=shown;stage=1;
            winrt::com_ptr<IUIAutomationElement> root;winrt::check_hresult(automation->ElementFromHandle(window,root.put()));int type{};winrt::check_hresult(root->get_CurrentControlType(&type));check(type==UIA_WindowControlTypeId);
            winrt::com_ptr<IUIAutomationTextPattern> wrong;const auto wrong_status=root->GetCurrentPatternAs(UIA_TextPatternId,__uuidof(IUIAutomationTextPattern),wrong.put_void());check(FAILED(wrong_status) || !wrong);
            VARIANT value{};value.vt=VT_I4;value.lVal=UIA_DocumentControlTypeId;winrt::com_ptr<IUIAutomationCondition> condition;winrt::check_hresult(automation->CreatePropertyCondition(UIA_ControlTypePropertyId,value,condition.put()));
            winrt::com_ptr<IUIAutomationElementArray> children;winrt::check_hresult(root->FindAll(TreeScope_Descendants,condition.get(),children.put()));int count{};winrt::check_hresult(children->get_Length(&count));
            const auto wanted=static_cast<int>(reinterpret_cast<INT_PTR>(GetPropW(window,L"OkuReadPrototype.ExpectedDocuments")));check(wanted==3 && count==wanted);
            RECT bounds{};check(GetWindowRect(window,&bounds)!=FALSE);bool window_global=true,window_pass=true;
            for(int i=0;i<count;++i) {
                ++documents;stage=2;winrt::com_ptr<IUIAutomationElement> element;winrt::check_hresult(children->GetElement(i,element.put()));
                int actual{};winrt::check_hresult(element->get_CurrentProcessId(&actual));check(static_cast<DWORD>(actual)==pid);BOOL focusable{};winrt::check_hresult(element->get_CurrentIsKeyboardFocusable(&focusable));check(!focusable);
                winrt::com_ptr<IUIAutomationTextPattern> pattern;winrt::check_hresult(element->GetCurrentPatternAs(UIA_TextPatternId,__uuidof(IUIAutomationTextPattern),pattern.put_void()));
                winrt::com_ptr<IUIAutomationTextRange> range;winrt::check_hresult(pattern->get_DocumentRange(range.put()));check(text(range.get())==expected[i]);
                if(revoke) { winrt::com_ptr<IUIAutomationTextRange> held;winrt::check_hresult(range->Clone(held.put()));retained.push_back(std::move(held)); }
                stage=3;Array rectangles;winrt::check_hresult(range->GetBoundingRectangles(&rectangles.value));check(rectangles.value && SafeArrayGetDim(rectangles.value)==1);
                LONG first{},last_index{};winrt::check_hresult(SafeArrayGetLBound(rectangles.value,1,&first));winrt::check_hresult(SafeArrayGetUBound(rectangles.value,1,&last_index));check(last_index-first==3);double box[4]{};
                for(LONG n=0;n<4;++n) { LONG at=first+n;winrt::check_hresult(SafeArrayGetElement(rectangles.value,&at,&box[n]));check(std::isfinite(box[n])); }
                check(box[2]>0 && box[3]>0 && box[0]>=bounds.left-1 && box[1]>=bounds.top-1 && box[0]+box[2]<=bounds.right+1 && box[1]+box[3]<=bounds.bottom+1);
                // Coordinates come from the generated fixture, independently
                // of the provider's returned rectangles and transforms.
                POINT point{static_cast<LONG>(reinterpret_cast<INT_PTR>(GetPropW(window,L"OkuReadPrototype.ProbeX"))),static_cast<LONG>(reinterpret_cast<INT_PTR>(GetPropW(window,L"OkuReadPrototype.ProbeY")))+50*i};last=point;inside=inside && PtInRect(&bounds,point);
                stage=4;winrt::com_ptr<IUIAutomationTextRange> from;winrt::check_hresult(pattern->RangeFromPoint(point,from.put()));check(text(from.get()).empty());
                winrt::check_hresult(from->ExpandToEnclosingUnit(TextUnit_Word));const auto word=text(from.get());auto plain_word=word;while(!plain_word.empty() && iswspace(plain_word.back()))plain_word.pop_back();check(plain_word==first_words[i]);++points;
                winrt::check_hresult(automation->AddAutomationEventHandler(UIA_Text_TextSelectionChangedEventId,element.get(),TreeScope_Element,nullptr,events.get()));
                stage=5;winrt::check_hresult(from->Select());winrt::com_ptr<IUIAutomationTextRangeArray> selection;winrt::check_hresult(pattern->GetSelection(selection.put()));int selected{};winrt::check_hresult(selection->get_Length(&selected));check(selected==1);
                winrt::com_ptr<IUIAutomationTextRange> selected_range;winrt::check_hresult(selection->GetElement(0,selected_range.put()));BOOL same{};winrt::check_hresult(from->Compare(selected_range.get(),&same));check(same && text(selected_range.get())==word);
                winrt::com_ptr<IUIAutomationTextPattern2> caret;winrt::check_hresult(element->GetCurrentPatternAs(UIA_TextPattern2Id,__uuidof(IUIAutomationTextPattern2),caret.put_void()));BOOL active{};winrt::com_ptr<IUIAutomationTextRange> position;winrt::check_hresult(caret->GetCaretRange(&active,position.put()));int difference{};
                winrt::check_hresult(position->CompareEndpoints(TextPatternRangeEndpoint_Start,from.get(),TextPatternRangeEndpoint_End,&difference));check(difference==0 && !active);
                if(revoke)winrt::check_hresult(automation->AddAutomationEventHandler(UIA_Text_TextChangedEventId,element.get(),TreeScope_Element,nullptr,events.get()));
                else winrt::check_hresult(automation->RemoveAutomationEventHandler(UIA_Text_TextSelectionChangedEventId,element.get(),events.get()));
                stage=6;winrt::com_ptr<IUIAutomationTextRangeArray> visible_ranges;winrt::check_hresult(pattern->GetVisibleRanges(visible_ranges.put()));int visible_count{};winrt::check_hresult(visible_ranges->get_Length(&visible_count));if(shown)check(visible_count>0);
                winrt::com_ptr<IUIAutomationLegacyIAccessiblePattern> legacy;winrt::check_hresult(element->GetCurrentPatternAs(UIA_LegacyIAccessiblePatternId,__uuidof(IUIAutomationLegacyIAccessiblePattern),legacy.put_void()));String legacy_value;winrt::check_hresult(legacy->get_CurrentValue(&legacy_value.value));check(legacy_value.str()==expected[i]);
                if(!shown)continue;stage=7;
                const auto hit=WindowFromPoint(point);DWORD hit_pid{};GetWindowThreadProcessId(hit,&hit_pid);
                window_pass=window_pass && hit_pid==source_pid && reinterpret_cast<std::uintptr_t>(GetPropW(GetAncestor(hit,GA_ROOT),cross?L"OkuReadPrototype.Source":L"OkuReadPrototype.PointSource"))==source_pid;
                // Query UIA only after native hit identity confirms our own
                // overlay. Never inspect an unrelated desktop/AT element.
                if(hit_pid!=pid || GetAncestor(hit,GA_ROOT)!=window) { window_global=false;continue; }
                winrt::com_ptr<IUIAutomationElement> found;winrt::check_hresult(automation->ElementFromPoint(point,found.put()));winrt::check_hresult(found->get_CurrentControlType(&type));check(type==UIA_DocumentControlTypeId);
                winrt::check_hresult(automation->CompareElements(element.get(),found.get(),&same));check(same);winrt::com_ptr<IUIAutomationTextPattern> found_pattern;winrt::check_hresult(found->GetCurrentPatternAs(UIA_TextPatternId,__uuidof(IUIAutomationTextPattern),found_pattern.put_void()));winrt::com_ptr<IUIAutomationTextRange> found_range;winrt::check_hresult(found_pattern->get_DocumentRange(found_range.put()));check(text(found_range.get())==expected[i]);
            }
            if(shown) { discovered+=window_global;passed_through+=window_pass; }
        }
        events_seen=events->count.load();
        if(revoke) {
            std::printf("{\"event\":\"overlay_range_held\",\"ranges\":%zu}\n",retained.size());std::fflush(stdout);
            std::atomic<bool> stopped{};bool instruction_ok=false;
            if(load) {
                std::thread instruction([&] { char command{};DWORD read{};instruction_ok=ReadFile(GetStdHandle(STD_INPUT_HANDLE),&command,1,&read,nullptr) && read==1 && command=='C';stopped=true; });
                const auto deadline=GetTickCount64()+3000;
                bool queries_ok=true;const auto allowed=[](HRESULT result) { return SUCCEEDED(result) || result==UIA_E_ELEMENTNOTAVAILABLE || result==RPC_E_DISCONNECTED || result==CO_E_OBJNOTCONNECTED; };
                while(!stopped && GetTickCount64()<deadline)for(const auto& range:retained) { ++live_queries;String old;const auto result=range->GetText(128,&old.value);Array boxes;const auto geometry=range->GetBoundingRectangles(&boxes.value);queries_ok=queries_ok && allowed(result) && allowed(geometry); }
                instruction.join();check(instruction_ok && live_queries>0 && queries_ok);
            } else { char command{};DWORD read{};check(ReadFile(GetStdHandle(STD_INPUT_HANDLE),&command,1,&read,nullptr) && read==1 && command=='C'); }
            for(const auto& range:retained) { String old;const auto status=range->GetText(128,&old.value);check(old.str().empty() && (status==UIA_E_ELEMENTNOTAVAILABLE || status==RPC_E_DISCONNECTED || status==CO_E_OBJNOTCONNECTED));++revoked; }
        }
        winrt::check_hresult(automation->RemoveAllEventHandlers());
    }catch(const winrt::hresult_error& failure) { error=static_cast<unsigned long>(failure.code().value); }catch(...) { error=ERROR_INVALID_DATA; }
    const bool methods=!windows.empty() && documents==windows.size()*3 && points==documents && inside && !error && (!revoke || revoked==documents);const bool global=visible>0 && discovered==visible;
    std::printf("{\"event\":\"overlay_point_discovery\",\"methods_passed\":%s,\"global_discovery_passed\":%s,\"windows\":%zu,\"documents\":%u,\"direct_points\":%u,\"visible\":%u,\"discovered_overlays\":%u,\"discovered_ancestor\":0,\"pass_through_points\":%u,\"point_inside\":%s,\"point_x\":%ld,\"point_y\":%ld,\"stage\":%u,\"error\":%lu,\"selection_events\":%u,\"live_queries\":%u,\"input_sent\":false,\"images_saved\":false}\n",methods?"true":"false",global?"true":"false",windows.size(),documents,points,visible,discovered,passed_through,inside?"true":"false",last.x,last.y,stage,error,events_seen,live_queries);
    if(revoke)std::printf("{\"event\":\"overlay_cached_ranges_revoked\",\"passed\":%s,\"ranges\":%zu,\"revoked\":%u}\n",methods?"true":"false",retained.size(),revoked);
    return methods && (!visible || global)?0:1;
}
}
