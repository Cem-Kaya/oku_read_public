// Sequencing and race tests for the parallel asset-verification candidate.
// All mutations happen on generated scratch files under the project work
// directory; pinned product assets are only ever read (by the bench,
// not here). The baseline under comparison is okuread::hash_file / sha256
// from the frozen baseline sources, never a re-implementation.
#include <okuread/ocr/verified_file.hpp>
#include <okuread/ocr/resident_assets.hpp>
#include <okuread/ocr/install_paths.hpp>
#include "plan_bytes.hpp"
#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <chrono>
#include <fstream>
#endif
#include <cstdio>
#include <filesystem>
#include <random>
#include <thread>

namespace {
using namespace okuread;
int failures{};
void check(bool condition, const char* name) {
    if (!condition) {
        std::fprintf(stderr, "FAIL %s\n", name);
        ++failures;
    }
}
#ifdef _WIN32
std::wstring scratch_root() {
    const std::filesystem::path base=okuread::installation::data_root()/L"build/verified-file-scratch";
    std::filesystem::create_directories(base);
    auto root = base / (std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64()));
    if(!std::filesystem::create_directory(root))throw std::runtime_error("scratch directory already exists");
    return root.wstring();
}
#else
std::filesystem::path scratch_root() {
    const std::filesystem::path base=okuread::installation::data_root()/"build/verified-file-scratch";
    std::filesystem::create_directories(base);
    const auto stamp=std::chrono::steady_clock::now().time_since_epoch().count();
    auto root = base / (std::to_string(::getpid())+"-"+std::to_string(stamp));
    if(!std::filesystem::create_directory(root))throw std::runtime_error("scratch directory already exists");
    return root;
}
#endif
std::vector<std::byte> pattern(std::size_t size, std::uint32_t seed) {
    std::vector<std::byte> bytes(size);
    std::mt19937 rng(seed);
    for (auto& b : bytes) b = static_cast<std::byte>(rng() & 0xFF);
    return bytes;
}
#ifdef _WIN32
void write_file(const std::filesystem::path& path, std::span<const std::byte> bytes) {
    const auto file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) throw std::runtime_error("scratch write open failed");
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        DWORD done{};
        const auto want = static_cast<DWORD>(std::min<std::size_t>(bytes.size() - offset, 1024 * 1024));
        if (!WriteFile(file, bytes.data() + offset, want, &done, nullptr) || done != want) {
            CloseHandle(file);
            throw std::runtime_error("scratch write failed");
        }
        offset += done;
    }
    FlushFileBuffers(file);
    CloseHandle(file);
}
#else
void write_file(const std::filesystem::path& path, std::span<const std::byte> bytes) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    file.flush();
    if (!file) throw std::runtime_error("scratch write failed");
}
void append_byte(const std::filesystem::path& path) {
    std::ofstream file(path, std::ios::binary | std::ios::app);
    file.put('x');
    file.flush();
    if (!file) throw std::runtime_error("scratch append failed");
}
// Overwrites the first byte in place: size, inode and end of file stay.
void overwrite_first_byte(const std::filesystem::path& path, std::byte value) {
    const int file = ::open(path.c_str(), O_WRONLY | O_CLOEXEC);
    const bool written = file >= 0 && ::pwrite(file, &value, 1, 0) == 1;
    if (file >= 0) ::close(file);
    if (!written) throw std::runtime_error("scratch overwrite failed");
}
// Old times make any later write visible, whatever the timestamp granularity.
void age(const std::filesystem::path& path) {
    const timespec times[2]{{1'000'000'000, 0}, {1'000'000'000, 0}};
    if (::utimensat(AT_FDCWD, path.c_str(), times, 0) != 0) throw std::runtime_error("scratch utimensat failed");
}
#endif
bool read_fails(const std::filesystem::path& path, std::uint64_t limit) {
    try {
        (void)read_verified(path, limit);
        return false;
    } catch (const std::runtime_error&) {
        return true;
    }
}
} // namespace

