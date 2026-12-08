#include "close_processes.hpp"
#include <iostream>
using namespace okuread::setup::closing;
int main(){
 unsigned checks{};const auto check=[&](bool value){++checks;if(!value)throw std::runtime_error("contract failed");};
 const std::vector<BYTE> user{1},other{2};
 check(selected(L"C:\\App",L"c:\\app\\oku_read.exe",user,user));
 check(!selected(L"C:\\App",L"C:\\Application\\oku_read.exe",user,user));
 check(!selected(L"C:\\App",L"C:\\App\\oku_read.exe",user,other));
 check(!selected(L"C:\\App",L"C:\\Else\\oku_read.exe",user,user));
 check(selected(L"C:\\App",L"C:\\App\\sub\\helper.exe",user,user));
 struct Fake{unsigned tick{},requests{},kills{};bool stubborn{},denied{},alive{true};
 bool scan(){return alive;}unsigned now(){return tick;}void pause(){tick+=50;if(!stubborn && requests)alive=false;}
 void request(){++requests;}void terminate(){++kills;if(!denied)alive=false;}};
 Fake graceful;check(drain(graceful,100));check(graceful.requests>=1 && graceful.kills==0);
 Fake forced;forced.stubborn=true;check(drain(forced,100));check(forced.kills==1);
 Fake denied;denied.stubborn=denied.denied=true;try{drain(denied,100);check(false);}catch(const std::runtime_error& e){check(std::string(e.what())==failure);}
 Fake empty;empty.alive=false;check(!drain(empty));check(empty.requests==0);
 for(unsigned ui:{2U,3U,4U,5U})for(int option:{-1,0,1})for(bool running:{false,true})for(bool success:{false,true})for(bool uninstall:{false,true}){
  const bool full=ui==5;const auto expected=success && !uninstall && option!=0 && (option==1 || full || running);check(launch(full,option,running,success,uninstall)==expected);
 }
 const auto folder=std::filesystem::temp_directory_path();check(canonical_path(folder)==canonical_path(folder/L"."));
 wchar_t short_name[32768]{};if(GetShortPathNameW(folder.c_str(),short_name,32768))check(canonical_path(folder)==canonical_path(short_name));
 std::cout<<"closing contracts: "<<checks<<" passed\n";
}
