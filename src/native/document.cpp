#include "document.hpp"
#include "capture_exposure.hpp"

namespace okuread::native_app {
namespace {
HWND document_window(DWORD pid){
    if(!pid)return nullptr;
    struct Context{DWORD pid;HWND root;};Context context{pid,nullptr};
    EnumWindows([](HWND window,LPARAM data)->BOOL{auto& c=*reinterpret_cast<Context*>(data);DWORD owner{};GetWindowThreadProcessId(window,&owner);
        wchar_t type[64]{};GetClassNameW(window,type,64);
        if(owner==c.pid && std::wstring_view(type)==L"OkuReadNativeDocument-v1"){c.root=window;return FALSE;}return TRUE;},reinterpret_cast<LPARAM>(&context));
    return context.root;
}
void post_document_size(HWND window,int points){
    if(window)PostMessageW(window,document_size_applied_message,GetCurrentProcessId(),points);
}
}
std::optional<DocumentPlacement> Document::note_placement(){
    const auto root=document_window(pid_.load());RECT box{};
    std::lock_guard lock(mutex_);
    if(root && !IsIconic(root) && GetWindowRect(root,&box) && box.right>box.left && box.bottom>box.top)
        placement_=DocumentPlacement{box.left,box.top,box.right-box.left,box.bottom-box.top};
    return placement_;
}
Document::Document(HWND owner,bool isolated,int default_points,std::filesystem::path directory):
    owner_(owner),private_(isolated),default_points_(default_points),directory_(std::move(directory)),thread_([this]{run();}){}
Document::~Document(){
    {std::lock_guard lock(mutex_);stop_=true;desired_.reset();++revision_;pid_=0;ready_=false;}
    changed_.notify_all();if(thread_.joinable())thread_.join();
}
void Document::show(std::wstring text,std::uint64_t generation,bool screenshots,int points,bool activate,bool dark,bool high_contrast,DocumentFacts facts){
    require(!text.empty() && text.size()<=native_snapshot_wire::maximum_document_characters && generation && points>=document_min_size && points<=document_max_size,"Invalid reading document.");
    {std::lock_guard lock(mutex_);
     // Read document on an already-open generation is a focus request. Do
     // not destroy its provider, held ranges, selection or caret to refocus it.
     // An appearance change alone is not a reason to restart it either: the
     // open document keeps its colours (and follows system high contrast by
     // itself); the next snapshot opens with the new appearance.
     // A read that failed while this text stayed open restarts it once, so the
     // document can say that it shows the earlier text.
     if(desired_ && desired_->generation==generation && desired_->screenshots==screenshots && desired_->facts.quiet_capture==facts.quiet_capture && desired_->facts.stale==facts.stale && desired_->facts.no_text==facts.no_text && desired_->facts.failure==facts.failure && desired_->text==text){
         if(activate)focus_revision_=revision_;
     }else{desired_=Content{std::move(text),generation,screenshots,activate,dark,high_contrast,points,facts};++revision_;focus_revision_=0;pid_=0;ready_=false;}}
    // Screenshot testing, or the Settings switch, shows this window without capture exclusion.
    if(screenshots)capture_exposure().note(CaptureExposure::document_show);
    changed_.notify_all();
}
void Document::set_points(int points){
    std::lock_guard lock(mutex_);
    if(!desired_)return;
    // Posted even when unchanged: a press at a limit is said again.
    desired_->points=points;
    // If the process is still starting, run() will deliver the newer size
    // once it is ready. A live update never touches revision or focus.
    if(ready_)post_document_size(document_window(pid_.load()),points);
}
void Document::hide() noexcept{
    {std::lock_guard lock(mutex_);desired_.reset();++revision_;focus_revision_=0;pid_=0;ready_=false;}
    changed_.notify_all();
}
bool Document::hide_and_wait(){
    std::unique_lock lock(mutex_);desired_.reset();const auto revision=++revision_;focus_revision_=0;pid_=0;ready_=false;changed_.notify_all();
    return changed_.wait_for(lock,std::chrono::milliseconds(3500),[&]{return stop_ || settled_>=revision;});
}
void Document::run() noexcept{
    std::unique_ptr<Process> process;std::uint64_t observed{};bool exposed{};
    const auto window=[&](){return process?document_window(process->pid()):nullptr;};
    const auto close=[&](){
        if(!process)return;
        // No synchronous call enters the RichEdit/UIA process. Its process job
        // is the final bound if an accessibility client stalls its event loop.
        if(const auto root=window())PostMessageW(root,WM_CLOSE,0,0);
        if(!process->wait(1500))process->stop();process.reset();deadline_.cancel();
        // Record every document-process teardown before settling, so the
        // broker's barrier (after hide_and_wait) flushes its composition. The
        // document's system menu is not capture-excluded and its notification
        // is posted asynchronously, so an excluded document is not proof that
        // nothing capturable left with it. Costs one flush per read only while
        // a reading document is open.
        exposed=false;capture_exposure().note(CaptureExposure::document_close);
    };
    try{
        for(;;){
            std::optional<Content> content;std::optional<DocumentPlacement> placement;std::uint64_t revision{},focus_generation{};
            {std::unique_lock lock(mutex_);changed_.wait_for(lock,std::chrono::milliseconds(30),[&]{return stop_ || revision_!=observed || focus_revision_;});
             if(stop_)break;
             if(revision_==observed){
                 if(focus_revision_==observed && desired_)focus_generation=desired_->generation;
                 focus_revision_=0;if(!focus_generation)continue;
            }else{revision=revision_;content=desired_;placement=placement_;}}
            if(focus_generation){
                if(const auto root=window();root && process && process->running()){
                    PostMessageW(root,document_activate_message,GetCurrentProcessId(),static_cast<LPARAM>(focus_generation));
                }else{
                    // A document process can fail independently. A focus
                    // request for its still-retained content must reopen it.
                    std::lock_guard lock(mutex_);
                    if(desired_ && desired_->generation==focus_generation && revision_==observed){desired_->activate=true;++revision_;pid_=0;}
                }
                continue;
            }
            close();
            if(content){
                auto args=private_?std::wstring(L"--private-document "):std::wstring{};args+=L"--points "+std::to_wstring(content->points);
                args+=L" --default-points "+std::to_wstring(default_points_);
                args+=L" --text-scale "+std::to_wstring(std::clamp(content->facts.text_scale,100,225));
                if(placement)args+=L" --place "+std::to_wstring(placement->left)+L" "+std::to_wstring(placement->top)+L" "+std::to_wstring(placement->width)+L" "+std::to_wstring(placement->height);
                process=std::make_unique<Process>(directory_/L"oku_read_document.exe",args);
                require(deadline_.arm(process->pid(),std::chrono::milliseconds(5000)),"Reading document startup deadline failed.");
                {
                    std::lock_guard lock(mutex_);
                    // Establish request authority before the child can show
                    // its controls. Delivery still waits for its ready signal.
                    if(revision_==revision){
                        ready_=false;
                        generation_=content->generation;
                        pid_=process->pid();previous_pid_=last_pid_.load();last_pid_=process->pid();
                    }
                }
                DocumentHeader header;header.characters=static_cast<unsigned>(content->text.size());header.owner_pid=GetCurrentProcessId();
                header.flags=(content->screenshots?1U:0U)|(content->activate?2U:0U)|(content->dark?4U:0U)|(content->high_contrast?8U:0U)|
                             (content->facts.stale?document_flag_stale:0U)|(content->facts.no_text?document_flag_no_text:0U)|prototype::document_failure_bits(content->facts.failure)|
                             (content->screenshots && content->facts.quiet_capture?document_flag_quiet_capture:0U);exposed=content->screenshots;
                if(exposed)capture_exposure().note(CaptureExposure::document_show);header.owner_window=reinterpret_cast<std::uint64_t>(owner_);header.generation=content->generation;
                header.words=content->facts.words;header.lines=content->facts.lines;header.read_time=content->facts.read_time;
                header.caret=content->facts.caret;header.top=content->facts.top;
                // Private tests count document processes: none may start in front of a read.
                if(private_){const auto started=reinterpret_cast<UINT_PTR>(GetPropW(owner_,L"OkuRead.Test.DocumentStarts"));SetPropW(owner_,L"OkuRead.Test.DocumentStarts",reinterpret_cast<HANDLE>(started+1));}
                process->write(std::as_bytes(std::span(&header,1)));process->write(std::as_bytes(std::span(content->text)));process->close_input();
                std::vector<std::byte> ready;const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(5);
                while(ready.size()<4 && process->read_some(ready,4) && std::chrono::steady_clock::now()<end)process->wait_output(5);
                std::uint32_t code{};if(ready.size()==4)std::memcpy(&code,ready.data(),4);
                require(code==0x314b4f44 && process->running(),"Reading document did not become ready.");deadline_.cancel();
                {
                    std::lock_guard lock(mutex_);
                    if(revision_==revision){
                        ready_=true;
                        if(desired_->points!=content->points)post_document_size(window(),desired_->points);
                    }
                }
            }
            {std::lock_guard lock(mutex_);observed=revision;settled_=revision;}changed_.notify_all();
        }
    }catch(...){pid_=0;close();PostMessageW(owner_,WM_APP+136,0,0);}
    close();pid_=0;{std::lock_guard lock(mutex_);settled_=revision_;}changed_.notify_all();
}
} // namespace okuread::native_app
