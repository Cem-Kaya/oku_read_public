#pragma once
#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#else
#include <okuread/ocr/artifacts.hpp>
#endif
#include <array>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <vector>
#ifndef OKUREAD_SOURCE_KEY_CPU_ONLY
#include <cuda_runtime_api.h>
#include <okuread/prototype/gpu.hpp>
#endif
namespace okuread::prototype::sourceproof {
using Digest=std::array<unsigned char,32>;
// A process-local deterministic preprocessing identity, not an OCR/result or
// provider cache. The full authority is already inside source and descriptor.
inline Digest key(const Digest& source,std::span<const unsigned char> descriptor){
 if(descriptor.size()>16*1024*1024)throw std::length_error("Source descriptor bound.");
 std::vector<unsigned char> b;const char tag[]="OKUSOURCEKEY1";
 b.insert(b.end(),tag,tag+sizeof(tag)-1);b.insert(b.end(),source.begin(),source.end());
 const auto n=std::uint64_t(descriptor.size());for(int i=0;i<8;++i)b.push_back(static_cast<unsigned char>(n>>(8*i)));
 b.insert(b.end(),descriptor.begin(),descriptor.end());
#ifndef _WIN32
 return okuread::sha256(std::as_bytes(std::span(b)));
#else
 Digest out{};
 if(BCryptHash(BCRYPT_SHA256_ALG_HANDLE,nullptr,0,b.data(),static_cast<ULONG>(b.size()),out.data(),32)<0)throw std::runtime_error("Source key hash failed.");
 return out;
#endif
}
#ifndef OKUREAD_SOURCE_KEY_CPU_ONLY
void hash_image(gpu::Image,size_t,unsigned char*,cudaStream_t);
#endif
}
