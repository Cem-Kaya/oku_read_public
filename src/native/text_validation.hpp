#pragma once
#include <okuread/prototype/text_unit.hpp>
#include <string_view>

namespace okuread::native_app {
// The Windows text boundary uses UTF-16, including paired supplementary characters.
inline bool valid_document_text(text_view text) noexcept {
    for(std::size_t i=0;i<text.size();++i){
        const auto unit=static_cast<unsigned>(text[i]);
        if(unit==0 || (unit<32 && unit!=9 && unit!=10 && unit!=13))return false;
        if(unit>=0xd800 && unit<=0xdbff){
            if(++i==text.size())return false;
            const auto low=static_cast<unsigned>(text[i]);if(low<0xdc00 || low>0xdfff)return false;
        }else if(unit>=0xdc00 && unit<=0xdfff)return false;
    }
    return true;
}
}
