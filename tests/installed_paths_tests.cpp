#include <okuread/ocr/install_paths.hpp>
#include <chrono>
#include <cstdio>
#include <fstream>

namespace fs=std::filesystem;
using namespace okuread::installation;
int wmain(int argc,wchar_t** argv){
    unsigned checks{};const auto check=[&](bool value,const char* text){++checks;if(!value)throw std::runtime_error(text);};
    const auto refuses=[](const auto& action){try{action();return false;}catch(const std::exception&){return true;}};
    try{
        if(argc!=2)throw std::runtime_error("A dedicated generated fixture directory is required.");
        const fs::path root=argv[1];const auto base=fs::path(L"Z:\\Projects\\OkuRead\\local-work-data\\evidence");
        check(root.is_absolute() && root.parent_path()==base && root.filename().native().starts_with(L"installed-paths-"),"unexpected fixture root");
        check(fs::create_directory(root),"fixture root must be new");
        const std::string id(32,'a');const auto assets=root/L"assets",generation=assets/L"generations"/id;
        fs::create_directories(generation);
        const auto write=[](const fs::path& path,std::string_view value){std::ofstream out(path,std::ios::binary|std::ios::trunc);out.write(value.data(),static_cast<std::streamsize>(value.size()));if(!out)throw std::runtime_error("fixture write failed");};
        const auto active=assets/L"active.txt",owner=generation/L"owner.txt",ready=generation/L"ready.txt";
        write(active,id+"\n");write(owner,std::string(medium_manifest)+"\n"+id+"\n");write(ready,std::string(medium_manifest)+"\nready\n");
        check(installed_data_root(root)==generation,"valid completed generation did not resolve");
        check(generation_id(id) && !generation_id(std::string(32,'A')) && !generation_id(std::string(31,'a')),"generation parser boundary");
        for(const auto& bad:std::vector<std::string>{"",std::string(31,'a')+"\n",id,id+"\r\n",id+"\nx",std::string(32,'A')+"\n",std::string(32,'.')+"\n",std::string(1024,'a'),std::string("\0",1)+std::string(31,'a')+"\n"}){
            write(active,bad);check(refuses([&]{(void)installed_data_root(root);}),"malformed active marker accepted");
        }
        write(active,id+"\n");
        for(const auto& bad:std::vector<std::string>{"","ready\n",std::string(medium_manifest)+"\nready\ntrailing",std::string(512,'x')}){
            write(ready,bad);check(refuses([&]{(void)installed_data_root(root);}),"incomplete generation accepted");
        }
        write(ready,std::string(medium_manifest)+"\nready\n");write(owner,std::string(medium_manifest)+"\n"+std::string(32,'b')+"\n");
        check(refuses([&]{(void)installed_data_root(root);}),"generation ownership mismatch accepted");
        write(owner,std::string(medium_manifest)+"\n"+id+"\n");
        fs::remove(ready);check(refuses([&]{(void)installed_data_root(root);}),"missing completion marker accepted");
        fs::create_directory(ready);check(refuses([&]{(void)installed_data_root(root);}),"directory used as marker");fs::remove(ready);
        write(ready,std::string(medium_manifest)+"\nready\n");
        check(refuses([&]{ordinary_path(root/L".."/root.filename());}),"parent traversal accepted");
        check(refuses([&]{ordinary_path(fs::path(L"\\\\server\\share\\models"));}),"network model root accepted");
        check(refuses([&]{ordinary_path(fs::path(L"relative\\models"));}),"relative model root accepted");
        const auto link=root/L"redirected";
        const bool link_created=CreateSymbolicLinkW(link.c_str(),assets.c_str(),SYMBOLIC_LINK_FLAG_DIRECTORY|SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)!=FALSE;
        if(link_created){check(refuses([&]{ordinary_path(link/L"active.txt");}),"redirected model ancestor accepted");check(RemoveDirectoryW(link.c_str())!=FALSE,"fixture symlink cleanup failed");}
#ifdef OKUREAD_INSTALLED_LAYOUT
        check(tensorrt_bin(root)==module_directory()/L"runtime" && cuda_bin(root)==tensorrt_bin(root),"installed libraries depend on development storage");
#else
        check(data_root()==fs::path(L"Z:\\Projects\\OkuRead\\local-work-data"),"development layout changed");
        check(tensorrt_bin(root)==root/L"sdks/tensorrt-11.4.0.106/bin","development runtime path changed");
#endif
        check(installed_data_root(root)==generation,"rejected marker damaged later resolution");
        for(const auto& file:{active,owner,ready})check(fs::remove(file),"fixture marker cleanup failed");
        for(const auto& folder:{generation,assets/L"generations",assets,root})check(fs::remove(folder),"fixture folder cleanup failed");
        std::printf("{\"passed\":true,\"checks\":%u,\"reparse_test_exercised\":%s,\"network_used\":false,\"gpu_used\":false,\"windows_created\":false}\n",checks,link_created?"true":"false");return 0;
    }catch(const std::exception& failure){std::fprintf(stderr,"Installed path contract: %s\n",failure.what());return 1;}
}
