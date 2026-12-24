#include "ocr_kernels.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#ifdef _WIN32
#include <windows.h>
#endif
#include <atomic>
#include <bit>
#include "argmax.hpp"

namespace okuread::gpu_ocr {
namespace {
// Work on non-overlapping rows or crops. Join before the next inference
// so that the CPU transforms and the ORT pool never contend for cores.
template<class F>
void parallel_for(unsigned threads, int count, int grain, const F& run) {
    const int lanes=std::min(static_cast<int>(threads),count/grain);
    if (lanes<2) {
        for (int i=0;i<count;++i) run(i);
        return;
    }
    struct Work {
        const F& run;
        int count, lanes;
        std::atomic<int> next{};
        void process() noexcept {
            // Claim contiguous strips. A faster core can pick up more work
            // without pinning the pool to a processor group or SMT sibling.
            const int strip=std::max(1,count/(lanes*4));
            for (;;) {
                const int first=next.fetch_add(strip,std::memory_order_relaxed);
                if (first>=count) break;
                for (int i=first;i<std::min(count,first+strip);++i) run(i);
            }
        }
    } work{run,count,lanes};
#ifdef _WIN32
    auto* task=CreateThreadpoolWork([](PTP_CALLBACK_INSTANCE, void* data, PTP_WORK) noexcept {
        static_cast<Work*>(data)->process();
    }, &work, nullptr);
    if (!task) {
        for (int i=0;i<count;++i) run(i);
        return;
    }
    for (int i=1;i<lanes;++i) SubmitThreadpoolWork(task);
    work.process();
    WaitForThreadpoolWorkCallbacks(task,FALSE);
    CloseThreadpoolWork(task);
#else
    std::vector<std::jthread> pool;
    pool.reserve(lanes-1);
    for (int i=1;i<lanes;++i) pool.emplace_back([&work] { work.process(); });
    work.process();
#endif
}

using Bgr = std::array<float,3>;
struct Image {
    const unsigned char* bytes;
    int width, height;
    PrivacyBuffer masks;

