#pragma once
#include <okuread/prototype/text_unit.hpp>
#include <cstdint>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>

namespace okuread::prototype {
// Actual engine checkpoints, never a time-derived percentage. Cached engines
// report ready too; the worker opens progress only after a cache miss.
enum class PreparationPhase:std::uint32_t { optimizing=1,validating=2,saving=3,ready=4 };
using EnginePreparation=std::function<void(bool detection,PreparationPhase)>;
struct PreparationProgress {
    PreparationPhase phase{};
    std::uint32_t component{},components{};
    void validate() const {
        if(phase<PreparationPhase::optimizing || phase>PreparationPhase::ready ||
           components<2 || components>64 || components%2 || component<1 || component>components)
            throw std::runtime_error("Invalid engine preparation progress.");
    }
    [[nodiscard]] bool finished() const noexcept {return phase==PreparationPhase::ready && component==components;}
    [[nodiscard]] std::uint32_t completed() const noexcept {return component-1+(phase==PreparationPhase::ready?1:0);}
    [[nodiscard]] text_string description() const {
        validate();
        const auto name=components%4==0?(component%4==1?OKUREAD_TEXT("text detection"):component%4==2?OKUREAD_TEXT("text recognition"):component%4==3?OKUREAD_TEXT("optional fast text detection"):OKUREAD_TEXT("optional fast text recognition")):(component%2?OKUREAD_TEXT("text detection"):OKUREAD_TEXT("text recognition"));
        // Optional steps end even when the model is disabled or unavailable.
        const bool optional_finished=phase==PreparationPhase::ready && components%4==0 && (component-1)%4>=2;
        text_string result=phase==PreparationPhase::optimizing?OKUREAD_TEXT("Preparing "):
                            phase==PreparationPhase::validating?OKUREAD_TEXT("Checking "):
                            phase==PreparationPhase::saving?OKUREAD_TEXT("Saving "):optional_finished?OKUREAD_TEXT("Finished setup step for "):OKUREAD_TEXT("Ready: ");
        result+=name;
        const unsigned per_gpu=components%4==0?4:2;
        if(components>per_gpu)result+=OKUREAD_TEXT(" · GPU ")+text_number((component+per_gpu-1)/per_gpu)+OKUREAD_TEXT(" of ")+text_number(components/per_gpu);
        return result;
    }
};
// A sign of life for a long setup step (UI council rounds 5 and 6): the time
// since the setup card opened, on its own visible row under the step count.
// It is measured and counts up; it is not a percentage, a countdown or a claim
// about the work that is left (decision 0013). The first seconds show nothing,
// so a short setup never flashes "0 seconds". Whole words, because the row is
// also what a screen reader says once a minute.
inline constexpr std::uint64_t setup_time_quiet_seconds=5;
[[nodiscard]] inline text_string setup_time_text(std::uint64_t seconds){
    if(seconds<setup_time_quiet_seconds)return {};
    const auto part=[](std::uint64_t count,const text_unit* unit){return text_number(count)+OKUREAD_TEXT(" ")+unit+(count==1?OKUREAD_TEXT(""):OKUREAD_TEXT("s"));};
    const auto minutes=seconds/60,rest=seconds%60;
    text_string result=minutes?part(minutes,OKUREAD_TEXT("minute")):text_string{};
    if(rest || !minutes)result+=(minutes?OKUREAD_TEXT(" "):OKUREAD_TEXT(""))+part(rest,OKUREAD_TEXT("second"));
    return result+OKUREAD_TEXT(" so far");
}
// The longest text the row can show before the setup watchdog ends the read.
// The card reserves this much room when it opens, so the clock never moves
// another line or changes the card's size.
[[nodiscard]] inline text_string setup_time_longest(){return setup_time_text(59*60+59);}
class PreparationSequence {
    std::optional<PreparationProgress> last_;
public:
    void accept(const PreparationProgress& value){
        value.validate();
        if(!last_){
            if(value.phase!=PreparationPhase::optimizing)throw std::runtime_error("Preparation did not start with a missing component.");
        }else{
            const auto& previous=*last_;
            if(previous.finished() || value.components!=previous.components || value.component<previous.component ||
               (value.component==previous.component && value.phase<previous.phase) ||
               (value.component!=previous.component && (value.component!=previous.component+1 || previous.phase!=PreparationPhase::ready)))
                throw std::runtime_error("Preparation checkpoint order is invalid.");
        }
        last_=value;
    }
};
} // namespace okuread::prototype
