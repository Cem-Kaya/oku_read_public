#pragma once
#include <string>

namespace okuread::prototype::test {
// Generated literals shared by the test writer and independent UIA client.
// No screen or OCR data is accepted through this diagnostic channel.
inline std::wstring generated_reading_data(unsigned kind,unsigned paragraphs) {
    std::wstring source;
    if(kind==0)for(unsigned i=0;i<paragraphs;++i)source+=L"Generated paragraph "+std::to_wstring(i)+L": \u015Eehir 12345 \U0001F600.\n";
    else if(kind==1)for(unsigned i=0;i<16;++i)source+=L"Wrapped "+std::to_wstring(i)+L": caf\u00E9 A\u0308 \u015Eehir \U0001F600 \u65E5\u672C\u8A9E \u0627\u0644\u0639\u0631\u0628\u064A\u0629 12345. ";
    else if(kind==2)source=L"\n\nMonitor 1\n\n\n\n\n\n\n\n\n\n\n\nMonitor 2\n\n";
    else if(kind==3)for(unsigned i=0;i<128;++i)source+=L"W\U0001F600A\u0308";
    return source;
}
}
