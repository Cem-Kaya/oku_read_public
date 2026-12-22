#pragma once
#include <okuread/ocr/artifacts.hpp>
#include <okuread/ocr/plan_version.hpp>
#include <okuread/ocr/verified_file.hpp>
#include <memory>
#include <cstring>
#include <stdexcept>
#include <utility>

namespace okuread::prototype {
inline constexpr std::size_t plan_envelope_size=116;

// Own the verified envelope throughout deserialization. Its payload is a
// view into those same bytes, rather than a second model-sized allocation.
struct PlanBytes {
    std::vector<std::byte> storage;
    std::shared_ptr<const ResidentVerifiedFile> resident;
    std::size_t offset{};
    PlanBytes()=default;
    PlanBytes(std::vector<std::byte> bytes,std::size_t skip=0):storage(std::move(bytes)),offset(skip) {}
    PlanBytes(std::shared_ptr<const ResidentVerifiedFile> bytes,std::size_t skip=0):resident(std::move(bytes)),offset(skip) {}
    PlanBytes(PlanBytes&& other) noexcept:storage(std::move(other.storage)),resident(std::move(other.resident)),offset(std::exchange(other.offset,0)) {}
    PlanBytes& operator=(PlanBytes&& other) noexcept {
        if(this!=&other){storage=std::move(other.storage);resident=std::move(other.resident);offset=std::exchange(other.offset,0);}return *this;
    }
    [[nodiscard]] std::span<const std::byte> view() const { return (resident?resident->bytes():std::span<const std::byte>(storage)).subspan(offset); }
    [[nodiscard]] bool empty() const noexcept { return (resident?resident->bytes().size():storage.size())==offset; }
    [[nodiscard]] std::size_t size() const noexcept { return (resident?resident->bytes().size():storage.size())-offset; }
    [[nodiscard]] const std::byte* data() const noexcept { return empty()?nullptr:view().data(); }
};

inline void validate_plan(std::span<const std::byte> bytes,unsigned version,const Digest& key,const Digest& source,unsigned refusal,std::string* payload_sha) {
    const auto magic=plan_magic(version);
    if(bytes.size()<=plan_envelope_size || std::memcmp(bytes.data(),magic.data(),magic.size()) || std::memcmp(bytes.data()+8,key.data(),32) ||
       std::memcmp(bytes.data()+40,source.data(),32))throw std::runtime_error("Prepared OCR plan identity mismatch.");
    std::uint64_t size{};std::uint32_t reason{};std::memcpy(&size,bytes.data()+104,8);std::memcpy(&reason,bytes.data()+112,4);
    if(size!=bytes.size()-plan_envelope_size || reason!=refusal)throw std::runtime_error("Prepared OCR plan receipt mismatch.");
    const auto hash=sha256(std::span(bytes).subspan(plan_envelope_size));
    if(std::memcmp(bytes.data()+72,hash.data(),32))throw std::runtime_error("Prepared OCR plan payload is damaged.");
    if(payload_sha)*payload_sha=hex_digest(hash);
}
inline PlanBytes unwrap_plan(std::vector<std::byte> bytes,unsigned version,const Digest& key,const Digest& source,unsigned refusal,std::string* payload_sha) {
    validate_plan(bytes,version,key,source,refusal,payload_sha);return {std::move(bytes),plan_envelope_size};
}
inline PlanBytes unwrap_plan(std::shared_ptr<const ResidentVerifiedFile> bytes,unsigned version,const Digest& key,const Digest& source,unsigned refusal,std::string* payload_sha) {
    if(!bytes)throw std::invalid_argument("A verified OCR plan lease is required.");
    validate_plan(bytes->bytes(),version,key,source,refusal,payload_sha);return {std::move(bytes),plan_envelope_size};
}
} // namespace okuread::prototype
