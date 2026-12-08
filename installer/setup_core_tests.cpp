#include "setup_download.hpp"
#include "overlapped_io.hpp"
#include <cstdio>
using namespace okuread::setup;
int wmain(int argc,wchar_t** argv){
    unsigned checks{};
    const auto check=[&](bool condition){++checks;require(condition,"Offline setup contract failed.");};
    const auto refuses=[&](const auto& action){try{action();return false;}catch(const std::exception&){return true;}};
    try{
        require(argc==2,"An isolated fixture folder is required.");
        const auto root=fs::absolute(argv[1]).lexically_normal();
        require(root.native().starts_with(L"Z:\\Projects\\OkuRead\\local-work-data\\evidence\\msi-core-"),"Test storage is outside its dedicated fixture.");
        make_directories(root);
        const std::string first(32,'a'),stable(32,'b'),failed(32,'c'),unknown(32,'d');
        auto transaction=Transaction::begin(root,first);check(active_id(root).empty());
        check(refuses([&]{transaction.publish();}));
        write_new(transaction.generation()/L"ready.txt",std::string(manifest_id)+"\nready\n");transaction.publish();check(active_id(root)==first);
        transaction.rollback();check(active_id(root).empty() && !fs::exists(transaction.generation()) && !fs::exists(transaction.journal()));
        transaction=Transaction::begin(root,stable);write_new(transaction.generation()/L"ready.txt",std::string(manifest_id)+"\nready\n");transaction.publish();transaction.commit();
        check(active_id(root)==stable && fs::exists(transaction.generation()) && !fs::exists(transaction.journal()));
        auto replacement=Transaction::begin(root,failed);write_new(replacement.generation()/L"ready.txt",std::string(manifest_id)+"\nready\n");replacement.publish();check(active_id(root)==failed);
        Transaction::load(root,failed).rollback();check(active_id(root)==stable && !fs::exists(replacement.generation()));
        auto protected_generation=Transaction::begin(root,unknown);
        const auto foreign=protected_generation.generation()/L"unowned.bin";write_new(foreign,"generated fixture");
        check(refuses([&]{protected_generation.rollback();}));check(fs::exists(foreign) && active_id(root)==stable);
        require(DeleteFileW(foreign.c_str())!=FALSE,"Cannot remove the fixture's known file.");protected_generation.rollback();
        auto interrupted=Transaction::begin(root,std::string(32,'e'));
        make_directories(interrupted.generation()/L"engines");
        write_new(interrupted.generation()/L"engines"/(std::wstring(64,L'a')+L".tmp"),"interrupted generated plan bytes");
        const auto foreign_temporary=interrupted.generation()/L"engines/unrelated.tmp";write_new(foreign_temporary,"owner fixture");
        check(refuses([&]{interrupted.rollback();}));check(fs::exists(foreign_temporary) && active_id(root)==stable);
        require(DeleteFileW(foreign_temporary.c_str())!=FALSE,"Cannot remove known foreign fixture.");
        interrupted.rollback();check(!fs::exists(interrupted.generation()) && !fs::exists(interrupted.journal()) && active_id(root)==stable);
        // Isolated per-case application data; never write owner's preferences.
        for(unsigned scenario=0;scenario<7;++scenario){
            const auto base=root/(L"optional-case-"+std::to_wstring(scenario));
            auto old=Transaction::begin(base/L"assets",std::string(32,'2'));
            // A 0.2.11 generation owns the Medium files and dictionary, with
            // no optional files or availability marker.
            for(const auto& asset:assets){make_directories((old.generation()/asset.relative).parent_path());write_new(old.generation()/asset.relative,"previous Medium asset fixture");}
            make_directories((old.generation()/dictionary.relative).parent_path());write_new(old.generation()/dictionary.relative,"previous dictionary fixture");
            write_new(old.generation()/L"ready.txt",std::string(manifest_id)+"\nready\n");old.publish();old.commit();
            okuread::prototype::UiSettings preferences;preferences.interval_ms=5000;
            auto preference_bytes=okuread::prototype::serialize(preferences);
            if(scenario==0){const auto start=preference_bytes.find("extra_models=");preference_bytes.erase(start,preference_bytes.find('\n',start)-start+1);}
            write_new(base/L"settings.txt",preference_bytes);
            auto next=Transaction::begin(base/L"assets",std::string(32,'3'));
            unsigned fetched{};
            const auto present=install_optional(next.generation(),scenario!=3,[&](const Asset& item){
                ++fetched;make_directories((next.generation()/item.relative).parent_path());
                write_new(next.generation()/item.relative,"synthetic verified fixture");
                if((scenario==1 && item.relative==optional_assets[1].relative) || scenario==2)throw Error("Injected optional verification/download failure");
            });
            check(present[0]==(scenario!=1 && scenario!=2 && scenario!=3));check(present[1]==(scenario!=2 && scenario!=3));
            if(scenario==3){check(fetched==0);next.save_extra_models(false);check(!okuread::prototype::parse_settings(small_text(base/L"settings.txt"))->extra_models);}
            if(scenario==4 || scenario==6){
                // Actual mandatory hash/size failure after optional success.
                const auto bad=next.generation()/L"models/det/medium/inference.onnx.part";
                make_directories(bad.parent_path());write_new(bad,"corrupt mandatory fixture");
                check(refuses([&]{copy_verified(bad,next.generation()/assets[0].relative,assets[0]);}));
                // Prior generation/settings survive rollback.
                if(scenario==6)next.save_extra_models(false);
                next.rollback();check(active_id(next.root)==old.id && !fs::exists(next.generation()));
                check(small_text(base/L"settings.txt")==okuread::prototype::serialize(preferences));
                for(const auto& asset:assets)check(small_text(old.generation()/asset.relative)=="previous Medium asset fixture");
            }else{
                write_new(next.generation()/L"ready.txt",std::string(manifest_id)+"\nready\n");next.publish();next.commit();
                check(!fs::exists(old.generation()) && active_id(next.root)==next.id);
                check(okuread::prototype::parse_settings(small_text(base/L"settings.txt"))->interval_ms==5000);
                if(scenario==0)check(small_text(base/L"settings.txt")==preference_bytes && extra_models_option(next.root,L"").enabled);
            }
            const auto removed=cleanup_owned_generations(next.root,{});check(removed.removed==1 && removed.preserved==0);
        }
        for(unsigned saved=0;saved<4;++saved)for(const auto property:{L"",L"0",L"1"}){
            const auto base=root/(L"property-"+std::to_wstring(saved)+L"-"+(property[0]?std::wstring(property):L"absent"));
            auto tx=Transaction::begin(base/L"assets",std::string(32,'4'));
            okuread::prototype::UiSettings preferences;preferences.interval_ms=5000;preferences.extra_models=saved!=2;
            if(saved){auto text=okuread::prototype::serialize(preferences);if(saved==1){const auto start=text.find("extra_models=");text.erase(start,text.find('\n',start)-start+1);}write_new(base/L"settings.txt",text);}
            const auto option=extra_models_option(tx.root,property);
            const bool expected=property[0]?property[0]==L'1':saved!=2;
            check(option.enabled==expected && option.persist==bool(property[0]));
            unsigned downloads{};const auto present=install_optional(tx.generation(),option.enabled,[&](const Asset& a){++downloads;make_directories((tx.generation()/a.relative).parent_path());write_new(tx.generation()/a.relative,"verified synthetic fixture");});
            check(downloads==(expected?4U:0U) && present[0]==expected && present[1]==expected);
            if(option.persist)tx.save_extra_models(option.enabled);
            if(saved || option.persist){const auto settings=okuread::prototype::parse_settings(small_text(base/L"settings.txt"));check(settings && settings->extra_models==expected && settings->interval_ms==(saved?5000:3000));}
            write_new(tx.generation()/L"ready.txt",std::string(manifest_id)+"\nready\n");tx.publish();tx.commit();
            check(active_id(tx.root)==tx.id);
            const bool has_settings=fs::exists(base/L"settings.txt");const auto committed=has_settings?small_text(base/L"settings.txt"):std::string{};
            auto undo=Transaction::begin(tx.root,std::string(32,'5'));undo.save_extra_models(!expected);undo.rollback();
            check(active_id(tx.root)==tx.id && fs::exists(base/L"settings.txt")==has_settings);
            if(has_settings)check(small_text(base/L"settings.txt")==committed);
            const auto removed=cleanup_owned_generations(tx.root,{});check(removed.removed==1 && removed.preserved==0);
        }
        // Real pending pipe operations cancelled while unwinding. No GPU,
        // windows, child processes, input or screenshots are involved.
        const auto pipe_name=L"\\\\.\\pipe\\OkuReadSetupTest-"+std::to_wstring(GetCurrentProcessId());
        Handle pipe(CreateNamedPipeW(pipe_name.c_str(),PIPE_ACCESS_INBOUND|FILE_FLAG_OVERLAPPED|FILE_FLAG_FIRST_PIPE_INSTANCE,PIPE_TYPE_BYTE|PIPE_WAIT|PIPE_REJECT_REMOTE_CLIENTS,1,4096,4096,0,nullptr));check(pipe.valid());
        Handle completion(CreateEventW(nullptr,TRUE,FALSE,nullptr));check(completion.valid());
        OVERLAPPED connecting{};connecting.hEvent=completion.get();
        check(!ConnectNamedPipe(pipe.get(),&connecting) && GetLastError()==ERROR_IO_PENDING);
        try{PendingPipeIo pending(pipe.get(),connecting,true);throw Error("generated cancellation");}catch(const Error&){}
        DWORD transferred{};check(!GetOverlappedResult(pipe.get(),&connecting,&transferred,FALSE) && GetLastError()==ERROR_OPERATION_ABORTED);
        check(DisconnectNamedPipe(pipe.get())!=FALSE);ResetEvent(completion.get());connecting={};connecting.hEvent=completion.get();
        check(!ConnectNamedPipe(pipe.get(),&connecting) && GetLastError()==ERROR_IO_PENDING);
        Handle client(CreateFileW(pipe_name.c_str(),GENERIC_WRITE,0,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr));check(client.valid());
        check(GetOverlappedResult(pipe.get(),&connecting,&transferred,TRUE)!=FALSE);
        ResetEvent(completion.get());OVERLAPPED reading{};reading.hEvent=completion.get();std::array<char,64> packet{};
        check(!ReadFile(pipe.get(),packet.data(),static_cast<DWORD>(packet.size()),&transferred,&reading) && GetLastError()==ERROR_IO_PENDING);
        try{PendingPipeIo pending(pipe.get(),reading,true);throw Error("generated cancellation");}catch(const Error&){}
        check(!GetOverlappedResult(pipe.get(),&reading,&transferred,FALSE) && GetLastError()==ERROR_OPERATION_ABORTED);
        const std::string bytes="generated setup verification fixture";Hash hash;hash.add(std::as_bytes(std::span(bytes.data(),bytes.size())));const auto digest=hash.finish();
        const auto source=root/L"source.bin",copy=root/L"copy.bin";write_new(source,bytes);
        const Asset asset{L"copy.bin",L"",digest,bytes.size()};
        check(matches(source,digest,bytes.size()));check(!matches(source,digest,bytes.size()+1));check(!matches(source,std::string(64,'0'),bytes.size()));
        copy_verified(source,copy,asset);check(matches(copy,digest,bytes.size()));check(refuses([&]{copy_verified(source,copy,asset);}));
        check(refuses([&]{copy_verified(source,root/L"cancelled.bin",asset,[]{return true;});}));
        check(refuses([&]{ordinary_ancestors(root/L".."/L"escape");}));check(refuses([&]{ordinary_ancestors(fs::path(L"\\\\server\\share\\test"));}));
        for(const auto url:{L"http://huggingface.co/file",L"https://huggingface.co.evil.example/file",L"https://user@huggingface.co/file",L"https://huggingface.co:444/file",L"https://huggingface.co/file#fragment"})check(refuses([&]{(void)download_url(url);}));
        for(const auto& item:optional_assets){check(item.sha256.size()==64 && item.bytes>0);check(!download_url(std::wstring(item.url)).path.empty());}
        for(const auto& item:assets){check(item.sha256.size()==64 && item.bytes>0);check(!download_url(std::wstring(item.url)).path.empty());}
        check(download_url(L"https://cdn-lfs.hf.co/file?signature=generated").port==443);
        auto stale=Transaction::begin(root,std::string(32,'f'));
        auto keep_unknown=Transaction::begin(root,std::string(32,'1'));
        const auto unknown_file=keep_unknown.generation()/L"unrelated.bin";write_new(unknown_file,"generated unrelated data");
        const auto unicode_folder=root/L"generations"/L"\u8cc7\u6599";make_directories(unicode_folder);write_new(unicode_folder/L"keep.txt","unrelated Unicode fixture");
        const auto cleaned=cleanup_owned_generations(root,stable);
        check(cleaned.removed==1 && cleaned.preserved==2);
        check(!fs::exists(stale.generation()) && !fs::exists(stale.journal()));
        check(active_id(root)==stable && fs::exists(transaction.generation()) && fs::exists(unknown_file));
        check(small_text(unicode_folder/L"keep.txt",128)=="unrelated Unicode fixture");
        require(DeleteFileW((unicode_folder/L"keep.txt").c_str())!=FALSE && RemoveDirectoryW(unicode_folder.c_str())!=FALSE,"Cannot remove known Unicode fixture.");
        require(DeleteFileW(unknown_file.c_str())!=FALSE,"Cannot remove known unrelated fixture.");
        keep_unknown.rollback();
        const auto uninstalled=cleanup_owned_generations(root,{});check(uninstalled.removed==1 && uninstalled.preserved==0);
        check(!fs::exists(root/L"generations"/stable));
        require(DeleteFileW((root/L"active.txt").c_str())!=FALSE,"Cannot clear fixture state.");
        std::printf("{\"event\":\"msi_offline_contract\",\"passed\":true,\"checks\":%u,\"network_used\":false,\"msi_installed\":false,\"windows_created\":false}\n",checks);return 0;
    }catch(const std::exception& error){std::fprintf(stderr,"Offline setup contract: %s\n",error.what());return 1;}
}
