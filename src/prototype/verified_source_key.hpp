#pragma once
#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#else
#include <okuread/ocr/artifacts.hpp>
#endif
#include <array>
#include <bit>
#include <climits>
#include <cstdint>
#include <cstring>
#include <span>
#include <stdexcept>
#include <vector>
#ifndef OKUREAD_SOURCE_KEY_CPU_ONLY
#include <cuda_runtime_api.h>
#include <okuread/prototype/gpu.hpp>
#endif
namespace okuread::prototype::sourceproof {
using Digest=std::array<unsigned char,32>;
inline Digest sha(std::span<const unsigned char> bytes) {
#ifndef _WIN32
 return okuread::sha256(std::as_bytes(bytes));
#else
 // A read hashes one short key per label. Creating a hash object takes as long
 // as hashing such a key, so every thread keeps one and uses it again.
 struct Hash {
  BCRYPT_HASH_HANDLE handle{};
  ~Hash() { close(); }
  void close() noexcept { if(handle)BCryptDestroyHash(handle);handle=nullptr; }
  bool run(std::span<const unsigned char> data,Digest& out) {
   return (handle || BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE,&handle,nullptr,0,nullptr,0,BCRYPT_HASH_REUSABLE_FLAG)>=0) &&
          BCryptHashData(handle,const_cast<PUCHAR>(data.data()),static_cast<ULONG>(data.size()),0)>=0 &&
          BCryptFinishHash(handle,out.data(),static_cast<ULONG>(out.size()),0)>=0;
  }
 };
 thread_local Hash hash;
 Digest out{};
 if(bytes.size()>ULONG_MAX || !hash.run(bytes,out)) {
  hash.close(); // It may hold part of this message.
  throw std::runtime_error("SHA-256 of a cache key failed.");
 }
 return out;
#endif
}
inline void append(std::vector<unsigned char>& b,const void* p,size_t n) {
 const auto at=b.size();
 b.resize(at+n);
 if(n)std::memcpy(b.data()+at,p,n);
}
inline void u64(std::vector<unsigned char>& b,std::uint64_t v) {
 static_assert(std::endian::native==std::endian::little);
 append(b,&v,sizeof(v));
}
// A process-local deterministic preprocessing identity, not an OCR/result or
// provider cache. The full authority is already inside source and descriptor.
// `source` starts the message; its own fields give its length.
inline Digest key(std::vector<unsigned char>& source,std::span<const unsigned char> descriptor){
 if(descriptor.size()>16*1024*1024)throw std::length_error("Source descriptor bound.");
 append(source,"OKUSOURCEKEY1",13);
 u64(source,descriptor.size());
 append(source,descriptor.data(),descriptor.size());
 return sha(source);
}
inline Digest key(const Digest& source,std::span<const unsigned char> descriptor){
 std::vector<unsigned char> b;
 b.reserve(source.size()+21+descriptor.size());
 append(b,source.data(),source.size());
 return key(b,descriptor);
}
#ifndef OKUREAD_SOURCE_KEY_CPU_ONLY
void hash_image(gpu::Image,size_t,unsigned char*,cudaStream_t);
#endif
}
