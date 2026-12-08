#pragma once
#include <windows.h>
#include <shlobj.h>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace okuread::installation {
inline constexpr std::string_view medium_manifest="okuread-medium-20261103-v1";
inline bool generation_id(std::string_view value){
    return value.size()==32 && value.find_first_not_of("0123456789abcdef")==std::string_view::npos;
}
inline void ordinary_path(const std::filesystem::path& path){
    if(!path.is_absolute() || path.native().starts_with(L"\\\\"))throw std::runtime_error("OkuRead requires ordinary local model folders. Repair OkuRead in Installed apps.");
    auto current=path.root_path();
    for(const auto& part:path.relative_path()){
        if(part==L"." || part==L".." || part.native().find(L':')!=std::wstring::npos)
            throw std::runtime_error("OkuRead's installed model path is invalid.");
        current/=part;
        const auto attributes=GetFileAttributesW(current.c_str());
        if(attributes==INVALID_FILE_ATTRIBUTES || (attributes&FILE_ATTRIBUTE_REPARSE_POINT))
            throw std::runtime_error("OkuRead's installed models are unavailable. Repair OkuRead in Installed apps.");
    }
}
inline std::string marker(const std::filesystem::path& path,std::size_t limit){
    ordinary_path(path);
    const auto file=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    if(file==INVALID_HANDLE_VALUE)throw std::runtime_error("OkuRead's model configuration is unavailable. Repair OkuRead in Installed apps.");
    struct Close{HANDLE value;~Close(){CloseHandle(value);}} close{file};
    BY_HANDLE_FILE_INFORMATION info{};
    if(!GetFileInformationByHandle(file,&info) || (info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)) ||
       info.nFileSizeHigh || !info.nFileSizeLow || info.nFileSizeLow>limit)
        throw std::runtime_error("OkuRead's model configuration is invalid. Repair OkuRead in Installed apps.");
    std::string bytes(info.nFileSizeLow,'\0');DWORD count{};
    if(!ReadFile(file,bytes.data(),info.nFileSizeLow,&count,nullptr) || count!=info.nFileSizeLow)
        throw std::runtime_error("OkuRead's model configuration could not be read.");
    return bytes;
}
inline std::filesystem::path module_directory(){
    std::wstring value(32768,L'\0');const auto count=GetModuleFileNameW(nullptr,value.data(),static_cast<DWORD>(value.size()));
    if(!count || count>=value.size())throw std::runtime_error("OkuRead's application folder is unavailable.");
    value.resize(count);return std::filesystem::path(value).parent_path();
}
inline std::filesystem::path user_root(){
    PWSTR value{};
    if(FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData,KF_FLAG_DEFAULT,nullptr,&value)))
        throw std::runtime_error("The current user's application data folder is unavailable.");
    struct Free{PWSTR value;~Free(){CoTaskMemFree(value);}} free{value};
    return std::filesystem::path(value)/L"OkuRead";
}
inline std::filesystem::path installed_data_root(const std::filesystem::path& app_data){
    const auto root=app_data/L"assets";const auto active=marker(root/L"active.txt",33);
    if(active.size()!=33 || active.back()!='\n' || !generation_id(std::string_view(active).substr(0,32)))
        throw std::runtime_error("OkuRead's Medium models are not ready. Repair OkuRead in Installed apps.");
    const auto generation=root/L"generations"/active.substr(0,32);
    if(marker(generation/L"ready.txt",128)!=std::string(medium_manifest)+"\nready\n" ||
       marker(generation/L"owner.txt",128)!=std::string(medium_manifest)+"\n"+active.substr(0,32)+"\n")
        throw std::runtime_error("OkuRead's Medium setup did not finish. Repair OkuRead in Installed apps.");
    return generation;
}
inline std::filesystem::path data_root(){
#ifdef OKUREAD_INSTALLED_LAYOUT
    return installed_data_root(user_root());
#else
    return std::filesystem::path(L"Z:\\Projects\\OkuRead\\local-work-data");
#endif
}
inline std::filesystem::path tensorrt_bin(const std::filesystem::path& development_data){
#ifdef OKUREAD_INSTALLED_LAYOUT
    (void)development_data;return module_directory()/L"runtime";
#else
    return development_data/L"sdks/tensorrt-11.4.0.106/bin";
#endif
}
inline std::filesystem::path cuda_bin(const std::filesystem::path& development_data){
#ifdef OKUREAD_INSTALLED_LAYOUT
    (void)development_data;return module_directory()/L"runtime";
#else
    return development_data/L"sdks/cuda-12.9/bin";
#endif
}
} // namespace okuread::installation