    Bgr at(int x, int y) const {
        for (const auto& r : masks)
            if (x>=r.x && y>=r.y && x-r.x<r.width && y-r.y<r.height) return {255,255,255};
        const auto* p = bytes + (y*width+x)*4;
        return {float(p[0]),float(p[1]),float(p[2])};
    }
    Bgr sample(float x, float y) const {
        x = std::clamp(x,0.f,float(width-1));
        y = std::clamp(y,0.f,float(height-1));
        const int i=int(x), j=int(y), k=std::min(i+1,width-1), l=std::min(j+1,height-1);
        const auto a=at(i,j), b=at(k,j), c=at(i,l), d=at(k,l);
        Bgr value{};
        for (int t=0;t<3;++t) {
            const float p=a[t]+(b[t]-a[t])*(x-i), q=c[t]+(d[t]-c[t])*(x-i);
            value[t]=p+(q-p)*(y-j);
        }
        return value;
    }
};

// Eight-connected components and a principal-axis rectangle, matching
// the detector's threshold, score and unclip policy in the GPU kernels.
DetectPostResult boxes(const DetectPostJob& job, int limit) {
    const int w=job.map_w, h=job.map_h;
    const float* map=job.prob_map->handle()+job.map_offset/sizeof(float);
    DetectPostResult out;
    std::vector<unsigned char> marked(w*h);
    for (int i=0;i<w*h;++i) {
        const float value=map[i];
        if (!(value>=0 && value<=1.0001f)) { out.status.invalid_probability=1; return out; }
        marked[i]=value>0.2f;
    }
    std::vector<int> component;
    for (int root=0;root<w*h;++root) {
        if (!marked[root]) continue;
        component.clear();
        component.push_back(root);
        marked[root]=0;
        double xsum=0, ysum=0, xx=0, xy=0, yy=0;
        for (std::size_t pos=0;pos<component.size();++pos) {
            const int x=component[pos]%w, y=component[pos]/w;
            xsum+=x; ysum+=y; xx+=x*x; xy+=x*y; yy+=y*y;
            for (int j=std::max(0,y-1);j<=std::min(h-1,y+1);++j)
                for (int i=std::max(0,x-1);i<=std::min(w-1,x+1);++i)
                    if (marked[j*w+i]) { marked[j*w+i]=0; component.push_back(j*w+i); }
        }
        if (component.size()<9) continue;
        const double n=static_cast<double>(component.size());
        const double a=0.5*std::atan2(2*(n*xy-xsum*ysum), n*(xx-yy)-xsum*xsum+ysum*ysum);
        const float c=float(std::cos(a)), s=float(std::sin(a));
        float u0=1e9f,v0=1e9f,u1=-1e9f,v1=-1e9f;
        for (int i : component) {
            const float u=(i%w)*c+(i/w)*s, v=(i/w)*c-(i%w)*s;
            u0=std::min(u0,u); u1=std::max(u1,u);
            v0=std::min(v0,v); v1=std::max(v1,v);
        }
        const float bw=u1-u0+1, bh=v1-v0+1;
        if (bw<3 || bh<3) continue;
        const auto corner=[&](int k,float d){
            const float u=(k==0||k==3)?u0-d:u1+d, v=k<2?v0-d:v1+d;
            return std::pair{u*c-v*s,u*s+v*c};
        };
        int left=w,top=h,right=0,bottom=0;
        for (int k=0;k<4;++k) {
            auto [x,y]=corner(k,0);
            left=std::min(left,int(std::floor(x))); top=std::min(top,int(std::floor(y)));
            right=std::max(right,int(std::ceil(x))); bottom=std::max(bottom,int(std::ceil(y)));
        }
        double sum=0;
        int samples=0;
        for (int y=std::max(0,top);y<=std::min(h-1,bottom);++y)
            for (int x=std::max(0,left);x<=std::min(w-1,right);++x) {
                const float u=x*c+y*s,v=y*c-x*s;
                if (u>=u0 && u<=u1 && v>=v0 && v<=v1) {sum+=map[y*w+x];++samples;}
            }
        if (!samples || sum/samples<0.4) continue;
        DetectQuad q;
        q.component_root=root;
        q.score=static_cast<float>(sum/samples);
        const float d=bw*bh*0.7f/(bw+bh);
        for (int k=0;k<4;++k) {
            auto [x,y]=corner(bh>bw*1.5f?(k+3)%4:k,d);
            q.xy[k*2]=std::clamp(x,0.f,float(w))*job.source_w/w;
            q.xy[k*2+1]=std::clamp(y,0.f,float(h))*job.source_h/h;
        }
        if (++out.status.eligible>limit) break; // common pipeline splits the tile
        out.quads.push_back(q);
    }
    return out;
}
}

OcrKernels::OcrKernels(const Context& ctx) : ctx_(&ctx) {}
PrivacyBuffer OcrKernels::upload_privacy(std::span<const Rect> masks) const { return masks; }
QuadBuffer OcrKernels::upload_quads(std::span<const DetectQuad> quads) const { return quads; }

void OcrKernels::normalize_detect_batch(const Buffer& pixels, int w, int h, const PrivacyBuffer& masks,
                                       std::span<const DetectInput> tiles, InferenceBatch*) const {
    const Image src{reinterpret_cast<const unsigned char*>(pixels.handle()),w,h,masks};
    constexpr Bgr mean{.485f,.456f,.406f}, dev{.229f,.224f,.225f};
    // Use the exact scalar formula once per byte for unscaled, unmasked
    // tiles. The three lookup tables together occupy 3 KiB.
    static constexpr auto normalized=[](Bgr m,Bgr d) {
        std::array<Bgr,256> table{};
        for (int v=0;v<256;++v)
            for (int k=0;k<3;++k) table[v][k]=(float(v)/255-m[k])/d[k];
        return table;
    }(mean,dev);
    for (const auto& tile : tiles) {
        auto* dst=tile.out_tensor->handle()+tile.tensor_offset/sizeof(float);
        const int plane=tile.out_w*tile.out_h;
        const auto roi=tile.roi;
        const float step=float(tile.divisor)/tile.scale;
        const bool direct=step==1.f && masks.empty() && roi.x>=0 && roi.y>=0 &&
                          roi.x<=w-roi.width && roi.y<=h-roi.height;
        parallel_for(ctx_->threads,tile.out_h,16,[&](int y) noexcept {
            if (direct) {
                const int visible=y<roi.height ? std::min(tile.out_w,roi.width) : 0;
                auto* row=dst+y*tile.out_w;
                if (visible) {
                    const auto* p=src.bytes+4*((roi.y+y)*w+roi.x);
                    for (int x=0;x<visible;++x,p+=4) {
                        row[x]=normalized[p[0]][0];
                        row[x+plane]=normalized[p[1]][1];
                        row[x+2*plane]=normalized[p[2]][2];
                    }
                }
                for (int k=0;k<3;++k)
                    std::fill(row+k*plane+visible,row+k*plane+tile.out_w,normalized[255][k]);
                return;
            }
            for (int x=0;x<tile.out_w;++x) {
                const auto color=x>=roi.width||y>=roi.height ? Bgr{255,255,255}
                    : src.sample((roi.x+x+.5f)*step-.5f,(roi.y+y+.5f)*step-.5f);
                for (int k=0;k<3;++k)
                    dst[plane*k+y*tile.out_w+x]=(color[k]/255-mean[k])/dev[k];
            }
        });
    }
}

std::vector<DetectPostResult> OcrKernels::detect_post_batch(std::span<const DetectPostJob> jobs,
                                                            int limit, DetectScratch*) const {
    std::vector<DetectPostResult> results;
    for (const auto& job : jobs) results.push_back(boxes(job,limit));
    return results;
}

void OcrKernels::rectify_batch(const Buffer& pixels, int w, int h, const PrivacyBuffer& masks,
                              const QuadBuffer& quads, int first, int samples, int width, bool normalize,
                              const Buffer& output, InferenceBatch*) const {
    const Image src{reinterpret_cast<const unsigned char*>(pixels.handle()),w,h,masks};
    const int plane=width*48;
    parallel_for(ctx_->threads,samples,1,[&](int i) noexcept {
        auto* dst=output.handle()+i*3*plane;
        const auto& q=quads[first+i];
        const auto& p=q.xy;
        const int valid=std::clamp(q.valid_width,1,width);
        // The sampling loop overwrites all visible pixels in all channels.
        if (valid<width) {
            for (int row=0;row<3*48;++row)
                std::fill(dst+row*width+valid,dst+(row+1)*width,0.f);
        }
        bool gray=normalize && can_normalize_label(q);
        bool invert=false;
        if (gray) {
            Bgr bg{};
            for (int k=0;k<8;k+=2) {
                auto a=src.at(std::clamp(int(p[k]),0,w-1),std::clamp(int(p[k+1]),0,h-1));
                for (int t=0;t<3;++t) bg[t]+=a[t]/4;
            }
            gray=std::max({bg[0],bg[1],bg[2]})-std::min({bg[0],bg[1],bg[2]})<=40;
            invert=.114f*bg[0]+.587f*bg[1]+.299f*bg[2]<110;
        }
        for (int y=0;y<48;++y) for (int x=0;x<valid;++x) {
            float u=(x+.5f)/valid, v=(y+.5f)/48;
            if (q.stack_cells>0) {
                const float sc=u*q.stack_cells;
                u=(int(sc)+v)/q.stack_cells;
                v=.5f+(.5f-(sc-int(sc)))*.82f;
            }
            const auto coord=[&](int t) {
                return (p[t]*(1-u)+p[t+2]*u)*(1-v)+(p[t+6]*(1-u)+p[t+4]*u)*v-.5f;
            };
            auto color=src.sample(coord(0),coord(1));
            if (gray) {
                const float mean=(color[0]+color[1]+color[2])/3;
                color.fill(invert?255-mean:mean);
            }
            for (int k=0;k<3;++k) dst[k*plane+y*width+x]=color[k]/127.5f-1;
        }
    });
}

ArgmaxResult OcrKernels::decode_argmax(const Buffer& probabilities, int samples, int steps, int classes,
                                      std::size_t stride, ArgmaxScratch*) const {
    ArgmaxResult result;
    if (!stride) stride=std::size_t(steps)*classes;
    const int count=samples*steps;
    result.ids.resize(count);
    result.scores.resize(count);
    result.space_scores.resize(count);
    const auto argmax=cpu::best_argmax();
    std::atomic_bool invalid{};
    parallel_for(ctx_->threads,count,8,[&](int row) noexcept {
        const auto* p=probabilities.handle()+stride*(row/steps)+(row%steps)*classes;
        const int best=argmax(p,classes);
        if (best<0) { invalid=true; return; }
        result.ids[row]=best;
        result.scores[row]=p[best];
        result.space_scores[row]=p[classes-1];
    });
    if (invalid) throw std::runtime_error("Invalid recognition output");
    return result;
}

std::vector<Palette> OcrKernels::palettes(const Buffer& pixels,int width,int,std::span<const Rect> regions) const {
    const auto* data=reinterpret_cast<const unsigned char*>(pixels.handle());
    const auto diff=[](unsigned a,unsigned b) {
        int maximum=0;
        for(int shift=0;shift<24;shift+=8)
            maximum=std::max(maximum,std::abs(int((a>>shift)&255)-int((b>>shift)&255)));
        return maximum;
    };
    std::vector<Palette> result;
    for(const auto& r:regions) {
        std::array<unsigned,128> colors{};
        int votes=0, paper=0, ink=0, contrast=0;
        unsigned bg=0, fg=0;
        for (int i=0;i<128;++i) {
            const int x=r.x+(2*(i%16)+1)*r.width/32,y=r.y+(2*(i/16)+1)*r.height/16;
            const auto* p=data+4*(y*width+x);
            colors[i]=p[0]+(p[1]<<8)+(p[2]<<16);
            if(!votes) bg=colors[i];
            votes+=diff(bg,colors[i])<=10?1:-1;
        }
        for (auto color:colors) {
            const int d=diff(color,bg);
            if(d<=10) ++paper;
            if(d>contrast) {contrast=d;fg=color;}
        }
        for (auto color:colors) if(diff(color,fg)<=24) ++ink;
        result.push_back(paper>=70 && contrast>=64 && ink>=3 ? Palette{fg,bg} : Palette{});
    }
    return result;
}
}