int main() {
    const std::filesystem::path root{scratch_root()};
    struct Cleanup {
        std::filesystem::path root;
        ~Cleanup() { std::error_code ec; std::filesystem::remove_all(root, ec); }
    } cleanup{root};

    // The exact verified envelope owns the deserialization span. Moving it
    // must not allocate/copy payload bytes, and all three receipt gates stay.
    {
        using namespace okuread::prototype;
        const auto payload=pattern(8193,19);const auto key=sha256(pattern(31,2)),source=sha256(pattern(27,3)),digest=sha256(payload);
        const auto envelope=[&] {
            std::vector<std::byte> bytes(plan_envelope_size+payload.size());
            const auto magic=okuread::plan_magic(7);std::memcpy(bytes.data(),magic.data(),magic.size());std::memcpy(bytes.data()+8,key.data(),32);std::memcpy(bytes.data()+40,source.data(),32);
            std::memcpy(bytes.data()+72,digest.data(),32);const auto size=static_cast<std::uint64_t>(payload.size());const std::uint32_t refusal=0;
            std::memcpy(bytes.data()+104,&size,8);std::memcpy(bytes.data()+112,&refusal,4);std::memcpy(bytes.data()+plan_envelope_size,payload.data(),payload.size());return bytes;
        };
        auto bytes=envelope();const auto* address=bytes.data();std::string receipt;
        auto plan=unwrap_plan(std::move(bytes),7,key,source,0,&receipt);
        check(plan.storage.data()==address && plan.data()==address+plan_envelope_size && plan.size()==payload.size(),"plan payload keeps original allocation");
        check(sha256(plan.view())==digest && receipt==hex_digest(digest),"plan payload and digest unchanged");
        PlanBytes moved; moved=std::move(plan);
        check(plan.empty() && moved.storage.data()==address,"plan move transfers allocation and resets source");
        const auto plan_path=root/L"resident-plan.bin";write_file(plan_path,envelope());
        ResidentAssets plan_cache;plan_cache.enable(true);const auto lease=plan_cache.read(plan_path,1024*1024);
        const auto* resident_address=lease->bytes().data();
        auto resident_plan=unwrap_plan(lease,7,key,source,0,&receipt);plan_cache.enable(false);
        check(resident_plan.data()==resident_address+plan_envelope_size && sha256(resident_plan.view())==digest,
              "RAM plan retains exact payload without allocation or copy");
        PlanBytes moved_resident=std::move(resident_plan);
        check(resident_plan.empty() && moved_resident.data()==resident_address+plan_envelope_size,
              "resident plan move preserves lease and clears moved-from view");
        for(const auto offset:{std::size_t{8},std::size_t{104},plan_envelope_size+9}) {
            auto damaged=envelope();damaged[offset]^=std::byte{1};receipt="retained";bool refused=false;
            try{(void)unwrap_plan(std::move(damaged),7,key,source,0,&receipt);}catch(const std::runtime_error&){refused=true;}
            check(refused && receipt=="retained","identity receipt and payload corruption do not commit digest");
        }
        bool other_version=false;
        try{(void)unwrap_plan(envelope(),8,key,source,0,&receipt);}catch(const std::runtime_error&){other_version=true;}
        check(other_version,"a plan of another version is refused");
        // Plans prepared by released versions start with these bytes.
        const auto released=okuread::plan_magic(1);
        check(std::string_view(released.data(),released.size())=="ORENG001","version 1 keeps the released file header");
    }

    // Baseline agreement: digest and bytes equal hash_file/sha256 exactly.
    const auto small = root / L"small.bin";
    const auto small_bytes = pattern(123457, 7);
    write_file(small, small_bytes);
    const auto verified = read_verified(small, 1ULL << 30);
    check(verified.bytes == small_bytes, "verified bytes equal file bytes");
    check(verified.digest == sha256(small_bytes), "verified digest equals baseline sha256");
    check(verified.digest == hash_file(small, 1ULL << 30).content, "verified digest equals baseline hash_file");
    check(verified.identity.size == small_bytes.size(), "identity size recorded");

    // Model residency leases retain the original verified allocation and file
    // authority. GPU unloading may drop cache ownership, never a caller's use.
    {
        ResidentAssets cache(1024*1024);cache.enable(true);
        auto first=cache.read(small,1024*1024);
        auto second=cache.read(small,1024*1024);
        check(first && first==second && first->digest()==verified.digest &&
              std::equal(first->bytes().begin(),first->bytes().end(),small_bytes.begin()),"RAM hit reuses exact verified model allocation");
        check(cache.statistics().hits==1 && cache.statistics().misses==1 &&
              cache.statistics().bytes==small_bytes.size(),"bounded residency accounts bytes and hits");
#ifdef _WIN32
        auto writer=CreateFileW(small.c_str(),GENERIC_WRITE,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
        check(writer==INVALID_HANDLE_VALUE && GetLastError()==ERROR_SHARING_VIOLATION,"resident model rejects concurrent write");
        if(writer!=INVALID_HANDLE_VALUE)CloseHandle(writer);
        check(!DeleteFileW(small.c_str()) && first->path_still_same(small),"resident model cannot be renamed or replaced");
#else
        check(first->path_still_same(small),"resident model still names its verified file");
#endif
        cache.enable(false);
        check(!cache.read(small,1024*1024) && cache.statistics().bytes==0 && cache.statistics().entries==0,"RAM disable drops cache ownership without reloading");
        check(first->bytes().size()==small_bytes.size() && first->path_still_same(small),"active lease survives cache disable");
        first.reset();second.reset();
#ifdef _WIN32
        writer=CreateFileW(small.c_str(),GENERIC_WRITE,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
        check(writer!=INVALID_HANDLE_VALUE,"last lease releases deny-write handle");
        if(writer!=INVALID_HANDLE_VALUE)CloseHandle(writer);
#endif
        cache.enable(true);
        bool cancelled{};try{(void)cache.read(small,1024*1024,[]{return true;});}catch(const std::runtime_error&){cancelled=true;}
        check(cancelled && cache.statistics().bytes==0,"cancel before cache fill creates no retained model");
        auto held=cache.read(small,1024*1024);
        cancelled=false;try{(void)cache.read(small,1024*1024,[]{return true;});}catch(const std::runtime_error&){cancelled=true;}
        check(cancelled,"RAM hit still observes cancellation");
        bool limited{};try{(void)cache.read(small,1);}catch(const std::runtime_error&){limited=true;}
        check(limited,"a cached file cannot bypass a tighter size limit");
        held.reset();cache.enable(false);
        ResidentAssets tiny(1);tiny.enable(true);auto transient=tiny.read(small,1024*1024);
        check(transient && tiny.statistics().bytes==0 && tiny.statistics().entries==0,"oversized cache item is verified but not retained");
    }
    {
        ResidentAssets cache;cache.enable(true);
        std::array<std::shared_ptr<const ResidentVerifiedFile>,8> leases;
        std::vector<std::jthread> readers;
        for(std::size_t i=0;i<leases.size();++i)readers.emplace_back([&,i]{leases[i]=cache.read(small,1024*1024);});
        for(auto& reader:readers)reader.join();
        check(std::all_of(leases.begin(),leases.end(),[&](const auto& lease){return lease==leases.front();}) &&
              cache.statistics().misses==1 && cache.statistics().hits==7,"concurrent model reloads share one verified allocation");
        cache.discard(small);
        check(cache.statistics().bytes==0 && leases.front()->path_still_same(small),"explicit discard respects active leases");
    }

    // Baseline refusal gates keep their meaning.
    check(read_fails(root / L"missing.bin", 1024), "missing file refused");
    check(read_fails(root, 1024), "directory refused");
    const auto empty = root / L"empty.bin";
    write_file(empty, {});
    check(read_fails(empty, 1024), "empty file refused");
    check(read_fails(small, 1024), "over-limit file refused");
    const auto link = root / L"link.bin";
#ifdef _WIN32
    if (CreateSymbolicLinkW(link.c_str(), small.c_str(), 0))
        check(read_fails(link, 1ULL << 30), "reparse point refused");
    else
        std::printf("note: symlink creation unavailable, reparse case skipped\n");
#else
    std::filesystem::create_symlink(small, link);
    check(read_fails(link, 1ULL << 30), "symbolic link refused");
    bool link_error{};
    try { (void)read_verified(link, 1ULL << 30); }
    catch (const std::runtime_error& error) {
        link_error = std::string_view(error.what()) == "OCR assets must be ordinary local files.";
    }
    check(link_error, "symbolic link reported like a reparse point");
    const auto fifo = root / "fifo.bin";
    check(::mkfifo(fifo.c_str(), 0600) == 0 && read_fails(fifo, 1ULL << 30), "FIFO refused without blocking");
#endif

    // Deny-write: while a file is held for load, writers and replacers fail,
    // and the path keeps naming the verified file object.
    const auto held_path = root / L"held.bin";
    const auto held_bytes = pattern(1024 * 1024 + 17, 11);
    write_file(held_path, held_bytes);
    {
        ResidentAssets cache;
        cache.enable(true);
        const AssetRequest source{held_path,1ULL << 30,false};
        const auto proof = cache.read(source);
        check(proof->bytes().empty() && proof->digest() == sha256(held_bytes) &&
              cache.statistics().bytes == 0 && cache.statistics().entries == 1,
              "source pin keeps a whole-file digest without retaining the graph");
#ifdef _WIN32
        check(cache.read(source) == proof && !DeleteFileW(held_path.c_str()),
              "source pin hit keeps the original deny-delete handle");
#else
        check(cache.read(source) == proof, "source pin hit keeps the original verified descriptor");
#endif
        const auto snapshot = cache.read(held_path,source.size_limit);
        check(snapshot != proof && snapshot->digest() == proof->digest() &&
              std::ranges::equal(snapshot->bytes(),held_bytes) && cache.statistics().bytes == held_bytes.size(),
              "byte consumer obtains a fresh verified snapshot after a digest-only hit");
        check(cache.read(source) == snapshot,"a full snapshot also satisfies a source pin check");
        cache.discard(held_path);
        check(cache.statistics().bytes == 0 && cache.statistics().entries == 0,"mixed leases are charged once");
        unsigned polls = 0;
        bool cancelled = false;
        try { (void)cache.read(source,[&]{return ++polls == 2;}); }
        catch(const std::runtime_error& e) { cancelled = std::string_view(e.what()) == "Asset verification cancelled."; }
        check(cancelled && cache.statistics().entries == 0,"cancelled digest-only reads leave no receipt");
    }
    {
        HeldVerifiedFile held(held_path, 1ULL << 30);
        check(held.digest() == sha256(held_bytes), "held digest equals baseline sha256");
#ifdef _WIN32
        const auto writer = CreateFileW(held_path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                        OPEN_EXISTING, 0, nullptr);
        check(writer == INVALID_HANDLE_VALUE && GetLastError() == ERROR_SHARING_VIOLATION,
              "writer open denied while held");
        if (writer != INVALID_HANDLE_VALUE) CloseHandle(writer);
        check(!DeleteFileW(held_path.c_str()), "delete denied while held");
#endif
        check(held.path_still_same(held_path), "held path identity stable");
    }
    // The deny-delete hold also blocks rename-based replacement, and the
    // identity check distinguishes a different file object with equal bytes.
    {
        HeldVerifiedFile held(held_path, 1ULL << 30);
#ifdef _WIN32
        const auto moved = root / L"held-moved.bin";
        check(MoveFileW(held_path.c_str(), moved.c_str()) == FALSE, "rename denied while held");
#endif
        const auto twin = root / L"held-twin.bin";
        write_file(twin, held_bytes);
        check(held.path_still_same(held_path), "held path still itself");
        check(!held.path_still_same(twin), "equal-bytes different file object detected");
        check(!held.path_still_same(root / L"missing-twin.bin"), "missing path is not the held file");
    }

    // Mutation after verification cannot change consumed bytes: callers keep
    // the owned verified copy, never a pathname receipt.
    const auto raced = root / L"raced.bin";
    const auto raced_bytes = pattern(256 * 1024, 23);
    write_file(raced, raced_bytes);
    {
        auto owned = read_verified(raced, 1ULL << 30);
        write_file(raced, pattern(64, 99)); // attacker replaces content after verify
        check(owned.bytes == raced_bytes && owned.digest == sha256(owned.bytes),
              "consumed bytes remain the verified bytes after replacement");
    }
    // Mutation during read: a pre-opened writer cannot coexist with the
    // deny-write verification open (its write access conflicts with our
    // FILE_SHARE_READ), so verification refuses to start rather than racing.
    // A writer that arrives after the open is denied the same way (covered
    // by the held-file case above). The post-read identity re-check remains
    // as defense in depth for mutation paths sharing modes cannot see.
#ifdef _WIN32
    {
        write_file(raced, raced_bytes);
        const auto writer = CreateFileW(raced.c_str(), GENERIC_WRITE,
                                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                        nullptr, OPEN_EXISTING, 0, nullptr);
        check(writer != INVALID_HANDLE_VALUE, "pre-opened writer for race test");
        check(read_fails(raced, 1ULL << 30), "verification refuses to race a live writer");
        CloseHandle(writer);
        check(read_verified(raced, 1ULL << 30).digest == sha256(raced_bytes),
              "verification succeeds once the writer is gone");
    }
#else
    // Linux cannot refuse a writer, so a write between chunks must fail the
    // post-read checks instead of producing a receipt. The cancel poll runs
    // between chunks, which makes the race deterministic.
    {
        const auto racing = root / "racing.bin";
        const auto racing_bytes = pattern(2 * 1024 * 1024 + 5, 29);
        write_file(racing, racing_bytes);
        for (const bool retain : {true, false}) {
            write_file(racing, racing_bytes);
            int polls = 0;
            bool detected = false;
            try {
                const auto writer = [&] {
                    if (++polls == 2) append_byte(racing);
                    return false;
                };
                if (retain) (void)read_verified(racing, 1ULL << 30, writer);
                else HeldVerifiedFile held(racing, 1ULL << 30, writer);
            } catch (const std::runtime_error& error) {
                detected = std::string_view(error.what()) == "Local OCR asset changed while it was being verified.";
            }
            check(polls >= 2 && detected, retain ? "write during a byte read is detected"
                                                 : "write during a digest-only read is detected");
        }
        // A same-size overwrite keeps the size, inode and end of file; only the
        // modification and status-change times reveal it.
        for (const bool retain : {true, false}) {
            write_file(racing, racing_bytes);
            age(racing);
            int polls = 0;
            bool detected = false;
            try {
                const auto writer = [&] {
                    if (++polls == 2) overwrite_first_byte(racing, ~racing_bytes[0]);
                    return false;
                };
                if (retain) (void)read_verified(racing, 1ULL << 30, writer);
                else HeldVerifiedFile held(racing, 1ULL << 30, writer);
            } catch (const std::runtime_error& error) {
                detected = std::string_view(error.what()) == "Local OCR asset changed while it was being verified.";
            }
            check(polls >= 2 && detected, retain ? "same-size overwrite during a byte read is detected"
                                                 : "same-size overwrite during a digest-only read is detected");
        }
        const auto changing = root / "changing.bin";
        write_file(changing, racing_bytes);
        const auto lease = std::make_shared<ResidentVerifiedFile>(changing, 1ULL << 30);
        append_byte(changing);
        check(!lease->path_still_same(changing) && std::ranges::equal(lease->bytes(), racing_bytes),
              "a later write changes the identity but never the verified bytes");
        HeldVerifiedFile held(changing, 1ULL << 30);
        const auto twin = root / "changing-twin.bin";
        write_file(twin, racing_bytes);
        std::filesystem::rename(twin, changing);
        check(!held.path_still_same(changing), "rename over a held path is detected");
    }
#endif
    // Cancel between chunks is prompt and total (no partial acceptance).
    {
        const auto big = root / L"big.bin";
        write_file(big, pattern(2 * 1024 * 1024 + 17, 31));
        std::atomic<int> polls{};
        bool cancelled = false;
        try {
            (void)read_verified(big, 1ULL << 30, [&] { return ++polls >= 2; });
        } catch (const std::runtime_error& error) {
            cancelled = std::string_view(error.what()) == "Asset verification cancelled.";
        }
        check(cancelled, "cancel aborts verification between chunks");
    }
    // Parallel set: every digest still whole-file and order-stable, including
    // a stream-only (non-retained) entry; one bad member fails the whole set.
    {
        std::vector<std::filesystem::path> paths;
        std::vector<std::vector<std::byte>> contents;
        for (unsigned i = 0; i < 6; ++i) {
            auto path = root / (L"set" + std::to_wstring(i) + L".bin");
            contents.push_back(pattern(100000 + i * 77777, 100 + i));
            write_file(path, contents.back());
            paths.push_back(path);
        }
        std::vector<AssetRequest> requests;
        for (std::size_t i = 0; i < paths.size(); ++i)
            requests.push_back({paths[i], 1ULL << 30, i != 2});
        const auto results = verify_assets(requests);
        bool all = results.size() == paths.size();
        for (std::size_t i = 0; i < paths.size() && all; ++i) {
            all = results[i].digest == hash_file(paths[i], 1ULL << 30).content;
            if (i == 2) all = all && results[i].bytes.empty();
            else all = all && results[i].bytes == contents[i];
        }
        check(all, "parallel set digests and bytes match baseline per file");
        requests.push_back({root / L"missing-set.bin", 1024, true});
        for(unsigned repeat=0;repeat<4;++repeat) {
            bool missing = false;
            try { (void)verify_assets(requests); }
            catch (const std::runtime_error& error) {
                missing = std::string_view(error.what()) == "A required local OCR asset is missing or unavailable.";
            }
            check(missing, "a later missing member cannot cancel an earlier successful request");
        }
        bool cancel_threw = false;
        try { (void)verify_assets(requests, [] { return true; }); }
        catch (const std::runtime_error&) { cancel_threw = true; }
        check(cancel_threw, "cancelled set throws instead of partial results");
    }

    if (failures) std::fprintf(stderr, "%d verified-file failures\n", failures);
    std::printf("{\"event\":\"verified_file_tests\",\"passed\":%s,\"failures\":%d}\n",
                failures ? "false" : "true", failures);
    return failures ? 1 : 0;
}
