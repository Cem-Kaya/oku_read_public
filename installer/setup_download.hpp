#pragma once
#include "setup_core.hpp"
#include <winhttp.h>
#include <chrono>
#include <cwctype>

namespace okuread::setup {
class Internet {
public:
    explicit Internet(HINTERNET value=nullptr):value_(value){}
    ~Internet(){if(value_)WinHttpCloseHandle(value_);}
    Internet(const Internet&)=delete;Internet& operator=(const Internet&)=delete;
    HINTERNET get()const{return value_;}
private:HINTERNET value_{};
};
inline bool allowed_download_host(std::wstring host) {
    std::transform(host.begin(),host.end(),host.begin(),[](wchar_t c){return static_cast<wchar_t>(std::towlower(c));});
    return host==L"huggingface.co" || host==L"hf.co" || host.ends_with(L".huggingface.co") || host.ends_with(L".hf.co");
}
struct DownloadUrl { std::wstring host,path;INTERNET_PORT port{}; };
inline DownloadUrl download_url(const std::wstring& url) {
    require(url.size()<16384,"A model download redirect exceeds its bound.");
    URL_COMPONENTS parts{};parts.dwStructSize=sizeof(parts);parts.dwHostNameLength=static_cast<DWORD>(-1);parts.dwUrlPathLength=static_cast<DWORD>(-1);parts.dwExtraInfoLength=static_cast<DWORD>(-1);parts.dwUserNameLength=static_cast<DWORD>(-1);parts.dwPasswordLength=static_cast<DWORD>(-1);
    require(WinHttpCrackUrl(url.c_str(),0,0,&parts)!=FALSE && parts.nScheme==INTERNET_SCHEME_HTTPS && parts.nPort==443 && !parts.dwUserNameLength && !parts.dwPasswordLength,"A model download requires a trusted HTTPS address.");
    DownloadUrl result{std::wstring(parts.lpszHostName,parts.dwHostNameLength),std::wstring(parts.lpszUrlPath,parts.dwUrlPathLength),parts.nPort};
    require(allowed_download_host(result.host),"A model download redirected outside its trusted hosts.");
    if(parts.dwExtraInfoLength)result.path.append(parts.lpszExtraInfo,parts.dwExtraInfoLength);
    require(result.path.find(L'#')==std::wstring::npos,"A model download address is invalid.");return result;
}
inline std::wstring header(HINTERNET request,DWORD name) {
    DWORD bytes{};
    if(WinHttpQueryHeaders(request,name,WINHTTP_HEADER_NAME_BY_INDEX,nullptr,&bytes,WINHTTP_NO_HEADER_INDEX))return {};
    if(GetLastError()==ERROR_WINHTTP_HEADER_NOT_FOUND)return {};
    require(GetLastError()==ERROR_INSUFFICIENT_BUFFER && bytes>0 && bytes<=32768,"A model download header is invalid.");
    std::wstring value(bytes/sizeof(wchar_t),L'\0');
    require(WinHttpQueryHeaders(request,name,WINHTTP_HEADER_NAME_BY_INDEX,value.data(),&bytes,WINHTTP_NO_HEADER_INDEX)!=FALSE,"A model download header is unavailable.");
    value.resize(bytes/sizeof(wchar_t));while(!value.empty() && !value.back())value.pop_back();return value;
}
inline void download_once(const Asset& asset,const fs::path& destination,const Cancel& cancel,const Progress& progress) {
    cancelled(cancel);make_directories(destination.parent_path());
    require(!fs::exists(destination),"A model download will not overwrite an existing file.");
    const auto part=fs::path(destination.native()+L".part");ordinary_ancestors(part);
    struct Partial {fs::path path;bool owned{};~Partial(){if(owned)DeleteFileW(path.c_str());}} partial{part,false};
    Internet session(WinHttpOpen(L"OkuReadSetup/0.1",WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,WINHTTP_NO_PROXY_NAME,WINHTTP_NO_PROXY_BYPASS,0));
    require(session.get()!=nullptr,"Windows networking is unavailable. Check your connection and retry.");
    require(WinHttpSetTimeouts(session.get(),5000,5000,5000,5000)!=FALSE,"Model download timeouts could not be configured.");
    std::wstring url(asset.url);const auto started=std::chrono::steady_clock::now();
    for(unsigned redirects=0;redirects<=8;++redirects){
        cancelled(cancel);const auto address=download_url(url);
        Internet connection(WinHttpConnect(session.get(),address.host.c_str(),address.port,0));
        require(connection.get()!=nullptr,"The model server cannot be reached. Check your connection or proxy and retry.");
        Internet request(WinHttpOpenRequest(connection.get(),L"GET",address.path.c_str(),nullptr,WINHTTP_NO_REFERER,WINHTTP_DEFAULT_ACCEPT_TYPES,WINHTTP_FLAG_SECURE));
        require(request.get()!=nullptr,"The model download could not start.");
        DWORD disabled=WINHTTP_DISABLE_REDIRECTS;
        require(WinHttpSetOption(request.get(),WINHTTP_OPTION_DISABLE_FEATURE,&disabled,sizeof(disabled))!=FALSE,"Secure model redirects could not be configured.");
        require(WinHttpSendRequest(request.get(),L"Accept-Encoding: identity\r\n",static_cast<DWORD>(-1),WINHTTP_NO_REQUEST_DATA,0,0,0)!=FALSE && WinHttpReceiveResponse(request.get(),nullptr)!=FALSE,"The model download failed. Check your internet, proxy and TLS connection, then retry.");
        DWORD status{},bytes=sizeof(status);
        require(WinHttpQueryHeaders(request.get(),WINHTTP_QUERY_STATUS_CODE|WINHTTP_QUERY_FLAG_NUMBER,WINHTTP_HEADER_NAME_BY_INDEX,&status,&bytes,WINHTTP_NO_HEADER_INDEX)!=FALSE,"The model server's response is invalid.");
        if(status==301 || status==302 || status==303 || status==307 || status==308){
            require(redirects<8,"The model server sent too many redirects.");const auto next=header(request.get(),WINHTTP_QUERY_LOCATION);
            require(!next.empty(),"The model server sent an empty redirect.");
            url=next.starts_with(L"/")?L"https://"+address.host+next:next;
            (void)download_url(url);continue;
        }
        require(status==200,"The model server refused the download. Retry after checking internet access.");
        const auto encoding=header(request.get(),WINHTTP_QUERY_CONTENT_ENCODING);
        require(encoding.empty() || encoding==L"identity","The model server changed its transfer encoding.");
        const auto length=header(request.get(),WINHTTP_QUERY_CONTENT_LENGTH);
        if(!length.empty()){
            require(length.find_first_not_of(L"0123456789")==std::wstring::npos && length.size()<=12,"The model server reported an invalid file length.");
            require(std::stoull(length)==asset.bytes,"The model server reported an unexpected file length.");
        }
        Handle file(CreateFileW(part.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL|FILE_FLAG_WRITE_THROUGH,nullptr));
        require(file.valid(),"A model staging file could not be created. Check available disk space.");partial.owned=true;
        Hash hash;std::array<std::byte,64*1024> buffer{};std::uint64_t total{};
        for(;;){
            cancelled(cancel);require(std::chrono::steady_clock::now()-started<std::chrono::minutes(15),"The model download exceeded its time limit. Retry with a working connection.");
            DWORD received{};
            require(WinHttpReadData(request.get(),buffer.data(),static_cast<DWORD>(buffer.size()),&received)!=FALSE,"The model download was interrupted. Check your connection and retry.");
            if(!received)break;total+=received;require(total<=asset.bytes,"The downloaded model exceeds its pinned length.");
            hash.add(std::span(buffer.data(),received));DWORD written{};
            require(WriteFile(file.get(),buffer.data(),received,&written,nullptr)!=FALSE && written==received,"There is insufficient writable space for the model download.");
            if(progress)progress(fs::path(asset.relative).filename().wstring(),total,asset.bytes);
        }
        cancelled(cancel);
        require(total==asset.bytes && hash.finish()==asset.sha256,"The downloaded model failed SHA-256 verification. Retry; unverified bytes will not be used.");
        require(FlushFileBuffers(file.get())!=FALSE,"The verified model could not be saved.");file=Handle{};
        require(MoveFileExW(part.c_str(),destination.c_str(),MOVEFILE_WRITE_THROUGH)!=FALSE,"The verified model could not be published.");partial.owned=false;return;
    }
    throw Error("The model download did not complete.");
}
}
