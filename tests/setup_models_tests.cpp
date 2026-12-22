// Setup keeps prepared models across an update, and drops the ones the new
// version no longer uses. Works on generated scratch files under the project
// work directory only; no installer, GPU or network.
#include "../installer/setup_core.hpp"
#include <cstdio>
#include <string>

namespace {
using namespace okuread;
using namespace okuread::setup;
int failures{};
void check(bool condition,const char* name) {
    if(!condition){std::fprintf(stderr,"FAIL %s\n",name);++failures;}
}
std::string digest_of(std::string_view text) {
    Hash hash;hash.add(std::as_bytes(std::span(text)));return hash.finish();
}
std::string from_hex(std::string_view text) {
    std::string bytes;for(size_t i=0;i<text.size();i+=2)bytes.push_back(static_cast<char>(std::stoi(std::string(text.substr(i,2)),nullptr,16)));return bytes;
}
void write(const fs::path& path,std::string_view bytes) { make_directories(path.parent_path());write_new(path,bytes); }
// A plan file as engine.cpp writes it, with a stand-in payload.
fs::path write_plan(const fs::path& generation,unsigned version,std::string_view model,std::string_view recipe) {
    const auto magic=plan_magic(version);const auto key=digest_of(recipe);
    auto bytes=std::string(magic.data(),magic.size())+from_hex(key)+from_hex(model);
    check(bytes.size()==plan_model_offset+32,"plan header layout");
    bytes+="payload of "+std::string(recipe);
    const auto name=key+"-"+digest_of(bytes)+".plan";
    const auto path=generation/"engines"/name;write(path,bytes);return path.filename();
}
size_t plans(const fs::path& generation) {
    size_t count{};if(fs::exists(generation/"engines"))for(const auto& item:fs::directory_iterator(generation/"engines")){(void)item;++count;}
    return count;
}
void run() {
    // A plan's path takes up to 188 characters below this folder, and Windows
    // allows 259 in all. Keep the folder name short.
    const auto root=installation::data_root()/L"build"/(L"su"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64()%1000));
    check(!fs::exists(root),"scratch folder is new");
    make_directories(root);
    struct Cleanup {fs::path root;~Cleanup(){std::error_code ignored;fs::remove_all(root,ignored);}} cleanup{root};
    const auto& detector=assets[0];const auto& recognizer=assets[3];const auto& tiny=optional_assets[0];const auto& small=optional_assets[2];
    check(detector.relative==L"models/det/medium/inference.onnx" && recognizer.relative==L"models/rec/medium/inference.onnx" &&
          tiny.relative==L"models/det/tiny/inference.onnx" && small.relative==L"models/rec/small/inference.onnx","model table order");

    auto first=Transaction::begin(root,new_id());
    write(first.generation()/L"ready.txt",std::string(manifest_id)+"\nready\n");first.publish();first.commit();
    const auto before=first.generation();
    const auto kept_detector=write_plan(before,detector_plan.version,detector.sha256,"detector, GPU 1");
    const auto second_gpu=write_plan(before,detector_plan.version,detector.sha256,"detector, GPU 2");
    const auto kept_recognizer=write_plan(before,recognizer_plan.version,recognizer.sha256,"recognizer");
    const auto kept_tiny=write_plan(before,detector_plan.version,tiny.sha256,"tiny");
    const auto old_recognizer=write_plan(before,recognizer_plan.version-1,recognizer.sha256,"recognizer, older version");
    const auto not_installed=write_plan(before,recognizer_plan.version,small.sha256,"small, not installed");
    const auto other_model=write_plan(before,detector_plan.version,digest_of("another model"),"replaced model");
    const auto damaged=write_plan(before,detector_plan.version,detector.sha256,"damaged");
    {
        Handle file(CreateFileW((before/L"engines"/damaged).c_str(),GENERIC_WRITE,0,nullptr,OPEN_EXISTING,0,nullptr));
        SetFilePointer(file.get(),-1,nullptr,FILE_END);DWORD written{};check(WriteFile(file.get(),"X",1,&written,nullptr)!=FALSE,"damage a plan");
    }
    write(before/L"engines"/(std::wstring(64,L'a')+L".tmp"),"interrupted");
    check(plans(before)==9,"nine files before the update");

    auto second=Transaction::begin(root,new_id());check(second.previous==first.id,"the update follows the first installation");
    const auto after=second.generation();
    for(const auto* asset:{&detector,&recognizer,&tiny})write(after/asset->relative,"stand-in model");
    check(keep_prepared_plans(before,after)==4,"current plans of installed models are kept");
    check(plans(after)==4,"nothing else is copied");
    for(const auto& name:{kept_detector,second_gpu,kept_recognizer,kept_tiny}) {
        const auto wide=name.wstring();std::string content;for(const auto c:wide.substr(65,64))content.push_back(static_cast<char>(c));
        check(matches(after/L"engines"/name,content,fs::file_size(before/L"engines"/name)),"a kept plan is byte-identical");
    }
    for(const auto& name:{old_recognizer,not_installed,other_model,damaged})check(!fs::exists(after/L"engines"/name),"an outdated, unusable or damaged plan is dropped");
    check(plans(before)==9,"the previous generation is untouched, so a rollback still has its plans");

    // The new generation still passes the ownership rules for cleanup.
    write(after/L"ready.txt",std::string(manifest_id)+"\nready\n");second.publish();second.commit();
    check(!fs::exists(before) && plans(after)==4 && active_id(root)==second.id,"commit removes only the previous generation");

    auto third=Transaction::begin(root,new_id());bool stopped=false;
    write(third.generation()/detector.relative,"stand-in model");
    try{(void)keep_prepared_plans(after,third.generation(),[]{return true;});}catch(const Cancelled&){stopped=true;}
    check(stopped,"cancelling setup stops the copy");
    third.rollback();
    check(plans(after)==4 && active_id(root)==second.id && !fs::exists(third.generation()),"rollback keeps the active plans");
    check(keep_prepared_plans(root/L"generations/missing",after)==0,"a generation without plans is not an error");
}
}

int main() {
    try { run(); }
    catch(const std::exception& error) { std::fprintf(stderr,"FAIL %s\n",error.what());++failures; }
    std::printf("{\"event\":\"setup_models_contract\",\"passed\":%s,\"failures\":%d}\n",failures?"false":"true",failures);
    return failures?1:0;
}
