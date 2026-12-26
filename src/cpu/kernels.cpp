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
    Bgr sample(float x, float y) const { return sample(x,y,{0,0,width,height}); }
    // Repeats the edge of area outside of it.
    Bgr sample(float x, float y, const Rect& area) const {
        const int right=area.x+area.width-1, bottom=area.y+area.height-1;
        x = std::clamp(x,float(area.x),float(right));
        y = std::clamp(y,float(area.y),float(bottom));
        const int i=int(x), j=int(y), k=std::min(i+1,right), l=std::min(j+1,bottom);
        const auto a=at(i,j), b=at(k,j), c=at(i,l), d=at(k,l);
        Bgr value{};
        for (int t=0;t<3;++t) {
            const float p=a[t]+(b[t]-a[t])*(x-i), q=c[t]+(d[t]-c[t])*(x-i);
            value[t]=p+(q-p)*(y-j);
        }
        return value;
    }
};

// Visits the eight-connected components of marked pixels in root order and
// clears the marks. Stops when the callback returns false.
template<class F>
void components(std::vector<unsigned char>& marked, int w, int h, const F& found) {
    std::vector<int> component;
    for (int root=0;root<w*h;++root) {
        if (!marked[root]) continue;
        component.clear();
        component.push_back(root);
        marked[root]=0;
        for (std::size_t pos=0;pos<component.size();++pos) {
            const int x=component[pos]%w, y=component[pos]/w;
            for (int j=std::max(0,y-1);j<=std::min(h-1,y+1);++j)
                for (int i=std::max(0,x-1);i<=std::min(w-1,x+1);++i)
                    if (marked[j*w+i]) { marked[j*w+i]=0; component.push_back(j*w+i); }
        }
        if (!found(root,component)) return;
    }
}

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
    components(marked,w,h,[&](int root,const std::vector<int>& component) {
        if (component.size()<9) return true;
        double xsum=0, ysum=0, xx=0, xy=0, yy=0;
        for (const int i : component) {
            const int x=i%w, y=i/w;
            xsum+=x; ysum+=y; xx+=x*x; xy+=x*y; yy+=y*y;
        }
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
        if (bw<3 || bh<3) return true;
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
        if (!samples || sum/samples<0.4) return true;
        DetectQuad q;
        q.component_root=root;
        q.score=static_cast<float>(sum/samples);
        const float d=bw*bh*0.7f/(bw+bh);
        for (int k=0;k<4;++k) {
            auto [x,y]=corner(bh>bw*1.5f?(k+3)%4:k,d);
            q.xy[k*2]=std::clamp(x,0.f,float(w))*job.source_w/w;
            q.xy[k*2+1]=std::clamp(y,0.f,float(h))*job.source_h/h;
        }
        if (++out.status.eligible>limit) return false; // common pipeline splits the tile
        out.quads.push_back(q);
        return true;
    });
    return out;
}
}

