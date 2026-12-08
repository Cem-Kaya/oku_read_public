#include <windows.h>
#include <ole2.h>
#include <oleacc.h>
#include <UIAutomation.h>
#include <winrt/base.h>
#include <cstdint>
#include <string>
#include <cstdio>
#include <vector>
#include <cmath>
#include <limits>
#include <string_view>
#include "spatial_contract_probe.hpp"
#include "generated_reading_probe.hpp"

namespace {
struct SafeArrayOwner { SAFEARRAY* value{};~SafeArrayOwner() { if(value)SafeArrayDestroy(value); } };
struct PointWindows { DWORD pid{};std::vector<HWND> overlays; };
BOOL CALLBACK point_window(HWND window,LPARAM context) {
    auto& data=*reinterpret_cast<PointWindows*>(context);DWORD pid{};GetWindowThreadProcessId(window,&pid);
    if(pid==data.pid && reinterpret_cast<std::uintptr_t>(GetPropW(window,L"OkuReadPrototype.PointOverlay"))==pid)data.overlays.push_back(window);return TRUE;
}
int overlay_point_probe(wchar_t* owner,wchar_t* source=nullptr,bool revoke=false,bool load=false) {
    unsigned tested{},direct{},discovered{},pass_through{},visible{},discovered_ancestor{},stage{},characters{},revoked{};bool point_inside=false;POINT last_point{};unsigned long error{};
    try {
        size_t used{};const auto pid=std::stoul(owner,&used);if(!pid || used!=wcslen(owner))return 2;
        const auto source_pid=source?std::stoul(source,&used):pid;if(!source_pid || (source && used!=wcslen(source)))return 2;
        PointWindows windows{pid,{}};EnumWindows(point_window,reinterpret_cast<LPARAM>(&windows));
        if(!windows.overlays.empty() && GetPropW(windows.overlays.front(),L"OkuReadPrototype.SpatialOverlay"))return okuread::prototype::test::spatial_contract_probe(windows.overlays,pid,source_pid,source!=nullptr,revoke,load);
        winrt::init_apartment(winrt::apartment_type::multi_threaded);winrt::com_ptr<IUIAutomation> automation;
        std::vector<winrt::com_ptr<IUIAutomationTextRange>> retained;
        winrt::check_hresult(CoCreateInstance(__uuidof(CUIAutomation),nullptr,CLSCTX_INPROC_SERVER,__uuidof(IUIAutomation),automation.put_void()));
        for(const auto window:windows.overlays) {
            ++tested;const bool shown=IsWindowVisible(window)!=FALSE;visible+=shown;
            stage=1;winrt::com_ptr<IUIAutomationElement> root;winrt::check_hresult(automation->ElementFromHandle(window,root.put()));
            stage=2;winrt::com_ptr<IUIAutomationTextPattern> pattern;winrt::check_hresult(root->GetCurrentPatternAs(UIA_TextPatternId,__uuidof(IUIAutomationTextPattern),pattern.put_void()));
            stage=3;winrt::com_ptr<IUIAutomationTextRange> range;winrt::check_hresult(pattern->get_DocumentRange(range.put()));
            if(revoke) { winrt::com_ptr<IUIAutomationTextRange> held;winrt::check_hresult(range->Clone(held.put()));retained.push_back(std::move(held)); }
            BSTR all{};winrt::check_hresult(range->GetText(128,&all));characters=SysStringLen(all);SysFreeString(all);
            winrt::check_hresult(range->MoveEndpointByRange(TextPatternRangeEndpoint_End,range.get(),TextPatternRangeEndpoint_Start));winrt::check_hresult(range->ExpandToEnclosingUnit(TextUnit_Word));
            stage=4;
            SafeArrayOwner rectangles;winrt::check_hresult(range->GetBoundingRectangles(&rectangles.value));double box[4]{};LONG start{},end{};
            if(!rectangles.value || SafeArrayGetDim(rectangles.value)!=1)winrt::throw_hresult(E_UNEXPECTED);
            winrt::check_hresult(SafeArrayGetLBound(rectangles.value,1,&start));winrt::check_hresult(SafeArrayGetUBound(rectangles.value,1,&end));
            if(static_cast<std::int64_t>(end)-start<3)winrt::throw_hresult(E_UNEXPECTED);
            for(LONG i=0;i<4;++i) { LONG at=start+i;winrt::check_hresult(SafeArrayGetElement(rectangles.value,&at,&box[i]));if(!std::isfinite(box[i]))winrt::throw_hresult(E_UNEXPECTED); }
            const auto x=box[0]+box[2]/2,y=box[1]+box[3]/2;
            if(box[2]<=0 || box[3]<=0 || !std::isfinite(x) || !std::isfinite(y) || x<std::numeric_limits<LONG>::min() || x>std::numeric_limits<LONG>::max() || y<std::numeric_limits<LONG>::min() || y>std::numeric_limits<LONG>::max())winrt::throw_hresult(E_UNEXPECTED);
            POINT point{static_cast<LONG>(x),static_cast<LONG>(y)};
            last_point=point;RECT bounds{};if(!GetWindowRect(window,&bounds))winrt::throw_last_error();point_inside=PtInRect(&bounds,point)!=FALSE;
            stage=5;winrt::com_ptr<IUIAutomationTextRange> from;winrt::check_hresult(pattern->RangeFromPoint(point,from.put()));BSTR word{};winrt::check_hresult(from->ExpandToEnclosingUnit(TextUnit_Word));winrt::check_hresult(from->GetText(100,&word));direct+=SysStringLen(word)>0;SysFreeString(word);
            if(!shown)continue;
            stage=6;
            const auto hit=WindowFromPoint(point);DWORD hit_pid{};GetWindowThreadProcessId(hit,&hit_pid);
            const auto property=source?L"OkuReadPrototype.Source":L"OkuReadPrototype.PointSource";
            pass_through+=hit_pid==source_pid && reinterpret_cast<std::uintptr_t>(GetPropW(GetAncestor(hit,GA_ROOT),property))==source_pid;
            // Only our marked overlay may be asked for text. A generated
            // source may belong to the separately bounded test process.
            winrt::com_ptr<IUIAutomationElement> element;winrt::check_hresult(automation->ElementFromPoint(point,element.put()));int actual{};winrt::check_hresult(element->get_CurrentProcessId(&actual));
            if(static_cast<unsigned long>(actual)==pid) {
                winrt::com_ptr<IUIAutomationTreeWalker> walker;winrt::check_hresult(automation->get_RawViewWalker(walker.put()));
                for(unsigned depth=0;depth<6 && element;++depth) {
                    BOOL same{};winrt::check_hresult(automation->CompareElements(root.get(),element.get(),&same));
                    if(same) { ++discovered;discovered_ancestor+=depth>0;break; }
                    winrt::com_ptr<IUIAutomationElement> parent;winrt::check_hresult(walker->GetParentElement(element.get(),parent.put()));element=std::move(parent);
                    if(element) { winrt::check_hresult(element->get_CurrentProcessId(&actual));if(static_cast<unsigned long>(actual)!=pid)break; }
                }
            }
        }
        if(revoke && direct==tested && tested) {
            std::printf("{\"event\":\"overlay_range_held\",\"windows\":%u}\n",tested);std::fflush(stdout);char instruction{};DWORD received{};
            if(!ReadFile(GetStdHandle(STD_INPUT_HANDLE),&instruction,1,&received,nullptr) || received!=1 || instruction!='C')winrt::throw_hresult(E_ABORT);
            for(const auto& held:retained) { BSTR old{};const auto status=held->GetText(128,&old);const auto count=SysStringLen(old);SysFreeString(old);
                if(!count && (status==UIA_E_ELEMENTNOTAVAILABLE || status==RPC_E_DISCONNECTED || status==CO_E_OBJNOTCONNECTED))++revoked;
            }
        }
    }catch(const winrt::hresult_error& failure) { error=static_cast<unsigned long>(failure.code().value); }catch(...) { error=ERROR_INVALID_DATA; }
    const bool methods=tested>0 && direct==tested && point_inside && !error && (!revoke || revoked==tested);const bool global=visible>0 && discovered==visible;
    std::printf("{\"event\":\"overlay_point_discovery\",\"methods_passed\":%s,\"global_discovery_passed\":%s,\"windows\":%u,\"direct_points\":%u,\"visible\":%u,\"discovered_overlays\":%u,\"discovered_ancestor\":%u,\"pass_through_points\":%u,\"stage\":%u,\"characters\":%u,\"point_inside\":%s,\"point_x\":%ld,\"point_y\":%ld,\"error\":%lu,\"input_sent\":false,\"images_saved\":false}\n",methods?"true":"false",global?"true":"false",tested,direct,visible,discovered,discovered_ancestor,pass_through,stage,characters,point_inside?"true":"false",last_point.x,last_point.y,error);
    if(revoke)std::printf("{\"event\":\"overlay_cached_ranges_revoked\",\"passed\":%s,\"ranges\":%u,\"revoked\":%u}\n",methods?"true":"false",tested,revoked);
    return methods && (!visible || global)?0:1;
}
struct SourceWindows { DWORD pid{};std::vector<HWND> windows; };
BOOL CALLBACK source_window(HWND window,LPARAM context) {
    auto& data=*reinterpret_cast<SourceWindows*>(context);DWORD actual{};GetWindowThreadProcessId(window,&actual);
    if(actual==data.pid && reinterpret_cast<std::uintptr_t>(GetPropW(window,L"OkuReadPrototype.Source"))==data.pid)data.windows.push_back(window);
    return TRUE;
}
int source_probe(wchar_t* owner,wchar_t* expected) {
    bool passed=false;unsigned labels{},windows{},wanted{},visible{};
    try {
        size_t used{};const auto pid=std::stoul(owner,&used);if(!pid || used!=wcslen(owner))return 2;
        wanted=std::stoul(expected,&used);if(!wanted || wanted>32 || used!=wcslen(expected))return 2;
        SourceWindows data{pid,{}};if(!EnumWindows(source_window,reinterpret_cast<LPARAM>(&data)))return 2;windows=static_cast<unsigned>(data.windows.size());
        winrt::init_apartment(winrt::apartment_type::multi_threaded);winrt::com_ptr<IUIAutomation> automation;
        winrt::check_hresult(CoCreateInstance(__uuidof(CUIAutomation),nullptr,CLSCTX_INPROC_SERVER,__uuidof(IUIAutomation),automation.put_void()));
        for(const auto window:data.windows) {
            visible+=IsWindowVisible(window)!=FALSE;
            winrt::com_ptr<IUIAutomationElement> root;winrt::check_hresult(automation->ElementFromHandle(window,root.put()));
            for(const auto* name:{L"Alpha upper left",L"Alpha upper right",L"Alpha lower left",L"Alpha lower right",L"Alpha beneath controls"}) {
                VARIANT value{};value.vt=VT_BSTR;value.bstrVal=SysAllocString(name);if(!value.bstrVal)return 2;
                winrt::com_ptr<IUIAutomationCondition> condition;const auto status=automation->CreatePropertyCondition(UIA_NamePropertyId,value,condition.put());VariantClear(&value);winrt::check_hresult(status);
                winrt::com_ptr<IUIAutomationElement> label;winrt::check_hresult(root->FindFirst(TreeScope_Descendants,condition.get(),label.put()));labels+=static_cast<bool>(label);
            }
        }
        passed=windows==wanted && labels==wanted*5;
    } catch(...) { }
    std::printf("{\"event\":\"source_uia_mta\",\"passed\":%s,\"windows\":%u,\"expected_windows\":%u,\"accessible_markers\":%u,\"visible_windows\":%u}\n",passed?"true":"false",windows,wanted,labels,visible);
    return passed?0:1;
}
int reading_probe(wchar_t* address,wchar_t* owner,bool expected_empty=false) {
    bool passed=false;unsigned length{},stage{};BOOL keyboard{};bool read_only=false,visible=false,root_available=false,text_available=false,word_navigation=false,point_reading=false,topmost=false;
    bool legacy_text=false,legacy_read_only=false,value_text=false,point_discovery=false,legacy_hit=false,bounds_available=false,tree_discovery=false;unsigned long error{};
    try {
        stage=1;
        size_t used{};const auto id=std::stoull(address,&used);if(!id || used!=wcslen(address))return 2;
        const auto pid=std::stoul(owner,&used);if(!pid || used!=wcslen(owner))return 2;
        const auto window=reinterpret_cast<HWND>(static_cast<std::uintptr_t>(id));DWORD actual{};GetWindowThreadProcessId(window,&actual);
        if(actual!=pid || reinterpret_cast<std::uintptr_t>(GetPropW(window,L"OkuReadPrototype.Reading"))!=pid)return 2;
        visible=IsWindowVisible(window)!=FALSE;topmost=(GetWindowLongPtrW(window,GWL_EXSTYLE)&WS_EX_TOPMOST)!=0;stage=2;
        winrt::init_apartment(winrt::apartment_type::multi_threaded);winrt::com_ptr<IUIAutomation> automation;
        winrt::check_hresult(CoCreateInstance(__uuidof(CUIAutomation),nullptr,CLSCTX_INPROC_SERVER,__uuidof(IUIAutomation),automation.put_void()));
        winrt::com_ptr<IUIAutomationElement> root;winrt::check_hresult(automation->ElementFromHandle(window,root.put()));
        root_available=static_cast<bool>(root);stage=3;
        // This is the fixed child ID of our marked native RichEdit document.
        const auto child=GetDlgItem(window,1001);if(!child || !IsChild(window,child))return 2;
        VARIANT value{};value.vt=VT_BSTR;value.bstrVal=SysAllocString(L"1001");if(!value.bstrVal)return 2;
        winrt::com_ptr<IUIAutomationCondition> condition;const auto status=automation->CreatePropertyCondition(UIA_AutomationIdPropertyId,value,condition.put());VariantClear(&value);winrt::check_hresult(status);
        winrt::com_ptr<IUIAutomationElement> text;winrt::check_hresult(root->FindFirst(TreeScope_Descendants,condition.get(),text.put()));tree_discovery=static_cast<bool>(text);
        // The system HWND proxy omits children of an unshown root. Headless
        // method checks may address our fixed child directly; visible checks
        // still require ordinary tree and global point discovery.
        if(!text && !visible)winrt::check_hresult(automation->ElementFromHandle(child,text.put()));
        text_available=static_cast<bool>(text);stage=4;if(!text)winrt::throw_hresult(UIA_E_ELEMENTNOTAVAILABLE);
        winrt::check_hresult(text->get_CurrentIsKeyboardFocusable(&keyboard));winrt::com_ptr<IUIAutomationTextPattern> pattern;
        stage=5;
        winrt::check_hresult(text->GetCurrentPatternAs(UIA_TextPatternId,__uuidof(IUIAutomationTextPattern),pattern.put_void()));
        stage=6;
        winrt::com_ptr<IUIAutomationTextRange> range;winrt::check_hresult(pattern->get_DocumentRange(range.put()));
        const auto canonical=[](BSTR value) {
            std::wstring result;const auto count=SysStringLen(value);result.reserve(count);
            for(unsigned i=0;i<count;++i) { if(value[i]==L'\r') { result+=L'\n';if(i+1<count && value[i+1]==L'\n')++i; }else result+=value[i]; }
            // RichEdit's implicit final paragraph and CRLF representation are
            // formatting differences, not missing recognized characters.
            while(!result.empty() && result.back()==L'\n')result.pop_back();return result;
        };
        BSTR content{};winrt::check_hresult(range->GetText(100000,&content));const auto document=canonical(content);length=static_cast<unsigned>(document.size());SysFreeString(content);
        winrt::com_ptr<IUIAutomationValuePattern> values;
        if(SUCCEEDED(text->GetCurrentPatternAs(UIA_ValuePatternId,__uuidof(IUIAutomationValuePattern),values.put_void()))) {
            BSTR value_content{};if(SUCCEEDED(values->get_CurrentValue(&value_content)))value_text=canonical(value_content)==document;SysFreeString(value_content);
        }
        winrt::com_ptr<IAccessible> legacy;winrt::check_hresult(AccessibleObjectFromWindow(child,static_cast<DWORD>(OBJID_CLIENT),__uuidof(IAccessible),legacy.put_void()));
        VARIANT self{};self.vt=VT_I4;self.lVal=CHILDID_SELF;BSTR legacy_content{};
        winrt::check_hresult(legacy->get_accValue(self,&legacy_content));legacy_text=canonical(legacy_content)==document;SysFreeString(legacy_content);
        VARIANT state{};winrt::check_hresult(legacy->get_accState(self,&state));legacy_read_only=state.vt==VT_I4 && (state.lVal&STATE_SYSTEM_READONLY);VariantClear(&state);
        stage=7;
        winrt::check_hresult(range->GetAttributeValue(UIA_IsReadOnlyAttributeId,&value));read_only=value.vt==VT_BOOL && value.boolVal==VARIANT_TRUE;VariantClear(&value);
        stage=8;
        const auto has_text=[](IUIAutomationTextRange* candidate) {
            BSTR value{};const auto status=candidate->GetText(100000,&value);const auto count=SysStringLen(value);SysFreeString(value);winrt::check_hresult(status);return count>0 && count<100000;
        };
        if(length) {
            winrt::com_ptr<IUIAutomationTextRange> word;winrt::check_hresult(range->Clone(word.put()));
            winrt::check_hresult(word->MoveEndpointByRange(TextPatternRangeEndpoint_End,word.get(),TextPatternRangeEndpoint_Start));
            winrt::check_hresult(word->ExpandToEnclosingUnit(TextUnit_Word));const bool first_word=has_text(word.get());int moved{};
            winrt::check_hresult(word->Move(TextUnit_Word,1,&moved));word_navigation=first_word && moved==1 && has_text(word.get());
        }
        stage=9;
        struct Rectangles { SAFEARRAY* value{};~Rectangles(){if(value)SafeArrayDestroy(value);} } rectangles;
        // Query the first visible word, not every paragraph in a long document.
        // System RichEdit can reject bounding rectangles for a range extending
        // beyond its viewport even though document text is fully available.
        winrt::com_ptr<IUIAutomationTextRange> first;winrt::check_hresult(range->Clone(first.put()));
        winrt::check_hresult(first->MoveEndpointByRange(TextPatternRangeEndpoint_End,first.get(),TextPatternRangeEndpoint_Start));
        if(length)winrt::check_hresult(first->ExpandToEnclosingUnit(TextUnit_Word));
        winrt::check_hresult(first->GetBoundingRectangles(&rectangles.value));
        POINT query{};bool have_point=false;
        if(rectangles.value && SafeArrayGetDim(rectangles.value)==1) {
            LONG begin{},end{};winrt::check_hresult(SafeArrayGetLBound(rectangles.value,1,&begin));winrt::check_hresult(SafeArrayGetUBound(rectangles.value,1,&end));
            if(end>=begin+3 && end-begin<400000) {
                double box[4]{};for(LONG i=0;i<4;++i) { LONG index=begin+i;winrt::check_hresult(SafeArrayGetElement(rectangles.value,&index,&box[i])); }
                if(std::isfinite(box[0]) && std::isfinite(box[1]) && std::isfinite(box[2]) && std::isfinite(box[3]) && box[2]>0 && box[3]>0) {
                    const double x=box[0]+box[2]*.25,y=box[1]+box[3]*.5;
                    if(x<std::numeric_limits<LONG>::min() || x>std::numeric_limits<LONG>::max() || y<std::numeric_limits<LONG>::min() || y>std::numeric_limits<LONG>::max())winrt::throw_hresult(E_INVALIDARG);
                    query={static_cast<LONG>(x),static_cast<LONG>(y)};have_point=true;bounds_available=true;
                }
            }
        }
        if(!have_point && !visible && length) { query={8,8};have_point=ClientToScreen(child,&query)!=FALSE; }
        if(have_point) {
            winrt::com_ptr<IUIAutomationTextRange> pointed;winrt::check_hresult(pattern->RangeFromPoint(query,pointed.put()));
            if(pointed) { winrt::check_hresult(pointed->ExpandToEnclosingUnit(TextUnit_Word));point_reading=has_text(pointed.get()); }
            if(visible) {
                // Global discovery is tested only after Win32 confirms the
                // point belongs to this own marked document. No pointer/input
                // changes, foreign text reads or assistive-app inspection.
                DWORD point_pid{};const auto hit=WindowFromPoint(query);GetWindowThreadProcessId(hit,&point_pid);
                if(point_pid==pid && (hit==window || IsChild(window,hit))) {
                    winrt::com_ptr<IUIAutomationElement> found;winrt::check_hresult(automation->ElementFromPoint(query,found.put()));
                    int found_pid{};winrt::check_hresult(found->get_CurrentProcessId(&found_pid));
                    if(static_cast<unsigned long>(found_pid)==pid) {
                        winrt::com_ptr<IUIAutomationTextPattern> discovered;winrt::check_hresult(found->GetCurrentPatternAs(UIA_TextPatternId,__uuidof(IUIAutomationTextPattern),discovered.put_void()));
                        winrt::com_ptr<IUIAutomationTextRange> discovered_range;winrt::check_hresult(discovered->RangeFromPoint(query,discovered_range.put()));
                        winrt::check_hresult(discovered_range->ExpandToEnclosingUnit(TextUnit_Word));point_discovery=has_text(discovered_range.get());
                    }
                    VARIANT hit_result{};winrt::check_hresult(legacy->accHitTest(query.x,query.y,&hit_result));legacy_hit=hit_result.vt==VT_I4 && hit_result.lVal==CHILDID_SELF;VariantClear(&hit_result);
                }
            }
        }
        const bool content_ok=expected_empty?length==0:length>0 && length<100000 && word_navigation && point_reading;
        passed=keyboard && read_only && content_ok && value_text && legacy_text && legacy_read_only && (!visible || (topmost && tree_discovery && (expected_empty || (bounds_available && point_discovery && legacy_hit))));stage=10;
    } catch(const winrt::hresult_error& failure) { error=static_cast<unsigned long>(failure.code().value); } catch(...) { error=ERROR_INVALID_DATA; }
    // Numeric-only, bounded and restricted to the marked OkuRead reading host.
    std::printf("{\"event\":\"reading_uia_mta\",\"passed\":%s,\"text_characters\":%u,\"read_only\":%s,\"keyboard_focusable\":%s,\"visible\":%s,\"topmost\":%s,\"word_navigation\":%s,\"point_reading\":%s,\"uia_root\":%s,\"text_element\":%s,\"value_text\":%s,\"legacy_text\":%s,\"legacy_read_only\":%s,\"tree_discovery\":%s,\"global_point_discovery\":%s,\"legacy_hit\":%s,\"bounds_available\":%s,\"stage\":%u,\"error\":%lu}\n",passed?"true":"false",length,read_only?"true":"false",keyboard?"true":"false",visible?"true":"false",topmost?"true":"false",word_navigation?"true":"false",point_reading?"true":"false",root_available?"true":"false",text_available?"true":"false",value_text?"true":"false",legacy_text?"true":"false",legacy_read_only?"true":"false",tree_discovery?"true":"false",point_discovery?"true":"false",legacy_hit?"true":"false",bounds_available?"true":"false",stage,error);
    return passed?0:1;
}
}

