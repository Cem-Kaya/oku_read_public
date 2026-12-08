#pragma once
#include <string>
#include <string_view>
#include <vector>
#include <cwctype>

namespace okuread::reading_fixture {
struct Word {
    int start{},end{};
    std::wstring value;
    bool ordinary{};
};
struct Document {
    std::wstring value;
    std::vector<Word> words;
};
inline Document from_text(std::wstring value) {
    Document result;result.value=std::move(value);
    for(size_t at=0;at<result.value.size();) {
        if(iswspace(result.value[at])) { ++at;continue; }
        const auto start=at;bool ordinary=true;
        while(at<result.value.size() && !iswspace(result.value[at])) { ordinary=ordinary && result.value[at]<128 && iswalnum(result.value[at]);++at; }
        result.words.push_back({static_cast<int>(start),static_cast<int>(at),result.value.substr(start,at-start),ordinary});
    }
    return result;
}
inline Document generated(std::wstring_view kind,unsigned cluster,unsigned clusters,unsigned generation=0) {
    std::wstring value;
    auto& text=value;
    if(clusters>1 || generation)text=L"Block "+std::to_wstring(cluster+1)+L" update "+std::to_wstring(generation)+L"\n";
    if(kind==L"sentence")text+=L"Please try to read this";
    else if(kind==L"passage") {
        text+=L"Please try to read this longer passage\n"
            L"The river runs beside the quiet forest and the path continues across the bridge\n"
            L"Keep reading through the next line without opening another page\n\n"
            L"A small bird rests near the water while a fox waits under the old tree\n"
            L"Every word belongs to the same native document and the last word is finish";
    } else if(kind==L"unicode") {
        text+=L"Please try to read this\n"
            L"Türkçe İstanbul café naïve\n"
            L"Αλφα Βητα Привет мир\n"
            L"日本語 漢字 e\u0301 \U0001F642\n"
            L"The final word is finish";
    } else if(kind==L"long") {
        for(unsigned line=0;line<80;++line) {
            if(line)text+=L'\n';
            text+=L"The river runs beside the quiet forest and every word remains available for reading";
        }
        text+=L"\nThe final word is finish";
    }
    return from_text(std::move(value));
}
}
