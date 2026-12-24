#pragma once
#include <okuread/app/session.hpp>
#include <okuread/prototype/snapshot_limits.hpp>
#include "preparation_progress.hpp"
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

namespace okuread::prototype::ipc {
constexpr std::uint32_t magic=0x3350524f; // ORP3: readable OCR and visual geometry are separate authorities
inline constexpr char models_released[]="GPU models released under the residency preference. No background OCR is running.";
constexpr std::uint32_t maximum_payload=4*1024*1024;
enum class Kind:std::uint32_t { read=1,cancel=2,prepare=3,residency=4,quit=5,preload=6,ready=101,status=102,result=103,failure=104,cancelled=105,prepared=106,metrics=107,residency_state=108,preparation_progress=109 };
struct Header { std::uint32_t magic{},bytes{},kind{}; };
static_assert(sizeof(Header)==12);
struct Writer {
    std::vector<std::byte> bytes;
    template<class T> void value(T n) {
        static_assert(std::is_trivially_copyable_v<T> && sizeof(T)<=8);
        if(bytes.size()>maximum_payload-sizeof(T))throw std::length_error("Worker message exceeds its bound.");
        const auto raw=std::as_bytes(std::span(&n,1));bytes.insert(bytes.end(),raw.begin(),raw.end());
    }
    void text(const std::string& s) {
        if(s.size()>8192 || bytes.size()+s.size()+4>maximum_payload)throw std::length_error("Worker text exceeds its bound.");
        value(static_cast<std::uint32_t>(s.size()));const auto raw=std::as_bytes(std::span(s.data(),s.size()));bytes.insert(bytes.end(),raw.begin(),raw.end());
    }
    void token(RequestToken token) { value(token.session);value(token.request); }
};
struct Reader {
    std::span<const std::byte> bytes;size_t offset{};
    template<class T> T value() {
        static_assert(std::is_trivially_copyable_v<T> && sizeof(T)<=8);
        if(offset>bytes.size() || sizeof(T)>bytes.size()-offset)throw std::runtime_error("Truncated worker message.");
        T n{};std::memcpy(&n,bytes.data()+offset,sizeof(T));offset+=sizeof(T);return n;
    }
    std::string text() {
        const auto n=value<std::uint32_t>();if(n>8192 || n>bytes.size()-offset)throw std::runtime_error("Invalid worker text size.");
        std::string s(reinterpret_cast<const char*>(bytes.data()+offset),n);offset+=n;return s;
    }
    RequestToken token() { const auto s=value<std::uint64_t>();return {s,value<std::uint64_t>()}; }
    void end() const { if(offset!=bytes.size())throw std::runtime_error("Unexpected worker payload."); }
};
// Numeric in-memory telemetry, requested by read.parameter bit 0. It never
// contains source titles, OCR strings or image data and does not save a log.
struct WorkerTiming {
    // Keep privacy_before and privacy_after at zero for wire compatibility (decision 0019).
    enum Phase:unsigned{inventory,models,privacy_before,capture,privacy_after,ocr,frame_release,topology,encode,capture_item,capture_pool,capture_session,capture_first_frame,capture_copy,capture_close,inventory_first,inventory_second,capture_device,capture_target,phase_count};
    std::array<double,phase_count> milliseconds{};
    std::uint32_t monitors{},detector_calls{},recognizer_calls{};
    // Optional numeric extension. A failure stage is one-based (item..close).
    // Without it and without frame adapters, a read keeps the shortest form.
    std::uint32_t hybrid_monitors{},capture_failure_stage{},capture_hresult{};
    // Optional numeric extension: the distinct frame adapters (packed DXGI
    // LUIDs, HighPart<<32|LowPart) of the read's monitor routes, in first
    // monitor order. They own capture and OCR, unlike display adapters. They
    // are only for in-process DXGI matching: never send or save the values.
    // When present, the capture triple above is always written first, so the
    // shorter legacy representations keep their meaning and stay decodable.
    static constexpr std::uint32_t frame_adapter_tag=0x41555047; // 'GPUA'
    std::uint32_t frame_adapter_count{};
    std::array<std::uint64_t,snapshot_limits::monitors> frame_adapters{};
    // Ignores zero (no adapter), repeats and anything past the bound.
    void add_frame_adapter(std::uint64_t luid) noexcept {
        if(!luid || frame_adapter_count>=frame_adapters.size())return;
        for(std::uint32_t i=0;i<frame_adapter_count;++i)if(frame_adapters[i]==luid)return;
        frame_adapters[frame_adapter_count++]=luid;
    }
    [[nodiscard]] static bool valid_frame_adapters(std::uint32_t count,const std::array<std::uint64_t,snapshot_limits::monitors>& luids) noexcept {
        if(count>luids.size())return false;
        for(std::uint32_t i=0;i<count;++i) {
            if(!luids[i])return false;
            for(std::uint32_t j=0;j<i;++j)if(luids[j]==luids[i])return false;
        }
        for(std::uint32_t i=count;i<luids.size();++i)if(luids[i])return false;
        return true;
    }
    Writer encode_for(RequestToken token) const {
        if(frame_adapter_count>monitors || !valid_frame_adapters(frame_adapter_count,frame_adapters))throw std::invalid_argument("Invalid worker frame adapters.");
        Writer result;result.token(token);for(const auto n:milliseconds)result.value(n);
        result.value(monitors);result.value(detector_calls);result.value(recognizer_calls);
        if(hybrid_monitors || capture_failure_stage || capture_hresult || frame_adapter_count) {
            result.value(hybrid_monitors);result.value(capture_failure_stage);result.value(capture_hresult);
        }
        if(frame_adapter_count) {
            result.value(frame_adapter_tag);result.value(frame_adapter_count);
            for(std::uint32_t i=0;i<frame_adapter_count;++i)result.value(frame_adapters[i]);
        }
        return result;
    }
    static WorkerTiming decode(Reader& reader){
        WorkerTiming result;
        for(auto& n:result.milliseconds){n=reader.value<double>();if(!std::isfinite(n) || n<0 || n>900000)throw std::runtime_error("Invalid worker phase timing.");}
        result.monitors=reader.value<std::uint32_t>();result.detector_calls=reader.value<std::uint32_t>();result.recognizer_calls=reader.value<std::uint32_t>();
        if(reader.offset!=reader.bytes.size()) {
            result.hybrid_monitors=reader.value<std::uint32_t>();
            result.capture_failure_stage=reader.value<std::uint32_t>();
            result.capture_hresult=reader.value<std::uint32_t>();
            if(reader.offset!=reader.bytes.size()) {
                if(reader.value<std::uint32_t>()!=frame_adapter_tag)throw std::runtime_error("Invalid worker frame adapters.");
                const auto count=reader.value<std::uint32_t>();
                if(!count || count>result.frame_adapters.size() || count>result.monitors)throw std::runtime_error("Invalid worker frame adapters.");
                for(std::uint32_t i=0;i<count;++i)result.frame_adapters[i]=reader.value<std::uint64_t>();
                if(!valid_frame_adapters(count,result.frame_adapters))throw std::runtime_error("Invalid worker frame adapters.");
                result.frame_adapter_count=count;
            }
            if(result.hybrid_monitors>result.monitors || (!result.hybrid_monitors && !result.capture_failure_stage && !result.frame_adapter_count) ||
               result.capture_failure_stage>capture_close-capture_item+1 ||
               (result.capture_failure_stage?!(result.capture_hresult&0x80000000U):result.capture_hresult!=0))
                throw std::runtime_error("Invalid capture metrics.");
        }
        reader.end();
        if(!result.monitors || result.monitors>snapshot_limits::monitors || result.detector_calls>snapshot_limits::monitors*4096 || result.recognizer_calls>snapshot_limits::monitors*8192)throw std::runtime_error("Invalid worker phase counts.");return result;
    }
};
// foreground is a legacy compatibility slot, ignored by screen OCR.
struct Command { Kind kind{};RequestToken token;std::uint64_t foreground{};std::uint32_t parameter{}; };
inline Writer encode_preparation(RequestToken token,PreparationProgress progress) {
    progress.validate();Writer w;w.token(token);w.value(static_cast<std::uint32_t>(progress.phase));
    w.value(progress.component);w.value(progress.components);return w;
}
inline PreparationProgress decode_preparation(Reader& r) {
    PreparationProgress progress{static_cast<PreparationPhase>(r.value<std::uint32_t>()),r.value<std::uint32_t>(),r.value<std::uint32_t>()};
    r.end();progress.validate();return progress;
}
struct ResidencyOptions {
    unsigned budget_mib{1536};bool gpu{true},memory{},extra_models{true};
    [[nodiscard]] std::uint32_t encode() const {
        if(budget_mib<512 || budget_mib>8192)throw std::invalid_argument("Invalid model residency budget.");
        return (budget_mib<<8)|(gpu?1U:0U)|(memory?2U:0U)|(extra_models?0U:4U);
    }
    [[nodiscard]] static ResidencyOptions decode(std::uint32_t value){
        ResidencyOptions result{value>>8,(value&1)!=0,(value&2)!=0,(value&4)==0};
        if((value&0xf8)!=0 || result.budget_mib<512 || result.budget_mib>8192)
            throw std::invalid_argument("Invalid model residency request.");
        return result;
    }
};
// A token with session 0 and nonzero request identifies an idle broker control
// operation, never an OCR snapshot. Only that explicit request gets this reply.
struct ResidencyState {
    std::uint64_t memory_bytes{};std::uint32_t gpu_devices{};bool memory_enabled{};
    [[nodiscard]] Writer encode_for(RequestToken token) const {
        if(token.session!=0 || token.request==0 || memory_bytes>512ULL*1024*1024 || gpu_devices>32 || (!memory_enabled && memory_bytes))
            throw std::invalid_argument("Invalid model residency control reply.");
        Writer result;result.token(token);result.value(memory_bytes);result.value(gpu_devices);
        result.value<std::uint32_t>(memory_enabled?1:0);return result;
    }
    [[nodiscard]] static ResidencyState decode(Reader& reader){
        ResidencyState result;result.memory_bytes=reader.value<std::uint64_t>();result.gpu_devices=reader.value<std::uint32_t>();
        const auto flags=reader.value<std::uint32_t>();reader.end();
        if(flags>1 || result.memory_bytes>512ULL*1024*1024 || result.gpu_devices>32 || (!flags && result.memory_bytes))
            throw std::runtime_error("Invalid model residency state.");
        result.memory_enabled=flags!=0;return result;
    }
};
inline Writer encode(const Command& command) { Writer w;w.token(command.token);w.value(command.foreground);w.value(command.parameter);return w; }
inline Command command(Kind kind,std::span<const std::byte> bytes) {
    if(kind<Kind::read || kind>Kind::preload)throw std::runtime_error("Unknown worker command.");
    Reader r{bytes};Command result{kind,r.token(),r.value<std::uint64_t>(),r.value<std::uint32_t>()};r.end();return result;
}
inline std::vector<std::byte> packet(Kind kind,const Writer& payload) {
    if(payload.bytes.size()>maximum_payload)throw std::length_error("Worker packet exceeds its bound.");
    const Header header{magic,static_cast<std::uint32_t>(payload.bytes.size()),static_cast<std::uint32_t>(kind)};
    const auto raw=std::as_bytes(std::span(&header,1));std::vector<std::byte> result(raw.begin(),raw.end());
    result.insert(result.end(),payload.bytes.begin(),payload.bytes.end());return result;
}
}