int wmain(int argc,wchar_t** argv) {
    // Validation-only queries of marked, generated or own-process UIA targets.
    if(argc==4 && std::wstring_view(argv[1])==L"--reading-probe")return reading_probe(argv[2],argv[3]);
    if(argc==4 && std::wstring_view(argv[1])==L"--generated-reading-contract")return okuread::prototype::test::generated_reading_probe(argv[2],argv[3]);
    if(argc==4 && std::wstring_view(argv[1])==L"--generated-reading-revoke")return okuread::prototype::test::generated_reading_probe(argv[2],argv[3],true);
    if(argc==4 && std::wstring_view(argv[1])==L"--empty-reading-probe")return reading_probe(argv[2],argv[3],true);
    if(argc==4 && std::wstring_view(argv[1])==L"--source-probe")return source_probe(argv[2],argv[3]);
    if(argc==3 && std::wstring_view(argv[1])==L"--overlay-point-probe")return overlay_point_probe(argv[2]);
    if(argc==4 && std::wstring_view(argv[1])==L"--overlay-point-probe")return overlay_point_probe(argv[2],argv[3]);
    if(argc==3 && std::wstring_view(argv[1])==L"--overlay-revoke-probe")return overlay_point_probe(argv[2],nullptr,true);
    if(argc==3 && std::wstring_view(argv[1])==L"--overlay-load-probe")return overlay_point_probe(argv[2],nullptr,true,true);
    if(argc==4 && std::wstring_view(argv[1])==L"--overlay-revoke-probe")return overlay_point_probe(argv[2],argv[3],true);
    return 2;
}
