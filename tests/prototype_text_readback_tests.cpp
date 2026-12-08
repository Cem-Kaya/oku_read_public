#include "text_readback.hpp"
#include "protocol.hpp"
#include <algorithm>
#include <array>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace std::string_view_literals;
void require(bool value,const char* reason) { if(!value)throw std::runtime_error(reason); }
bool matches(std::u16string_view source,std::u16string_view stored,std::size_t chunk) {
    okuread::prototype::TextReadback<char16_t> reader(source);
    for(std::size_t at=0;at<stored.size();at+=chunk)
        if(!reader.consume(std::span(stored.data()+at,std::min(chunk,stored.size()-at))))return false;
    return reader.complete();
}
}
int main() {
    try {
        const std::array<std::u16string_view,7> sources{u"",u"Alpha",u"\n\nMonitor 1\n\n",u"A\r\nB\rC\n",u"\u015Eehir A\u0308 \U0001F600 \u65E5\u672C\u8A9E",u"\u0627\u0644\u0639\u0631\u0628\u064A\u0629 12345",u"Alpha\0Omega"sv};
        unsigned cases{};
        for(const auto source:sources) {
            std::u16string lf,cr,crlf;
            for(std::size_t i=0;i<source.size();++i) {
                auto c=source[i];if(c==u'\r') { c=u'\n';if(i+1<source.size() && source[i+1]==u'\n')++i; }
                lf+=c;cr+=c==u'\n'?u'\r':c;if(c==u'\n')crlf+=u'\r';crlf+=c;
            }
            for(const auto& stored:{lf,cr,crlf})for(std::size_t chunk=1;chunk<=stored.size()+1;++chunk) {
                require(matches(source,stored,chunk),"Equivalent Unicode text failed across a chunk boundary.");++cases;
                if(!stored.empty())require(!matches(source,std::u16string_view(stored).substr(0,stored.size()-1),chunk) || (stored.back()==u'\n' && stored.size()>1 && stored[stored.size()-2]==u'\r'),"Truncated text was accepted.");
            }
        }
        require(!matches(u"Alpha",u"",1),"An empty native control was accepted for a nonempty document.");
        require(!matches(u"Alpha",u"AlXha",1),"Corrupted middle text was accepted.");
        require(!matches(u"Alpha",u"AlphaX",2),"Unexpected appended text was accepted.");
        require(!matches(u"\U0001F600",u"\U0001F601",1),"A changed surrogate pair was accepted.");
        require(!matches(u"A\u0308",u"\u00C4",1),"Distinct source code units were conflated.");
        std::u16string large(200000,u'X');large[100001]=u'\n';require(matches(large,large,1024),"A large document did not compare continuously.");
        large[99999]=u'Y';require(!matches(std::u16string(200000,u'X'),large,1024),"A large middle-document corruption was accepted.");
        using namespace okuread::prototype::ipc;
        const Command original{Kind::read,{7,9},0,123};const auto encoded=encode(original);const auto decoded=command(Kind::read,encoded.bytes);
        require(decoded.token==original.token && decoded.parameter==original.parameter,"The window-free protocol command round trip failed.");
        bool refused=false;try { command(Kind::read,std::span(encoded.bytes).first(encoded.bytes.size()-1)); }catch(const std::exception&) { refused=true; }
        require(refused,"A truncated protocol command was accepted.");
        std::cout<<"{\"event\":\"text_readback_contract\",\"passed\":true,\"chunk_cases\":"<<cases<<",\"windows_created\":false}\n";
        return 0;
    }catch(const std::exception& error) { std::cerr<<error.what()<<'\n';return 1; }
}
