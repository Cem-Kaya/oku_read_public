#pragma once
#include "install_paths.hpp"
#include "setup_manifest.hpp"
#include "../src/prototype/ui_settings.hpp"
#include <okuread/ocr/plan_version.hpp>
#include <bcrypt.h>
#include <objbase.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <functional>
#include <span>
#include <utility>

namespace okuread::setup {
namespace fs=std::filesystem;
class Error:public std::runtime_error {
public:
    Error(const char* text,DWORD value=ERROR_INSTALL_FAILURE):std::runtime_error(text),code(value){}
    DWORD code;
};
struct Cancelled:Error { Cancelled():Error("Installation cancelled.",ERROR_INSTALL_USEREXIT){} };
using Cancel=std::function<bool()>;
using Progress=std::function<void(const std::wstring&,std::uint64_t,std::uint64_t)>;
inline void require(bool value,const char* text) { if(!value)throw Error(text); }
inline void cancelled(const Cancel& cancel) { if(cancel && cancel())throw Cancelled{}; }
// A machine can have both an older GPU and a supported RTX. Keep this
// preflight independent of display routing, engine construction and capture.
template<class Compatible>
int first_compatible_device(int count,Compatible compatible,const Cancel& cancel) {
    cancelled(cancel);
    for(int device=0;device<count;++device) {
        const bool supported=compatible(device);
        cancelled(cancel);
        if(supported)return device;
    }
    return -1;
}
class Handle {
public:
    explicit Handle(HANDLE value=nullptr):value_(value){}
    ~Handle(){if(valid())CloseHandle(value_);}
    Handle(const Handle&)=delete;Handle& operator=(const Handle&)=delete;
    Handle(Handle&& other) noexcept:value_(std::exchange(other.value_,nullptr)){}
    Handle& operator=(Handle&& other) noexcept {if(this!=&other){if(valid())CloseHandle(value_);value_=std::exchange(other.value_,nullptr);}return *this;}
    bool valid()const{return value_ && value_!=INVALID_HANDLE_VALUE;}
    HANDLE get()const{return value_;}
private:HANDLE value_{};
};
inline std::string hex(std::span<const unsigned char> bytes) {
    std::string result;constexpr char digits[]="0123456789abcdef";
    for(const auto c:bytes){result+=digits[c>>4];result+=digits[c&15];}return result;
}
class Hash {
public:
    Hash() {
        require(BCryptOpenAlgorithmProvider(&algorithm_,BCRYPT_SHA256_ALGORITHM,nullptr,0)>=0,"SHA-256 is unavailable.");
        DWORD bytes{},returned{};
        if(BCryptGetProperty(algorithm_,BCRYPT_OBJECT_LENGTH,reinterpret_cast<PUCHAR>(&bytes),sizeof(bytes),&returned,0)<0){BCryptCloseAlgorithmProvider(algorithm_,0);throw Error("SHA-256 is unavailable.");}
        storage_.resize(bytes);
        if(BCryptCreateHash(algorithm_,&hash_,storage_.data(),bytes,nullptr,0,0)<0){BCryptCloseAlgorithmProvider(algorithm_,0);throw Error("SHA-256 is unavailable.");}
    }
    ~Hash(){if(hash_)BCryptDestroyHash(hash_);if(algorithm_)BCryptCloseAlgorithmProvider(algorithm_,0);}
    Hash(const Hash&)=delete;Hash& operator=(const Hash&)=delete;
    void add(std::span<const std::byte> bytes) {
        require(bytes.size()<=MAXDWORD,"Hash input exceeds its bound.");
        require(BCryptHashData(hash_,reinterpret_cast<PUCHAR>(const_cast<std::byte*>(bytes.data())),static_cast<ULONG>(bytes.size()),0)>=0,"SHA-256 failed.");
    }
    std::string finish() {
        std::array<unsigned char,32> bytes{};require(BCryptFinishHash(hash_,bytes.data(),static_cast<ULONG>(bytes.size()),0)>=0,"SHA-256 failed.");
        return hex(bytes);
    }
private:BCRYPT_ALG_HANDLE algorithm_{};BCRYPT_HASH_HANDLE hash_{};std::vector<UCHAR> storage_;
};
inline std::string new_id() {
    GUID guid{};require(SUCCEEDED(CoCreateGuid(&guid)),"A setup transaction could not be created.");
    const auto bytes=std::as_bytes(std::span(&guid,1));Hash hash;hash.add(bytes);return hash.finish().substr(0,32);
}
inline void ordinary_ancestors(const fs::path& path) {
    require(path.is_absolute(),"Setup requires an absolute local folder.");
    require(!path.native().starts_with(L"\\\\"),"Network setup folders are not supported.");
    auto current=path.root_path();
    for(const auto& part:path.relative_path()) {
        require(part!=L".." && part!=L"." && part.native().find(L':')==std::wstring::npos,"Invalid setup path.");
        current/=part;
        const auto attributes=GetFileAttributesW(current.c_str());
        if(attributes==INVALID_FILE_ATTRIBUTES){require(GetLastError()==ERROR_FILE_NOT_FOUND || GetLastError()==ERROR_PATH_NOT_FOUND,"A setup folder is unavailable.");continue;}
        require((attributes&FILE_ATTRIBUTE_REPARSE_POINT)==0,"Setup does not follow redirected folders.");
    }
}
inline void make_directories(const fs::path& path) {
    ordinary_ancestors(path);fs::create_directories(path);ordinary_ancestors(path);
}
inline Handle read_file(const fs::path& path) {
    ordinary_ancestors(path);
    Handle result(CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_SEQUENTIAL_SCAN,nullptr));
    require(result.valid(),"A required setup file is unavailable.");
    BY_HANDLE_FILE_INFORMATION info{};require(GetFileInformationByHandle(result.get(),&info)!=FALSE,"A setup file cannot be inspected.");
    require((info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))==0,"Setup requires ordinary files.");
    return result;
}
inline bool matches(const fs::path& path,std::string_view expected,std::uint64_t bytes,const Cancel& cancel={}) {
    try {
        auto file=read_file(path);LARGE_INTEGER size{};
        require(GetFileSizeEx(file.get(),&size)!=FALSE,"Cannot inspect a setup file's length.");
        if(size.QuadPart<0 || static_cast<std::uint64_t>(size.QuadPart)!=bytes)return false;
        Hash hash;std::array<std::byte,64*1024> buffer{};std::uint64_t received{};
        for(;;){cancelled(cancel);DWORD count{};require(ReadFile(file.get(),buffer.data(),static_cast<DWORD>(buffer.size()),&count,nullptr)!=FALSE,"Cannot read a setup file.");if(!count)break;received+=count;if(received>bytes)return false;hash.add(std::span(buffer.data(),count));}
        return received==bytes && hash.finish()==expected;
    }catch(const Cancelled&){throw;}catch(const std::exception&){return false;}
}
inline void write_new(const fs::path& path,std::string_view bytes) {
    ordinary_ancestors(path);
    Handle file(CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL|FILE_FLAG_WRITE_THROUGH,nullptr));
    require(file.valid(),"A setup transaction file could not be created.");
    DWORD count{};
    if(!WriteFile(file.get(),bytes.data(),static_cast<DWORD>(bytes.size()),&count,nullptr) || count!=bytes.size() || !FlushFileBuffers(file.get())){
        file=Handle{};DeleteFileW(path.c_str());
        throw Error("A setup transaction could not be saved.");
    }
}
inline std::string small_text(const fs::path& path,size_t limit=8192) {
    auto file=read_file(path);LARGE_INTEGER size{};require(GetFileSizeEx(file.get(),&size)!=FALSE && size.QuadPart>=0 && static_cast<std::uint64_t>(size.QuadPart)<=limit,"A setup transaction file is invalid.");
    std::string result(static_cast<size_t>(size.QuadPart),'\0');DWORD count{};
    require(ReadFile(file.get(),result.data(),static_cast<DWORD>(result.size()),&count,nullptr)!=FALSE && count==result.size(),"A setup transaction could not be read.");return result;
}
inline void copy_verified(const fs::path& source,const fs::path& destination,const Asset& asset,const Cancel& cancel={}) {
    make_directories(destination.parent_path());auto input=read_file(source);
    Handle output(CreateFileW(destination.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL|FILE_FLAG_WRITE_THROUGH,nullptr));
    require(output.valid(),"An existing setup file was not overwritten.");Hash hash;std::array<std::byte,64*1024> buffer{};std::uint64_t total{};
    for(;;){cancelled(cancel);DWORD count{};require(ReadFile(input.get(),buffer.data(),static_cast<DWORD>(buffer.size()),&count,nullptr)!=FALSE,"A verified setup file could not be copied.");if(!count)break;total+=count;require(total<=asset.bytes,"A setup file changed during copying.");hash.add(std::span(buffer.data(),count));DWORD written{};require(WriteFile(output.get(),buffer.data(),count,&written,nullptr)!=FALSE && written==count,"There is insufficient writable space for OkuRead.");}
    require(total==asset.bytes && hash.finish()==asset.sha256 && FlushFileBuffers(output.get()),"A copied setup file failed verification.");
}
inline std::string active_id(const fs::path& root) {
    const auto file=root/L"active.txt";if(!fs::exists(file))return {};
    const auto value=small_text(file,33);
    require(value.size()==33 && value.back()=='\n' && installation::generation_id(std::string_view(value).substr(0,32)),"OkuRead's active model configuration is invalid.");return value.substr(0,32);
}
inline void set_active(const fs::path& root,const std::string& id,const std::string& transaction) {
    require(installation::generation_id(id) && installation::generation_id(transaction),"An asset generation is invalid.");
    const auto part=root/(transaction+".active.part");write_new(part,id+"\n");
    require(MoveFileExW(part.c_str(),(root/L"active.txt").c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)!=FALSE,"OkuRead's model configuration could not be published.");
}
// "<recipe hash>-<content hash>.plan", as publish_artifact names a plan.
inline bool plan_name(std::wstring_view name) {
    const auto hash=[&](size_t at){return name.substr(at,64).find_first_not_of(L"0123456789abcdef")==std::wstring_view::npos;};
    return name.size()==134 && name.ends_with(L".plan") && name[64]==L'-' && hash(0) && hash(65);
}
// Whether this version of OkuRead still builds plans this way, for a model that
// the new generation has.
inline bool current_plan(const fs::path& plan,const fs::path& generation) {
    std::array<unsigned char,plan_model_offset+32> head{};DWORD count{};
    {
        const auto file=read_file(plan);
        require(ReadFile(file.get(),head.data(),static_cast<DWORD>(head.size()),&count,nullptr)!=FALSE,"Cannot read a prepared model.");
    }
    if(count!=head.size())return false;
    const auto model=hex(std::span(head).subspan(plan_model_offset));
    const auto matches_model=[&](const Asset& asset) {
        if(asset.sha256!=model || !fs::exists(generation/asset.relative))return false;
        const auto magic=plan_magic((asset.relative.starts_with(L"models/det/")?detector_plan:recognizer_plan).version);
        return std::memcmp(head.data(),magic.data(),magic.size())==0;
    };
    return std::any_of(assets.begin(),assets.end(),matches_model) || std::any_of(optional_assets.begin(),optional_assets.end(),matches_model);
}
// An app update rarely changes how models are prepared, so keep every intact
// plan that is still current. The app checks GPU, runtime and recipe itself
// before it uses one. A plan that cannot be kept is prepared again on the next
// read; it never fails setup.
inline unsigned keep_prepared_plans(const fs::path& previous,const fs::path& generation,const Cancel& cancel={}) {
    constexpr std::uint64_t limit=1024ULL*1024*1024;
    const auto source=previous/L"engines",destination=generation/L"engines";unsigned kept{},entries{};std::uint64_t total{};
    try {
        if(!fs::is_directory(source))return 0;
        ordinary_ancestors(source);
        for(const auto& entry:fs::directory_iterator(source)) {
            cancelled(cancel);const auto name=entry.path().filename().wstring();
            if(++entries>1024)break;
            if(!plan_name(name))continue;
            const auto target=destination/name;
            try {
                const auto bytes=entry.file_size();
                if(!bytes || bytes>limit-total || !current_plan(entry.path(),generation))continue;
                std::string content;for(const auto c:name.substr(65,64))content.push_back(static_cast<char>(c));
                copy_verified(entry.path(),target,Asset{{},{},content,bytes},cancel);total+=bytes;++kept;
            } catch(const Cancelled&) { throw; }
            catch(const std::exception&) { DeleteFileW(target.c_str()); }
        }
    } catch(const Cancelled&) { throw; }
    catch(const std::exception&) { }
    return kept;
}
// The directory is exclusively created by this transaction. Never traverse a
// reparse point; never delete an unrelated directory selected by a journal.
inline void remove_generation(const fs::path& root,const std::string& id) {
    require(installation::generation_id(id),"Invalid cleanup generation.");
    const auto directory=root/L"generations"/id;
    if(!fs::exists(directory))return;
    ordinary_ancestors(directory);
    require(small_text(directory/L"owner.txt",128)==std::string(manifest_id)+"\n"+id+"\n","An unowned model generation was preserved.");
    std::vector<fs::path> files,folders;size_t entries{};
    for(const auto& entry:fs::recursive_directory_iterator(directory)){
        require(++entries<=1024,"An unexpected model generation was preserved.");ordinary_ancestors(entry.path());
        const auto relative=entry.path().lexically_relative(directory).generic_wstring();
        if(entry.is_directory()){folders.push_back(entry.path());continue;}
        bool owned=relative==L"directml-only.txt" || relative==L"owner.txt" || relative==L"ready.txt" || relative==L"optional-models.txt" || relative==L"settings-before.txt" || relative==L"settings-after.txt" || relative==L"models/rec/medium/dictionary.bin";
        for(const auto& asset:assets)owned=owned || relative==asset.relative || relative==std::wstring(asset.relative)+L".part";
        for(const auto& asset:optional_assets)owned=owned || relative==asset.relative || relative==std::wstring(asset.relative)+L".part";
        const auto name=entry.path().filename().wstring();
        if(entry.path().parent_path()==directory/L"engines"){
            // publish_artifact uses an exclusive, random 256-bit temporary
            // name. A terminated setup helper cannot run its normal cleanup.
            const bool interrupted=name.size()==68 && name.ends_with(L".tmp") && name.substr(0,64).find_first_not_of(L"0123456789abcdef")==std::wstring::npos && entry.file_size()<=1024ULL*1024*1024;
            owned=owned || plan_name(name) || interrupted;
        }
        require(owned,"Unexpected files in a model generation were preserved.");files.push_back(entry.path());
    }
    for(const auto& file:files)require(DeleteFileW(file.c_str())!=FALSE,"An in-use model generation was preserved.");
    std::sort(folders.begin(),folders.end(),[](const auto& a,const auto& b){return a.native().size()>b.native().size();});
    for(const auto& folder:folders)fs::remove(folder);fs::remove(directory);
}
struct ExtraModelsOption {bool enabled;bool persist;};
inline ExtraModelsOption extra_models_option(const fs::path& root,std::wstring_view property) {
    require(property.empty() || property==L"0" || property==L"1","Invalid extra models option.");
    if(!property.empty())return {property==L"1",true};
    const auto settings=root.parent_path()/L"settings.txt";
    if(!fs::exists(settings))return {true,false};
    const auto value=prototype::parse_settings(small_text(settings,prototype::maximum_settings_bytes));
    require(value.has_value(),"Existing settings are invalid; they were preserved.");
    return {value->extra_models,false};
}
struct Transaction {
    fs::path root;std::string id,previous;
    fs::path generation()const{return root/L"generations"/id;}
    fs::path journal()const{return root/L"transactions"/(id+".txt");}
    static Transaction begin(const fs::path& root,const std::string& id) {
        require(installation::generation_id(id),"Invalid setup transaction.");make_directories(root/L"transactions");make_directories(root/L"generations");
        Transaction tx{root,id,active_id(root)};
        write_new(tx.journal(),std::string(manifest_id)+"\n"+id+"\n"+tx.previous+"\n");
        require(CreateDirectoryW(tx.generation().c_str(),nullptr)!=FALSE,"A setup generation already exists.");
        try{write_new(tx.generation()/L"owner.txt",std::string(manifest_id)+"\n"+id+"\n");}
        catch(...){
            // This call exclusively created the folder. Remove only that
            // still-empty folder; never traverse or remove unknown contents.
            RemoveDirectoryW(tx.generation().c_str());throw;
        }
        return tx;
    }
    static Transaction load(const fs::path& root,const std::string& id) {
        require(installation::generation_id(id),"Invalid setup transaction.");Transaction tx{root,id,{}};
        const auto prefix=std::string(manifest_id)+"\n"+id+"\n";const auto value=small_text(tx.journal(),256);
        require(value.starts_with(prefix) && value.back()=='\n',"Invalid setup journal.");tx.previous=value.substr(prefix.size(),value.size()-prefix.size()-1);
        require(tx.previous.empty() || installation::generation_id(tx.previous),"Invalid prior generation.");return tx;
    }
    void publish() {
        require(small_text(generation()/L"ready.txt",128)==std::string(manifest_id)+"\nready\n","Models are not ready.");
        require(active_id(root)==previous,"Another setup changed OkuRead's models.");set_active(root,id,id);
    }
    void save_extra_models(bool enabled) {
        const auto settings=root.parent_path()/L"settings.txt";
        prototype::UiSettings value;
        const bool existed=fs::exists(settings);
        const auto before=existed?small_text(settings,prototype::maximum_settings_bytes):std::string{};
        if(existed){const auto parsed=prototype::parse_settings(before);require(parsed.has_value(),"Existing settings are invalid; they were preserved.");value=*parsed;}
        value.extra_models=enabled;
        const auto after=prototype::serialize(value);
        write_new(generation()/L"settings-before.txt",before);
        write_new(generation()/L"settings-after.txt",after);
        const auto part=root/(id+".settings.part");write_new(part,after);
        require(MoveFileExW(part.c_str(),settings.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)!=FALSE,"Settings could not be saved.");
    }
    void rollback() {
        const auto backup=generation()/L"settings-before.txt", written=generation()/L"settings-after.txt";
        const auto settings=root.parent_path()/L"settings.txt";
        if(fs::exists(backup) && fs::exists(written) && fs::exists(settings) && small_text(settings,512)==small_text(written,512)){
            const auto before=small_text(backup,512);
            if(before.empty())require(DeleteFileW(settings.c_str())!=FALSE,"Cannot restore settings.");
            else {const auto part=root/(id+".restore.part");write_new(part,before);require(MoveFileExW(part.c_str(),settings.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)!=FALSE,"Cannot restore settings.");}
        }
        fs::remove(root/(id+".settings.part"));
        const auto active=active_id(root);
        if(active==id){if(previous.empty())require(DeleteFileW((root/L"active.txt").c_str())!=FALSE,"Cannot clear the failed asset generation.");else set_active(root,previous,id);}
        else require(active==previous,"A newer model generation was preserved.");
        remove_generation(root,id);fs::remove(root/(id+".active.part"));fs::remove(journal());
    }
    // DirectML-only setup can persist an explicit preference without creating
    // an active CUDA generation. The ordinary rollback restores the old value.
    void mark_directml_only() {
        write_new(generation()/L"directml-only.txt",id);
    }
    bool directml_only() const {
        const auto file=generation()/L"directml-only.txt";
        return fs::exists(file) && small_text(file,32)==id;
    }
    void commit_settings_only() {
        require(active_id(root)==previous,"Another setup changed OkuRead's models.");
        remove_generation(root,id);
        fs::remove(journal());
    }
    void commit() {
        require(active_id(root)==id,"The prepared asset generation is not active.");
        // A previous generation may still be held by an open reading app.
        // Preservation is safer than failing an already committed installation.
        if(!previous.empty())try{remove_generation(root,previous);}catch(const std::exception&){}
        fs::remove(generation()/L"settings-before.txt");fs::remove(generation()/L"settings-after.txt");
        fs::remove(journal());
    }
};
struct GenerationCleanup {unsigned removed{},preserved{};};
// Reclaim only generations whose marker and bounded contents prove ownership.
// A prior installer/service termination may leave a staging generation even
// after Windows Installer has removed its product registration.
inline GenerationCleanup cleanup_owned_generations(const fs::path& root,const std::string& keep) {
    GenerationCleanup result;const auto directory=root/L"generations";
    if(!fs::exists(directory))return result;
    ordinary_ancestors(directory);unsigned entries{};
    for(const auto& entry:fs::directory_iterator(directory)){
        if(++entries>1024){++result.preserved;break;}
        const auto wide=entry.path().filename().wstring();
        if(wide.size()!=32 || wide.find_first_not_of(L"0123456789abcdef")!=std::wstring::npos){++result.preserved;continue;}
        std::string name;name.reserve(32);for(const auto character:wide)name.push_back(static_cast<char>(character));if(name==keep)continue;
        try{
            ordinary_ancestors(entry.path());
            require(entry.is_directory(),"A non-directory model entry was preserved.");
            const auto journal=root/L"transactions"/(name+".txt");
            if(fs::exists(journal))(void)Transaction::load(root,name);
            remove_generation(root,name);++result.removed;
            if(fs::exists(journal))require(DeleteFileW(journal.c_str())!=FALSE,"An old setup journal was preserved.");
        }catch(const std::exception&){++result.preserved;}
    }
    return result;
}
}

namespace okuread::setup {
// A model is available only as a fully verified pair. Cancellation propagates.
template<class Fetch> std::array<bool,2> install_optional(const fs::path& generation,bool enabled,Fetch fetch) {
    std::array<bool,2> present{};
    if(enabled)for(size_t model=0;model<2;++model){
        try{for(size_t file=0;file<2;++file)fetch(optional_assets[model*2+file]);present[model]=true;}
        catch(const Cancelled&){throw;}
        catch(const std::exception&){
            for(size_t file=0;file<2;++file){const auto path=generation/optional_assets[model*2+file].relative;fs::remove(path);fs::remove(path.wstring()+L".part");}
        }
    }
    write_new(generation/L"optional-models.txt",std::string("tiny=")+(present[0]?"1":"0")+"\nsmall="+(present[1]?"1":"0")+"\n");
    return present;
}
}
