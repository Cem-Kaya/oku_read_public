#pragma once
#ifdef _WIN32
#include <windows.h>
#include <shlobj.h>
#ifdef small
#undef small
#endif
#else
#include <cstdlib>
#endif
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace okuread::installation {
inline constexpr std::string_view medium_manifest="okuread-medium-20261103-v1";
inline bool generation_id(std::string_view value){
    return value.size()==32 && value.find_first_not_of("0123456789abcdef")==std::string_view::npos;
}
#ifdef _WIN32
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
inline std::filesystem::path env_path(const wchar_t* name){
    wchar_t value[32768]{};
    const auto count=GetEnvironmentVariableW(name,value,32768);
    if(!count || count>=32768)return {};
    return std::filesystem::path(value).lexically_normal();
}
#else
// Linux development layout only. The installed (packaged) Linux layout is not
// decided yet; see docs/decisions/0028-linux-build.md.
inline std::filesystem::path module_directory(){
    std::error_code ec;
    const auto executable=std::filesystem::read_symlink("/proc/self/exe",ec);
    if(ec || !executable.is_absolute())throw std::runtime_error("OkuRead's application folder is unavailable.");
    return executable.parent_path();
}
inline std::filesystem::path env_path(const wchar_t* name){
    std::string narrow;
    for(auto* c=name;*c;++c){
        if(*c<=0 || *c>0x7f)return {};
        narrow.push_back(static_cast<char>(*c));
    }
    const char* value=std::getenv(narrow.c_str());
    if(!value || !*value)return {};
    return std::filesystem::path(value).lexically_normal();
}
#endif
inline std::filesystem::path work_root(){
    if(const auto override_root=env_path(L"OKUREAD_WORK_DIR");!override_root.empty())return override_root;
    // Derive `<work>` from `<work>/build/<preset>/<exe>` so moving or deleting
    // a repo or worktree needs zero hardcoded paths.
    auto cursor=module_directory();
    for(int depth=0;depth<5 && cursor.has_parent_path();++depth){
        const auto parent=cursor.parent_path();
        if(cursor.filename()==L"build" && parent!=cursor)return parent;
        if(std::filesystem::is_directory(cursor/L".work"))return cursor/L".work";
        if(parent==cursor)break;
        cursor=parent;
    }
    return module_directory().parent_path();
}
inline std::filesystem::path worktree_common_work(const std::filesystem::path& local_work){
    // In a git worktree, `<repo>/.git` is a file containing `gitdir: <main>/.git/worktrees/<name>`.
    // Share read-only models and compiled TensorRT engines from `<main>/.work` while keeping
    // build trees and test evidence isolated inside each worktree's own `.work/`.
    const auto repo=local_work.filename()==L".work"?local_work.parent_path():std::filesystem::path{};
    if(repo.empty())return {};
    std::error_code ec;
    const auto dot_git=repo/L".git";
    if(!std::filesystem::is_regular_file(dot_git,ec))return {};
    std::ifstream in(dot_git);
    std::string line;
    if(!std::getline(in,line))return {};
    while(!line.empty() && (line.back()=='\r' || line.back()=='\n' || line.back()==' '))line.pop_back();
    constexpr std::string_view prefix="gitdir:";
    if(!line.starts_with(prefix))return {};
    auto rest=line.substr(prefix.size());
    while(!rest.empty() && rest.front()==' ')rest.erase(rest.begin());
    std::filesystem::path gitdir(rest);
    if(gitdir.is_relative())gitdir=(repo/gitdir).lexically_normal();
    // `<main>/.git/worktrees/<name>` -> walk up to `<main>`.
    if(gitdir.has_parent_path() && gitdir.parent_path().filename()==L"worktrees" &&
       gitdir.parent_path().has_parent_path() && gitdir.parent_path().parent_path().filename()==L".git"){
        const auto common_work=gitdir.parent_path().parent_path().parent_path()/L".work";
        if(std::filesystem::is_directory(common_work/L"models",ec))return common_work;
    }
    return {};
}
inline std::filesystem::path data_root(){
#ifdef OKUREAD_INSTALLED_LAYOUT
#ifndef _WIN32
#error "OkuRead has no installed Linux layout yet; build Linux without OKUREAD_INSTALLED_LAYOUT."
#endif
    return installed_data_root(user_root());
#else
    if(const auto override_assets=env_path(L"OKUREAD_ASSETS_DIR");!override_assets.empty())return override_assets;
    const auto local=work_root();
    std::error_code ec;
    if(std::filesystem::is_directory(local/L"models",ec))return local;
    if(const auto shared=worktree_common_work(local);!shared.empty())return shared;
    return local;
#endif
}
inline std::filesystem::path evidence_root(){
    return work_root()/L"evidence";
}
inline bool is_under_evidence(const std::filesystem::path& candidate){
#ifdef _WIN32
    if(candidate.empty())return false;
    auto normalized=candidate.lexically_normal();
    normalized.make_preferred();
    const auto text=normalized.wstring();
    if(text.find(L"..")!=std::wstring::npos)return false;
    auto base=evidence_root().lexically_normal();
    base.make_preferred();
    auto prefix=base.wstring();
    if(!prefix.empty() && prefix.back()!=L'\\')prefix.push_back(L'\\');
    return text.size()>prefix.size() && _wcsnicmp(text.c_str(),prefix.c_str(),prefix.size())==0;
#else
    // Linux paths are case-sensitive.
    if(candidate.empty() || !candidate.is_absolute())return false;
    const auto text=candidate.lexically_normal().native();
    if(text.find("..")!=std::string::npos)return false;
    auto prefix=evidence_root().lexically_normal().native();
    if(!prefix.empty() && prefix.back()!='/')prefix.push_back('/');
    return text.size()>prefix.size() && text.compare(0,prefix.size(),prefix)==0;
#endif
}
#ifdef _WIN32
inline std::filesystem::path tensorrt_bin(const std::filesystem::path& development_data){
#ifdef OKUREAD_INSTALLED_LAYOUT
    (void)development_data;return module_directory()/L"runtime";
#else
#ifdef OKUREAD_TENSORRT_RTX
    (void)development_data;
    if(const auto root=env_path(L"TENSORRT_RTX_ROOT");!root.empty())return root/L"bin";
    throw std::runtime_error("Set TENSORRT_RTX_ROOT to the TensorRT for RTX SDK folder.");
#else
    if(const auto root=env_path(L"TENSORRT_ROOT");!root.empty())return root/L"bin";
    if(const auto root=env_path(L"OKUREAD_TENSORRT_DIR");!root.empty())return root/L"bin";
    const auto local=development_data/L"sdks/tensorrt/bin";
    if(std::filesystem::is_directory(local))return local;
    throw std::runtime_error("TensorRT runtime directory not found. Set TENSORRT_ROOT to your global TensorRT SDK folder.");
#endif
#endif
}
inline std::filesystem::path cuda_bin(const std::filesystem::path& development_data){
#ifdef OKUREAD_INSTALLED_LAYOUT
    (void)development_data;return module_directory()/L"runtime";
#else
    const auto pick=[](const std::filesystem::path& root)->std::filesystem::path{
        if(root.empty())return {};
        // CUDA 13.x places runtime/NVRTC DLLs in bin/x64; CUDA 12.x places them in bin.
#ifdef _M_ARM64
        if(std::filesystem::is_directory(root/L"bin/arm64"))return root/L"bin/arm64";
#else
        if(std::filesystem::is_directory(root/L"bin/x64"))return root/L"bin/x64";
#endif
        if(std::filesystem::is_directory(root/L"bin"))return root/L"bin";
        return {};
    };
    if(const auto explicit_bin=env_path(L"OKUREAD_CUDA_BIN");!explicit_bin.empty())return explicit_bin;
    if(const auto from_env=pick(env_path(L"CUDA_PATH"));!from_env.empty())return from_env;
    if(const auto from_local=pick(development_data/L"sdks/cuda");!from_local.empty())return from_local;
    throw std::runtime_error("CUDA runtime directory not found. Set CUDA_PATH to your global CUDA Toolkit folder.");
#endif
}
#endif
} // namespace okuread::installation
