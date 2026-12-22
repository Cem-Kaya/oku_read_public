#include "capture_exposure.hpp"
#include <atomic>
#include <cstdio>
#include <thread>
#include <vector>

namespace {
using okuread::native_app::CaptureExposure;
using okuread::native_app::CompositionPacer;
using namespace std::chrono_literals;
unsigned checks{},failures{};
void check(bool ok){++checks;if(!ok)++failures;}
// The broker's decision, exactly as the app barrier makes it.
bool barrier(CaptureExposure& e,bool flush_ok=true){
    const auto seen=e.current();if(e.composed(seen))return false;
    if(flush_ok)e.flushed(seen);return true;
}
}
int main(){
    {CaptureExposure e;check(barrier(e));check(!barrier(e));check(!barrier(e));} // first read of a process flushes
    {CaptureExposure e;(void)barrier(e);e.note();check(barrier(e));check(!barrier(e));}
    {CaptureExposure e;(void)barrier(e);e.note();check(barrier(e,false));check(barrier(e));check(!barrier(e));} // failed flush proves nothing
    {CaptureExposure e;(void)barrier(e);const auto seen=e.current();e.note();e.flushed(seen);check(!e.composed(e.current()));check(barrier(e));} // exposure during a flush
    {CaptureExposure e;e.flushed(5);e.flushed(3);check(e.composed(5));} // monotonic
    {CaptureExposure e;(void)barrier(e);std::vector<std::thread> t;for(int i=0;i<4;++i)t.emplace_back([&]{for(int k=0;k<10000;++k)e.note();});for(auto& x:t)x.join();
     check(e.current()==40001);check(barrier(e));check(!barrier(e));}
    // The pacer is backpressure only: it never certifies an exposure, so the
    // barrier still flushes after one even when a pacer flush has completed.
    {CaptureExposure e;(void)barrier(e);CompositionPacer p([]{std::this_thread::sleep_for(40ms);return true;});
     check(p.settle(0ms));e.note();p.request();check(p.settle(2000ms));check(p.flushes()==1);check(!e.composed(e.current()));check(barrier(e));check(!barrier(e));}
    // A pending flush is reported, never waited past the bound: the caller fails closed.
    {std::atomic<bool> entered{};
     CompositionPacer p([&]{entered.store(true);std::this_thread::sleep_for(300ms);return true;});
     p.request();
     const auto wait_enter=std::chrono::steady_clock::now()+2000ms;
     while(!entered.load() && std::chrono::steady_clock::now()<wait_enter)std::this_thread::sleep_for(1ms);
     check(entered.load());check(!p.settle(10ms));check(p.settle(3000ms));}
    {CompositionPacer p([]{return false;});p.request();check(p.settle(2000ms));check(p.flushes()==1);} // a failed flush still settles
    {auto* p=new CompositionPacer([]{std::this_thread::sleep_for(50ms);return true;});p->request();delete p;check(true);} // stops cleanly
    // Shutdown is bounded even when the flush does not return in time; the
    // abandoned thread owns its state and finishes later without touching freed memory.
    {std::atomic<bool> entered{},release{},finished{};
     auto* p=new CompositionPacer([&]{entered.store(true);while(!release.load())std::this_thread::sleep_for(1ms);finished.store(true);return true;},50ms);
     p->request();
     const auto wait_enter=std::chrono::steady_clock::now()+2000ms;
     while(!entered.load() && std::chrono::steady_clock::now()<wait_enter)std::this_thread::sleep_for(1ms);
     check(entered.load());check(!p->settle(10ms));
     const auto start=std::chrono::steady_clock::now();delete p;
     check(std::chrono::steady_clock::now()-start<1500ms);
     check(!finished.load());release.store(true);
     const auto wait_finish=std::chrono::steady_clock::now()+2000ms;
     while(!finished.load() && std::chrono::steady_clock::now()<wait_finish)std::this_thread::sleep_for(1ms);
     check(finished.load());std::this_thread::sleep_for(20ms);}
    std::printf("{\"event\":\"native_capture_exposure\",\"checks\":%u,\"failures\":%u}\n",checks,failures);
    return failures?1:0;
}
