#include "ocr_kernels.hpp"
#include "argmax.hpp"
#include "packed_kernel_cases.hpp"
#include "word_ink_cases.hpp"
#include <cstdio>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>

using namespace okuread::gpu_ocr;

int main() {
    using namespace okuread::cpu;
    // Exercise every supported implementation, including short and unaligned
    // rows, wide ties, exceptional lanes and the real recognizer class count.
    Argmax fastest=nullptr;
    for (const auto isa : {Isa::scalar,Isa::sse2,Isa::avx2,Isa::avx512,Isa::neon}) {
        const auto fn=available_argmax(isa);
        if (!fn) continue;
        fastest=fn;
        constexpr const char* names[]={"scalar","SSE2","AVX2","AVX-512","NEON"};
        std::printf("Testing %s\n",names[static_cast<unsigned>(isa)]);
        for (int n : {1,4,7,8,15,16,17,33,18710}) {
            std::vector<float> input(n+1);
            auto* values=input.data()+1;
            if (fn(values,n)!=0) return 7;
            for (int pos : {0,n/2,n-1}) {
                values[pos]=1.0001f;
                if (fn(values,n)!=pos) return 8;
                values[n-1]=1.0001f;
                if (fn(values,n)!=pos) return 9;
                values[n-1]=0.f;
                values[pos]=-0.f;
                if (fn(values,n)!=0) return 10;
                for (float bad : {-1.f,1.001f,std::numeric_limits<float>::infinity(),
                                  std::numeric_limits<float>::quiet_NaN()}) {
                    values[pos]=bad;
                    if (fn(values,n)!=-1) return 11;
                }
                values[pos]=0.f;
            }
        }
    }
    if (best_argmax()!=fastest) return 12;
    Context context(0);
    OcrKernels kernels(context);
    // 10 classes exercises both four-lane blocks and the scalar tail.
    const auto probs=context.create_storage_buffer(20*10*sizeof(float));
    auto* p=probs.handle();
    std::fill_n(p,200,0.f);
    for (int row=0;row<20;++row) {
        p[row*10+9]=0.1f;
        p[row*10+row%10]=0.7f;
    }
    p[7]=0.7f; // tie with class zero
    const auto result=kernels.decode_argmax(probs,2,10,10);
    for (int row=0;row<20;++row)
        if (result.ids.at(row)!=row%10 || result.scores.at(row)!=0.7f) return 1;
    p[100+5]=1.00001f;
    if (kernels.decode_argmax(probs,2,10,10).ids.at(10)!=5) return 2;
    if (kernels.decode_argmax(probs,2,1,10,100).ids.at(1)!=5) return 3;
    for (int index : {0,7,9,199}) {
        const float saved=p[index];
        for (float bad : {-0.01f,1.1f,std::numeric_limits<float>::infinity(),std::numeric_limits<float>::quiet_NaN()}) {
            p[index]=bad;
            try {
                (void)kernels.decode_argmax(probs,2,10,10);
                return 4;
            } catch (const std::runtime_error&) {}
        }
        p[index]=saved;
    }
    // Compare direct row packing with bilinear sampling at pixel centers.
    constexpr int w=33,h=65,plane=40*72;
    const auto image=context.create_storage_buffer(w*h*4);
    auto* bytes=reinterpret_cast<unsigned char*>(image.handle());
    for (int i=0;i<w*h*4;++i) bytes[i]=static_cast<unsigned char>(i);
    const auto a=context.create_storage_buffer(3*plane*sizeof(float));
    const auto b=context.create_storage_buffer(a.size());
    std::array<DetectInput,1> tiles{{{{1,1,w-1,h-1},1,1,40,72,&a,0}}};
    kernels.normalize_detect_batch(image,w,h,{},tiles);
    tiles[0].out_tensor=&b;
    const std::array<Rect,1> outside{{{0,0,1,1}}};
    kernels.normalize_detect_batch(image,w,h,kernels.upload_privacy(outside),tiles);
    for (int i=0;i<3*plane;++i)
        if (!(std::abs(a.handle()[i]-b.handle()[i])<1e-6f)) return 5;
    const std::array<Rect,1> hidden{{{1,1,1,1}}};
    kernels.normalize_detect_batch(image,w,h,kernels.upload_privacy(hidden),tiles);
    if (b.handle()[0]!=b.handle()[39] || b.handle()[0]==a.handle()[0]) return 6;
    bool passed=true;
    const auto check=[&](bool okay, const std::string& name) {
        if (!okay) std::fprintf(stderr,"FAIL %s\n",name.c_str());
        passed=passed && okay;
    };
    packed_kernel_cases(context, kernels, check, "CPU");
    word_ink_cases([&](const std::vector<std::uint32_t>& image, int w, int h, std::span<const WordFrame> words) {
        const auto surface = context.create_storage_buffer(image.size() * 4);
        surface.upload(image.data(), image.size() * 4);
        return kernels.measure_words(surface, w, h, words);
    }, check, "CPU");
    return passed?0:13;
}
