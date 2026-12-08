#include "close_processes.hpp"
#include "../src/prototype/isolated_desktop.hpp"
#include <iostream>
namespace fs=std::filesystem;
using namespace okuread::setup::closing;
int wmain(int argc,wchar_t** argv){
 if(argc==2 && std::wstring_view(argv[1])==L"--hang"){Sleep(INFINITE);return 1;}
 if(argc!=2)return 77;
 const fs::path folder=argv[1];const auto path=folder.native();
 if(path.find(L"Z:\\Projects\\OkuRead\\local-work-data\\")==std::wstring::npos || path.find(L"..")!=std::wstring::npos)return 77;
 const std::wstring name=L"OkuReadTest-installer-"+std::to_wstring(GetCurrentProcessId());
 auto desktop=CreateDesktopW(name.c_str(),nullptr,nullptr,0,DESKTOP_CREATEWINDOW|DESKTOP_READOBJECTS|DESKTOP_WRITEOBJECTS|DESKTOP_ENUMERATE,nullptr);
 bool input=true;if(!desktop || !okuread::prototype::desktop_receives_input(desktop,input) || input)return 77;
 Handle job(CreateJobObjectW(nullptr,nullptr));JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;SetInformationJobObject(job.h,JobObjectExtendedLimitInformation,&limits,sizeof(limits));
 const auto start=[&](const fs::path& exe,std::wstring args){
  std::wstring command=L"\""+exe.native()+L"\" "+args;STARTUPINFOW si{};si.cb=sizeof(si);si.lpDesktop=const_cast<wchar_t*>(name.c_str());PROCESS_INFORMATION pi{};
  if(!CreateProcessW(exe.c_str(),command.data(),nullptr,nullptr,FALSE,CREATE_SUSPENDED|CREATE_NO_WINDOW,nullptr,exe.parent_path().c_str(),&si,&pi))throw std::runtime_error("fixture launch failed");
  if(!AssignProcessToJobObject(job.h,pi.hProcess)){TerminateProcess(pi.hProcess,1);throw std::runtime_error("job failed");}ResumeThread(pi.hThread);CloseHandle(pi.hThread);return Handle(pi.hProcess);
 };
 try{
  auto app=start(folder/L"oku_read.exe",L"--private-app --private-preload --private-worker protocol");
  HWND root{};const auto until=GetTickCount64()+10000;
  do{struct C{DWORD pid;HWND root;};C c{GetProcessId(app.h),nullptr};
   EnumDesktopWindows(desktop,[](HWND w,LPARAM data)->BOOL{auto& c=*reinterpret_cast<C*>(data);DWORD pid{};GetWindowThreadProcessId(w,&pid);if(pid==c.pid && GetPropW(w,L"OkuRead.App.Native"))c.root=w;return TRUE;},reinterpret_cast<LPARAM>(&c));root=c.root;if(root && GetPropW(root,L"OkuRead.App.WorkerPid"))break;Sleep(25);
  }while(GetTickCount64()<until);
  if(!root || !GetPropW(root,L"OkuRead.App.WorkerPid"))throw std::runtime_error("real app/worker not ready");
  auto duplicate=start(folder/L"oku_read.exe",L"--private-app --private-worker protocol");
  if(WaitForSingleObject(duplicate.h,5000)!=WAIT_OBJECT_0)throw std::runtime_error("duplicate instance remained");
  PostMessageW(root,WM_APP+150,2101,0);
  const auto read_until=GetTickCount64()+10000;
  while(!GetPropW(root,L"OkuReadLines.Generation") && GetTickCount64()<read_until)Sleep(25);
  if(!GetPropW(root,L"OkuReadLines.Generation"))throw std::runtime_error("fixture read failed");
  PostMessageW(root,WM_APP+150,2103,0);
  const auto user=sid(GetCurrentProcess());const auto document_until=GetTickCount64()+10000;
  while(processes(canonical_path(folder),user).size()<3 && GetTickCount64()<document_until)Sleep(25);
  if(processes(canonical_path(folder),user).size()<3)throw std::runtime_error("document child missing");
  const auto begin=GetTickCount64();
  if(!close(folder,user) || WaitForSingleObject(app.h,0)!=WAIT_OBJECT_0 || !processes(canonical_path(folder),user).empty())throw std::runtime_error("graceful close failed");
  DWORD code{};GetExitCodeProcess(app.h,&code);if(code)throw std::runtime_error("app was terminated");
  auto future=start(folder/L"oku_read.exe",L"--private-app --startup");
  HWND future_root{};const auto future_until=GetTickCount64()+10000;
  do{struct C{DWORD pid;HWND root;};C c{GetProcessId(future.h),nullptr};
   EnumDesktopWindows(desktop,[](HWND w,LPARAM data)->BOOL{auto& c=*reinterpret_cast<C*>(data);DWORD pid{};GetWindowThreadProcessId(w,&pid);if(pid==c.pid && GetPropW(w,L"OkuRead.App.Native"))c.root=w;return TRUE;},reinterpret_cast<LPARAM>(&c));future_root=c.root;if(future_root)break;Sleep(25);
  }while(GetTickCount64()<future_until);
  if(!future_root || !PostMessageW(future_root,RegisterWindowMessageW(L"OkuRead.RequestExit.v1"),0,0) || WaitForSingleObject(future.h,10000)!=WAIT_OBJECT_0)throw std::runtime_error("explicit exit request failed");
  GetExitCodeProcess(future.h,&code);if(code)throw std::runtime_error("explicit exit was not graceful");
  fs::rename(folder/L"oku_read.exe",folder/L"oku_read.closed.exe");
  wchar_t self[32768]{};GetModuleFileNameW(nullptr,self,32768);fs::copy_file(self,folder/L"oku_read.exe");
  const auto outside=folder.parent_path()/L"outside";fs::create_directory(outside);fs::copy_file(self,outside/L"oku_read.exe");
  auto survivor=start(outside/L"oku_read.exe",L"--hang");auto hung=start(folder/L"oku_read.exe",L"--hang");
  if(!close(folder,user) || WaitForSingleObject(hung.h,0)!=WAIT_OBJECT_0 || WaitForSingleObject(survivor.h,0)!=WAIT_TIMEOUT)throw std::runtime_error("termination scope failed");
  fs::rename(folder/L"oku_read.exe",folder/L"oku_read.terminated.exe");TerminateProcess(survivor.h,0);WaitForSingleObject(survivor.h,5000);
  CloseDesktop(desktop);std::cout<<"fixture: 4 cases passed; graceful exit code 0; files replaceable; elapsed_ms="<<GetTickCount64()-begin<<"\n";return 0;
 }catch(const std::exception& e){std::cerr<<e.what()<<"\n";CloseDesktop(desktop);return 1;}
}
