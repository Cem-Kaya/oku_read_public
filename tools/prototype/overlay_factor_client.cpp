// Out-of-process UIA client for tests/prototype_overlay_factor_tests.cpp.
// It queries only windows owned by the fixture process that started it, on the
// same private test desktop. No input, pixels, settings or other processes.
#include "isolated_desktop.hpp"
#include <windows.h>
#include <ole2.h>
#include <UIAutomation.h>
#include <winrt/base.h>
#include <cmath>
#include <cstdio>
#include <cwctype>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {
using winrt::com_ptr;
struct Array { SAFEARRAY* value{};~Array() { if(value)SafeArrayDestroy(value); } };
struct String { BSTR value{};~String() { SysFreeString(value); } };
void check(bool okay) { if(!okay)winrt::throw_hresult(E_UNEXPECTED); }
std::wstring text(IUIAutomationTextRange* range) { String value;winrt::check_hresult(range->GetText(-1,&value.value));return value.value?std::wstring(value.value,SysStringLen(value.value)):std::wstring{}; }
std::wstring trimmed(std::wstring value) {
    while(!value.empty() && iswspace(value.back()))value.pop_back();
    size_t first{};while(first<value.size() && iswspace(value[first]))++first;return value.substr(first);
}
// RichEdit stores paragraph marks as CR and may append a final mark. This is
// the only normalization; every other UTF-16 unit is compared exactly.
std::wstring normalized(const std::wstring& value) {
    std::wstring result;for(size_t i=0;i<value.size();++i) { if(value[i]==L'\r') { result+=L'\n';if(i+1<value.size() && value[i+1]==L'\n')++i; }else result+=value[i]; }
    if(!result.empty() && result.back()==L'\n')result.pop_back();return result;
}
std::wstring widen(const std::string& value) { return std::wstring(value.begin(),value.end()); }
std::vector<std::wstring> split(const std::wstring& value,wchar_t separator) {
    std::vector<std::wstring> result;std::wstring current;for(const auto c:value) { if(c==separator) { result.push_back(current);current.clear(); }else current+=c; }result.push_back(current);return result;
}
std::vector<std::wstring> units(IUIAutomationTextPattern* pattern,TextUnit unit,unsigned& rectangles_ok) {
    com_ptr<IUIAutomationTextRange> document,cursor;winrt::check_hresult(pattern->get_DocumentRange(document.put()));winrt::check_hresult(document->Clone(cursor.put()));
    winrt::check_hresult(cursor->MoveEndpointByRange(TextPatternRangeEndpoint_End,cursor.get(),TextPatternRangeEndpoint_Start));
    std::vector<std::wstring> result;
    for(int i=0;i<64;++i) {
        com_ptr<IUIAutomationTextRange> item;winrt::check_hresult(cursor->Clone(item.put()));winrt::check_hresult(item->ExpandToEnclosingUnit(unit));
        const auto value=trimmed(text(item.get()));
        if(!value.empty()) {
            result.push_back(value);
            Array boxes;if(SUCCEEDED(item->GetBoundingRectangles(&boxes.value)) && boxes.value) {
                LONG low{},high{};SafeArrayGetLBound(boxes.value,1,&low);SafeArrayGetUBound(boxes.value,1,&high);
                bool positive=high-low+1>=4;for(LONG at=low;positive && at+3<=high;at+=4) { LONG w=at+2,h=at+3;double width{},height{};SafeArrayGetElement(boxes.value,&w,&width);SafeArrayGetElement(boxes.value,&h,&height);positive=width>0 && height>0; }
                rectangles_ok+=positive;
            }
        }
        // Stop at the document end: expanding a degenerate end position
        // returns the last unit again (observed with RichEdit lines).
        int moved{},at_end{};winrt::check_hresult(cursor->Move(unit,1,&moved));if(!moved)break;
        winrt::check_hresult(cursor->CompareEndpoints(TextPatternRangeEndpoint_Start,document.get(),TextPatternRangeEndpoint_End,&at_end));if(at_end>=0)break;
    }
    return result;
}
unsigned rectangle_count(IUIAutomationTextRange* range) {
    Array boxes;if(FAILED(range->GetBoundingRectangles(&boxes.value)) || !boxes.value)return 0;LONG low{},high{};SafeArrayGetLBound(boxes.value,1,&low);SafeArrayGetUBound(boxes.value,1,&high);return static_cast<unsigned>((high-low+1)/4);
}
bool range_contains(IUIAutomationTextRange* range,POINT point) {
    Array boxes;if(FAILED(range->GetBoundingRectangles(&boxes.value)) || !boxes.value)return false;LONG low{},high{};SafeArrayGetLBound(boxes.value,1,&low);SafeArrayGetUBound(boxes.value,1,&high);
    for(LONG at=low;at+3<=high;at+=4) { double b[4]{};for(LONG n=0;n<4;++n) { LONG i=at+n;SafeArrayGetElement(boxes.value,&i,&b[n]); }if(point.x>=b[0]-2 && point.x<=b[0]+b[2]+2 && point.y>=b[1]-2 && point.y<=b[1]+b[3]+2)return true; }
    return false;
}
HWND hit_root(POINT point,DWORD& pid) { const auto hit=WindowFromPoint(point);const auto root=hit?GetAncestor(hit,GA_ROOT):nullptr;pid=0;if(root)GetWindowThreadProcessId(root,&pid);return root; }
}

