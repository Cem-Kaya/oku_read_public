#pragma once
#include <windows.h>
#include <UIAutomation.h>
#include <winrt/base.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>
#include "generated_reading_data.hpp"

namespace okuread::prototype::test {
inline std::wstring normalized(std::wstring value) {
    std::wstring result;for(size_t i=0;i<value.size();++i) { if(value[i]==L'\r') { if(i+1<value.size() && value[i+1]==L'\n')++i;result+=L'\n'; }else result+=value[i]; }return result;
}
inline std::wstring without_final_break(std::wstring value) { while(!value.empty() && value.back()==L'\n')value.pop_back();return value; }
inline std::wstring page_body(std::wstring value) { value=without_final_break(std::move(value));const auto first=value.find_first_not_of(L'\n');return first==std::wstring::npos?std::wstring{}:value.substr(first); }
inline int generated_reading_probe(wchar_t* address,wchar_t* owner,bool revoke=false) {
    unsigned stage{},lines{},characters{},rectangles{},consumed{},revocations{},bounds_checks{};unsigned long error{},whole_bounds_error{};bool selected=false;int type{};
    try {
        size_t used{};const auto pid=std::stoul(owner,&used);check(pid && used==wcslen(owner));const auto window=reinterpret_cast<HWND>(static_cast<std::uintptr_t>(std::stoull(address,&used)));check(used==wcslen(address));DWORD actual{};GetWindowThreadProcessId(window,&actual);
        check(actual==pid && reinterpret_cast<std::uintptr_t>(GetPropW(window,L"OkuReadPrototype.GeneratedReading"))==pid && !IsWindowVisible(window));const auto child=GetDlgItem(window,1001);check(child!=nullptr);
        const auto paragraphs=static_cast<unsigned>(reinterpret_cast<INT_PTR>(GetPropW(window,L"OkuReadPrototype.GeneratedParagraphs")));check(paragraphs>0 && paragraphs<=100);
        const auto kind=static_cast<unsigned>(reinterpret_cast<INT_PTR>(GetPropW(window,L"OkuReadPrototype.GeneratedCase")));check(kind<=3);const auto expected=generated_reading_data(kind,paragraphs);characters=static_cast<unsigned>(expected.size());check(!expected.empty());
        const auto body=without_final_break(expected);
        winrt::init_apartment(winrt::apartment_type::multi_threaded);winrt::com_ptr<IUIAutomation> automation;winrt::check_hresult(CoCreateInstance(__uuidof(CUIAutomation),nullptr,CLSCTX_INPROC_SERVER,__uuidof(IUIAutomation),automation.put_void()));
        stage=1;winrt::com_ptr<IUIAutomationElement> element;winrt::check_hresult(automation->ElementFromHandle(child,element.put()));winrt::check_hresult(element->get_CurrentControlType(&type));check(type==UIA_DocumentControlTypeId);
        winrt::com_ptr<IUIAutomationTextPattern> pattern;winrt::check_hresult(element->GetCurrentPatternAs(UIA_TextPatternId,__uuidof(IUIAutomationTextPattern),pattern.put_void()));check(pattern!=nullptr);
        winrt::com_ptr<IUIAutomationTextRange> whole;winrt::check_hresult(pattern->get_DocumentRange(whole.put()));check(whole!=nullptr);check(without_final_break(normalized(text(whole.get())))==body);
        winrt::com_ptr<IUIAutomationValuePattern> value;winrt::check_hresult(element->GetCurrentPatternAs(UIA_ValuePatternId,__uuidof(IUIAutomationValuePattern),value.put_void()));check(value!=nullptr);String plain;winrt::check_hresult(value->get_CurrentValue(&plain.value));check(without_final_break(normalized(plain.str()))==body);
        winrt::com_ptr<IUIAutomationLegacyIAccessiblePattern> legacy;winrt::check_hresult(element->GetCurrentPatternAs(UIA_LegacyIAccessiblePatternId,__uuidof(IUIAutomationLegacyIAccessiblePattern),legacy.put_void()));check(legacy!=nullptr);String old;winrt::check_hresult(legacy->get_CurrentValue(&old.value));check(without_final_break(normalized(old.str()))==body);
        // Retain the reproduced system RichEdit whole-range bounds limitation
        // as evidence. It must not shorten the public reading document.
        stage=2;Array all_bounds;const auto all_status=whole->GetBoundingRectangles(&all_bounds.value);whole_bounds_error=static_cast<unsigned long>(all_status);check(SUCCEEDED(all_status) || all_status==E_UNEXPECTED);
        stage=3;winrt::com_ptr<IUIAutomationTextRange> line;winrt::check_hresult(whole->Clone(line.put()));winrt::check_hresult(line->MoveEndpointByRange(TextPatternRangeEndpoint_End,line.get(),TextPatternRangeEndpoint_Start));winrt::check_hresult(line->ExpandToEnclosingUnit(TextUnit_Line));
        std::wstring traversed;std::vector<winrt::com_ptr<IUIAutomationTextRange>> samples;
        for(size_t guard=0;guard<=expected.size();++guard) {
            const auto part=normalized(text(line.get()));traversed+=part;++lines;
            const auto checked=without_final_break(traversed);check(body.starts_with(checked));
            if(part.find_first_not_of(L"\n\r \t")!=std::wstring::npos && (samples.empty() || checked.size()>=body.size()/2)) { winrt::com_ptr<IUIAutomationTextRange> sample;winrt::check_hresult(line->Clone(sample.put()));if(samples.size()<3)samples.push_back(std::move(sample));else samples.back()=std::move(sample); }
            if(checked==body)break;
            int moved{};winrt::check_hresult(line->Move(TextUnit_Line,1,&moved));check(moved==1);
        }
        check(without_final_break(traversed)==body);consumed=characters;check(!samples.empty());
        // Read at the start, middle and end, in the same provider. Navigation
        // uses standard UIA only: no private page messages or test properties.
        winrt::com_ptr<IUIAutomationTextRange> held;
        for(auto& sample:samples) {
            stage=4;winrt::check_hresult(sample->MoveEndpointByRange(TextPatternRangeEndpoint_End,sample.get(),TextPatternRangeEndpoint_Start));winrt::check_hresult(sample->ExpandToEnclosingUnit(TextUnit_Word));winrt::check_hresult(sample->Select());
            winrt::com_ptr<IUIAutomationTextRangeArray> selection;winrt::check_hresult(pattern->GetSelection(selection.put()));int count{};winrt::check_hresult(selection->get_Length(&count));check(count==1);winrt::com_ptr<IUIAutomationTextRange> current;winrt::check_hresult(selection->GetElement(0,current.put()));BOOL same{};winrt::check_hresult(sample->Compare(current.get(),&same));check(same);selected=true;
            winrt::com_ptr<IUIAutomationTextRange> character;winrt::check_hresult(sample->Clone(character.put()));winrt::check_hresult(character->MoveEndpointByRange(TextPatternRangeEndpoint_End,character.get(),TextPatternRangeEndpoint_Start));winrt::check_hresult(character->ExpandToEnclosingUnit(TextUnit_Character));winrt::check_hresult(character->ScrollIntoView(TRUE));
            stage=5;Array bounds;winrt::check_hresult(character->GetBoundingRectangles(&bounds.value));check(bounds.value && SafeArrayGetDim(bounds.value)==1);LONG first{},last{};winrt::check_hresult(SafeArrayGetLBound(bounds.value,1,&first));winrt::check_hresult(SafeArrayGetUBound(bounds.value,1,&last));check(last>=first && (last-first+1)%4==0);
            RECT viewport{};check(GetWindowRect(child,&viewport)!=FALSE);
            for(LONG offset=first;offset<=last;offset+=4) { double box[4]{};for(LONG n=0;n<4;++n) { LONG at=offset+n;winrt::check_hresult(SafeArrayGetElement(bounds.value,&at,&box[n]));check(std::isfinite(box[n])); }check(box[2]>0 && box[3]>0 && box[0]>=viewport.left-1 && box[1]>=viewport.top-1 && box[0]+box[2]<=viewport.right+1 && box[1]+box[3]<=viewport.bottom+1);++rectangles; }++bounds_checks;
            if(revoke) { held=nullptr;winrt::check_hresult(sample->Clone(held.put())); }
        }
        stage=6;winrt::com_ptr<IUIAutomationTextRangeArray> visible;winrt::check_hresult(pattern->GetVisibleRanges(visible.put()));check(visible!=nullptr && !IsWindowVisible(window));
        check(without_final_break(normalized(text(whole.get())))==body);
        if(revoke) {
            const auto command=[](const char* event,char expected) { std::printf("{\"event\":\"%s\"}\n",event);std::fflush(stdout);char value{};DWORD read{};check(ReadFile(GetStdHandle(STD_INPUT_HANDLE),&value,1,&read,nullptr) && read==1 && value==expected); };
            const auto unavailable=[](HRESULT status) { return status==UIA_E_ELEMENTNOTAVAILABLE || status==RPC_E_DISCONNECTED || status==CO_E_OBJNOTCONNECTED; };
            stage=7;command("generated_reading_clear",'C');String cleared;const auto clear_status=held->GetText(128,&cleared.value);check(cleared.str().empty() && (SUCCEEDED(clear_status) || unavailable(clear_status)));++revocations;
            stage=8;command("generated_reading_destroy",'D');String destroyed;const auto destroy_status=held->GetText(128,&destroyed.value);check(!IsWindow(window) && destroyed.str().empty() && unavailable(destroy_status));++revocations;
        }
    }catch(const winrt::hresult_error& failure) { error=static_cast<unsigned long>(failure.code().value); }catch(...) { error=ERROR_INVALID_DATA; }
    const bool passed=!error && consumed==characters && selected && bounds_checks>0 && (!revoke || revocations==2);
    if(revoke)std::printf("{\"event\":\"native_cached_range_revocations\",\"passed\":%s,\"revocations\":%u}\n",passed?"true":"false",revocations);
    std::printf("{\"event\":\"generated_native_reading_contract\",\"passed\":%s,\"characters\":%u,\"source_characters_covered\":%u,\"lines_checked\":%u,\"small_range_rectangles\":%u,\"whole_bounds_hresult\":%lu,\"selection_round_trip\":%s,\"control_type\":%d,\"stage\":%u,\"error\":%lu,\"desktop_used\":false,\"text_saved\":false}\n",passed?"true":"false",characters,consumed,lines,rectangles,whole_bounds_error,selected?"true":"false",type,stage,error);return passed?0:1;
}
}
