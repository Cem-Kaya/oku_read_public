#pragma once
#include <cstdint>
#ifdef OKUREAD_HAS_DIRECTML_WORKER
#include "../src/prototype/accelerator.hpp"
#endif
namespace okuread::setup {
enum class Stage:std::uint32_t { inventory=1,detector=2,recognizer=3,smoke_detector=4,smoke_recognizer=5,ready=6,error=7,optional_models=8 };
struct Message {
    std::uint32_t magic{0x3153524f};Stage stage{};
    std::uint32_t device{},devices{},driver{},major{},minor{};
    char uuid[33]{};
    std::uint32_t error{};
};
static_assert(sizeof(Message)==68);
}