int overlay_factor_client(unsigned long fixture) {
    if(!okuread::prototype::on_isolated_test_desktop())return 77;
    winrt::init_apartment(winrt::apartment_type::multi_threaded);com_ptr<IUIAutomation> automation;
    winrt::check_hresult(CoCreateInstance(__uuidof(CUIAutomation),nullptr,CLSCTX_INPROC_SERVER,__uuidof(IUIAutomation),automation.put_void()));
    VARIANT document_type{};document_type.vt=VT_I4;document_type.lVal=UIA_DocumentControlTypeId;com_ptr<IUIAutomationCondition> is_document;
    winrt::check_hresult(automation->CreatePropertyCondition(UIA_ControlTypePropertyId,document_type,is_document.put()));
    std::printf("READY\n");std::fflush(stdout);
    for(std::string line;std::getline(std::cin,line);) {
        if(line=="QUIT")return 0;
        // CELL \t id \t hwnd \t source \t gap_x \t gap_y \t docs('#', lines '|') \t x,y,doc;...
        std::vector<std::string> field;{ std::stringstream stream(line);for(std::string part;std::getline(stream,part,'\t');)field.push_back(part); }
        if(field.size()!=8 || field[0]!="CELL")return 2;
        const auto id=field[1];const auto window=reinterpret_cast<HWND>(static_cast<std::uintptr_t>(std::stoull(field[2])));const auto source=reinterpret_cast<HWND>(static_cast<std::uintptr_t>(std::stoull(field[3])));
        const POINT gap{std::stol(field[4]),std::stol(field[5])};const auto documents=split(widen(field[6]),L'#');
        std::vector<POINT> points;std::vector<int> point_documents;{ std::stringstream stream(field[7]);for(std::string item;std::getline(stream,item,';');) { long x{},y{};int d{};if(sscanf_s(item.c_str(),"%ld,%ld,%d",&x,&y,&d)!=3)return 2;points.push_back({x,y});point_documents.push_back(d); } }
        std::vector<std::wstring> expected_words,expected_lines;
        for(const auto& document:documents)for(const auto& text_line:split(document,L'|')) { expected_lines.push_back(text_line);for(const auto& word:split(text_line,L' '))expected_words.push_back(word); }
        int root_type{},element_type{};unsigned document_rects{},document_cover{},stage{},found_documents{},exact{},raw_exact{},point_matches{},point_in_rect{},hit_own{},hit_source{},element_matches{},element_own_text{},element_exact{},word_rects{},line_rects{},found_lines{};
        bool root_text=false,words_ok=false,lines_ok=false,gap_own=false,gap_source=false,selection_ok=false,caret_available=false,caret_active=false,caret_at_end=false,focusable=false,focused=false,retained_unavailable=false,stale_after_close=false;
        long retained_status{};unsigned long error{};const auto started=GetTickCount64();std::vector<com_ptr<IUIAutomationElement>> elements;com_ptr<IUIAutomationTextRange> retained;
        try {
            DWORD owner{};GetWindowThreadProcessId(window,&owner);check(owner==fixture && GetPropW(window,L"OkuReadFactor.Cell"));
            stage=1;com_ptr<IUIAutomationElement> root;winrt::check_hresult(automation->ElementFromHandle(window,root.put()));winrt::check_hresult(root->get_CurrentControlType(&root_type));
            { com_ptr<IUIAutomationTextPattern> own;root_text=SUCCEEDED(root->GetCurrentPatternAs(UIA_TextPatternId,__uuidof(IUIAutomationTextPattern),own.put_void())) && own; }
            // Provider boundary: the text must be on Document elements. A
            // root fallback is reported separately and never counted as one.
            stage=2;com_ptr<IUIAutomationElementArray> all;winrt::check_hresult(root->FindAll(TreeScope_Subtree,is_document.get(),all.put()));int count{};winrt::check_hresult(all->get_Length(&count));found_documents=static_cast<unsigned>(count);
            for(int i=0;i<count;++i) { com_ptr<IUIAutomationElement> element;winrt::check_hresult(all->GetElement(i,element.put()));elements.push_back(std::move(element)); }
            if(elements.empty() && root_text)elements.push_back(root);
            std::vector<com_ptr<IUIAutomationTextPattern>> patterns;std::vector<std::wstring> words,lines;
            stage=3;
            for(size_t i=0;i<elements.size();++i) {
                com_ptr<IUIAutomationTextPattern> pattern;winrt::check_hresult(elements[i]->GetCurrentPatternAs(UIA_TextPatternId,__uuidof(IUIAutomationTextPattern),pattern.put_void()));check(static_cast<bool>(pattern));
                com_ptr<IUIAutomationTextRange> range;winrt::check_hresult(pattern->get_DocumentRange(range.put()));const auto value=text(range.get());
                if(i<documents.size()) { auto wanted=documents[i];for(auto& c:wanted)if(c==L'|')c=L'\n';exact+=normalized(value)==wanted;raw_exact+=value==wanted; }
                if(i==0) { winrt::check_hresult(range->Clone(retained.put())); }
                document_rects+=rectangle_count(range.get());
                for(size_t w=0;w<points.size();++w)if(static_cast<size_t>(point_documents[w])==i)document_cover+=range_contains(range.get(),points[w]);
                for(auto& w:units(pattern.get(),TextUnit_Word,word_rects))words.push_back(w);
                for(auto& l:units(pattern.get(),TextUnit_Line,line_rects))lines.push_back(l);
                patterns.push_back(std::move(pattern));
            }
            words_ok=words==expected_words;lines_ok=lines==expected_lines;found_lines=static_cast<unsigned>(lines.size());
            stage=4;
            for(size_t w=0;w<points.size();++w) {
                const auto d=static_cast<size_t>(point_documents[w]);if(d>=patterns.size())continue;
                com_ptr<IUIAutomationTextRange> from;winrt::check_hresult(patterns[d]->RangeFromPoint(points[w],from.put()));winrt::check_hresult(from->ExpandToEnclosingUnit(TextUnit_Word));
                point_matches+=w<expected_words.size() && trimmed(text(from.get()))==expected_words[w];point_in_rect+=range_contains(from.get(),points[w]);
                DWORD pid{};const auto hit=hit_root(points[w],pid);hit_own+=hit==window;hit_source+=hit==source;
                // UIA point discovery only after native identity is ours.
                if(pid!=fixture)continue;
                com_ptr<IUIAutomationElement> found;winrt::check_hresult(automation->ElementFromPoint(points[w],found.put()));winrt::check_hresult(found->get_CurrentControlType(&element_type));
                BOOL same{};winrt::check_hresult(automation->CompareElements(found.get(),elements[d].get(),&same));element_matches+=same!=FALSE;
                com_ptr<IUIAutomationTextPattern> own;if(SUCCEEDED(found->GetCurrentPatternAs(UIA_TextPatternId,__uuidof(IUIAutomationTextPattern),own.put_void())) && own) {
                    ++element_own_text;com_ptr<IUIAutomationTextRange> range;if(SUCCEEDED(own->get_DocumentRange(range.put()))) { auto wanted=documents[d];for(auto& c:wanted)if(c==L'|')c=L'\n';element_exact+=normalized(text(range.get()))==wanted; }
                }
            }
            { DWORD pid{};const auto hit=hit_root(gap,pid);gap_own=hit==window;gap_source=hit==source; }
            stage=5;
            if(!patterns.empty() && !points.empty()) {
                com_ptr<IUIAutomationTextRange> word;winrt::check_hresult(patterns[0]->RangeFromPoint(points[0],word.put()));winrt::check_hresult(word->ExpandToEnclosingUnit(TextUnit_Word));
                // Select the word itself, without its trailing separator.
                const auto plain=trimmed(text(word.get()));int moved{};winrt::check_hresult(word->MoveEndpointByRange(TextPatternRangeEndpoint_End,word.get(),TextPatternRangeEndpoint_Start));
                winrt::check_hresult(word->MoveEndpointByUnit(TextPatternRangeEndpoint_End,TextUnit_Character,static_cast<int>(plain.size()),&moved));
                winrt::check_hresult(word->Select());com_ptr<IUIAutomationTextRangeArray> selection;winrt::check_hresult(patterns[0]->GetSelection(selection.put()));int selected{};winrt::check_hresult(selection->get_Length(&selected));
                if(selected==1) { com_ptr<IUIAutomationTextRange> current;winrt::check_hresult(selection->GetElement(0,current.put()));BOOL same{};winrt::check_hresult(word->Compare(current.get(),&same));selection_ok=same && text(current.get())==plain; }
                com_ptr<IUIAutomationTextPattern2> caret;
                if(SUCCEEDED(elements[0]->GetCurrentPatternAs(UIA_TextPattern2Id,__uuidof(IUIAutomationTextPattern2),caret.put_void())) && caret) {
                    BOOL active{};com_ptr<IUIAutomationTextRange> position;
                    if(SUCCEEDED(caret->GetCaretRange(&active,position.put())) && position) { caret_available=true;caret_active=active!=FALSE;int difference{};caret_at_end=SUCCEEDED(position->CompareEndpoints(TextPatternRangeEndpoint_Start,word.get(),TextPatternRangeEndpoint_End,&difference)) && difference==0; }
                }
                BOOL value{};winrt::check_hresult(elements[0]->get_CurrentIsKeyboardFocusable(&value));focusable=value!=FALSE;winrt::check_hresult(elements[0]->get_CurrentHasKeyboardFocus(&value));focused=value!=FALSE;
            }
        }catch(const winrt::hresult_error& failure) { error=static_cast<unsigned long>(failure.code().value); }catch(...) { error=ERROR_INVALID_DATA; }
        const auto query_ms=GetTickCount64()-started;
        std::printf("HELD\t%s\n",id.c_str());std::fflush(stdout);
        std::string closed;if(!std::getline(std::cin,closed) || closed!="CLOSED\t"+id)return 2;
        try {
            if(retained) { String old;const auto status=retained->GetText(-1,&old.value);retained_status=status;retained_unavailable=FAILED(status) && SysStringLen(old.value)==0; }
            if(!points.empty()) {
                DWORD pid{};hit_root(points[0],pid);
                if(pid==fixture) { com_ptr<IUIAutomationElement> found;if(SUCCEEDED(automation->ElementFromPoint(points[0],found.put())) && found) { int type{},owner_pid{};found->get_CurrentControlType(&type);found->get_CurrentProcessId(&owner_pid);stale_after_close=type==UIA_DocumentControlTypeId && static_cast<unsigned long>(owner_pid)==fixture; } }
            }
        }catch(...) { stale_after_close=true; }
        std::printf("RESULT\t{\"id\":\"%s\",\"stage\":%u,\"error\":%lu,\"root_type\":%d,\"root_text_pattern\":%s,\"documents_expected\":%zu,\"documents_found\":%u,\"text_elements\":%zu,\"documents_exact\":%u,\"documents_raw_exact\":%u,"
            "\"document_rects\":%u,\"document_rects_cover_points\":%u,\"words_expected\":%zu,\"words_ok\":%s,\"word_rects_ok\":%u,\"lines_expected\":%zu,\"lines_found\":%u,\"lines_ok\":%s,\"line_rects_ok\":%u,\"points\":%zu,\"point_word_matches\":%u,\"point_in_word_rect\":%u,"
            "\"hit_own\":%u,\"hit_source\":%u,\"element_doc_matches\":%u,\"element_type\":%d,\"element_own_text\":%u,\"element_text_exact\":%u,\"gap_hit_own\":%s,\"gap_hit_source\":%s,"
            "\"selection_ok\":%s,\"caret_available\":%s,\"caret_active\":%s,\"caret_at_selection_end\":%s,\"keyboard_focusable\":%s,\"has_keyboard_focus\":%s,"
            "\"retained_unavailable_after_close\":%s,\"retained_status\":%ld,\"stale_document_at_point_after_close\":%s,\"query_ms\":%llu}\n",
            id.c_str(),stage,error,root_type,root_text?"true":"false",documents.size(),found_documents,elements.size(),exact,raw_exact,
            document_rects,document_cover,expected_words.size(),words_ok?"true":"false",word_rects,expected_lines.size(),found_lines,lines_ok?"true":"false",line_rects,points.size(),point_matches,point_in_rect,
            hit_own,hit_source,element_matches,element_type,element_own_text,element_exact,gap_own?"true":"false",gap_source?"true":"false",
            selection_ok?"true":"false",caret_available?"true":"false",caret_active?"true":"false",caret_at_end?"true":"false",focusable?"true":"false",focused?"true":"false",
            retained_unavailable?"true":"false",retained_status,stale_after_close?"true":"false",static_cast<unsigned long long>(query_ms));
        std::fflush(stdout);
    }
    return 2;
}
