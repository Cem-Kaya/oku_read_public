#pragma once
#include <okuread/ocr/verified_file.hpp>
#include <map>
#include <memory>
#include <mutex>

namespace okuread {
// Process-local, bounded residency for model receipts and model/plan bytes.
// A hit revalidates path -> original held file identity; no hash is waived for
// mutable bytes. Dropping the last lease releases both bytes and file handle.
class ResidentAssets final {
public:
    struct Statistics {std::uint64_t hits{},misses{},bytes{};std::size_t entries{};};
    explicit ResidentAssets(std::uint64_t limit=512ULL*1024*1024):limit_(limit){}
    void enable(bool value){std::lock_guard lock(mutex_);enabled_=value;if(!value){files_.clear();bytes_=0;}}
    [[nodiscard]] bool enabled() const {std::lock_guard lock(mutex_);return enabled_;}
    void discard(const std::filesystem::path& path){
        std::lock_guard lock(mutex_);const auto key=std::filesystem::absolute(path).lexically_normal();
        if(auto found=files_.find(key);found!=files_.end()){bytes_-=found->second->bytes().size();files_.erase(found);}
    }
    [[nodiscard]] std::shared_ptr<const ResidentVerifiedFile> read(const std::filesystem::path& path,
                                                                 std::uint64_t limit,const VerifyCancel& cancel={}) {
        return read(AssetRequest{path,limit},cancel);
    }
    [[nodiscard]] std::shared_ptr<const ResidentVerifiedFile> read(const AssetRequest& request,const VerifyCancel& cancel={}) {
        std::lock_guard lock(mutex_);
        if(cancel && cancel())throw std::runtime_error("Asset verification cancelled.");
        if(!enabled_)return {};
        const auto key=std::filesystem::absolute(request.path).lexically_normal();
        if(auto found=files_.find(key);found!=files_.end()){
            const bool has_content=!request.retain_bytes || !found->second->bytes().empty();
            if(has_content && found->second->identity().size<=request.size_limit && found->second->path_still_same(request.path)){
                ++hits_;return found->second;
            }
            bytes_-=found->second->bytes().size();files_.erase(found);
        }
        ++misses_;
        auto file=std::make_shared<ResidentVerifiedFile>(request,cancel);
        const auto size=file->bytes().size();
        if(size<=limit_){
            // Leases held by a caller survive removal; callers use them only
            // while loading and must finish before the broker evicts models.
            if(files_.size()>=32 || bytes_>limit_-size){files_.clear();bytes_=0;}
            files_.emplace(key,file);bytes_+=size;
        }
        return file;
    }
    [[nodiscard]] Statistics statistics() const {
        std::lock_guard lock(mutex_);return {hits_,misses_,bytes_,files_.size()};
    }
private:
    std::uint64_t limit_,bytes_{},hits_{},misses_{};
    mutable std::mutex mutex_;
    bool enabled_{};
    std::map<std::filesystem::path,std::shared_ptr<const ResidentVerifiedFile>> files_;
};
} // namespace okuread