OcrKernels::OcrKernels(const Context& ctx) : ctx_(&ctx) {}
PrivacyBuffer OcrKernels::upload_privacy(std::span<const Rect> masks) const { return masks; }
QuadBuffer OcrKernels::upload_quads(std::span<const DetectQuad> quads) const {
    check_rows(quads);
    return quads;
}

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
        const int stride=tile.full_w(), plane=stride*tile.full_h();
        auto* dst=tile.out_tensor->handle()+tile.tensor_offset/sizeof(float)+tile.y*stride+tile.x;
        const bool edge=tile.outside==DetectInput::Outside::edge;
        const auto roi=tile.roi;
        const float step=float(tile.divisor)/tile.scale;
        const Rect area=edge ? Rect{tile.roi.x/tile.scale,tile.roi.y/tile.scale,tile.roi.width/tile.scale,tile.roi.height/tile.scale}
                             : Rect{0,0,w,h};
        const bool direct=step==1.f && !edge && masks.empty() && roi.x>=0 && roi.y>=0 &&
                          roi.x<=w-roi.width && roi.y<=h-roi.height;
        parallel_for(ctx_->threads,tile.out_h,16,[&](int y) noexcept {
            auto* row=dst+y*stride;
            if (tile.outside==DetectInput::Outside::clear) {
                for (int k=0;k<3;++k) std::fill_n(row+k*plane,tile.out_w,0.f);
                return;
            }
            if (direct) {
                const int visible=y<roi.height ? std::min(tile.out_w,roi.width) : 0;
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
                const auto color=!edge && (x>=roi.width||y>=roi.height) ? Bgr{255,255,255}
                    : src.sample((roi.x+x+.5f)*step-.5f,(roi.y+y+.5f)*step-.5f,area);
                for (int k=0;k<3;++k)
                    row[plane*k+x]=(color[k]/255-mean[k])/dev[k];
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

std::vector<DetectProposals> OcrKernels::propose_batch(std::span<const DetectPostJob> jobs, float threshold,
                                                       int limit, DetectScratch*) const {
    if (limit<1 || limit>8192 || !(threshold>0.f && threshold<1.f))
        throw std::invalid_argument("Unsupported proposal limits.");
    std::vector<DetectProposals> results(jobs.size());
    parallel_for(ctx_->threads,static_cast<int>(jobs.size()),1,[&](int k) {
        const auto& job=jobs[k];
        const int w=job.map_w, h=job.map_h;
        const float* map=job.prob_map->handle()+job.map_offset/sizeof(float);
        auto& out=results[k];
        std::vector<unsigned char> marked(w*h);
        for (int i=0;i<w*h;++i) {
            if (!(map[i]>=0 && map[i]<=1.0001f)) { out.invalid_probability=true; return; }
            marked[i]=map[i]>threshold && i%w<job.source_w && i/w<job.source_h;
        }
        components(marked,w,h,[&](int,const std::vector<int>& component) {
            int left=w,top=h,right=0,bottom=0;
            for (const int i : component) {
                left=std::min(left,i%w); right=std::max(right,i%w);
                top=std::min(top,i/w); bottom=std::max(bottom,i/w);
            }
            if (static_cast<int>(out.boxes.size())==limit) { out.overflow=true; return false; }
            out.boxes.push_back({left,top,right-left+1,bottom-top+1});
            return true;
        });
    });
    return results;
}

void OcrKernels::rectify_batch(const Buffer& pixels, int w, int h, const PrivacyBuffer& masks,
                              const QuadBuffer& quads, int first, int samples, int width, bool normalize,
                              const Buffer& output, InferenceBatch*) const {
    const Image src{reinterpret_cast<const unsigned char*>(pixels.handle()),w,h,masks};
    const int plane=width*48;
    // Fill the neutral columns after a label, up to the next one or the end.
    const auto blank=[&](float* dst,int begin,int end) noexcept {
        if (begin<end)
            for (int row=0;row<3*48;++row) std::fill(dst+row*width+begin,dst+row*width+end,0.f);
    };
    const auto draw=[&](float* dst,const DetectQuad& q,int end) noexcept {
        const auto& p=q.xy;
        const int valid=std::clamp(q.valid_width,1,width-q.column);
        // The sampling loop overwrites all visible pixels in all channels.
        blank(dst,q.column+valid,end);
        dst+=q.column;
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
    };
    parallel_for(ctx_->threads,samples,1,[&](int i) noexcept {
        auto* dst=output.handle()+i*3*plane;
        const auto& row=quads[first+i];
        if (!row.row_slots) return draw(dst,row,width);
        for (int s=0;s<row.row_slots;++s) {
            const auto* q=&quads[row.row_first+s];
            draw(dst,*q,s+1<row.row_slots?q[1].column:width);
        }
    });
}

ArgmaxResult OcrKernels::decode_argmax(const Buffer& probabilities, int samples, int steps, int classes,
                                      std::size_t stride, ArgmaxScratch*, bool logits) const {
    if (logits) throw std::invalid_argument("The CPU recognizer ends in a softmax.");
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

// The same steps as src/vulkan/shaders/ocr_word_palette.comp.
std::vector<WordInk> OcrKernels::measure_words(const Buffer& pixels,int width,int height,std::span<const WordFrame> words) const {
    if (words.empty()) return {};
    if (width<=0 || height<=0 || pixels.size()<4ULL*width*height || !std::ranges::all_of(words,&WordFrame::valid))
        throw std::invalid_argument("Invalid word surface or frame.");
    const auto* data=reinterpret_cast<const unsigned char*>(pixels.handle());
    const auto diff=[](unsigned a,unsigned b) {
        int maximum=0;
        for(int shift=0;shift<24;shift+=8)
            maximum=std::max(maximum,std::abs(int((a>>shift)&255)-int((b>>shift)&255)));
        return maximum;
    };
    const auto majority=[&](std::span<const unsigned> colors) {
        unsigned bg=0;
        int votes=0;
        for(auto color:colors) {
            if(!votes) bg=color;
            votes+=diff(bg,color)<=10?1:-1;
        }
        return bg;
    };
    std::vector<WordInk> result(words.size());
    parallel_for(ctx_->threads,static_cast<int>(words.size()),8,[&](int index) noexcept {
        const auto& f=words[index];
        auto& out=result[index];
        const auto at=[&](float u,float v) {
            const int x=std::clamp(static_cast<int>(std::floor(f.x+u*f.along_x+v*f.down_x)),0,width-1);
            const int y=std::clamp(static_cast<int>(std::floor(f.y+u*f.along_y+v*f.down_y)),0,height-1);
            const auto* p=data+4*(std::size_t(y)*width+x);
            return unsigned(p[0]+(p[1]<<8)+(p[2]<<16));
        };
        std::array<unsigned,128> colors;
        for (int i=0;i<128;++i) colors[i]=at(float(2*(i%16)+1)/32,float(2*(i/16)+1)/16);
        const auto palette=[&](unsigned bg,int min_paper,int min_contrast,bool soft) {
            unsigned fg=0;
            int paper=0, contrast=0, ink=0;
            for (auto color:colors) {
                const int d=diff(bg,color);
                if(d<=10) ++paper;
                if(d>contrast) {contrast=d;fg=color;}
            }
            for (auto color:colors) if(soft?2*diff(bg,color)>=contrast:diff(fg,color)<=24) ++ink;
            if(paper<min_paper || contrast<min_contrast || ink<3) return false;
            out.ink=fg;
            out.paper=bg;
            return true;
        };
        if (!palette(majority(colors),70,64,false)) {
            std::array<unsigned,64> border;
            const float side=.5F/f.columns, edge=.5F/f.rows;
            for (int i=0;i<48;++i) border[i]=at(float(2*(i%24)+1)/48,i<24?edge:1-edge);
            for (int i=48;i<64;++i) border[i]=at(i<56?side:1-side,float(2*(i%8)+1)/16);
            const auto bg=majority(border);
            const int agree=int(std::ranges::count_if(border,[&](auto c){return diff(bg,c)<=10;}));
            if (!palette(bg,std::max(24,100-2*agree),32,true)) return;
        }
        const int limit=std::max(12,diff(out.ink,out.paper)/3);
        for (int row=0;row<f.rows;++row)
            for (int column=0;column<f.columns;++column)
                if (diff(out.paper,at((column+.5F)/f.columns,(row+.5F)/f.rows))>=limit) {
                    out.rows[row/32]|=1U<<(row%32);
                    break;
                }
    });
    return result;
}
}
