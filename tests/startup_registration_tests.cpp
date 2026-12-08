#include "startup_registration.hpp"
#include <iostream>
#include <stdexcept>

using namespace okuread::native_app;
#define CHECK(value) do { if(!(value))throw std::runtime_error("Startup check failed at line "+std::to_string(__LINE__)); } while(false)
int main(){
    const auto path=std::filesystem::path(L"C:\\Apps with spaces\\OkuRead\\oku_read.exe");
    const auto command=startup_command(path);
    CHECK(command==L"\"C:\\Apps with spaces\\OkuRead\\oku_read.exe\" --startup");
    for(const auto bad:{L"relative.exe",L"C:\\bad\"name.exe",L"C:\\bad\nname.exe"}){
        bool rejected{};try{(void)startup_command(bad);}catch(const std::invalid_argument&){rejected=true;}CHECK(rejected);
    }
    const auto test_key=L"Software\\OkuReadStartupTest-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64());
    HKEY key{};
    CHECK(RegCreateKeyExW(HKEY_CURRENT_USER,test_key.c_str(),0,nullptr,REG_OPTION_VOLATILE,KEY_ALL_ACCESS,nullptr,&key,nullptr)==ERROR_SUCCESS);
    struct Cleanup {std::wstring path;HKEY handle;~Cleanup(){if(handle)RegCloseKey(handle);if(!path.empty())RegDeleteTreeW(HKEY_CURRENT_USER,path.c_str());}} cleanup{test_key,key};
    StartupRegistration entry(HKEY_CURRENT_USER,test_key);
    CHECK(!entry.enabled(path));CHECK(entry.set(path,false));CHECK(entry.set(path,true));CHECK(entry.enabled(path));
    CHECK(entry.set(path,true));
    const wchar_t other[]=L"unrelated value";
    CHECK(RegSetValueExW(key,L"OtherApplication",0,REG_SZ,reinterpret_cast<const BYTE*>(other),sizeof(other))==ERROR_SUCCESS);
    CHECK(entry.set(path,false));CHECK(!entry.enabled(path));
    DWORD bytes{};CHECK(RegQueryValueExW(key,L"OtherApplication",nullptr,nullptr,nullptr,&bytes)==ERROR_SUCCESS);
    const auto second=std::filesystem::path(L"C:\\Other folder\\oku_read.exe");
    CHECK(entry.set(second,true));CHECK(!entry.enabled(path));CHECK(!entry.set(path,false));CHECK(entry.enabled(second));
    CHECK(entry.set(second,false));
    const DWORD foreign=42;
    CHECK(RegSetValueExW(key,startup_value_name,0,REG_DWORD,reinterpret_cast<const BYTE*>(&foreign),sizeof(foreign))==ERROR_SUCCESS);
    CHECK(!entry.enabled(path));CHECK(!entry.set(path,false));
    DWORD type{};bytes=sizeof(DWORD);DWORD retained{};
    CHECK(RegQueryValueExW(key,startup_value_name,nullptr,&type,reinterpret_cast<BYTE*>(&retained),&bytes)==ERROR_SUCCESS);
    CHECK(type==REG_DWORD && retained==foreign);
    const wchar_t malformed[]={L'x',L'y'};
    CHECK(RegSetValueExW(key,startup_value_name,0,REG_SZ,reinterpret_cast<const BYTE*>(malformed),sizeof(malformed))==ERROR_SUCCESS);
    CHECK(!entry.enabled(path));CHECK(!entry.set(path,false));
    CHECK(entry.set(path,true));CHECK(entry.set(path,false));
    StartupRegistration invalid(nullptr,L"invalid");CHECK(!invalid.set(path,true));
    CHECK(RegDeleteValueW(key,L"OtherApplication")==ERROR_SUCCESS);
    CHECK(RegCloseKey(key)==ERROR_SUCCESS);cleanup.handle=nullptr;
    CHECK(RegDeleteTreeW(HKEY_CURRENT_USER,test_key.c_str())==ERROR_SUCCESS);cleanup.path.clear();
    CHECK(RegOpenKeyExW(HKEY_CURRENT_USER,test_key.c_str(),0,KEY_READ,&key)==ERROR_FILE_NOT_FOUND);
    std::cout<<"{\"event\":\"startup_registration_contract\",\"passed\":true,\"real_startup_key_modified\":false,\"test_key_volatile\":true,\"test_key_removed\":true}\n";
}
