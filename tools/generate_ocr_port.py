"""Generate the reviewed surface OCR, curved-geometry and color extraction."""
from __future__ import annotations
import argparse
import hashlib
import json
import pathlib
import re
import sys

ROOT=pathlib.Path(__file__).resolve().parents[1]
PIN="c0e33a22bcdd9e711a114d3c155134b36242534d"
SOURCE="src/cuda/uct_kernels.cu"
FUNCTIONS=("init","root","join","connect","moments","axes","amin","amax","extents","boxes",
           "eligibleRank","countBoxes","boxOffsets","emitBoxes","fitRibbons","argmaxBatch","compactBatch")

def extract(source: str,name: str) -> str:
    found=next((match for match in re.finditer(r"^__(?:global|device)__[^\n]*\b"+name+r"\(",source,re.M)
                if ";" not in source[match.start():source.index("{",match.start())]),None)
    if not found:
        raise RuntimeError("Pinned function missing: "+name)
    begin=source.index("{",found.start())
    depth=1
    end=begin+1
    while depth:
        depth+=(source[end]=="{")-(source[end]=="}")
        end+=1
    return source[found.start():end]

def recover_crop_edge_ink(ink: str) -> str:
    """Add the bounded foreground-band retry; ordinary fits keep their path."""
    replacements = (
        (r'''    const bool strict_foreground=HasSearchFlag(search[i],strict_foreground_fit);''', r'''    const bool strict_foreground=HasSearchFlag(search[i],strict_foreground_fit);
    const bool recover_edge_background=strict_foreground && HasSearchFlag(search[i],foreground_band_fit);
    const bool recover_peripheral=recover_edge_background && HasSearchFlag(search[i],peripheral_scene_fit);'''),
        (r'''    __shared__ int rows[4096], changed, total, top, bottom, left, right, threshold, polarity, step, usable, columns, count;''', r'''    __shared__ int rows[4096], changed, total, top, bottom, left, right, threshold, polarity, step, usable, columns, count;
    __shared__ int coreTop,coreBottom,coreLeft,coreRight,coreSupported,coreMargin,inkLeft,inkRight;'''),
        (r'''    if (!t) out[i].reason = OrientedFitReason::UnanchoredInk;''', r'''    // Bounded retry only: derive an independently sampled dominant
    // foreground band before judging non-foreground crop-edge components.
    // Reuse row scratch; no extra image or persistent allocation exists.
    if(recover_edge_background) {
        for(int y=t;y<count;y+=256)rows[y]=0;
        if(!t){total=0;coreSupported=0;coreTop=0;coreBottom=-1;coreMargin=max(2,int(ceil(a.height*.08/step)));}
        __syncthreads();
        for(int k=t;k<columns*count;k+=256) {
            if(!(inkBits[k/32]&(1u<<(k%32))))continue;
            const unsigned labels=(reach[k/5]>>((k%5)*6))&63u;
            const unsigned sides=labels&15u;
            if((sides&3)==3 || (sides&12)==12)continue;
            const auto px=orientedPixel(image,a,double(k%columns)*step,double(k/columns)*step);
            const color_policy::Rgb fg{{c.foreground[0],c.foreground[1],c.foreground[2]}};
            if(px && color_policy::Compatible(px,fg)){atomicAdd(rows+k/columns,1);atomicAdd(&total,1);}
        }
        __syncthreads();
        if(!t) {
            int mt=-1,mb=-1,mass=-1,rt=-1,rb=-1,rm=0;
            for(int y=0;y<=count;++y) {
                if(y<count && !rows[y])continue;
                if(y<count && rt>=0 && y-rb<=2){rb=y;rm+=rows[y];continue;}
                if(rt>=0 && rm>mass){mt=rt;mb=rb;mass=rm;}
                if(y<count){rt=rb=y;rm=rows[y];}
            }
            coreSupported=total>=8 && mass>=total*.55;
            coreTop=mt;coreBottom=mb;total=0;
            coreMargin=max(2,int(ceil((mb-mt+1)*.08)));coreLeft=columns;coreRight=-1;
        }
        __syncthreads();
        if(coreSupported)for(int k=t;k<columns*count;k+=256) {
            const int y=k/columns;if(y<coreTop || y>coreBottom || !(inkBits[k/32]&(1u<<(k%32))))continue;
            const auto px=orientedPixel(image,a,double(k%columns)*step,double(y)*step);
            const color_policy::Rgb fg{{c.foreground[0],c.foreground[1],c.foreground[2]}};
            if(px && color_policy::Compatible(px,fg)){atomicMin(&coreLeft,k%columns);atomicMax(&coreRight,k%columns);}
        }
        __syncthreads();
        if(!t && coreSupported) {
            inkLeft=coreLeft;inkRight=coreRight;
            double first=a.width,last=0;for(int k=0;k<4;++k) {
                const double u=(detected[i].xy[2*k]-a.ox)*a.ux+(detected[i].xy[2*k+1]-a.oy)*a.uy;
                first=fmin(first,u);last=fmax(last,u);
            }
            coreLeft=min(coreLeft,max(0,int(floor(first/step))));coreRight=max(coreRight,min(columns-1,int(ceil(last/step))-1));
        }
        __syncthreads();
    }
    if (!t) out[i].reason = OrientedFitReason::UnanchoredInk;'''),
        (r'''        if (!exterior && !compatible && sides != 0 && (labels & 32u) && substantialInkComponent(inkBits, columns, count, k))''', r'''        // A final retry may ignore shallow top/bottom scenery, never a
        // component reaching the central body. Fully propagated labels make
        // any deep pixel veto the entire word, including a thin central spur.
        // Interior incompatible glyphs remain protected even without an edge.
        const int fringe=recover_peripheral && coreSupported?max(1,(coreBottom-coreTop+1)/10):0;
        const bool shallow_edge=recover_peripheral && (sides==4u || sides==8u);
        const int protected_top=recover_edge_background?(shallow_edge?coreTop+fringe:coreTop-coreMargin):0;
        const int protected_bottom=recover_edge_background?(shallow_edge?coreBottom-fringe:coreBottom+coreMargin):0;
        const int protected_left=recover_edge_background?(recover_peripheral?inkLeft:coreLeft-coreMargin):0;
        const int protected_right=recover_edge_background?(recover_peripheral?inkRight:coreRight+coreMargin):0;
        // In the final retry even a corner/opposite-edge component cannot
        // erase coloured ink inside the recognized body. Use the actual word
        // span, not its padded margin, to leave exterior picture pixels alone.
        const bool foreign_body=recover_peripheral && coreSupported && !compatible &&
            k/columns>=coreTop+fringe && k/columns<=coreBottom-fringe &&
            k%columns>=inkLeft && k%columns<=inkRight;
        if(foreign_body)atomicExch(&usable,0);
        if (!exterior && !compatible && (sides != 0 || recover_peripheral) && (labels & 32u) &&
            (!recover_edge_background || !coreSupported ||
             (k/columns>=protected_top && k/columns<=protected_bottom &&
              k%columns>=protected_left && k%columns<=protected_right)) &&
            substantialInkComponent(inkBits, columns, count, k))'''),
        (r'''    if (!t) out[i].reason = OrientedFitReason::UnanchoredInk;
    for (int k = t; k < columns * count; k += 256)''', r'''    if (!t) out[i].reason = OrientedFitReason::UnanchoredInk;
    // Below ten sampled rows a one-row allowance would consume too much of
    // a glyph. Keep the existing reading-only result for that final retry.
    if(recover_peripheral && (!coreSupported || coreBottom-coreTop+1<10))return;
    for (int k = t; k < columns * count; k += 256)'''),
        (r'''        if (u1 - u0 >= a.detectedWidth * .35 && v1 - v0 >= fmax(4.0, a.height * .25)) {''', r'''        double first=a.width,last=0;
        if(recover_peripheral)for(int k=0;k<4;++k) {
            const double u=(detected[i].xy[2*k]-a.ox)*a.ux+(detected[i].xy[2*k+1]-a.oy)*a.uy;
            first=fmin(first,u);last=fmax(last,u);
        }
        // Actual compatible ink must reach both recognized endpoints. A
        // partial prefix/suffix cannot acquire drawing from a width ratio.
        // CTC endpoints include half-step padding and are quantized. Keep
        // its bounded allowance separate from the measured ink body; scene
        // pixels in that padding cannot veto an otherwise complete word.
        const double tolerance=fmax(double(step),fmin(.15*(v1-v0),.05*(u1-u0)));
        const bool complete_span=!recover_peripheral ||
            (u0<=first+tolerance && u1>=last-tolerance && v0>=step && v1<=a.height-step);
        if (complete_span && u1 - u0 >= a.detectedWidth * .35 && v1 - v0 >= fmax(4.0, a.height * .25)) {'''),
        (r'''        return px && color_policy::Compatible(px,foreground);
    };''', r'''        if(!px || !color_policy::Compatible(px,foreground))return false;
        if(recover_edge_background && coreSupported && (iv<coreTop || iv>coreBottom)) {
            // A detached real foreground mark has source-pixel support of
            // its own. A solitary scene highlight outside the dominant band
            // cannot enlarge a recovered word. Near rows already belong to
            // the band (gaps <= 2), preserving small adjacent dot accents.
            bool supported=false;
            for(int dy=-1;dy<=1;++dy)for(int dx=-1;dx<=1;++dx) {
                if(!dx && !dy)continue;const int x=iu+dx,y=iv+dy;
                if(x<0 || y<0 || x>=columns || y>=count)continue;
                const auto neighbour=orientedPixel(image,a,double(x)*step,double(y)*step);
                supported=supported || (neighbour && color_policy::Compatible(neighbour,foreground));
            }
            if(!supported)return false;
        }
        return true;
    };'''),
    )
    for before, after in replacements:
        if ink.count(before) != 1:
            raise RuntimeError("Source-ink recovery generator anchor changed.")
        ink = ink.replace(before, after, 1)
    return ink

PREPROCESS=r'''
__global__ void cropBorder(const float* map,int w,int h,int edges,int* touched) {
    const int i=blockIdx.x*blockDim.x+threadIdx.x;if(i>=w*h)return;
    const int x=i%w,y=i/w;
    if(map[i]>.2F && (((edges&1)&&x<4)||((edges&2)&&y<4)||((edges&4)&&x>=w-4)||((edges&8)&&y>=h-4)))atomicExch(touched,1);
}
__global__ void probabilityStatus(const float* map,int size,DetectionStatus* status,int* root_count=nullptr) {
    if(root_count && blockIdx.x==0 && threadIdx.x==0)*root_count=0;
    const int i=blockIdx.x*blockDim.x+threadIdx.x;
    const bool in=i<size;
    const float value=in?map[i]:0.0f;
    const bool invalid=in && (!isfinite(value) || value<0.0f || value>1.0001f);
    const bool above=in && !invalid && value>0.2f;
    float vmax=(in && !invalid)?value:0.0f;
    const unsigned inv_mask=__ballot_sync(0xffffffffu,invalid);
    const int warp_above=__popc(__ballot_sync(0xffffffffu,above));
    for(int d=16;d;d>>=1)vmax=fmaxf(vmax,__shfl_down_sync(0xffffffffu,vmax,d));
    __shared__ int s_above[8],s_inv[8];
    __shared__ float s_max[8];
    const int lane=threadIdx.x&31,warp=threadIdx.x>>5;
    if(!lane){s_above[warp]=warp_above;s_max[warp]=vmax;s_inv[warp]=inv_mask!=0;}
    __syncthreads();
    if(!threadIdx.x){
        int block_above=0,any_inv=0;float block_max=0.0f;
        for(int k=0;k<8;++k){block_above+=s_above[k];any_inv|=s_inv[k];block_max=fmaxf(block_max,s_max[k]);}
        if(any_inv)atomicExch(&status->invalid_probability,1);
        if(block_above)atomicAdd(&status->above_threshold,block_above);
        if(block_max>0.0f)atomicMax(reinterpret_cast<unsigned*>(&status->maximum),__float_as_uint(block_max));
    }
}
__device__ float3 pixel(Image image,int x,int y) {
    for(int i=0;i<image.privacy_count;++i) {
        const auto mask=image.privacy[i];
        if(x>=mask.x && y>=mask.y && x-mask.x<mask.width && y-mask.y<mask.height)return make_float3(255,255,255);
    }
    color::Bgra value;
    if(image.fp16) {
        const auto p=surf2Dread<ushort4>(image.surface,x*static_cast<int>(sizeof(ushort4)),y);
        color::Recipe recipe;recipe.white_nits=image.white_nits;
        value=color::canonical_scrgb({__half2float(__ushort_as_half(p.x)),__half2float(__ushort_as_half(p.y)),
            __half2float(__ushort_as_half(p.z)),__half2float(__ushort_as_half(p.w))},recipe);
    } else {
        const auto p=surf2Dread<uchar4>(image.surface,x*static_cast<int>(sizeof(uchar4)),y);
        value=color::canonical_bgra8({p.x,p.y,p.z,p.w},{});
    }
    return make_float3(value.b,value.g,value.r); // Pinned vendor BGR order.
}
__device__ float3 sample(Image image,float x,float y,Region clamp) {
    x=fminf(fmaxf(x,static_cast<float>(clamp.x)),static_cast<float>(clamp.x+clamp.width-1));
    y=fminf(fmaxf(y,static_cast<float>(clamp.y)),static_cast<float>(clamp.y+clamp.height-1));
    const int ix=static_cast<int>(x),iy=static_cast<int>(y),jx=min(ix+1,clamp.x+clamp.width-1),jy=min(iy+1,clamp.y+clamp.height-1);
    const auto a=pixel(image,ix,iy),b=pixel(image,jx,iy),c=pixel(image,ix,jy),d=pixel(image,jx,jy);
    const float u=x-ix,v=y-iy;
    return make_float3((a.x*(1-u)+b.x*u)*(1-v)+(c.x*(1-u)+d.x*u)*v,
        (a.y*(1-u)+b.y*u)*(1-v)+(c.y*(1-u)+d.y*u)*v,
        (a.z*(1-u)+b.z*u)*(1-v)+(c.z*(1-u)+d.z*u)*v);
}
__global__ void normalize(Image image,DetectorRegion region,float* out,int ow,int oh,int divisor) {
    const int i=blockIdx.x*blockDim.x+threadIdx.x;if(i>=ow*oh)return;
    const int x=i%ow,y=i/ow;const auto roi=region.scaled;const int scale=region.scale;
    const auto p=x>=roi.width || y>=roi.height ? make_float3(255,255,255) :
        sample(image,(roi.x+x+.5f)*divisor/scale-.5f,(roi.y+y+.5f)*divisor/scale-.5f,{0,0,image.width,image.height});
    const float channel[3]{p.x,p.y,p.z},means[3]{.485f,.456f,.406f},dev[3]{.229f,.224f,.225f};
    for(int c=0;c<3;++c)out[c*ow*oh+i]=(channel[c]/255-means[c])/dev[c];
}
// Several page windows in one tensor. Each slot repeats normalize's sampling
// for its window (scale 1, the window's divisor); every other pixel is white.
__global__ void normalizeWindows(Image image,WindowSheet sheet,float* out,int ow,int oh) {
    const int i=blockIdx.x*blockDim.x+threadIdx.x;if(i>=ow*oh)return;
    const int x=i%ow,y=i/ow;
    auto p=make_float3(255,255,255);
    for(int k=0;k<sheet.count;++k) {
        const auto slot=sheet.slot[k];
        if(x<slot.x || y<slot.y || x>=slot.x+slot.columns || y>=slot.y+slot.rows)continue;
        p=sample(image,slot.source_x+(x-slot.x+.5f)*slot.divisor-.5f,slot.source_y+(y-slot.y+.5f)*slot.divisor-.5f,{0,0,image.width,image.height});
        break;
    }
    const float channel[3]{p.x,p.y,p.z},means[3]{.485f,.456f,.406f},dev[3]{.229f,.224f,.225f};
    for(int c=0;c<3;++c)out[c*ow*oh+i]=(channel[c]/255-means[c])/dev[c];
}
// Each slot includes source halo; remaining slot pixels replicate its edge.
__global__ void atlasSlot(Image image,Region source,Region slot,float* out,int ow,int oh,int scale) {
    const int i=blockIdx.x*blockDim.x+threadIdx.x;if(i>=slot.width*slot.height)return;
    const int x=i%slot.width,y=i/slot.width;
    const auto p=sample(image,source.x+(x+.5f)/scale-.5f,source.y+(y+.5f)/scale-.5f,source);
    const float channels[3]{p.x,p.y,p.z},means[3]{.485f,.456f,.406f},dev[3]{.229f,.224f,.225f};
    for(int c=0;c<3;++c)out[c*ow*oh+(slot.y+y)*ow+slot.x+x]=(channels[c]/255-means[c])/dev[c];
}
// Every slot of one atlas in one launch. Blocks map to slots through the
// host's cumulative block offsets; each pixel repeats atlasSlot's arithmetic
// and shelf-packed slots never overlap, so launch order cannot matter.
__global__ void atlasSlots(Image image,const AtlasSlotRequest* slots,int count,float* out,int ow,int oh) {
    __shared__ int owner;
    if(!threadIdx.x){
        int low=0,high=count-1;
        while(low<high){const int middle=(low+high+1)/2;if(slots[middle].first_block<=static_cast<int>(blockIdx.x))low=middle;else high=middle-1;}
        owner=low;
    }
    __syncthreads();
    const auto request=slots[owner];const auto source=request.source,slot=request.atlas;const int scale=request.scale;
    const int i=(static_cast<int>(blockIdx.x)-request.first_block)*blockDim.x+threadIdx.x;if(i>=slot.width*slot.height)return;
    const int x=i%slot.width,y=i/slot.width;
    const auto p=sample(image,source.x+(x+.5f)/scale-.5f,source.y+(y+.5f)/scale-.5f,source);
    const float channels[3]{p.x,p.y,p.z},means[3]{.485f,.456f,.406f},dev[3]{.229f,.224f,.225f};
    for(int c=0;c<3;++c)out[c*ow*oh+(slot.y+y)*ow+slot.x+x]=(channels[c]/255-means[c])/dev[c];
}
// Only for short, straight UI text. Neutral backgrounds let us remove
// coloured subpixel fringes and normalize dark themes. Preserve RGB on
// coloured surfaces where letters may differ mainly in hue. Corner reads
// use the same masked surface and verified crop footprint as sampling.
__device__ float3 sampleLabel(Image image,const Quad& q,float sx,float sy,bool normalize_labels) {
    const auto p=sample(image,sx,sy,{0,0,image.width,image.height});
    if(!normalize_labels || !CanNormalizeLabel(q))return p;
    float3 bg=make_float3(0,0,0);
    for(int k=0;k<4;++k) {
        const int x=max(0,min(image.width-1,int(q.xy[2*k])));
        const int y=max(0,min(image.height-1,int(q.xy[2*k+1])));
        const auto c=pixel(image,x,y);
        bg.x+=c.x*.25f;bg.y+=c.y*.25f;bg.z+=c.z*.25f;
    }
    if(fmaxf(fmaxf(bg.x,bg.y),bg.z)-fminf(fminf(bg.x,bg.y),bg.z)>40.f)return p;
    const float mean=(p.x+p.y+p.z)*(1.f/3.f);
    const float value=.114f*bg.x+.587f*bg.y+.299f*bg.z<110.f?255.f-mean:mean;
    return make_float3(value,value,value);
}
// A stacked label's first axis points down the column, the second points
// left. Each output cell reads one upright glyph inside the same quad.
__device__ void stackCoordinates(int count,float& u,float& v) {
    if(!count)return;
    const float x=u*count;
    const int cell=int(x);
    u=(cell+v)/count;
    v=.5f+(.5f-(x-cell))*.82f;
}
__global__ void rectifyBatch(Image image,const Quad* quads,int first,float* out,int ow,bool normalize_labels) {
    const int i=blockIdx.x*blockDim.x+threadIdx.x;if(i>=ow*48)return;
    const auto& q=quads[first+blockIdx.y];out+=static_cast<std::size_t>(blockIdx.y)*ow*48*3;
    const int x=i%ow,y=i/ow,valid=min(ow,q.validWidth);
    float u=(x+.5f)/valid,v=(y+.5f)/48;
    stackCoordinates(StackCells(q),u,v);
    float sx,sy;
    if(q.ribbon.valid) { const auto p=q.ribbon.At(u,v);sx=float(p.x)-.5f;sy=float(p.y)-.5f; }
    else { sx=q.xy[0]*(1-u)*(1-v)+q.xy[2]*u*(1-v)+q.xy[4]*u*v+q.xy[6]*(1-u)*v-.5f;
           sy=q.xy[1]*(1-u)*(1-v)+q.xy[3]*u*(1-v)+q.xy[5]*u*v+q.xy[7]*(1-u)*v-.5f; }
    const auto p=x>=valid?make_float3(127.5f,127.5f,127.5f):sampleLabel(image,q,sx,sy,normalize_labels);
    const float channel[3]{p.x,p.y,p.z};
    for(int c=0;c<3;++c)out[c*ow*48+i]=(channel[c]/255-.5f)*2;
}

// Packed recognizer rows: a slot's columns repeat rectifyBatch's arithmetic
// for its own crop with x relative to the slot offset; all other columns are
// rectifyBatch's normalized grey padding.
__global__ void rectifyPacked(Image image,const Quad* quads,PackLayout layout,float* out,bool normalize_labels) {
    constexpr int ow=pack_width;
    const int i=blockIdx.x*blockDim.x+threadIdx.x;if(i>=ow*48)return;
    const int row=blockIdx.y;out+=static_cast<std::size_t>(row)*ow*48*3;
    const int x=i%ow,y=i/ow;
    auto p=make_float3(127.5f,127.5f,127.5f);
    for(int k=layout.rowFirst[row];k<layout.rowFirst[row+1];++k) {
        const auto s=layout.slot[k];if(x<s.offset || x>=s.offset+s.width)continue;
        const auto& q=quads[s.crop];const int valid=s.width;
        float u=(x-s.offset+.5f)/valid,v=(y+.5f)/48;
        stackCoordinates(StackCells(q),u,v);
        float sx,sy;
        if(q.ribbon.valid) { const auto r=q.ribbon.At(u,v);sx=float(r.x)-.5f;sy=float(r.y)-.5f; }
        else { sx=q.xy[0]*(1-u)*(1-v)+q.xy[2]*u*(1-v)+q.xy[4]*u*v+q.xy[6]*(1-u)*v-.5f;
               sy=q.xy[1]*(1-u)*(1-v)+q.xy[3]*u*(1-v)+q.xy[5]*u*v+q.xy[7]*(1-u)*v-.5f; }
        p=sampleLabel(image,q,sx,sy,normalize_labels);break;
    }
    const float channel[3]{p.x,p.y,p.z};
    for(int c=0;c<3;++c)out[c*ow*48+i]=(channel[c]/255-.5f)*2;
}
// The timesteps of one row. The scan over them runs in sequence, and each read
// from GPU memory would hold it up. The whole block fetches them first.
constexpr int fetch_lanes=128,most_steps=1024;
static_assert(fetch_lanes>=pack_capacity); // One lane per slot of a row.
struct Timesteps { int id[most_steps];float score[most_steps],space[most_steps]; };
// False if any score is not finite. That invalidates the entire row.
__device__ bool fetchSteps(const float* p,int classes,bool compact,const int* ids,const float* scores,
                           std::size_t first,int steps,Timesteps& row) {
    bool finite=true;
    for(int t=threadIdx.x;t<steps;t+=fetch_lanes) {
        const auto at=first+t;
        float score;
        if(compact) {
            // The class head of a native FP16 plan already chose the best class.
            // As in argmaxBatch, a value above 1.0001f marks the row as invalid.
            const auto* value=p+at*class_scores;
            row.id[t]=static_cast<int>(value[0]);
            score=value[1]>=0.f && value[1]<=1.0001f?value[1]:NAN;
            row.space[t]=value[2];
        } else {
            row.id[t]=ids[at];
            score=scores[at];
            row.space[t]=p[at*classes+classes-1];
        }
        row.score[t]=score;
        finite=finite && isfinite(score);
    }
    return __syncthreads_and(finite)!=0;
}
// An internal CTC blank can hide a space. Retain only the strongest
// space posterior between glyphs. It takes a real blank timestep, cannot
// displace an emitted glyph, and never crosses a packed slot boundary.
// The caller opts in only for the pinned dictionary whose final ID is space.
__device__ int compactTokens(const Timesteps& row,int start,int limit,int classes,bool recover_spaces,Token* tokens) {
    int n=0,previous=0,newest=0,split=-1;
    float best=0.f;
    const int space=classes-1;
    for(int t=0;t<limit;++t) {
        const int id=row.id[start+t];
        if(!id) {
            if(recover_spaces && n && newest!=space) {
                const float confidence=row.space[start+t];
                if(confidence>best) {best=confidence;split=t;}
            }
        } else if(id==previous) {
            tokens[n-1].last=t;
        } else {
            if(id!=space && best>=.01f)tokens[n++]={space,split,split,best};
            tokens[n++]={id,t,t,row.score[start+t]};
            newest=id;
            best=0.f;
        }
        previous=id;
    }
    if(!n && limit>0) {
        // Preserve the weakest blank for the host's empty-crop retry rule.
        float weakest=row.score[start];
        for(int t=1;t<limit;++t)weakest=fminf(weakest,row.score[start+t]);
        tokens[0].confidence=weakest;
    }
    return n;
}

// One block per row and one lane per slot.
__global__ void compactPacked(const float* p,int classes,bool compact,bool recover_spaces,
                              const int* ids,const float* scores,int steps,PackLayout layout,Token* tokens,int* counts) {
    __shared__ Timesteps row;
    const int r=blockIdx.x;const auto offset=static_cast<std::size_t>(r)*steps;
    const bool finite=fetchSteps(p,classes,compact,ids,scores,offset,steps,row);
    const int k=layout.rowFirst[r]+threadIdx.x;if(k>=layout.rowFirst[r+1])return;
    const auto s=layout.slot[k];
    int* count=counts+k;int* gap=counts+layout.slots+k;*gap=0;
    if(!finite) { *count=-1;return; }
    const int start=s.offset*steps/pack_width;
    const int limit=min(steps-start,static_cast<int>(ceilf(steps*min(pack_width,s.width)/static_cast<float>(pack_width))));
    *count=compactTokens(row,start,limit,classes,recover_spaces,tokens+offset+start);
    const int next=k+1<layout.rowFirst[r+1]?layout.slot[k+1].offset*steps/pack_width:start+limit;
    int g=0;for(int t=start+limit;t<next;++t)g+=row.id[t]!=0;*gap=g;
}

'''

COLOR_SAMPLER=r'''
struct ColorRect { int x,y,w,h; };
struct PixelRef {
    unsigned char bgra[4]{};bool valid{};
    __device__ explicit operator bool() const { return valid; }
    __device__ operator const unsigned char*() const { return bgra; }
};
__device__ PixelRef color_pixel(Image image,int x,int y) {
    if(x<0 || y<0 || x>=image.width || y>=image.height)return {};
    const auto p=pixel(image,x,y);
    return {{static_cast<unsigned char>(p.x),static_cast<unsigned char>(p.y),static_cast<unsigned char>(p.z),255},true};
}
__device__ OrientedInk color_frame(const Quad& q) {
    const double w=hypot(double(q.xy[2])-q.xy[0],double(q.xy[3])-q.xy[1]);
    const double h=hypot(double(q.xy[6])-q.xy[0],double(q.xy[7])-q.xy[1]);
    if(w<1 || h<1)return {};
    return {q.xy[0],q.xy[1],(q.xy[2]-double(q.xy[0]))/w,(q.xy[3]-double(q.xy[1]))/w,
        (q.xy[6]-double(q.xy[0]))/h,(q.xy[7]-double(q.xy[1]))/h,w,h,w,1,
        double(q.xy[4])-q.xy[2]-q.xy[6]+q.xy[0],double(q.xy[5])-q.xy[3]-q.xy[7]+q.xy[1]};
}
// Preserve the pinned floor grid and explicit non-fused double operations.
// The screen pixel an oriented sample reads, for checks of its neighbours.
__device__ bool orientedPoint(Image image,const OrientedInk& a,double du,double dv,int& x,int& y) {
    double px=__dadd_rn(__dadd_rn(a.ox,__dmul_rn(du,a.ux)),__dmul_rn(dv,a.vx));
    double py=__dadd_rn(__dadd_rn(a.oy,__dmul_rn(du,a.uy)),__dmul_rn(dv,a.vy));
    if(a.warpX!=0.0 || a.warpY!=0.0){
        const double f=__dmul_rn(__ddiv_rn(du,a.width),__ddiv_rn(dv,a.height));
        px=__dadd_rn(px,__dmul_rn(a.warpX,f));
        py=__dadd_rn(py,__dmul_rn(a.warpY,f));
    }
    if(!(px>=0 && py>=0 && px<image.width && py<image.height))return false;
    x=int(floor(px));y=int(floor(py));
    return true;
}
__device__ PixelRef orientedPixel(Image image,const OrientedInk& a,double du,double dv) {
    int x,y;
    if(!orientedPoint(image,a,du,dv,x,y))return {};
    return color_pixel(image,x,y);
}
'''

WRAPPERS=r'''
} // namespace
void Normalize(Image image,DetectorRegion region,float* out,int ow,int oh,cudaStream_t s,int divisor) {
    const auto roi=region.scaled;const int scale=region.scale;
    // Two thirds is the only fractional scale. The other divisors belong to
    // the proposal model's coarser passes, which address whole source pixels.
    const bool shrunk=region.divisor==3 && scale==2 && divisor==1;
    if(!image.surface || !out || roi.x<0 || roi.y<0 || roi.width<1 || roi.height<1 ||
        (scale!=1 && scale!=2) || (divisor!=1 && divisor!=2 && divisor!=4) || (region.divisor!=1 && !shrunk) ||
        roi.x>(shrunk?region.extent(image.width):(image.width+divisor-1)/divisor*scale)-roi.width ||
        roi.y>(shrunk?region.extent(image.height):(image.height+divisor-1)/divisor*scale)-roi.height ||
        ow<32 || oh<32 || ow>960 || oh>960 || ow%32 || oh%32 || roi.width>ow || roi.height>oh)
        throw std::invalid_argument("Unsupported detector surface/shape.");
    normalize<<<(ow*oh+255)/256,256,0,s>>>(image,region,out,ow,oh,shrunk?region.divisor:divisor);
}
void NormalizeWindows(Image image,const WindowSheet& sheet,float* out,int ow,int oh,cudaStream_t s) {
    bool valid=image.surface && out && sheet.count>=1 && sheet.count<=window_slot_capacity &&
        ow>=32 && oh>=32 && ow<=960 && oh<=960 && !(ow%32) && !(oh%32);
    for(int k=0;valid && k<sheet.count;++k) {
        const auto& a=sheet.slot[k];
        valid=(a.divisor==1 || a.divisor==2 || a.divisor==4) && a.columns>=1 && a.rows>=1 && a.x>=0 && a.y>=0 &&
            a.x<=ow-a.columns && a.y<=oh-a.rows && a.source_x>=0 && a.source_y>=0 &&
            a.source_x<=image.width-a.divisor*(a.columns-1)-1 && a.source_y<=image.height-a.divisor*(a.rows-1)-1;
        for(int j=0;valid && j<k;++j) {
            const auto& b=sheet.slot[j];
            valid=a.x>=b.x+b.columns || b.x>=a.x+a.columns || a.y>=b.y+b.rows || b.y>=a.y+a.rows;
        }
    }
    if(!valid)throw std::invalid_argument("Unsupported detector window sheet.");
    normalizeWindows<<<(ow*oh+255)/256,256,0,s>>>(image,sheet,out,ow,oh);
}
__global__ void clockLoad(float* data,int count) {
    const int i=blockIdx.x*blockDim.x+threadIdx.x;
    if(i<count)data[i]=fmaf(data[i],.999f,.001f);
}
__global__ void probabilityGate(const float* map,int w,int h,int sw,int sh,DetectorRegion region,float threshold,int* count,Region* regions,int capacity) {
    __shared__ int values[256];
    const int columns=(w+31)/32,cell=blockIdx.x,x0=(cell%columns)*32,y0=(cell/columns)*32;
    int found=0;
    for(int k=threadIdx.x;k<1024;k+=256){const int x=x0+k%32,y=y0+k/32;
        if(x<w && y<h && x*sw/w<region.scaled.width && y*sh/h<region.scaled.height)found|=map[y*w+x]>=threshold;
    }
    values[threadIdx.x]=found;__syncthreads();
    for(int step=128;step;step/=2){if(threadIdx.x<step)values[threadIdx.x]|=values[threadIdx.x+step];__syncthreads();}
    if(!threadIdx.x && values[0]){
        const int left=(region.scaled.x+x0*sw/w)/region.scale,top=(region.scaled.y+y0*sh/h)/region.scale;
        const int right=(region.scaled.x+min(region.scaled.width,min(w,x0+32)*sw/w)+region.scale-1)/region.scale;
        const int bottom=(region.scaled.y+min(region.scaled.height,min(h,y0+32)*sh/h)+region.scale-1)/region.scale;
        if(right>left && bottom>top){const int index=atomicAdd(count,1);if(index<capacity)regions[index]={left,top,right-left,bottom-top};}
    }
}
void AtlasSlot(Image image,Region source,Region slot,float* out,int w,int h,cudaStream_t stream,int scale){
    if(scale!=1 && scale!=2)throw std::invalid_argument("Unsupported atlas slot scale.");
    atlasSlot<<<(slot.width*slot.height+255)/256,256,0,stream>>>(image,source,slot,out,w,h,scale);
}
void AtlasSlots(Image image,const AtlasSlotRequest* slots,int count,int blocks,float* out,int w,int h,cudaStream_t stream){
    if(count<0 || count>slot_border_capacity || blocks<0 || (count && (!slots || !out || blocks<count || w<1 || h<1)))
        throw std::invalid_argument("Unsupported batched atlas slot request.");
    if(count)atlasSlots<<<blocks,256,0,stream>>>(image,slots,count,out,w,h);
}
__global__ void proposalUnion(const Region* regions,int count,int columns,int rows,int dilation,int* cells){
    const int i=blockIdx.x*blockDim.x+threadIdx.x;if(i>=count)return;
    const auto b=regions[i];
    for(int y=max(0,b.y/32-dilation);y<min(rows,(b.y+b.height+31)/32+dilation);++y)
        for(int x=max(0,b.x/32-dilation);x<min(columns,(b.x+b.width+31)/32+dilation);++x)atomicExch(cells+y*columns+x,1);
}
void ProposalUnion(const Region* regions,int count,int columns,int rows,int dilation,int* cells,cudaStream_t stream){
    if(count)proposalUnion<<<(count+255)/256,256,0,stream>>>(regions,count,columns,rows,dilation,cells);
}
void ProbabilityGate(const float* map,int w,int h,int sw,int sh,DetectorRegion region,float threshold,int* count,Region* regions,int capacity,cudaStream_t stream){
    probabilityGate<<<((w+31)/32)*((h+31)/32),256,0,stream>>>(map,w,h,sw,sh,region,threshold,count,regions,capacity);
}
__global__ void textGate(Image image,int contrast,int density,int* count,int* cells,int capacity) {
    __shared__ int values[256];
    const int columns=(image.width+31)/32,cell=blockIdx.x;
    const int x0=(cell%columns)*32,y0=(cell/columns)*32;
    int edges=0;
    for(int k=threadIdx.x;k<1024;k+=256){
        const int x=x0+k%32,y=y0+k/32;
        if(x>=image.width || y>=image.height)continue;
        const auto a=pixel(image,x,y),b=pixel(image,min(x+1,image.width-1),y),c=pixel(image,x,min(y+1,image.height-1));
        const float dx=fmaxf(fabsf(a.x-b.x),fmaxf(fabsf(a.y-b.y),fabsf(a.z-b.z)));
        const float dy=fmaxf(fabsf(a.x-c.x),fmaxf(fabsf(a.y-c.y),fabsf(a.z-c.z)));
        edges+=fmaxf(dx,dy)>=contrast;
    }
    values[threadIdx.x]=edges;__syncthreads();
    for(int step=128;step;step/=2){if(threadIdx.x<step)values[threadIdx.x]+=values[threadIdx.x+step];__syncthreads();}
    if(!threadIdx.x && values[0]>=density){const int index=atomicAdd(count,1);if(index<capacity)cells[index]=cell;}
}
void TextGate(Image image,int contrast,int density,int* count,int* cells,int capacity,cudaStream_t stream){
    cudaMemsetAsync(count,0,sizeof(int),stream);
    textGate<<<((image.width+31)/32)*((image.height+31)/32),256,0,stream>>>(image,contrast,density,count,cells,capacity);
}
void ClockLoad(float* data,int count,int mode,cudaStream_t stream) {
    clockLoad<<<mode==2?1:(count+255)/256,mode==2?32:256,0,stream>>>(data,mode==2?32:count);
}
__global__ void slotBorder(const float* map,int w,int h,int sw,int sh,Region slot,int edges,int* touched){
    const int i=blockIdx.x*blockDim.x+threadIdx.x;if(i>=w*h)return;
    const int x=i%w,y=i/w,l=slot.x*w/sw,t=slot.y*h/sh,r=(slot.x+slot.width)*w/sw,b=(slot.y+slot.height)*h/sh;
    if(x<l || x>=r || y<t || y>=b)return;
    if(map[i]>.2F && (((edges&1)&&x<l+4)||((edges&2)&&y<t+4)||((edges&4)&&x>=r-4)||((edges&8)&&y>=b-4)))atomicExch(touched,1);
}
void SlotBorder(const float* map,int w,int h,int sw,int sh,Region slot,int edges,int* touched,cudaStream_t stream){
    cudaMemsetAsync(touched,0,sizeof(int),stream);slotBorder<<<(w*h+255)/256,256,0,stream>>>(map,w,h,sw,sh,slot,edges,touched);
}
__global__ void slotBorders(const float* map,int w,int h,int sw,int sh,const SlotBorderRequest* slots,int* touched){
    const auto req=slots[blockIdx.x];
    const int l=req.slot.x*w/sw,t=req.slot.y*h/sh,r=(req.slot.x+req.slot.width)*w/sw,b=(req.slot.y+req.slot.height)*h/sh;
    const int x0=max(0,l),x1=min(w,r),y0=max(0,t),y1=min(h,b);
    int hit=0;
    if(x0<x1 && y0<y1 && req.edges){
        if(req.edges&1){
            const int rx=min(x1,l+4),span=rx-x0;
            if(span>0){const int total=span*(y1-y0);for(int k=threadIdx.x;k<total;k+=256)hit|=map[(y0+k/span)*w+(x0+k%span)]>.2F;}
        }
        if(!hit && (req.edges&2)){
            const int by=min(y1,t+4),span=x1-x0;
            if(by>y0){const int total=span*(by-y0);for(int k=threadIdx.x;k<total;k+=256)hit|=map[(y0+k/span)*w+(x0+k%span)]>.2F;}
        }
        if(!hit && (req.edges&4)){
            const int lx=max(x0,r-4),span=x1-lx;
            if(span>0){const int total=span*(y1-y0);for(int k=threadIdx.x;k<total;k+=256)hit|=map[(y0+k/span)*w+(lx+k%span)]>.2F;}
        }
        if(!hit && (req.edges&8)){
            const int ty=max(y0,b-4),span=x1-x0;
            if(y1>ty){const int total=span*(y1-ty);for(int k=threadIdx.x;k<total;k+=256)hit|=map[(ty+k/span)*w+(x0+k%span)]>.2F;}
        }
    }
    const unsigned mask=__ballot_sync(0xffffffffu,hit!=0);
    __shared__ int s_any[8];
    if((threadIdx.x&31)==0)s_any[threadIdx.x>>5]=(mask!=0);
    __syncthreads();
    if(threadIdx.x==0){
        int any=0;for(int k=0;k<8;++k)any|=s_any[k];
        touched[blockIdx.x]=any;
    }
}
void SlotBorders(const float* map,int w,int h,int sw,int sh,const SlotBorderRequest* slots,int count,int* touched,cudaStream_t stream){
    if(count<0 || count>slot_border_capacity || (count && (!map || !slots || !touched || w<1 || h<1 || sw<1 || sh<1)))
        throw std::invalid_argument("Unsupported batched slot-border request.");
    if(count)slotBorders<<<count,256,0,stream>>>(map,w,h,sw,sh,slots,touched);
}
__global__ void proposalInit(const float* map,int w,int h,int sw,int sh,DetectorRegion region,float threshold,int* labels,Region* bounds){
    const int i=blockIdx.x*blockDim.x+threadIdx.x;if(i>=w*h)return;
    const bool active=isfinite(map[i]) && map[i]>=threshold && (i%w)*sw/w<region.scaled.width && (i/w)*sh/h<region.scaled.height;
    labels[i]=active?i:-1;
    if(active)bounds[i]={w,h,-1,-1};
}
__global__ void proposalConnectLocal(const float* map,int w,int h,int sw,int sh,DetectorRegion region,float threshold,int* labels,Region* bounds){
    const int lx=threadIdx.x,ly=threadIdx.y,lid=ly*32+lx;
    const int bx=blockIdx.x*32,by=blockIdx.y*8;
    const int x=bx+lx,y=by+ly;
    const bool in=x<w && y<h;
    const float mv=in?map[y*w+x]:0.0f;
    const bool active=in && isfinite(mv) && mv>=threshold && x*sw/w<region.scaled.width && y*sh/h<region.scaled.height;
    const unsigned mask=__ballot_sync(0xffffffffu,active);
    const unsigned zeros=(~mask) & ((1u<<lx)-1u);
    const int run_start=zeros?(32-__clz(zeros)):0;
    __shared__ int p[256];
    __shared__ unsigned occupancy[8];
    if(lx==0)occupancy[ly]=mask;
    p[lid]=active?(ly*32+run_start):-1;
    __syncthreads();
    if(active && ly>0){
        const int up=(ly-1)*32+lx;
        const unsigned above=occupancy[ly-1];
        const unsigned bit=1u<<lx;
        const bool up_left=above & (bit>>1);
        const bool up_here=above & bit;
        if(lx==run_start && up_left)s_join(p,lid,up-1);
        if(up_here && (lx==run_start || !up_left))s_join(p,lid,up);
        if((above & (bit<<1)) && !up_here)s_join(p,lid,up+1);
    }
    __syncthreads();
    if(in){
        if(active){
            const int lr=s_root(p,lid);
            const int g=(by+(lr>>5))*w+(bx+(lr&31));
            labels[y*w+x]=g;
            if(lr==lid)bounds[g]={w,h,-1,-1};
        }else{
            labels[y*w+x]=-1;
        }
    }
}
__global__ void proposalBounds(int* labels,Region* bounds,int w,int h){
    const int i=blockIdx.x*blockDim.x+threadIdx.x;
    const bool active=i<w*h && atomicOr(labels+i,0)>=0;
    const int r=active?root(labels,i):-1;
    const int px=active?(i%w):w,py=active?(i/w):h;
    int minx=px,miny=py,maxx=active?px:-1,maxy=active?py:-1;
    const int lane=threadIdx.x&31;
    const int prev_r=__shfl_up_sync(0xffffffffu,r,1);
    const unsigned heads=__ballot_sync(0xffffffffu,lane==0 || r!=prev_r);
    const unsigned low_mask=lane==31?0xffffffffu:((1u<<(lane+1))-1u);
    const int seg_start=31-__clz(heads & low_mask);
    const unsigned heads_gt=heads & ~low_mask;
    const int seg_end=heads_gt?(__ffs(heads_gt)-1):32;
    const int k=lane-seg_start;
    for(int d=1;d<32;d<<=1){
        const int nminx=__shfl_down_sync(0xffffffffu,minx,d);
        const int nminy=__shfl_down_sync(0xffffffffu,miny,d);
        const int nmaxx=__shfl_down_sync(0xffffffffu,maxx,d);
        const int nmaxy=__shfl_down_sync(0xffffffffu,maxy,d);
        if((k & ((d<<1)-1))==0 && lane+d<seg_end){
            minx=min(minx,nminx);miny=min(miny,nminy);maxx=max(maxx,nmaxx);maxy=max(maxy,nmaxy);
        }
    }
    if(active && k==0){atomicMin(&bounds[r].x,minx);atomicMin(&bounds[r].y,miny);atomicMax(&bounds[r].width,maxx);atomicMax(&bounds[r].height,maxy);}
}
__global__ void proposalTall(int* labels,Region* bounds,int w,int h,int sw,int sh,DetectorRegion region,int height,int* count,Region* regions,int capacity){
    const int i=blockIdx.x*blockDim.x+threadIdx.x;if(i>=w*h || labels[i]!=i)return;const auto b=bounds[i];
    if((b.height-b.y+1)*sh/h<=height)return;
    const int l=region.scaled.x+b.x*sw/w,t=region.scaled.y+b.y*sh/h,r=region.scaled.x+(b.width+1)*sw/w,bb=region.scaled.y+(b.height+1)*sh/h;
    const int n=atomicAdd(count,1);if(n<capacity)regions[n]={l,t,r-l,bb-t};
}
// Scale routing evidence: every level-0 proposer component writes its source
// height into each 32-px source cell its bounds cover (atomic minimum). A
// fragment cut by an internal top/bottom tile edge is skipped: the 48-px tile
// overlap shows any shorter component whole in the neighbouring tile, so only
// components taller than that overlap can be absent from the evidence.
__global__ void proposalHeights(const int* labels,const Region* bounds,int w,int h,int sw,int sh,DetectorRegion region,int image_height,int columns,int rows,int floor,int* heights){
    const int i=blockIdx.x*blockDim.x+threadIdx.x;if(i>=w*h || labels[i]!=i)return;const auto b=bounds[i];
    if((region.scaled.y>0 && b.y==0) || (region.scaled.y+region.scaled.height<image_height && (b.height+1)*sh/h>=region.scaled.height))return;
    const int height=(b.height-b.y+1)*sh/h;if(height<floor)return;
    const int l=region.scaled.x+b.x*sw/w,t=region.scaled.y+b.y*sh/h,r=region.scaled.x+(b.width+1)*sw/w,bb=region.scaled.y+(b.height+1)*sh/h;
    for(int y=max(0,t/32);y<=min(rows-1,(bb-1)/32);++y)for(int x=max(0,l/32);x<=min(columns-1,(r-1)/32);++x)atomicMin(heights+y*columns+x,height);
}
void ProposalHeights(const int* labels,const Region* bounds,int w,int h,int sw,int sh,DetectorRegion region,int image_height,int columns,int rows,int floor,int* heights,cudaStream_t stream){
    if(w<1 || h<1 || columns<1 || rows<1 || image_height<1 || floor<0 || !labels || !bounds || !heights)throw std::invalid_argument("Unsupported proposer height request.");
    proposalHeights<<<(w*h+255)/256,256,0,stream>>>(labels,bounds,w,h,sw,sh,region,image_height,columns,rows,floor,heights);
}
void TallComponents(const float* map,int w,int h,int sw,int sh,DetectorRegion region,float threshold,int height,int* labels,Region* bounds,int* count,Region* regions,int capacity,cudaStream_t stream){
    const int blocks=(w*h+255)/256;
    const dim3 tiles((w+31)/32,(h+7)/8);
    static const bool isolated=on_isolated_test_desktop() || owner_latency_run();
    const char* legacy_post=std::getenv("OKUREAD_TEST_LEGACY_DETECTOR_POST");
    if(isolated && legacy_post && legacy_post[0] && legacy_post[0]!='0'){
        proposalInit<<<blocks,256,0,stream>>>(map,w,h,sw,sh,region,threshold,labels,bounds);
        connectLocal<<<tiles,dim3(32,8),0,stream>>>(labels,w,h);
    }else{
        proposalConnectLocal<<<tiles,dim3(32,8),0,stream>>>(map,w,h,sw,sh,region,threshold,labels,bounds);
    }
    connectBorder<<<tiles,64,0,stream>>>(labels,w,h);
    proposalBounds<<<blocks,256,0,stream>>>(labels,bounds,w,h);
    proposalTall<<<blocks,256,0,stream>>>(labels,bounds,w,h,sw,sh,region,height,count,regions,capacity);
}
void CropBorder(const float* map,int w,int h,int edges,int* touched,cudaStream_t stream) {
    cudaMemsetAsync(touched,0,sizeof(int),stream);cropBorder<<<(w*h+255)/256,256,0,stream>>>(map,w,h,edges,touched);
}
void Detect(const float* map,int w,int h,int sw,int sh,int* labels,Component* comps,Quad* quads,DetectionStatus* status,cudaStream_t s,int* ribbon_offsets,cudaEvent_t* checkpoints) {
    const int blocks=(w*h+255)/256;
    constexpr int root_cap=3599;
    int* root_list=ribbon_offsets;
    int* root_count=ribbon_offsets?(ribbon_offsets+root_cap):nullptr;
    unsigned stage=0;const auto stamp=[&]{if(checkpoints)cudaEventRecord(checkpoints[stage++],s);};
    auto* count=&status->eligible;
    static const bool isolated=on_isolated_test_desktop() || owner_latency_run();
    const char* legacy_post=std::getenv("OKUREAD_TEST_LEGACY_DETECTOR_POST");
    const bool use_fast_post=!isolated || !legacy_post || !legacy_post[0] || legacy_post[0]=='0';
    cudaMemsetAsync(status,0,sizeof(DetectionStatus),s);
    const dim3 tiles((w+31)/32,(h+7)/8);
    if(use_fast_post && root_list){
        statusAndConnectLocal<<<tiles,dim3(32,8),0,s>>>(map,labels,comps,w,h,status,root_count);stamp();stamp();
    }else{
        probabilityStatus<<<blocks,256,0,s>>>(map,w*h,status,root_count);stamp();
        init<<<blocks,256,0,s>>>(map,labels,comps,w*h);stamp();
        connectLocal<<<tiles,dim3(32,8),0,s>>>(labels,w,h);
    }
    connectBorder<<<tiles,64,0,s>>>(labels,w,h);stamp();
    momentsFast<<<blocks,256,0,s>>>(labels,comps,w,h,root_list,root_cap);stamp();
    if(root_list)axesFromRoots<<<15,256,0,s>>>(comps,w*h,root_list,root_cap,labels);
    else axes<<<blocks,256,0,s>>>(comps,w*h);stamp();
    extentsFast<<<blocks,256,0,s>>>(labels,comps,w,h);stamp();
    const char* parallel=std::getenv("OKUREAD_TEST_PARALLEL_BOXES");
    const char* tree=std::getenv("OKUREAD_TEST_TREE_BOXES");
    const bool use_parallel=!isolated || !parallel || parallel[0]!='0';
    const bool use_tree=!isolated || !tree || tree[0]!='0';
    if(use_parallel && root_list)boxesFromRoots<<<128,256,0,s>>>(map,labels,comps,w,h,sw,sh,true,use_tree,root_list,root_cap);
    else if(!isolated || !parallel || parallel[0]!='0')boxesParallel<<<blocks,256,0,s>>>(map,labels,comps,w,h,sw,sh,ribbon_offsets!=nullptr,!isolated || !tree || tree[0]!='0');
    else boxes<<<blocks,256,0,s>>>(map,labels,comps,w,h,sw,sh,ribbon_offsets!=nullptr);
    check(cudaPeekAtLastError(),"detector_box_launch");stamp();
    if(root_list){
        emitFromRoots<<<1,256,0,s>>>(comps,w,h,sw,sh,root_list,root_cap,quads,count);
    }else{
        auto* offsets=labels;
        countBoxes<<<blocks,256,0,s>>>(comps,w*h,offsets);boxOffsets<<<1,1,0,s>>>(offsets,blocks,count);
        emitBoxes<<<blocks,256,0,s>>>(comps,w,h,sw,sh,offsets,quads);
    }check(cudaPeekAtLastError(),"detector_emit_launch");stamp();
    if(ribbon_offsets){
        const char* parallel_ribbons=std::getenv("OKUREAD_TEST_PARALLEL_RIBBONS");
        if(!isolated || !parallel_ribbons || parallel_ribbons[0]!='0')fitRibbonsParallel<<<128,256,0,s>>>(map,labels,comps,w,h,sw,sh,quads,count);
        else fitRibbons<<<128,256,0,s>>>(map,labels,comps,w,h,sw,sh,quads,count);
        check(cudaPeekAtLastError(),"detector_ribbon_launch");
    }stamp();
}
void RectifyBatch(Image image,const Quad* quads,int first,int samples,float* out,int ow,cudaStream_t s,bool normalize_labels) {
    if(!image.surface || !quads || !out || samples<1 || samples>32 || first<0 || (ow!=256 && ow!=512 && ow!=1024 && ow!=compact_retries::input_width))
        throw std::invalid_argument("Unsupported recognizer surface/shape.");
    rectifyBatch<<<dim3((ow*48+255)/256,samples),256,0,s>>>(image,quads,first,out,ow,normalize_labels);
}
void DecodeBatch(const float* p,int samples,int steps,int classes,const Quad* quads,int first,int width,
    int* ids,float* scores,Token* tokens,int* counts,cudaStream_t s,bool recover_spaces,bool compact) {
    if(!p || !quads || !ids || !scores || !tokens || !counts || samples<1 || samples>32 || steps<1 || steps>1024 ||
        classes<1 || classes>32768 || first<0 || (width!=256 && width!=512 && width!=1024 && width!=compact_retries::readout_width))
        throw std::invalid_argument("Unsupported CTC tensor/shape.");
    if(!compact)argmaxBatch<<<dim3(steps,samples),256,0,s>>>(p,steps,classes,ids,scores);
    compactBatch<<<samples,fetch_lanes,0,s>>>(p,classes,compact,recover_spaces,ids,scores,steps,quads,first,width,tokens,counts);
}
void RectifyPacked(Image image,const Quad* quads,const PackLayout& layout,float* out,cudaStream_t s,bool normalize_labels) {
    if(!image.surface || !quads || !out || layout.rows<1 || layout.rows>recognition_batch || layout.slots<1 || layout.slots>pack_capacity ||
       layout.rowFirst[0]!=0 || layout.rowFirst[layout.rows]!=layout.slots)
        throw std::invalid_argument("Unsupported packed recognizer layout.");
    for(int r=0;r<layout.rows;++r) {
        if(layout.rowFirst[r+1]<=layout.rowFirst[r])throw std::invalid_argument("Packed recognizer row is empty.");
        int end=0;
        for(int k=layout.rowFirst[r];k<layout.rowFirst[r+1];++k) {
            const auto& slot=layout.slot[k];
            if(slot.row!=r || slot.crop<0 || slot.width<1 || slot.offset<end || slot.offset%8 || slot.offset+slot.width>pack_width)
                throw std::invalid_argument("Packed recognizer slot is invalid.");
            end=slot.offset+(slot.width+7)/8*8;
        }
    }
    rectifyPacked<<<dim3((pack_width*48+255)/256,layout.rows),256,0,s>>>(image,quads,layout,out,normalize_labels);
}
void DecodePacked(const float* p,int steps,int classes,const PackLayout& layout,
    int* ids,float* scores,Token* tokens,int* counts,cudaStream_t s,bool recover_spaces,bool compact) {
    if(!p || !ids || !scores || !tokens || !counts || layout.rows<1 || layout.rows>recognition_batch || layout.slots<1 ||
       layout.slots>pack_capacity || steps<1 || steps>1024 || pack_width%steps || classes<1 || classes>32768)
        throw std::invalid_argument("Unsupported packed CTC tensor/shape.");
    if(!compact)argmaxBatch<<<dim3(steps,layout.rows),256,0,s>>>(p,steps,classes,ids,scores);
    compactPacked<<<layout.rows,fetch_lanes,0,s>>>(p,classes,compact,recover_spaces,ids,scores,steps,layout,tokens,counts);
}
void LineColors(Image image,const Quad* words,int count,Colors* out,cudaStream_t stream) {
    if(count<0 || count>32768 || !image.surface || !words || !out)throw std::invalid_argument("Unsupported color metadata request.");
    if(count)colors<<<count,256,0,stream>>>(image,words,out);
}
void PaperRings(Image image,const Quad* boxes,int count,Colors* io,cudaStream_t stream) {
    if(count<0 || count>32768 || !image.surface || !boxes || !io)throw std::invalid_argument("Unsupported paper metadata request.");
    if(count)paperRing<<<count,256,0,stream>>>(image,boxes,io);
}
void InkMasks(Image image,const InkMaskRequest* requests,int count,const Colors* colors,unsigned char* state,unsigned char* output,cudaStream_t stream,const unsigned* pool) {
    if(count<0 || count>32768 || !image.surface || !requests || !colors || !state || !output)throw std::invalid_argument("Unsupported ink mask request.");
    if(pool && count){
        const int strips=std::clamp(512/count,1,16);
        projectInkMasks<<<dim3(count,strips),256,0,stream>>>(requests,pool,state);
        check(cudaPeekAtLastError(),"project_word_mask_launch");
    }
    if(count)inkMask<<<count,256,0,stream>>>(image,requests,colors,state,output,pool);
    check(cudaPeekAtLastError(),"ink_mask_launch");
}
void InkFills(Image image,const InkMaskRequest* requests,int count,int bands,const Colors* colors,const unsigned char* output,int* offsets,unsigned char* packed,int capacity,cudaStream_t stream) {
    if(count<0 || count>4096 || bands<1 || bands>ink_mask_max_side/4 || capacity<0 || !image.surface || !requests || !colors || !output || !offsets || !packed)
        throw std::invalid_argument("Unsupported ink fill request.");
    if(!count)return;
    inkFillPlan<<<1,1024,0,stream>>>(requests,count,output,offsets,capacity);
    check(cudaPeekAtLastError(),"ink_fill_plan_launch");
    inkFill<<<dim3(count,bands),256,0,stream>>>(image,requests,colors,output,offsets,packed);
    check(cudaPeekAtLastError(),"ink_fill_launch");
}
void InkFits(Image image,const Quad* search,const Quad* detected,int count,const Colors* cs,OrientedFit* out,cudaStream_t stream,unsigned* pool) {
    if(count<0 || count>32768 || !image.surface || !search || !detected || !cs || !out)throw std::invalid_argument("Unsupported ink metadata request.");
    if(!count)return;
    constexpr size_t smem_bytes=32768+4096*sizeof(int);
    static std::atomic<unsigned> configured_devices{0};
    int dev=0;check(cudaGetDevice(&dev),"ink_fit_device");
    const unsigned bit=(dev>=0 && dev<32)?(1u<<dev):0u;
    if(!bit || !(configured_devices.load(std::memory_order_relaxed)&bit)){
        check(cudaFuncSetAttribute(orientedInk,cudaFuncAttributeMaxDynamicSharedMemorySize,static_cast<int>(smem_bytes)),
              "ink_fit_shared_memory");
        check(cudaFuncSetAttribute(finishInkFits,cudaFuncAttributeMaxDynamicSharedMemorySize,static_cast<int>(smem_bytes)),
              "shared_word_mask_shared_memory");
        if(bit)configured_devices.fetch_or(bit,std::memory_order_relaxed);
    }
    orientedInk<<<count,256,smem_bytes,stream>>>(image,search,detected,cs,out,pool);
    check(cudaPeekAtLastError(),"ink_fit_launch");
}
void OutlineFills(Image image,const Quad* frames,const Colors* colors,int count,int* io,cudaStream_t stream) {
    if(count<0 || count>32768 || !image.surface || !frames || !colors || !io)throw std::invalid_argument("Unsupported outline fill request.");
    if(count)outlineFills<<<count,256,0,stream>>>(image,frames,colors,io);
    check(cudaPeekAtLastError(),"outline_fill_launch");
}
void FinishInkFits(Image image,const Quad* boxes,int count,Colors* colors,OrientedFit* fits,unsigned* pool,cudaStream_t stream) {
    if(count)finishInkFits<<<count,256,32768+4096*sizeof(int),stream>>>(image,boxes,colors,fits,pool);
    check(cudaPeekAtLastError(),"shared_word_mask_launch");
}
} // namespace okuread::prototype::gpu
'''


# OkuRead's own kernel (decision 0026), not derived from OkuFlow.
PAPER_RING = r'''// Decision 0026. The two pixel rings just outside a word's drawn box are where a
// fill in the paper colour would meet the screen. Report how far they are from
// the measured paper colour: the 85th percentile of the largest channel
// difference, so a descender of the row above or the edge of a neighbouring word
// does not decide. One number per word; pixels never leave resident storage.
__global__ void paperRing(Image image,const Quad* boxes,Colors* io)
{
    const int t=threadIdx.x,index=blockIdx.x;
    __shared__ unsigned hist[256];
    __shared__ int paper[3],measured;
    if(!t){for(int c=0;c<3;++c)paper[c]=io[index].background[c];measured=io[index].valid;}
    hist[t]=0;
    __syncthreads();
    const int x0=int(boxes[index].xy[0]),y0=int(boxes[index].xy[1]),x1=int(boxes[index].xy[2]),y1=int(boxes[index].xy[3]);
    const int w=x1-x0,h=y1-y0;
    if(measured!=1 || w<1 || h<1 || w>8192 || h>8192){if(!t)io[index].valid=255;return;}
    // Two rows above and two below, each two pixels wider than the box on both
    // sides; two columns left and two right.
    const int rowLength=w+4,rows=4*rowLength,total=rows+4*h;
    for(int i=t;i<total;i+=256){
        int x,y;
        if(i<rows){const int r=i/rowLength;x=x0-2+i%rowLength;y=r==0?y0-2:r==1?y0-1:r==2?y1:y1+1;}
        else{const int k=i-rows,column=k/h;y=y0+k%h;x=column==0?x0-2:column==1?x0-1:column==2?x1:x1+1;}
        const auto px=color_pixel(image,x,y);
        if(!px)continue;
        int distance=0;
        for(int c=0;c<3;++c)distance=max(distance,abs(int(px[2-c])-paper[c]));
        atomicAdd(&hist[min(distance,254)],1u);
    }
    __syncthreads();
    if(!t){
        unsigned samples=0;for(int i=0;i<255;++i)samples+=hist[i];
        int spread=255;
        if(samples>=8){
            const unsigned wanted=(samples*85u+99u)/100u;unsigned seen=0;
            for(int i=0;i<255;++i){seen+=hist[i];if(seen>=wanted){spread=i;break;}}
        }
        io[index].valid=spread;
    }
}'''

# OkuRead's own kernel (round 8, decision 0026 amended), not derived from OkuFlow.
WORD_MEASUREMENT = r'''
template<class Sample>
__device__ void measureWordMask(int left,int top,int spanW,int spanH,int columns,int step,int flags,
                                bool display,const Colors& c,Sample sample,unsigned char* cell,int stride,
                                int* rows,OrientedFit& fit)
{
    const int t=threadIdx.x,right=left+spanW-1,bottom=top+spanH-1,count=bottom+1;
    const int ncells=spanW*spanH;
    if(display) {
        const auto anchor=[&](int x,int y){return (cell[y*stride+x]&2u)!=0;};
        grow_display_core(spanW,spanH,c,sample,anchor,reinterpret_cast<unsigned*>(rows),cell,stride,fit);
    }
    __syncthreads();
    const auto strokeOn=[&](int x,int y){
        return x>=left && x<=right && y>=top && y<=bottom && (cell[(y-top)*stride+x-left]&1u);
    };
    int localArea = 0, localEdges = 0;
    for (int k = t; k < ncells; k += 256) {
        const int gu = left + k % spanW, gv = top + k / spanW;
        if (!strokeOn(gu, gv)) continue;
        ++localArea;
        localEdges += (!strokeOn(gu - 1, gv)) + (!strokeOn(gu + 1, gv)) +
                      (!strokeOn(gu, gv - 1)) + (!strokeOn(gu, gv + 1));
    }
    const int sLane = t & 31, sWarp = t >> 5;
    for (int d = 16; d; d >>= 1) {
        localArea += __shfl_down_sync(0xffffffffu, localArea, d);
        localEdges += __shfl_down_sync(0xffffffffu, localEdges, d);
    }
    if (!sLane) { rows[sWarp] = localArea; rows[8 + sWarp] = localEdges; }
    __syncthreads();
    if (!t) {
        int area = 0, edges = 0;
        for (int w = 0; w < 8; ++w) { area += rows[w]; edges += rows[8 + w]; }
        fit.inkArea = area;
        fit.inkEdges = edges;
        fit.sampleStep = step;
    }

    // The row histogram is dead after edge refinement. Reuse its 4096
    // entries to reduce each retained ink column to two row indices.
    __syncthreads();
    const int expected = SearchLetterCount(flags);
    const unsigned raisedMark = SearchRaisedMark(flags);
    const bool finalBang = SearchFinalBang(flags);
    const bool outlinedCore = c.has_outline && fit.coreRgb;
    const int minimumHeightPx = HasSearchFlag(flags,tracked_letter_fit) ? 10 : (outlinedCore ? 16 : 25);
    if (expected < 2 || expected > LetterBands::capacity || columns > 2048 ||
        fit.v1-fit.v0 < minimumHeightPx || fit.u1-fit.u0 < 18 || fit.v1-fit.v0 > 240) return;
    // A weak antialiased bridge can join adjacent outlined capitals. Try
    // their strong seed columns only when the grown silhouette was ambiguous.
    const int attempts = outlinedCore ? 3 : 1;
    for (int attempt=0; attempt<attempts; ++attempt) {
        for (int x=left+t; x<=right; x+=256) {
            int lo=count, hi=-1, seeds=0;
            for (int y=top; y<=bottom; ++y) {
                const auto value=cell[(y-top)*stride+(x-left)];
                if (fit.coreRgb ? (value & 1u) : (value & 2u)) {
                    lo=min(lo,y); hi=max(hi,y);
                    seeds+=(value & 2u)!=0;
                }
            }
            if (attempt && seeds <= (attempt==1 ? 0 : (bottom-top+1)/14)) hi=-1;
            rows[2*x]=lo; rows[2*x+1]=hi;
        }
        __syncthreads();
        if (!t) {
            const auto readBands = [&]() -> LetterBands {
                LetterBands bands{};
                const auto unit=[](double p) { return static_cast<unsigned char>(fmin(255.,fmax(0.,floor(p*255.+.5)))); };
                for (int x=left; x<=right;) {
                    if(rows[2*x+1]<0) { ++x; continue; }
                    const int start=x;
                    int low=count, high=-1;
                    do {
                        low=min(low,rows[2*x]); high=max(high,rows[2*x+1]); ++x;
                    } while(x<=right && rows[2*x+1]>=0);
                    int end=x;
                    // Hand lettering can have a flourish below and to the right of a
                    // final bang. Its dot lies below its stem and on the body baseline.
                    // Remove only peripheral columns entirely below that baseline band.
                    if (finalBang && bands.count+1==expected && bands.count>=3) {
                        int baseLo=255, baseHi=0;
                        for(unsigned k=0;k<bands.count;++k) {
                            baseLo=min(baseLo,int(bands.values[k].bottom));
                            baseHi=max(baseHi,int(bands.values[k].bottom));
                        }
                        const double base=fit.v0+(baseLo+baseHi)/510.*(fit.v1-fit.v0);
                        if(baseHi-baseLo<=35 && (high+1)*step>base+.10*(fit.v1-fit.v0)) {
                            const double fringe=base-.06*(fit.v1-fit.v0);
                            while(end>start && rows[2*(end-1)]*step>=fringe) --end;
                            if(end==start || end-start>(right-left+1)/3) return {};
                            high=-1;
                            for(int col=start;col<end;++col) high=max(high,rows[2*col+1]);
                            if(fabs((high+1)*step-base)>.10*(fit.v1-fit.v0)) return {};
                        }
                    }
                    const double minimumHeight = bands.count+1==raisedMark ? .12 : .34;
                    if (bands.count>=expected || (high-low+1)*step < minimumHeight*(fit.v1-fit.v0)) return {};
                    LetterBand band{unit((start*step-fit.u0)/(fit.u1-fit.u0)),unit((end*step-fit.u0)/(fit.u1-fit.u0)),
                                    unit((low*step-fit.v0)/(fit.v1-fit.v0)),unit(((high+1)*step-fit.v0)/(fit.v1-fit.v0))};
                    if (band.left>=band.right || band.top>=band.bottom ||
                        (bands.count && band.left<=bands.values[bands.count-1].right)) return {};
                    bands.values[bands.count++]=band;
                }
                return bands;
            };
            const auto bands=readBands();
            if (bands.count==expected) fit.letters=bands;
        }
        __syncthreads();
        if (fit.letters.count) return;
    }
}

// Oriented fits can be tried speculatively. Only the selected fit enters this
// kernel. Its accepted bit plane then belongs to both measurements and cover.
__global__ void finishInkFits(Image image,const Quad* boxes,Colors* colors,OrientedFit* fits,unsigned* pool)
{
    const int i=blockIdx.x,t=threadIdx.x;
    auto& fit=fits[i];
    if(fit.maskOffset<0)return;
    const auto* saved=reinterpret_cast<const SavedInkTile*>(pool+fit.maskOffset);
    const auto tile=*saved;
    unsigned* planes=pool+fit.maskOffset+sizeof(SavedInkTile)/sizeof(unsigned);
    const auto palette=colors[i];
    const int area=tile.width*tile.height,words=(area+31)/32;
    extern __shared__ unsigned char smem[];
    int* rows=reinterpret_cast<int*>(smem+32768);
    for(int k=t;k<area;k+=blockDim.x) {
        const unsigned bit=1u<<(k%32);
        smem[k]=((planes[k/32]&bit)!=0) | (((planes[words+k/32]&bit)!=0)<<1);
    }
    __syncthreads();
    const auto sample=[&](int x,int y){return orientedPixel(image,tile.frame,(tile.left+x)*tile.step,(tile.top+y)*tile.step);};
    measureWordMask(tile.left,tile.top,tile.width,tile.height,tile.columns,tile.step,tile.flags,
                    tile.display,palette,sample,smem,tile.width,rows,fit);
    __syncthreads();
    if(fit.coreRgb) {
        // Replace the fallback stroke plane by the exact core used above.
        for(int base=0;base<words*32;base+=blockDim.x){
            const int k=base+t;
            const auto bits=__ballot_sync(0xffffffffu,k<area && (smem[k]&1u));
            if(!(t&31) && k<area)planes[k/32]=bits;
        }
        if(!t && boxes[i].validWidth)for(int ch=0;ch<3;++ch){
            const int shift=(2-ch)*8;
            colors[i].foreground[ch]=(fit.coreRgb>>shift)&255;
            if(fit.rimRgb)colors[i].outline[ch]=(fit.rimRgb>>shift)&255;
        }
    }
}
'''

INK_MASK = r'''// Inverse of the fitted source grid, shared by every pixel in this cover
// block. For straight boxes the per-pixel work is two dot products. Compute
// coefficients in double, then use pixel-local float coordinates for coverage.
struct MaskProjection {
    float ox,oy,ux,uy,vx,vy,warpU,warpV,invStep;
    int left,top,width,height;
};
__device__ MaskProjection maskProjection(const SavedInkTile& tile){
    const auto& a=tile.frame;
    const double det=a.ux*a.vy-a.uy*a.vx;
    if(fabs(det)<1e-8)return {};
    const double ux=a.vy/det,uy=-a.vx/det,vx=-a.uy/det,vy=a.ux/det;
    return {float(a.ox),float(a.oy),float(ux),float(uy),float(vx),float(vy),
            float((a.warpX*ux+a.warpY*uy)/(a.width*a.height)),
            float((a.warpX*vx+a.warpY*vy)/(a.width*a.height)),1.f/tile.step,
            tile.left,tile.top,tile.width,tile.height};
}
__device__ bool measuredInkAt(const MaskProjection& p,const unsigned* bits,int x,int y){
    const float dx=(x-p.ox)+.5f,dy=(y-p.oy)+.5f;
    const float u0=dx*p.ux+dy*p.uy,v0=dx*p.vx+dy*p.vy;
    float u=u0,v=v0;
    if(p.warpU || p.warpV){
        // u0=u+warpU*u*v, v0=v+warpV*u*v. Take the quadratic
        // root continuous with the affine mapping at zero warp.
        const float d=1+p.warpU*v0-p.warpV*u0;
        const float disc=d*d+4*p.warpV*u0;
        if(disc<0)return false;
        const float denom=d+sqrtf(disc);
        if(denom<=1e-6f)return false;
        u=__fdividef(2*u0,denom);
        const float scale=1+p.warpV*u;
        if(fabsf(scale)<1e-6f)return false;
        v=__fdividef(v0,scale);
    }
    // An oriented sample reads floor(origin + k*step). Choose the cell
    // containing this source pixel, resolving exact half-pixel ties downward.
    const int col=__float2int_ru((u+.5f)*p.invStep)-1-p.left;
    const int row=__float2int_ru((v+.5f)*p.invStep)-1-p.top;
    if(col<0 || row<0 || col>=p.width || row>=p.height)return false;
    const int k=row*p.width+col;
    return (bits[k/32]>>(k%32))&1u;
}

// Project large word boxes in strips. This is a read of the selected device
// bit plane, with no new classification or foreground growth. Several SMs can
// share one large word. The strip count is bounded even for dense pages.
__global__ void projectInkMasks(const InkMaskRequest* requests,const unsigned* pool,unsigned char* state){
    const auto request=requests[blockIdx.x];
    if(request.maskOffset<0)return;
    const auto* tile=reinterpret_cast<const SavedInkTile*>(pool+request.maskOffset);
    const auto* bits=reinterpret_cast<const unsigned*>(tile+1);
    __shared__ MaskProjection projection;
    if(!threadIdx.x)projection=maskProjection(*tile);
    __syncthreads();
    const int area=request.width*request.height;
    for(int k=blockIdx.y*blockDim.x+threadIdx.x;k<area;k+=gridDim.y*blockDim.x)
        state[request.state+k]=measuredInkAt(projection,bits,request.x+k%request.width,request.y+k/request.width);
}

// Round 8, decision 0026 amended. Seeded region growing of one word's letter
// ink inside its drawn box. Seeds are pixels close to the measured ink colour
// and closer to it than to the paper; a fixed number of parallel passes adds
// 8-neighbours whose colour stays close to the ink (or, for outlined lettering,
// to the measured outline), so growth stops at a colour jump and within a few
// pixels of a seed. A region too large for the box (a leak into a picture of
// the ink's colour) falls back to the two-class split; a fallback that is
// still too large gives no mask. A one- or two-pixel fringe then takes the
// anti-aliased edge. Out: the mask bits and a coarse grid of the background
// measured outside the mask, unknown cells filled from their neighbours.
// Round 9 (cover completion, from "Anti-aliased fringe" on; the classifier
// before it is the shared mask's): the request is the drawn box padded by a
// few pixels. The region keeps what the box reaches, outline support near the
// letter core only, and a fringe; a leak into paper of the ink's own colour is
// thinned instead of refused; on paper that is not flat the record asks for
// the per-pixel fill (inkFill below).
// Pixels never leave resident storage; only this bounded record is read back.
__global__ void inkMask(Image image,const InkMaskRequest* requests,const Colors* colors,unsigned char* state,unsigned char* output,const unsigned* pool)
{
    constexpr unsigned char regionBit=1,growBit=2,rimBit=4,nextBit=8,splitBit=16,keepBit=32,inkBit=64,ctBit=128;
    const int t=threadIdx.x;
    const auto request=requests[blockIdx.x];
    const int w=request.width,h=request.height,area=w*h,cell=request.cell;
    const int stride=(w+7)/8,columns=(w+cell-1)/cell,rows=(h+cell-1)/cell,cells=columns*rows;
    unsigned char* s=state+request.state;
    unsigned char* out=output+request.output;
    __shared__ int ink[3],paper[3],rim[3],outlined,rimWidth,contrast,rimLimit,kind;
    const bool measured=pool && request.maskOffset>=0;
    __shared__ unsigned seeds,region,split,changed;
    __shared__ unsigned sums[ink_mask_max_cells][4];
    __shared__ int known[ink_mask_max_cells][3];
    __shared__ unsigned char present[ink_mask_max_cells],filled[ink_mask_max_cells];
    __shared__ int low[3],high[3];
    __shared__ unsigned square[ink_mask_max_cells],lumaSum[ink_mask_max_cells],texturedCells,roughCells;
    __shared__ unsigned bandCount[4],bandExceed[4],bandForeign[4],innerCount,innerExceed;
    __shared__ float texture;
    // Round 9: the drawn box inside the padded rectangle (no inner box: all of it).
    const bool inner=request.innerWidth>0 && request.innerHeight>0;
    const int ix0=inner?request.innerX:0,iy0=inner?request.innerY:0;
    const int ix1=inner?ix0+request.innerWidth:w,iy1=inner?iy0+request.innerHeight:h;
    if(!t){
        const auto c=colors[request.colors];
        int ink_paper=0,rim_ink=0;
        for(int k=0;k<3;++k){ink[k]=c.foreground[k];paper[k]=c.background[k];rim[k]=c.outline[k];
            ink_paper=max(ink_paper,abs(ink[k]-paper[k]));rim_ink=max(rim_ink,abs(rim[k]-ink[k]));}
        outlined=c.has_outline==1 && c.outline_width>=1 && c.outline_width<=4 && rim_ink>=48;
        rimWidth=outlined?c.outline_width:0;rimLimit=max(24,rim_ink/3);
        contrast=ink_paper;kind=0;seeds=0;region=0;split=0;
        for(int k=0;k<ink_mask_header;++k)out[k]=0;
        out[0]=static_cast<unsigned char>(w&255);out[1]=static_cast<unsigned char>(w>>8);
        out[2]=static_cast<unsigned char>(h&255);out[3]=static_cast<unsigned char>(h>>8);out[4]=static_cast<unsigned char>(cell);
        // Round 9: the rectangle's offset from the drawn box and that box.
        const int dx=-ix0,dy=-iy0,bw=ix1-ix0,bh=iy1-iy0;
        out[8]=static_cast<unsigned char>(dx&255);out[9]=static_cast<unsigned char>((dx>>8)&255);
        out[10]=static_cast<unsigned char>(dy&255);out[11]=static_cast<unsigned char>((dy>>8)&255);
        out[12]=static_cast<unsigned char>(bw&255);out[13]=static_cast<unsigned char>(bw>>8);
        out[14]=static_cast<unsigned char>(bh&255);out[15]=static_cast<unsigned char>(bh>>8);
    }
    __syncthreads();
    if(contrast<32)return; // Header kind 0: no mask.
    // Optical bearings before the cover grows its rim. One warp measures at
    // most sixteen columns at either end. Only two four-bit insets leave the
    // device, in the existing mask header. No additional readback or wait.
    const int bw=ix1-ix0,bh=iy1-iy0;
    if(t<32 && inner && bw>=4 && bh>=4 && bh<=120) {
        const int column=t<16?t:31-t;
        const int x=t<16?ix0+column:ix1-1-column;
        int hits=0;
        if(column<bw && (bh>24 || column<4))for(int y=iy0;y<iy1;++y) {
            const auto px=color_pixel(image,request.x+x,request.y+y);
            if(!px)continue;
            int projection=0,norm=0,inkDistance=0;
            for(int k=0;k<3;++k) {
                const int delta=ink[k]-paper[k],value=px[2-k];
                projection+=(value-paper[k])*delta;
                norm+=delta*delta;
                inkDistance=max(inkDistance,abs(value-ink[k]));
            }
            hits+=bh<=24 ? 3*projection>=norm : inkDistance<=max(20,contrast/5);
        }
        const unsigned supported=__ballot_sync(0xffffffffu,hits>=max(1,bh/(bh<=24?16:9)));
        if(!t) {
            const unsigned leftSide=supported&0xffffU,rightSide=__brev(supported)&0xffffU;
            if(leftSide && rightSide) {
                const int left=__ffs(leftSide)-1,right=__ffs(rightSide)-1;
                if(left+right<bw)out[7]=static_cast<unsigned char>(left|(right<<4));
            }
        }
    }
    const int seedLimit=max(12,contrast/4),growLimit=max(24,contrast/2);
    unsigned localSeeds=0,localSplit=0;
    const auto countBits=[&](unsigned value,unsigned* total){
        for(int offset=16;offset;offset/=2)value+=__shfl_down_sync(0xffffffffu,value,offset);
        if(!(t&31) && value)atomicAdd(total,value);
    };
    for(int i=t;i<area;i+=256){
        const auto px=color_pixel(image,request.x+i%w,request.y+i/w);
        unsigned char bits=0;
        if(px){
            int toInk=0,toPaper=0,toRim=0;
            for(int k=0;k<3;++k){const int v=px[2-k];toInk=max(toInk,abs(v-ink[k]));toPaper=max(toPaper,abs(v-paper[k]));toRim=max(toRim,abs(v-rim[k]));}
            if(toInk<toPaper){
                bits|=splitBit;
                if(!measured && toInk<=seedLimit)bits|=regionBit;
                if(toInk<=growLimit)bits|=growBit;
            }
            if(outlined && toRim<=rimLimit && toRim<toPaper)bits|=rimBit;
        }
        if(measured && px && s[i])bits|=regionBit;
        s[i]=bits;
        localSeeds+=(bits&regionBit)!=0;
        localSplit+=(bits&splitBit)!=0;
    }
    countBits(localSeeds,&seeds);countBits(localSplit,&split);
    __syncthreads();
    // Fixed passes: one 8-neighbour step each, decided on the previous pass.
    const auto grow=[&](unsigned char allowed){
        // Use the record's still-unused packed output for decisions. All
        // neighbours see the preceding pass, including across warp boundaries.
        // (Join: past the round 9 cover header, in the mask bits written later.)
        unsigned char* decisions=out+ink_mask_header;
        for(int base=0;base<area;base+=blockDim.x){
            const int i=base+t,lane=t&31;
            bool touch=false;
            if(i<area && !(s[i]&regionBit) && (s[i]&allowed)){
                const int x=i%w,y=i/w;
                for(int dy=-1;dy<=1 && !touch;++dy)for(int dx=-1;dx<=1;++dx){
                    const int nx=x+dx,ny=y+dy;
                    if((dx || dy) && nx>=0 && ny>=0 && nx<w && ny<h && (s[ny*w+nx]&regionBit)){touch=true;break;}
                }
            }
            const auto votes=__ballot_sync(0xffffffffu,touch);
            const int byte=(i-lane)/8+lane;
            if(lane<4 && byte<(area+7)/8)decisions[byte]=static_cast<unsigned char>(votes>>(8*lane));
        }
        __syncthreads();
        for(int i=t;i<area;i+=256)if((decisions[i/8]>>(i%8))&1u)s[i]|=regionBit;
        __syncthreads();
    };
    const int passes=(measured?1:3)+(outlined?rimWidth+2:0);
    for(int pass=0;pass<passes;++pass)grow(outlined?growBit|rimBit:growBit);
    unsigned localRegion=0;
    for(int i=t;i<area;i+=256)localRegion+=(s[i]&regionBit)!=0;
    countBits(localRegion,&region);
    __syncthreads();
    if(!t){
        const unsigned limit=outlined?85u:75u;
        if(seeds>=4 && region*100u<=unsigned(area)*limit)kind=1;
        else if(split>=4 && split*100u<=unsigned(area)*75u)kind=2;
        out[5]=static_cast<unsigned char>(kind);
    }
    __syncthreads();
    // Round 9 (cover): from here on the region is the cover's. spread(from,
    // allowed, passes) adds 8-neighbours of `from` pixels that carry an
    // `allowed` bit (0: any pixel), one step per pass, decided on the previous.
    const auto spread=[&](unsigned char from,unsigned char allowed,int passes,bool outside=false){
        for(int pass=0;pass<passes;++pass){
            if(!t)changed=0;
            __syncthreads();
            for(int i=t;i<area;i+=256){
                const int x=i%w,y=i/w;
                if(outside && x>=ix0 && x<ix1 && y>=iy0 && y<iy1)continue;
                const auto v=s[i];
                if((v&from) || (allowed && !(v&allowed)))continue;
                bool touch=false;
                for(int dy=-1;dy<=1 && !touch;++dy)for(int dx=-1;dx<=1;++dx){
                    const int nx=x+dx,ny=y+dy;
                    if((dx || dy) && nx>=0 && ny>=0 && nx<w && ny<h && (s[ny*w+nx]&from)){touch=true;break;}
                }
                if(touch){s[i]=static_cast<unsigned char>(v|nextBit);changed=1;}
            }
            __syncthreads();
            const bool again=changed!=0;
            if(again)for(int i=t;i<area;i+=256)if(s[i]&nextBit)s[i]=static_cast<unsigned char>((s[i]|from)&~nextBit);
            __syncthreads();
            if(!again)break;
        }
    };
    // White-on-white rescue: the region leaked into paper of the ink's own
    // colour (a white word on a white shirt). Areas wider than a stroke survive
    // erosion; they and what touches them within one more pixel are removed,
    // the thin strokes stay. Kind 3 when what is left is a plausible mask.
    if(!kind && seeds>=4){
        // At most 8: strokes up to 16 px wide go, a shirt stays; stop once nothing is left.
        const int erosions=min(8,max(2,(iy1-iy0)*9/50));
        for(int i=t;i<area;i+=256)s[i]=static_cast<unsigned char>((s[i]&regionBit)?((s[i]|keepBit)&~nextBit):(s[i]&~(keepBit|nextBit)));
        __syncthreads();
        for(int pass=0;pass<erosions;++pass){
            if(!t)changed=0;
            __syncthreads();
            for(int i=t;i<area;i+=256){
                if(!(s[i]&keepBit))continue;
                const int x=i%w,y=i/w;bool edge=false;
                for(int dy=-1;dy<=1 && !edge;++dy)for(int dx=-1;dx<=1;++dx){
                    const int nx=x+dx,ny=y+dy;
                    if(nx>=0 && ny>=0 && nx<w && ny<h && !(s[ny*w+nx]&keepBit)){edge=true;break;}
                }
                s[i]=static_cast<unsigned char>(edge?(s[i]|nextBit):s[i]);
                if(!edge)changed=1;
            }
            __syncthreads();
            for(int i=t;i<area;i+=256)if(s[i]&nextBit)s[i]=static_cast<unsigned char>(s[i]&~(keepBit|nextBit));
            const bool left=changed!=0;
            __syncthreads();
            if(!left)break;
        }
        spread(keepBit,regionBit,erosions+1);
        if(!t)region=0;
        __syncthreads();
        for(int i=t;i<area;i+=256){
            const bool stroke=(s[i]&regionBit) && !(s[i]&keepBit);
            s[i]=static_cast<unsigned char>(stroke?(s[i]&~keepBit):(s[i]&~(regionBit|keepBit)));
            if(stroke)atomicAdd(&region,1u);
        }
        __syncthreads();
        if(!t){if(region>=4 && region*100u<=unsigned(area)*75u)kind=3;out[5]=static_cast<unsigned char>(kind);}
        __syncthreads();
    }
    if(!kind)return;
    if(kind==2)for(int i=t;i<area;i+=256)s[i]=(s[i]&splitBit)?regionBit:0;
    __syncthreads();
    // Anti-aliased fringe: every pixel within one (two from 40 px) of the region.
    // Round 9, first: the classes again from the pixels (the classifier's other
    // bits are its own), and only what the drawn box reaches: region parts
    // connected to the region inside the box within the padding stay, so the
    // ink of a neighbouring word in the padding does not.
    const int inkLimit=max(24,contrast/2);
    const int padding=max(max(ix0,iy0),max(w-ix1,h-iy1));
    // Round 11: a ClearType fringe of plain text on neutral paper is closer to
    // the paper than to the ink, so the split misses it. Its channels sit at
    // different coverages, each between paper and ink (a tenth of slack), at
    // least a quarter apart, and the pixel lies at least a quarter of the way
    // to the ink. ctBit marks it for the fringe spread below, which takes it only
    // beside retained letter ink.
    const int paperChroma=max(paper[0],max(paper[1],paper[2]))-min(paper[0],min(paper[1],paper[2]));
    const bool fringes=!outlined && inner && contrast>=96 && paperChroma<=16;
    const auto subpixelFringe=[&](const unsigned char* px){
        int lo=1<<20,hi=-(1<<20),dot=0,norm=0;
        for(int k=0;k<3;++k){
            const int d=ink[k]-paper[k],v=int(px[2-k])-paper[k];
            dot+=v*d;norm+=d*d;
            if(d>=32 || d<=-32){
                const int coverage=v*256/d;
                if(coverage<-26 || coverage>282)return false;
                lo=min(lo,coverage);hi=max(hi,coverage);
            } else if(v<-24 || v>24)return false;
        }
        return hi-lo>=64 && 4*dot>=norm;
    };
    for(int i=t;i<area;i+=256){
        const int x=i%w,y=i/w;
        const auto px=color_pixel(image,request.x+x,request.y+y);
        unsigned char bits=s[i]&regionBit;
        if(px){
            int toInk=0,toPaper=0;
            for(int k=0;k<3;++k){const int v=px[2-k];toInk=max(toInk,abs(v-ink[k]));toPaper=max(toPaper,abs(v-paper[k]));}
            if(toInk<toPaper){bits|=splitBit;if(toInk<=inkLimit)bits|=inkBit;}
            else if(fringes && subpixelFringe(px))bits|=ctBit;
        }
        if((bits&regionBit) && x>=ix0 && x<ix1 && y>=iy0 && y<iy1)bits|=keepBit;
        s[i]=bits;
    }
    __syncthreads();
    if(padding)spread(keepBit,regionBit,padding+2,true);
    for(int i=t;i<area;i+=256)s[i]=static_cast<unsigned char>((s[i]&keepBit)?(s[i]&~keepBit):(s[i]&~(regionBit|keepBit)));
    __syncthreads();
    // Outlined lettering: outline support within its width + 1 of the letter
    // core. Over a dark picture the outline colour runs on into the picture;
    // that is not the letter's and its cover would show as a dark patch.
    if(outlined){
        if(!t)region=0;
        __syncthreads();
        for(int i=t;i<area;i+=256)if((s[i]&regionBit) && (s[i]&inkBit)){s[i]=static_cast<unsigned char>(s[i]|keepBit);atomicAdd(&region,1u);}
        __syncthreads();
        const bool cored=region>0;
        __syncthreads();
        // Round 11: outline colour with no letter core in reach is the picture
        // or a neighbour's outline, not this word's lettering: no mask.
        if(!cored){if(!t)out[5]=0;return;}
        spread(keepBit,regionBit,rimWidth+1);
        for(int i=t;i<area;i+=256)s[i]=static_cast<unsigned char>((s[i]&keepBit)?(s[i]&~keepBit):(s[i]&~(regionBit|keepBit)));
        __syncthreads();
    }
    // Then the fringe, and one more pixel where it is still closer to the ink
    // than to the paper (a soft or compressed edge) or is a ClearType fringe
    // with a 4-neighbour of retained letter ink. inkBit alone is a colour test
    // that a neighbouring word's ink in the padding also passes; regionBit too
    // keeps the fringe from bridging into it. Neighbours' region and ink bits
    // do not change in this pass, so each thread clears only its own ctBit.
    spread(regionBit,0,(iy1-iy0)>=40?2:1);
    if(fringes){
        constexpr int ox[4]{-1,1,0,0},oy[4]{0,0,-1,1};
        for(int i=t;i<area;i+=256){
            if(!(s[i]&ctBit) || (s[i]&regionBit))continue;
            const int x=i%w,y=i/w;bool beside=false;
            for(int k=0;k<4 && !beside;++k){
                const int nx=x+ox[k],ny=y+oy[k];
                beside=nx>=0 && ny>=0 && nx<w && ny<h && (s[ny*w+nx]&(regionBit|inkBit))==(regionBit|inkBit);
            }
            if(!beside)s[i]=static_cast<unsigned char>(s[i]&~ctBit);
        }
        __syncthreads();
    }
    spread(regionBit,fringes?static_cast<unsigned char>(splitBit|ctBit):splitBit,1);
    if(!t)region=0;
    __syncthreads();
    for(int i=t;i<area;i+=256)if(s[i]&regionBit)atomicAdd(&region,1u);
    __syncthreads();
    if(!region){if(!t)out[5]=0;return;}
    for(int k=t;k<stride*h;k+=256){
        const int y=k/stride,x0=(k%stride)*8;unsigned char byte=0;
        for(int b=0;b<8;++b){const int x=x0+b;if(x<w && (s[y*w+x]&regionBit))byte|=static_cast<unsigned char>(1u<<b);}
        out[ink_mask_header+k]=byte;
    }
    for(int c=t;c<cells;c+=256){sums[c][0]=0;sums[c][1]=0;sums[c][2]=0;sums[c][3]=0;square[c]=0;lumaSum[c]=0;}
    if(!t){texture=0.f;texturedCells=0;roughCells=0;innerCount=0;innerExceed=0;}
    if(t<4){bandCount[t]=0;bandExceed[t]=0;bandForeign[t]=0;}
    __syncthreads();
    // The grid measures the paper outside a one-pixel guard ring around the
    // mask, so a residual anti-aliased pixel does not tint it. Round 9: also
    // how much the paper varies inside each cell (luma), its texture.
    // Round 11: with a flat-paper limit, the same pixels vote on whether the
    // paper is flat. Each pixel of the padding counts for one side band
    // (corners go to the top and bottom); one within a pixel of ink-like or
    // fringe colour is a neighbouring word's ink, foreign and not counted. A
    // pixel past the limit from the paper exceeds it. The box's own unmasked
    // pixels vote apart, so a picture inside the box is never flattened.
    const bool voting=request.flatLimit>=0;
    for(int i=t;i<area;i+=256){
        if(s[i]&regionBit)continue;
        const int x=i%w,y=i/w;bool guard=false,foreign=false;
        for(int dy=-1;dy<=1 && !guard;++dy)for(int dx=-1;dx<=1;++dx){
            const int nx=x+dx,ny=y+dy;
            if(nx<0 || ny<0 || nx>=w || ny>=h)continue;
            const auto v=s[ny*w+nx];
            if(v&regionBit){guard=true;break;}
            foreign=foreign || (v&(splitBit|ctBit));
        }
        if(guard)continue;
        const auto px=color_pixel(image,request.x+x,request.y+y);
        if(!px)continue;
        const int c=(y/cell)*columns+x/cell;
        for(int k=0;k<3;++k)atomicAdd(&sums[c][k],unsigned(px[2-k]));
        atomicAdd(&sums[c][3],1u);
        const unsigned luma=(77u*px[2]+150u*px[1]+29u*px[0])>>8;
        atomicAdd(&square[c],luma*luma);atomicAdd(&lumaSum[c],luma);
        if(!voting)continue;
        int off=0;for(int k=0;k<3;++k)off=max(off,abs(int(px[2-k])-paper[k]));
        const bool exceed=off>request.flatLimit;
        if(x>=ix0 && x<ix1 && y>=iy0 && y<iy1){atomicAdd(&innerCount,1u);if(exceed)atomicAdd(&innerExceed,1u);continue;}
        const int side=y<iy0?0:y>=iy1?1:x<ix0?2:3;
        if(foreign){atomicAdd(&bandForeign[side],1u);continue;}
        atomicAdd(&bandCount[side],1u);
        if(exceed)atomicAdd(&bandExceed[side],1u);
    }
    __syncthreads();
    const unsigned minimum=unsigned(max(1,cell*cell/8));
    for(int c=t;c<cells;c+=256){
        present[c]=sums[c][3]>=minimum;
        for(int k=0;k<3;++k)known[c][k]=present[c]?int((sums[c][k]+sums[c][3]/2)/sums[c][3]):paper[k];
        if(present[c] && sums[c][3]>=4){
            const float n=float(sums[c][3]);
            // Both moments of the same integer luma. Pairing a mean of the
            // unrounded luma with squares of the rounded one reads about the
            // mean luma less variance, so most textured cells looked smooth.
            const float mean=float(lumaSum[c])/n;
            const float deviation=sqrtf(fmaxf(0.f,float(square[c])/n-mean*mean));
            atomicAdd(&texture,deviation);
            atomicAdd(&texturedCells,1u);
            if(deviation>5.f)atomicAdd(&roughCells,1u);
        }
    }
    __syncthreads();
    // Round 11: flat paper around the box. At least three side bands with four
    // or more own pixels, no more foreign than own, and at most 15% past the
    // limit; the box's own pixels within the same share (or fewer than four).
    // A dense table's neighbouring rows then do not tint the grid or ask for a
    // per-pixel fill: the cover is the measured paper. Block-uniform.
    bool coverFlat=false;
    if(voting){
        int flatSides=0;
        for(int side=0;side<4;++side){
            const unsigned n=bandCount[side];
            flatSides+=n>=4 && bandForeign[side]<=n && 100u*bandExceed[side]<=15u*n;
        }
        coverFlat=flatSides>=3 && (innerCount<4 || 100u*innerExceed<=15u*innerCount);
    }
    if(coverFlat)for(int c=t;c<cells;c+=256){present[c]=1;for(int k=0;k<3;++k)known[c][k]=paper[k];}
    __syncthreads();
    // Cells under the letters take the mean of their measured neighbours,
    // ring by ring; whatever no pass reaches keeps the measured paper colour.
    for(int pass=0;pass<64;++pass){
        if(!t)changed=0;
        __syncthreads();
        for(int c=t;c<cells;c+=256){
            filled[c]=0;
            if(present[c])continue;
            const int cx=c%columns,cy=c/columns;int total[3]{};int n=0;
            for(int dy=-1;dy<=1;++dy)for(int dx=-1;dx<=1;++dx){
                const int nx=cx+dx,ny=cy+dy;
                if((!dx && !dy) || nx<0 || ny<0 || nx>=columns || ny>=rows || !present[ny*columns+nx])continue;
                for(int k=0;k<3;++k)total[k]+=known[ny*columns+nx][k];
                ++n;
            }
            if(!n)continue;
            for(int k=0;k<3;++k)sums[c][k]=unsigned((total[k]+n/2)/n);
            filled[c]=1;changed=1;
        }
        __syncthreads();
        for(int c=t;c<cells;c+=256)if(filled[c]){for(int k=0;k<3;++k)known[c][k]=int(sums[c][k]);present[c]=1;}
        const bool again=changed!=0;
        __syncthreads();
        if(!again)break;
    }
    for(int c=t;c<cells;c+=256)for(int k=0;k<3;++k)out[ink_mask_header+stride*h+c*3+k]=static_cast<unsigned char>(min(255,max(0,known[c][k])));
    // Round 9: on paper that is not flat and has texture (cells whose luma varies
    // by more than 5 levels on average: a photo, not a smooth gradient) the cover
    // wants one fill colour per masked pixel (inkFill below); flat paper, a grid
    // without visible steps or a smooth gradient keeps one colour or the grid.
    if(!t){for(int k=0;k<3;++k){low[k]=255;high[k]=0;}}
    __syncthreads();
    for(int c=t;c<cells;c+=256)for(int k=0;k<3;++k){atomicMin(&low[k],known[c][k]);atomicMax(&high[k],known[c][k]);}
    __syncthreads();
    if(t)return;
    const bool uniform=high[0]-low[0]<=4 && high[1]-low[1]<=4 && high[2]-low[2]<=4;
    const int spreadMeasured=colors[request.colors].valid;
    const bool flat=request.flatLimit>=0 && spreadMeasured>=0 && spreadMeasured<=request.flatLimit;
    // Round 11: and a third of the measured cells rough themselves, so a few
    // cells crossed by a gridline or a neighbour's letters are not a photo.
    const bool textured=texturedCells && texture>5.f*float(texturedCells) && 3u*roughCells>=texturedCells;
    out[6]=static_cast<unsigned char>(!uniform && !flat && textured);
    out[16]=static_cast<unsigned char>(region&255);out[17]=static_cast<unsigned char>((region>>8)&255);
    out[18]=static_cast<unsigned char>((region>>16)&255);out[19]=static_cast<unsigned char>(region>>24);
}

// Round 9: where each word's per-pixel fill goes in packed: in request order,
// 3 bytes per masked pixel for the words whose record asks for one, while the
// capacity lasts (-1: none). One block of 1024 threads, the same every time.
__global__ void inkFillPlan(const InkMaskRequest* requests,int count,const unsigned char* output,int* offsets,int capacity)
{
    const int t=threadIdx.x,per=(count+1023)/1024,first=min(count,t*per),last=min(count,first+per);
    const auto need=[&](int i){
        const auto* r=output+requests[i].output;
        const unsigned masked=unsigned(r[16])|(unsigned(r[17])<<8)|(unsigned(r[18])<<16)|(unsigned(r[19])<<24);
        return r[5] && r[6]==1?3u*masked:0u;
    };
    __shared__ unsigned sums[1024];
    unsigned local=0;
    for(int i=first;i<last;++i)local+=need(i);
    sums[t]=local;
    __syncthreads();
    for(int d=1;d<1024;d<<=1){
        const unsigned v=t>=d?sums[t-d]:0u;
        __syncthreads();
        sums[t]+=v;
        __syncthreads();
    }
    unsigned offset=sums[t]-local;
    for(int i=first;i<last;++i){
        const unsigned n=need(i);
        offsets[i]=n && offset+n<=unsigned(capacity)?int(offset):-1;
        offset+=n;
    }
}

// Round 9: the per-pixel fill of a word on paper that is not flat. Each masked
// pixel looks in eight directions for the nearest pixel around the letters
// (within 24 steps; past the rectangle the image itself) and takes their mean
// weighted by one over the squared distance, so at the patch edge it is its
// unmasked neighbour and the patch meets the picture without a seam; a pixel
// with none takes its grid cell. No passes: one block per band of four rows of
// one word, written in raster order of the masked pixels at the planned offset.
// Round 10: where lettering touches a picture's edge, the nearest pixel beyond
// the drawn box can be the page around the picture, as dark as the letters'
// outline, and its weight left dark specks in the patch. For a masked pixel
// inside the drawn box, a pixel outside the box that is clearly nearer the
// word's ink or outline colour than its paper (at least 64 levels from the
// paper) is not paper: that direction looks further, and the mean leaves it
// out while another direction found paper. Pixels outside the box, and words
// whose every sample is ink-like, keep the round 9 mean.
// Round 11: in dense tables the rows above and below are a word's height away.
// The reach is the box height (8 to 24 steps). For a compact word (box at most
// 24 px tall), a ray that starts within a quarter of its height (2 to 4 px) of
// the box stops where it leaves that margin. For a masked pixel outside the box,
// a plain unoutlined ink pixel outside the box (within 24 of the ink and at
// least 96 from the paper) is a neighbouring word: that direction looks
// further. A pixel whose every direction is refused takes its grid cell.
__global__ void inkFill(Image image,const InkMaskRequest* requests,const Colors* colors,const unsigned char* output,const int* offsets,unsigned char* packed)
{
    constexpr int band=4;
    const int t=threadIdx.x;
    if(offsets[blockIdx.x]<0)return;
    const auto request=requests[blockIdx.x];
    const int w=request.width,h=request.height,stride=(w+7)/8,y0=static_cast<int>(blockIdx.y)*band;
    if(w<1 || h<1 || w>ink_mask_max_side || h>ink_mask_max_side || y0>=h)return;
    const unsigned char* bits=output+request.output+ink_mask_header;
    const int rows=min(band,h-y0);
    __shared__ unsigned before;
    __shared__ unsigned rowStart[band];
    __shared__ unsigned short prefix[band][ink_mask_max_side/8+1];
    if(!t)before=0;
    __syncthreads();
    unsigned local=0;
    for(int k=t;k<y0*stride;k+=256)local+=__popc(unsigned(bits[k]));
    for(int d=16;d;d>>=1)local+=__shfl_down_sync(0xffffffffu,local,d);
    if(!(t&31) && local)atomicAdd(&before,local);
    if(t<rows){
        unsigned short n=0;const auto* row=bits+(y0+t)*stride;
        for(int k=0;k<stride;++k){prefix[t][k]=n;n=static_cast<unsigned short>(n+__popc(unsigned(row[k])));}
        prefix[t][stride]=n;
    }
    __syncthreads();
    if(!t){unsigned n=before;for(int r=0;r<rows;++r){rowStart[r]=n;n+=prefix[r][stride];}}
    __syncthreads();
    const auto masked=[&](int x,int y){return x>=0 && y>=0 && x<w && y<h && ((bits[y*stride+(x>>3)]>>(x&7))&1u);};
    const Colors palette=colors[request.colors];
    const int ix0=request.innerWidth>0?request.innerX:0,iy0=request.innerWidth>0?request.innerY:0;
    const int ix1=request.innerWidth>0?request.innerX+request.innerWidth:w,iy1=request.innerWidth>0?request.innerY+request.innerHeight:h;
    const auto inside=[&](int x,int y){return x>=ix0 && y>=iy0 && x<ix1 && y<iy1;};
    const auto inkLike=[&](const unsigned char* px){
        int paper=0,ink=0,outline=0;
        for(int c=0;c<3;++c){
            const int v=int(px[2-c]);
            paper=max(paper,abs(v-palette.background[c]));ink=max(ink,abs(v-palette.foreground[c]));outline=max(outline,abs(v-palette.outline[c]));
        }
        return paper>=64 && 4*(palette.has_outline==1?min(ink,outline):ink)<3*paper;
    };
    const auto plainInk=[&](const unsigned char* px){
        if(palette.has_outline==1)return false;
        int paper=0,ink=0;
        for(int c=0;c<3;++c){const int v=int(px[2-c]);paper=max(paper,abs(v-palette.background[c]));ink=max(ink,abs(v-palette.foreground[c]));}
        return ink<=24 && paper>=96;
    };
    const int boxHeight=iy1-iy0,reach=min(24,max(8,boxHeight));
    const bool compact=request.innerWidth>0 && boxHeight<=24;
    const int margin=min(4,max(2,boxHeight/4));
    const auto nearBox=[&](int x,int y){return x>=ix0-margin && y>=iy0-margin && x<ix1+margin && y<iy1+margin;};
    unsigned char* out=packed+offsets[blockIdx.x];
    for(int i=t;i<rows*w;i+=256){
        const int r=i/w,x=i%w,y=y0+r;
        const unsigned byte=bits[y*stride+(x>>3)];
        if(!((byte>>(x&7))&1u))continue;
        const unsigned index=rowStart[r]+prefix[r][x>>3]+__popc(byte&((1u<<(x&7))-1u));
        float total[3]{},weight=0.f,paper[3]{},paperWeight=0.f;
        const bool within=inside(x,y),clamped=compact && nearBox(x,y);
        constexpr int steps[8][2]{{-1,-1},{0,-1},{1,-1},{-1,0},{1,0},{-1,1},{0,1},{1,1}};
        for(int dir=0;dir<8;++dir){
            const int ex=steps[dir][0],ey=steps[dir][1];
            bool first=true;
            for(int k=1;k<=reach;++k){
                const int nx=x+k*ex,ny=y+k*ey;
                if(clamped && !nearBox(nx,ny))break;
                if(masked(nx,ny))continue;
                const auto px=color_pixel(image,request.x+nx,request.y+ny);
                if(!px)break;
                const float wt=1.f/(static_cast<float>(k*k)*((ex && ey)?2.f:1.f));
                if(!within){
                    if(!inside(nx,ny) && plainInk(px))continue;
                    for(int c=0;c<3;++c)total[c]+=wt*float(px[2-c]);
                    weight+=wt;
                    break;
                }
                if(first){for(int c=0;c<3;++c)total[c]+=wt*float(px[2-c]);weight+=wt;first=false;}
                if(!inside(nx,ny) && inkLike(px))continue;
                for(int c=0;c<3;++c)paper[c]+=wt*float(px[2-c]);
                paperWeight+=wt;
                break;
            }
        }
        if(within && paperWeight>0.f){for(int c=0;c<3;++c)total[c]=paper[c];weight=paperWeight;}
        unsigned char* o=out+3*index;
        if(weight>0.f)for(int c=0;c<3;++c)o[c]=static_cast<unsigned char>(min(255,max(0,__float2int_rn(total[c]/weight))));
        else {
            const int columns=(w+request.cell-1)/request.cell;
            const auto* grid=bits+stride*h;
            for(int c=0;c<3;++c)o[c]=grid[3*((y/request.cell)*columns+x/request.cell)+c];
        }
    }
}'''

OUTLINED_SOURCE_PALETTE = r'''
    __syncthreads();
    // Outlined & coloured display text recovery and matched-outline measurement.
    // 1. Light glyph with a dark outline on an intermediate surface: relax the
    //    rim check to tolerate anti-aliased dark rims over midtone surfaces while
    //    keeping ordinary dark text, unoutlined highlights and white paper intact.
    // 2. Saturated chromatic core with a dark outline (whether the dark rim won
    //    as foreground or as background): require pixels far off the 2-colour
    //    dark-to-bright RGB line segment so 2-colour AA/ClearType edges never match.
    // 3. Already-light/chromatic foreground over a distinct non-black surface
    //    that also carries a dark rim: record its matched outline without altering
    //    plain white-on-black dark-mode UI.
    if(HasSearchFlag(words[index],test_skip_outline_palette) || !measured.valid)return;
    __shared__ unsigned outlineWidthSum,outlineWidthCount,rimPixelCount;
    const int ink_luma=(77*measured.foreground[0]+150*measured.foreground[1]+29*measured.foreground[2])/256;
    const int paper_luma=(77*measured.background[0]+150*measured.background[1]+29*measured.background[2])/256;
    const int radius=min(32,max(2,int(ceil(frame.height*.22))));
    const auto px_chroma=[](const unsigned char* p){
        const int r=int(p[2]),g=int(p[1]),bl=int(p[0]);
        return max(r,max(g,bl))-min(r,min(g,bl));
    };
    const auto off_segment=[](const int rgb[3],const int a[3],const int b_ref[3]){
        const double sx=double(b_ref[0]-a[0]),sy=double(b_ref[1]-a[1]),sz=double(b_ref[2]-a[2]);
        const double len2=sx*sx+sy*sy+sz*sz;
        if(len2<100.0)return 0.0;
        const double rx=double(rgb[0]-a[0]),ry=double(rgb[1]-a[1]),rz=double(rgb[2]-a[2]);
        const double u=fmax(0.0,fmin(1.0,(rx*sx+ry*sy+rz*sz)/len2));
        return fmax(fabs(rx-u*sx),fmax(fabs(ry-u*sy),fabs(rz-u*sz)));
    };
    // Pass 1: Light core rescued when dark outline won as foreground.
    if(ink_luma<=80 && paper_luma>=80 && paper_luma<=235){
        for(int k=t;k<1536;k+=256)reinterpret_cast<unsigned*>(hist)[k]=0;
        if(t<2)ringCounts[t]=0;
        if(!t){outlineWidthSum=0;outlineWidthCount=0;}
        __syncthreads();
        const int bright_threshold=max(224,paper_luma+24);
        const int rim_luma_cap=min(75,paper_luma-45);
        const Rgb outline{{measured.foreground[0],measured.foreground[1],measured.foreground[2]}};
        const auto is_dark_rim=[&](const unsigned char* edge){
            return edge && (Compatible(edge,outline) || (luma(edge)<=rim_luma_cap && px_chroma(edge)<=60));
        };
        for(int k=t;k<nx*ny;k+=256){
            const int x=(k%nx)*bodyStep,y=(k/nx)*bodyStep;
            const auto core=pixel(x,y);
            if(!core || min(int(core[0]),min(int(core[1]),int(core[2])))<bright_threshold)continue;
            atomicAdd(ringCounts+1,1u);
            unsigned rim{};
            const int dx[4]{-1,1,0,0},dy[4]{0,0,-1,1};
            for(unsigned side=0;side<4;++side){
                for(int distance=1;distance<=radius;++distance){
                    const int ex=x+dx[side]*distance,ey=y+dy[side]*distance;
                    if(ex<0 || ex>=b.w || ey<0 || ey>=b.h)break;
                    const auto edge=pixel(ex,ey);
                    if(is_dark_rim(edge)){
                        rim|=1u<<side;
                        unsigned w_rim=1u;
                        for(int extra=1;extra<=5;++extra){
                            const int nx2=ex+dx[side]*extra,ny2=ey+dy[side]*extra;
                            if(nx2<0 || nx2>=b.w || ny2<0 || ny2>=b.h)break;
                            if(is_dark_rim(pixel(nx2,ny2)))++w_rim;
                            else{atomicAdd(&outlineWidthSum,w_rim);atomicAdd(&outlineWidthCount,1u);break;}
                        }
                        break;
                    }
                }
            }
            if((rim&3u)!=3u && (rim&12u)!=12u)continue;
            atomicAdd(ringCounts,1u);
            for(int channel=0;channel<3;++channel)atomicAdd(&hist[0][channel][core[2-channel]],1u);
        }
        __syncthreads();
        if(!t && ringCounts[0]>=8 && ringCounts[0]*10>=ringCounts[1]*7){
            const int core[3]{Median(hist[0][0],ringCounts[0]),Median(hist[0][1],ringCounts[0]),Median(hist[0][2],ringCounts[0])};
            if((77*core[0]+150*core[1]+29*core[2])/256-paper_luma>=24){
                // Keep the measured surface. Treating the dark rim as paper
                // would misclassify the actual grey counters as foreign ink.
                for(int channel=0;channel<3;++channel){
                    measured.outline[channel]=measured.foreground[channel];
                    measured.foreground[channel]=core[channel];
                }
                measured.has_outline=1;
                measured.outline_width=outlineWidthCount?min(4,max(1,int((outlineWidthSum+outlineWidthCount/2)/outlineWidthCount))):2;
                out[index]=measured;
            }
        }
        __syncthreads();
    }
    // Pass 2: Saturated 3rd-colour chromatic core rescued when dark outline won as foreground OR background.
    if(!measured.has_outline && b.h>=16 && ((ink_luma<=80 && paper_luma>=70) || (paper_luma<=55 && ink_luma>=85))){
        const bool dark_is_bg=(paper_luma<=55 && ink_luma>=85);
        int dark_ref[3],bright_ref[3];
        for(int ch=0;ch<3;++ch){
            dark_ref[ch]=dark_is_bg?measured.background[ch]:measured.foreground[ch];
            bright_ref[ch]=dark_is_bg?measured.foreground[ch]:measured.background[ch];
        }
        const int dark_luma=(77*dark_ref[0]+150*dark_ref[1]+29*dark_ref[2])/256;
        const int rim_luma_cap=min(55,dark_luma+28);
        // A dark measured paper is a caption's outline only when bright surface
        // surrounds the box: an unresolved touching ring, then at least three
        // expanded sides mostly of the bright class, more bright than dark ring
        // pixels and a bright endpoint that is the box's bright class. Plain
        // light-on-dark text (dark mode) has dark paper all around and keeps
        // the measured palette. The state is shared, so the branch is uniform.
        bool caption_surround=true;
        if(dark_is_bg){
            caption_surround=false;
            if(adjacentBackground<0){
                int bright_sides=0;unsigned bright_ring=0,dark_ring=0;
                for(int s=0;s<4;++s){
                    bright_ring+=sideCounts[s][1];dark_ring+=sideCounts[s][0];
                    if(sideTotals[s]>=4 && 4u*sideCounts[s][1]>=3u*sideTotals[s])++bright_sides;
                }
                caption_surround=bright_sides>=3 && bright_ring>dark_ring && CompatibleRgb(bright_ref,body[1]);
            }
        }
        __shared__ unsigned hueBins[12],winHits;
        __shared__ int winner;
        for(int k=t;k<1536;k+=256)reinterpret_cast<unsigned*>(hist)[k]=0;
        if(t<2)ringCounts[t]=0;
        if(t<12)hueBins[t]=0;
        if(!t){outlineWidthSum=0;outlineWidthCount=0;rimPixelCount=0;winHits=0;winner=-1;}
        __syncthreads();
        const auto is_chroma_rim=[&](const unsigned char* edge){
            if(!edge || luma(edge)>rim_luma_cap)return false;
            const int er[3]{int(edge[2]),int(edge[1]),int(edge[0])};
            return off_segment(er,dark_ref,bright_ref)<45.0;
        };
        // A sampled colour far off the dark-to-bright line: a third colour.
        const auto candidate=[&](const PixelRef& core){
            if(!core || px_chroma(core)<70 || luma(core)<dark_luma+15)return false;
            const int cr[3]{int(core[2]),int(core[1]),int(core[0])};
            return off_segment(cr,dark_ref,bright_ref)>=55.0;
        };
        // Residual of a colour from the dark-to-bright segment, and its position u.
        const auto residual=[&](const unsigned char* p,double r[3]){
            double s[3],d[3],dot=0,len2=0;
            for(int c=0;c<3;++c){s[c]=double(bright_ref[c]-dark_ref[c]);d[c]=double(int(p[2-c])-dark_ref[c]);dot+=d[c]*s[c];len2+=s[c]*s[c];}
            const double u=fmax(0.0,fmin(1.0,dot/len2));
            for(int c=0;c<3;++c)r[c]=d[c]-u*s[c];
            return u;
        };
        // ClearType: a sub-pixel fringe touches, in screen pixels, the opaque
        // stroke or the bright end (on the segment past its midpoint), or a
        // fringe of the complementary colour (opposite residual). A caption's
        // core touches its own colour and its dark outline instead.
        const auto fringe=[&](int x,int y,const unsigned char* core){
            int sx,sy;
            if(!orientedPoint(image,frame,double(x),double(y),sx,sy))return false;
            double rc[3];residual(core,rc);
            const int ox[4]{-1,1,0,0},oy[4]{0,0,-1,1};
            for(int k=0;k<4;++k){
                const auto q=color_pixel(image,sx+ox[k],sy+oy[k]);
                if(!q)continue;
                double rq[3];const double u=residual(q,rq);
                const double off=fmax(fabs(rq[0]),fmax(fabs(rq[1]),fabs(rq[2])));
                if((off<45.0 && u>=0.5) || (off>=20.0 && rq[0]*rc[0]+rq[1]*rc[1]+rq[2]*rc[2]<0.0))return true;
            }
            return false;
        };
        // Dark rim along the four sample directions; widths of runs that end
        // within five more pixels.
        const auto rim_sides=[&](int x,int y,unsigned widths[4]){
            unsigned rim{};
            const int dx[4]{-1,1,0,0},dy[4]{0,0,-1,1};
            for(unsigned side=0;side<4;++side){
                widths[side]=0;
                for(int distance=1;distance<=radius;++distance){
                    const int ex=x+dx[side]*distance,ey=y+dy[side]*distance;
                    if(ex<0 || ex>=b.w || ey<0 || ey>=b.h)break;
                    if(is_chroma_rim(pixel(ex,ey))){
                        rim|=1u<<side;
                        unsigned w_rim=1u;
                        for(int extra=1;extra<=5;++extra){
                            const int nx2=ex+dx[side]*extra,ny2=ey+dy[side]*extra;
                            if(nx2<0 || nx2>=b.w || ny2<0 || ny2>=b.h)break;
                            if(is_chroma_rim(pixel(nx2,ny2)))++w_rim;
                            else{widths[side]=w_rim;break;}
                        }
                        break;
                    }
                }
            }
            return rim;
        };
        if(caption_surround){
            // Scan 1: rim colour, candidates and the hue sectors of rim-supported cores.
            for(int k=t;k<nx*ny;k+=256){
                const int x=(k%nx)*bodyStep,y=(k/nx)*bodyStep;
                const auto core=pixel(x,y);
                if(is_chroma_rim(core)){
                    atomicAdd(&rimPixelCount,1u);
                    for(int channel=0;channel<3;++channel)atomicAdd(&hist[1][channel][core[2-channel]],1u);
                }
                if(!candidate(core))continue;
                atomicAdd(ringCounts+1,1u);
                if(fringe(x,y,core))continue;
                unsigned widths[4];
                const unsigned rim=rim_sides(x,y,widths);
                if((rim&3u)!=3u && (rim&12u)!=12u)continue;
                atomicAdd(ringCounts,1u);
                const int bin=HueBin12(core[2],core[1],core[0]);
                if(bin>=0)atomicAdd(hueBins+bin,1u);
            }
            __syncthreads();
            // One colour: 80% of the supported cores within one 60-degree arc.
            const unsigned min_hits=max(24u,static_cast<unsigned>(nx*ny)/16u);
            if(!t && ringCounts[0]>=min_hits && ringCounts[0]*10>=ringCounts[1]*6){
                unsigned pair_hits=0;
                const int best=BestHuePair(hueBins,pair_hits);
                if(best>=0 && 5u*pair_hits>=4u*ringCounts[0])winner=best;
            }
            __syncthreads();
        }
        if(winner>=0){
            // Scan 2: the same tests, the winning arc first; its cores' colour
            // and the widths of the opposite rim pairs that support them.
            for(int k=t;k<nx*ny;k+=256){
                const int x=(k%nx)*bodyStep,y=(k/nx)*bodyStep;
                const auto core=pixel(x,y);
                if(!candidate(core) || !InHuePair(HueBin12(core[2],core[1],core[0]),winner) || fringe(x,y,core))continue;
                unsigned widths[4];
                const unsigned rim=rim_sides(x,y,widths);
                const bool across=(rim&3u)==3u,along=(rim&12u)==12u;
                if(!across && !along)continue;
                atomicAdd(&winHits,1u);
                for(int channel=0;channel<3;++channel)atomicAdd(&hist[0][channel][core[2-channel]],1u);
                for(int side=0;side<4;++side)
                    if(widths[side] && (side<2?across:along)){atomicAdd(&outlineWidthSum,widths[side]);atomicAdd(&outlineWidthCount,1u);}
            }
            __syncthreads();
            if(!t && winHits){
                // Median per channel; every channel within 16 of the largest
                // median takes its upper quartile (dark anti-aliasing at the
                // outline pulls the bright channels down; ties keep all).
                const unsigned n=winHits;
                int core[3]{Median(hist[0][0],n),Median(hist[0][1],n),Median(hist[0][2],n)};
                const int top=max(core[0],max(core[1],core[2]));
                const unsigned q75_target=(n*3u)/4u;
                for(int channel=0;channel<3;++channel){
                    if(core[channel]<top-16)continue;
                    unsigned acc=0;
                    for(int v=0;v<256;++v){acc+=hist[0][channel][v];if(acc>q75_target){core[channel]=v;break;}}
                }
                const int core_chroma=max(core[0],max(core[1],core[2]))-min(core[0],min(core[1],core[2]));
                if(core_chroma>=70 && off_segment(core,dark_ref,bright_ref)>=55.0 && InHuePair(HueBin12(core[0],core[1],core[2]),winner)){
                    for(int channel=0;channel<3;++channel){
                        measured.outline[channel]=rimPixelCount>=8?Median(hist[1][channel],rimPixelCount):dark_ref[channel];
                        measured.foreground[channel]=core[channel];
                        measured.background[channel]=bright_ref[channel];
                    }
                    measured.has_outline=1;
                    measured.outline_width=outlineWidthCount?min(4,max(1,int((outlineWidthSum+outlineWidthCount/2)/outlineWidthCount))):2;
                    out[index]=measured;
                }
            }
        }
        __syncthreads();
    }
    // Pass 3: Already-light or chromatic foreground over a distinct non-black surface
    // that also has an opposite-side dark outline. Plain white-on-black UI (paper_luma<55)
    // never enters this pass.
    if(!measured.has_outline && b.h>=16 && paper_luma>=55){
        const int fg_min=min(measured.foreground[0],min(measured.foreground[1],measured.foreground[2]));
        const int fg_max=max(measured.foreground[0],max(measured.foreground[1],measured.foreground[2]));
        const int fg_chroma=fg_max-fg_min;
        const int rim_cap=min(70,min(ink_luma-70,paper_luma-28));
        if((fg_min>=210 || fg_chroma>=70) && rim_cap>=15){
            for(int k=t;k<1536;k+=256)reinterpret_cast<unsigned*>(hist)[k]=0;
            if(t<2)ringCounts[t]=0;
            if(!t){outlineWidthSum=0;outlineWidthCount=0;rimPixelCount=0;}
            __syncthreads();
            const bool is_white_fg=fg_min>=210;
            const auto is_core=[&](const unsigned char* p){
                if(!p)return false;
                if(is_white_fg)return min(int(p[0]),min(int(p[1]),int(p[2])))>=210;
                return px_chroma(p)>=50 && abs(int(p[2])-measured.foreground[0])<=45 &&
                       abs(int(p[1])-measured.foreground[1])<=45 && abs(int(p[0])-measured.foreground[2])<=45;
            };
            const auto is_rim=[&](const unsigned char* p){
                return p && luma(p)<=rim_cap && px_chroma(p)<=60;
            };
            for(int k=t;k<nx*ny;k+=256){
                const int x=(k%nx)*bodyStep,y=(k/nx)*bodyStep;
                const auto p=pixel(x,y);
                if(is_rim(p)){
                    atomicAdd(&rimPixelCount,1u);
                    for(int channel=0;channel<3;++channel)atomicAdd(&hist[1][channel][p[2-channel]],1u);
                }
                if(!is_core(p))continue;
                atomicAdd(ringCounts+1,1u);
                unsigned rim{};
                const int dx[4]{-1,1,0,0},dy[4]{0,0,-1,1};
                for(unsigned side=0;side<4;++side){
                    for(int distance=1;distance<=radius;++distance){
                        const int ex=x+dx[side]*distance,ey=y+dy[side]*distance;
                        if(ex<0 || ex>=b.w || ey<0 || ey>=b.h)break;
                        if(is_rim(pixel(ex,ey))){
                            rim|=1u<<side;
                            unsigned w_rim=1u;
                            for(int extra=1;extra<=5;++extra){
                                const int nx2=ex+dx[side]*extra,ny2=ey+dy[side]*extra;
                                if(nx2<0 || nx2>=b.w || ny2<0 || ny2>=b.h)break;
                                if(is_rim(pixel(nx2,ny2)))++w_rim;
                                else{atomicAdd(&outlineWidthSum,w_rim);atomicAdd(&outlineWidthCount,1u);break;}
                            }
                            break;
                        }
                    }
                }
                if((rim&3u)==3u || (rim&12u)==12u)atomicAdd(ringCounts,1u);
            }
            __syncthreads();
            if(!t && ringCounts[0]>=8 && ringCounts[0]*10>=ringCounts[1]*5 && rimPixelCount>=8){
                for(int channel=0;channel<3;++channel)measured.outline[channel]=Median(hist[1][channel],rimPixelCount);
                measured.has_outline=1;
                measured.outline_width=outlineWidthCount?min(4,max(1,int((outlineWidthSum+outlineWidthCount/2)/outlineWidthCount))):2;
                out[index]=measured;
            }
        }
    }'''


def fit_source_cores(ink: str) -> str:
    """Source-pixel core fitting; never change a recognized token."""
    replacements = (
        (r'''    auto a=color_frame(search[i]);a.detectedWidth=color_frame(detected[i]).width;''', r'''    auto a=color_frame(search[i]);a.detectedWidth=color_frame(detected[i]).width;
    a.detached=!HasSearchFlag(search[i],no_detached_ink_fit);'''),
        (r'''    const bool strict_foreground=HasSearchFlag(search[i],strict_foreground_fit);
    const bool recover_edge_background=strict_foreground && HasSearchFlag(search[i],foreground_band_fit);
''', r'''    // Bound bright cores by their measured colour, rather than intermediate
    // scene pixels above the luma midpoint.
    const bool bright_core=min(c.foreground[0],min(c.foreground[1],c.foreground[2]))>=224 &&
        (77*(c.foreground[0]-c.background[0])+150*(c.foreground[1]-c.background[1])+29*(c.foreground[2]-c.background[2]))/256>=24;
    const int fg_chroma=max(c.foreground[0],max(c.foreground[1],c.foreground[2]))-
                        min(c.foreground[0],min(c.foreground[1],c.foreground[2]));
    const bool chromatic_outlined=c.valid && c.has_outline && fg_chroma>=60;
    const bool strict_requested=HasSearchFlag(search[i],strict_foreground_fit);
    const bool strict_foreground=strict_requested || bright_core || chromatic_outlined;
    const bool recover_edge_background=strict_requested && HasSearchFlag(search[i],foreground_band_fit);
'''),
        (r'''    for (int pass = 0; pass < kOrientedInkMaxPropagationPasses; ++pass) {''', r'''    const int propagation_limit=bright_core?min(kOrientedInkMaxPropagationPasses,max(64,count*2)):64;
    for (int pass = 0; pass < propagation_limit; ++pass) {'''),
        (r'''                    if (gap <= fmax(2.0, a.height * .22)) { top = min(top, rt); bottom = max(bottom, rb); }''', r'''                    if (gap <= fmax(2.0, (mb-mt+1) * step * .3)) { top = min(top, rt); bottom = max(bottom, rb); }'''),
    )
    for old, new in replacements:
        if ink.count(old) != 1:
            raise RuntimeError("Source-core extraction guard changed: " + old[:64])
        ink = ink.replace(old, new, 1)
    return ink

COOPERATIVE_BOXES = r'''
__device__ void boxesOrdered(int i, const float *map, const int *labels, Component *comps, int w, int h, int sw,
                      int sh,bool curved,bool tree)
{
    if (i >= w * h || labels[i] != i || comps[i].n < 9)
        return;
    const auto c = comps[i];
    const float bw = c.u1 - c.u0 + 1, bh = c.v1 - c.v0 + 1;
    if (bw < 3 || bh < 3)
        return;
    float minx = 1e20f, miny = 1e20f, maxx = -1e20f, maxy = -1e20f;
    for (int k = 0; k < 4; ++k)
    {
        const float u = (k == 0 || k == 3) ? c.u0 : c.u1, v = k < 2 ? c.v0 : c.v1;
        const float x = u * c.c - v * c.s, y = u * c.s + v * c.c;
        minx = fminf(minx, x);
        maxx = fmaxf(maxx, x);
        miny = fminf(miny, y);
        maxy = fmaxf(maxy, y);
    }
    float score = 0;
    int samples = 0;
    const int lane=threadIdx.x&31;
    const int x0=max(0,int(floorf(minx))),x1=min(w-1,int(ceilf(maxx)));
    const int y0=max(0,int(floorf(miny))),y1=min(h-1,int(ceilf(maxy)));
    const int width=x1-x0+1,total=width*(y1-y0+1);
    if(tree){
        // A fixed lane-strided order followed by a fixed warp tree. Double
        // partials avoid accumulating long-box float rounding drift; no atomics.
        double partial=0;int number=0;
        for(int index=lane;index<total;index+=32){
            const int x=x0+index%width,y=y0+index/width;
            const float u=x*c.c+y*c.s,v=-x*c.s+y*c.c;
            if(u>=c.u0 && u<=c.u1 && v>=c.v0 && v<=c.v1){partial+=map[y*w+x];++number;}
        }
        for(int step=16;step;step/=2){partial+=__shfl_down_sync(0xffffffffu,partial,step);number+=__shfl_down_sync(0xffffffffu,number,step);}
        score=static_cast<float>(partial);samples=number;
    }else{
    for(int base=0;base<total;base+=32) {
        const int index=base+lane,x=x0+index%width,y=y0+index/width;
        const float u=x*c.c+y*c.s,v=-x*c.s+y*c.c;
        const bool accepted=index<total && u>=c.u0 && u<=c.u1 && v>=c.v0 && v<=c.v1;
        const float value=accepted?map[y*w+x]:0;
        for(int k=0;k<32 && base+k<total;++k) {
            const int take=__shfl_sync(0xffffffffu,int(accepted),k);
            const float next=__shfl_sync(0xffffffffu,value,k);
            if(lane==0 && take){score+=next;++samples;}
        }
    }
    }
    if(lane)return;
    if (!samples || !isfinite(score) || (!curved && score / samples < .4f))
        return;
    const float d = bw * bh * 1.4f / (2 * (bw + bh));
    Quad q{};
    q.score = score / samples;
    for (int k = 0; k < 4; ++k)
    {
        const float u = (k == 0 || k == 3) ? c.u0 - d : c.u1 + d, v = k < 2 ? c.v0 - d : c.v1 + d;
        q.xy[k * 2] = fminf(fmaxf((u * c.c - v * c.s) * sw / w, 0), static_cast<float>(sw));
        q.xy[k * 2 + 1] = fminf(fmaxf((u * c.s + v * c.c) * sh / h, 0), static_cast<float>(sh));
    }
    if (bh > bw * 1.5f)
    {
        Quad old = q;
        for (int k = 0; k < 4; ++k)
        {
            q.xy[k * 2] = old.xy[((k + 3) % 4) * 2];
            q.xy[k * 2 + 1] = old.xy[((k + 3) % 4) * 2 + 1];
        }
    }
    const float qw = hypotf(q.xy[2] - q.xy[0], q.xy[3] - q.xy[1]),
                qh = hypotf(q.xy[6] - q.xy[0], q.xy[7] - q.xy[1]);
    if (qw < 2 || qh < 2)
        return;
    comps[i].score = q.score;
}
__global__ void boxesParallel(const float* map,const int* labels,Component* comps,int w,int h,int sw,int sh,bool curved,bool tree) {
    __shared__ int roots[256];
    __shared__ int count;
    if(!threadIdx.x)count=0;
    __syncthreads();
    const int i=blockIdx.x*256+threadIdx.x;
    if(i<w*h && labels[i]==i && comps[i].n>=9)roots[atomicAdd(&count,1)]=i;
    __syncthreads();
    for(int j=threadIdx.x/32;j<count;j+=8)
        boxesOrdered(roots[j],map,labels,comps,w,h,sw,sh,curved,tree);
}

__device__ int s_root(int* p,int i) {
    int next=atomicOr(p+i,0);
    while(next!=i){
        const int anc=atomicOr(p+next,0);
        atomicMin(p+i,anc);
        i=next;next=anc;
    }
    return i;
}
__device__ void s_join(int* p,int a,int b) {
    for(;;){
        a=s_root(p,a);b=s_root(p,b);
        if(a==b)return;
        const int hi=max(a,b),lo=min(a,b);
        if(atomicCAS(p+hi,hi,lo)==hi)return;
    }
}
__global__ void connectLocal(int* labels,int w,int h) {
    const int lx=threadIdx.x,ly=threadIdx.y,lid=ly*32+lx;
    const int bx=blockIdx.x*32,by=blockIdx.y*8;
    const int x=bx+lx,y=by+ly;
    const bool active=x<w && y<h && labels[y*w+x]>=0;
    const unsigned mask=__ballot_sync(0xffffffffu,active);
    const unsigned zeros=(~mask) & ((1u<<lx)-1u);
    const int run_start=zeros?(32-__clz(zeros)):0;
    __shared__ int p[256];
    __shared__ unsigned occupancy[8];
    if(lx==0)occupancy[ly]=mask;
    p[lid]=active?(ly*32+run_start):-1;
    __syncthreads();
    if(active && ly>0){
        const int up=(ly-1)*32+lx;
        const unsigned above=occupancy[ly-1];
        const unsigned bit=1u<<lx;
        const bool up_left=above & (bit>>1);
        const bool up_here=above & bit;
        if(lx==run_start && up_left)s_join(p,lid,up-1);
        if(up_here && (lx==run_start || !up_left))s_join(p,lid,up);
        if((above & (bit<<1)) && !up_here)s_join(p,lid,up+1);
    }
    __syncthreads();
    if(active){
        const int lr=s_root(p,lid);
        labels[y*w+x]=(by+(lr>>5))*w+(bx+(lr&31));
    }
}
__global__ void statusAndConnectLocal(const float* map,int* labels,Component* comps,int w,int h,DetectionStatus* status,int* root_count) {
    const int lx=threadIdx.x,ly=threadIdx.y,lid=ly*32+lx;
    if(root_count && blockIdx.x==0 && blockIdx.y==0 && lid==0)*root_count=0;
    const int bx=blockIdx.x*32,by=blockIdx.y*8;
    const int x=bx+lx,y=by+ly;
    const bool in=x<w && y<h;
    const float value=in?map[y*w+x]:0.0f;
    const bool invalid=in && (!isfinite(value) || value<0.0f || value>1.0001f);
    const bool above=in && !invalid && value>0.2f;
    float vmax=(in && !invalid)?value:0.0f;
    const unsigned inv_mask=__ballot_sync(0xffffffffu,invalid);
    const int warp_above=__popc(__ballot_sync(0xffffffffu,above));
    for(int d=16;d;d>>=1)vmax=fmaxf(vmax,__shfl_down_sync(0xffffffffu,vmax,d));
    __shared__ int s_above[8],s_inv[8];
    __shared__ float s_max[8];
    if(lx==0){s_above[ly]=warp_above;s_max[ly]=vmax;s_inv[ly]=inv_mask!=0;}
    const bool active=in && isfinite(value) && value>.2f;
    const unsigned mask=__ballot_sync(0xffffffffu,active);
    const unsigned zeros=(~mask) & ((1u<<lx)-1u);
    const int run_start=zeros?(32-__clz(zeros)):0;
    __shared__ int p[256];
    __shared__ unsigned occupancy[8];
    if(lx==0)occupancy[ly]=mask;
    p[lid]=active?(ly*32+run_start):-1;
    __syncthreads();
    if(lid==0){
        int block_above=0,any_inv=0;float block_max=0.0f;
        for(int k=0;k<8;++k){block_above+=s_above[k];any_inv|=s_inv[k];block_max=fmaxf(block_max,s_max[k]);}
        if(any_inv)atomicExch(&status->invalid_probability,1);
        if(block_above)atomicAdd(&status->above_threshold,block_above);
        if(block_max>0.0f)atomicMax(reinterpret_cast<unsigned*>(&status->maximum),__float_as_uint(block_max));
    }
    if(active && ly>0){
        const int up=(ly-1)*32+lx;
        const unsigned above_occ=occupancy[ly-1];
        const unsigned bit=1u<<lx;
        const bool up_left=above_occ & (bit>>1);
        const bool up_here=above_occ & bit;
        if(lx==run_start && up_left)s_join(p,lid,up-1);
        if(up_here && (lx==run_start || !up_left))s_join(p,lid,up);
        if((above_occ & (bit<<1)) && !up_here)s_join(p,lid,up+1);
    }
    __syncthreads();
    if(in){
        if(active){
            const int lr=s_root(p,lid);
            const int g=(by+(lr>>5))*w+(bx+(lr&31));
            labels[y*w+x]=g;
            if(lr==lid){
                Component c{};
                c.u0=c.v0=1e20f;
                c.u1=c.v1=-1e20f;
                comps[g]=c;
            }
        }else{
            labels[y*w+x]=-1;
        }
    }
}
__global__ void connectBorder(int* labels,int w,int h) {
    const int bx=blockIdx.x*32,by=blockIdx.y*8;
    const int tid=threadIdx.x;
    if(tid<32){
        const int x=bx+tid;
        const bool active=by>0 && x<w && atomicOr(labels+by*w+x,0)>=0;
        const unsigned mask=__ballot_sync(0xffffffffu,active);
        const unsigned zeros=(~mask) & ((1u<<tid)-1u);
        const int run_start=zeros?(32-__clz(zeros)):0;
        if(active){
            const int i=by*w+x;
            const bool up_l=x>0 && atomicOr(labels+i-w-1,0)>=0;
            const bool up_m=atomicOr(labels+i-w,0)>=0;
            const bool up_r=x+1<w && atomicOr(labels+i-w+1,0)>=0;
            if(tid==run_start && up_l)join(labels,i,i-w-1);
            if(up_m && (tid==run_start || !up_l))join(labels,i,i-w);
            if(up_r && !up_m)join(labels,i,i-w+1);
        }
    }else{
        const int ly=tid-32;
        const int y=by+ly;
        const bool active=ly<8 && bx>0 && y<h && atomicOr(labels+y*w+bx,0)>=0;
        const unsigned mask=__ballot_sync(0xffffffffu,active);
        const unsigned zeros=(~mask) & ((1u<<ly)-1u);
        const int run_start=zeros?(32-__clz(zeros)):0;
        if(active){
            const int i=y*w+bx;
            const bool lt_u=y>0 && atomicOr(labels+i-w-1,0)>=0;
            const bool lt_m=atomicOr(labels+i-1,0)>=0;
            const bool lt_d=y+1<h && atomicOr(labels+i+w-1,0)>=0;
            if(ly==run_start && lt_u)join(labels,i,i-w-1);
            if(lt_m && (ly==run_start || !lt_u))join(labels,i,i-1);
            if(lt_d && !lt_m)join(labels,i,i+w-1);
        }
    }
}
__global__ void momentsFast(int* labels,Component* comps,int w,int h,int* root_list,int root_cap) {
    const int i=blockIdx.x*blockDim.x+threadIdx.x;
    const bool active=i<w*h && atomicOr(labels+i,0)>=0;
    int r=-1;
    if(active){
        r=root(labels,i);
        atomicMin(labels+i,r);
        if(i==r && root_list){
            const int slot=atomicAdd(root_list+root_cap,1);
            if(slot<root_cap)root_list[slot]=r;
        }
    }
    const long long x=active?((i%w)-(r%w)):0LL,y=active?((i/w)-(r/w)):0LL;
    int cn=active?1:0;
    long long sx=x,sy=y,sxx=x*x,syy=y*y,sxy=x*y;
    const int lane=threadIdx.x&31;
    const int prev_r=__shfl_up_sync(0xffffffffu,r,1);
    const unsigned heads=__ballot_sync(0xffffffffu,lane==0 || r!=prev_r);
    const unsigned low_mask=lane==31?0xffffffffu:((1u<<(lane+1))-1u);
    const int seg_start=31-__clz(heads & low_mask);
    const unsigned heads_gt=heads & ~low_mask;
    const int seg_end=heads_gt?(__ffs(heads_gt)-1):32;
    const int k=lane-seg_start;
    for(int d=1;d<32;d<<=1){
        const int ncn=__shfl_down_sync(0xffffffffu,cn,d);
        const long long nx=__shfl_down_sync(0xffffffffu,sx,d);
        const long long ny=__shfl_down_sync(0xffffffffu,sy,d);
        const long long nxx=__shfl_down_sync(0xffffffffu,sxx,d);
        const long long nyy=__shfl_down_sync(0xffffffffu,syy,d);
        const long long nxy=__shfl_down_sync(0xffffffffu,sxy,d);
        if((k & ((d<<1)-1))==0 && lane+d<seg_end){
            cn+=ncn;sx+=nx;sy+=ny;sxx+=nxx;syy+=nyy;sxy+=nxy;
        }
    }
    if(active && k==0){
        atomicAdd(&comps[r].n,cn);
        atomicAdd(reinterpret_cast<unsigned long long*>(&comps[r].x),static_cast<unsigned long long>(sx));
        atomicAdd(reinterpret_cast<unsigned long long*>(&comps[r].y),static_cast<unsigned long long>(sy));
        atomicAdd(reinterpret_cast<unsigned long long*>(&comps[r].xx),static_cast<unsigned long long>(sxx));
        atomicAdd(reinterpret_cast<unsigned long long*>(&comps[r].yy),static_cast<unsigned long long>(syy));
        atomicAdd(reinterpret_cast<unsigned long long*>(&comps[r].xy),static_cast<unsigned long long>(sxy));
    }
}
__global__ void axesFromRoots(Component* comps,int n,const int* root_list,int root_cap,const int* labels=nullptr) {
    const int cnt=root_list[root_cap];
    const int tid=blockIdx.x*blockDim.x+threadIdx.x;
    if(cnt<=root_cap){
        if(tid>=cnt)return;
        const int i=root_list[tid];
        if(comps[i].n<9)return;
        auto& c=comps[i];
        const double count=c.n,x=c.x,y=c.y;
        const double a=.5*atan2(2*(c.xy-x*y/count),c.xx-x*x/count-c.yy+y*y/count);
        c.c=static_cast<float>(cos(a));c.s=static_cast<float>(sin(a));
    }else{
        for(int i=tid;i<n;i+=gridDim.x*blockDim.x){
            if(labels && labels[i]!=i){comps[i].n=0;comps[i].score=0;continue;}
            if(comps[i].n<9)continue;
            auto& c=comps[i];
            const double count=c.n,x=c.x,y=c.y;
            const double a=.5*atan2(2*(c.xy-x*y/count),c.xx-x*x/count-c.yy+y*y/count);
            c.c=static_cast<float>(cos(a));c.s=static_cast<float>(sin(a));
        }
    }
}
__global__ void extentsFast(const int* labels,Component* comps,int w,int h) {
    const int i=blockIdx.x*blockDim.x+threadIdx.x;
    int r=-1;
    bool active=false;
    float u0=1e20f,u1=-1e20f,v0=1e20f,v1=-1e20f;
    if(i<w*h && labels[i]>=0){
        const int cand=labels[i];
        if(comps[cand].n>=9){
            r=cand;active=true;
            const float cc=comps[r].c,ss=comps[r].s;
            const float x=static_cast<float>(i%w),y=static_cast<float>(i/w);
            u0=u1=x*cc+y*ss;v0=v1=-x*ss+y*cc;
        }
    }
    const int lane=threadIdx.x&31;
    const int prev_r=__shfl_up_sync(0xffffffffu,r,1);
    const unsigned heads=__ballot_sync(0xffffffffu,lane==0 || r!=prev_r);
    const unsigned low_mask=lane==31?0xffffffffu:((1u<<(lane+1))-1u);
    const int seg_start=31-__clz(heads & low_mask);
    const unsigned heads_gt=heads & ~low_mask;
    const int seg_end=heads_gt?(__ffs(heads_gt)-1):32;
    const int k=lane-seg_start;
    for(int d=1;d<32;d<<=1){
        const float nu0=__shfl_down_sync(0xffffffffu,u0,d);
        const float nu1=__shfl_down_sync(0xffffffffu,u1,d);
        const float nv0=__shfl_down_sync(0xffffffffu,v0,d);
        const float nv1=__shfl_down_sync(0xffffffffu,v1,d);
        if((k & ((d<<1)-1))==0 && lane+d<seg_end){
            u0=fminf(u0,nu0);u1=fmaxf(u1,nu1);v0=fminf(v0,nv0);v1=fmaxf(v1,nv1);
        }
    }
    if(active && k==0){
        amin(&comps[r].u0,u0);amax(&comps[r].u1,u1);amin(&comps[r].v0,v0);amax(&comps[r].v1,v1);
    }
}
__device__ void boxesCoop(int i,const float* map,Component* comps,int w,int h,int sw,int sh,bool curved,int lane,int warp,double* warp_partial,int* warp_number) {
    const auto c=comps[i];
    const float bw=c.u1-c.u0+1,bh=c.v1-c.v0+1;
    float minx=1e20f,miny=1e20f,maxx=-1e20f,maxy=-1e20f;
    for(int k=0;k<4;++k){
        const float u=(k==0||k==3)?c.u0:c.u1,v=k<2?c.v0:c.v1;
        const float x=u*c.c-v*c.s,y=u*c.s+v*c.c;
        minx=fminf(minx,x);maxx=fmaxf(maxx,x);miny=fminf(miny,y);maxy=fmaxf(maxy,y);
    }
    const int x0=max(0,int(floorf(minx))),x1=min(w-1,int(ceilf(maxx)));
    const int y0=max(0,int(floorf(miny))),y1=min(h-1,int(ceilf(maxy)));
    const int width=x1-x0+1,x_chunks=(width+31)>>5,total_chunks=(y1-y0+1)*x_chunks;
    double partial=0.0;int number=0;
    for(int ch=warp;ch<total_chunks;ch+=8){
        const int y=y0+ch/x_chunks;
        const int x=x0+(ch%x_chunks)*32+lane;
        const float u=fmaf(c.c,static_cast<float>(x),__fmul_rn(c.s,static_cast<float>(y)));
        const float v=fmaf(c.s,-static_cast<float>(x),__fmul_rn(c.c,static_cast<float>(y)));
        if(x<=x1 && u>=c.u0 && u<=c.u1 && v>=c.v0 && v<=c.v1){partial+=map[y*w+x];++number;}
    }
    for(int step=16;step;step>>=1){
        partial+=__shfl_down_sync(0xffffffffu,partial,step);
        number+=__shfl_down_sync(0xffffffffu,number,step);
    }
    if(!lane){warp_partial[warp]=partial;warp_number[warp]=number;}
    __syncthreads();
    if(!threadIdx.x){
        double sum=0.0;int samples=0;
        for(int k=0;k<8;++k){sum+=warp_partial[k];samples+=warp_number[k];}
        const float score=static_cast<float>(sum);
        if(samples && isfinite(score) && (curved || score/samples>=.4f)){
            const float d=bw*bh*1.4f/(2*(bw+bh));
            Quad q{};q.score=score/samples;
            for(int k=0;k<4;++k){
                const float u=(k==0||k==3)?c.u0-d:c.u1+d,v=k<2?c.v0-d:c.v1+d;
                const float x_proj=__fsub_rn(__fmul_rn(u,c.c),__fmul_rn(v,c.s));
                const float y_proj=fmaf(v,c.c,__fmul_rn(u,c.s));
                q.xy[k*2]=fminf(fmaxf(x_proj*sw/w,0),static_cast<float>(sw));
                q.xy[k*2+1]=fminf(fmaxf(y_proj*sh/h,0),static_cast<float>(sh));
            }
            if(bh>bw*1.5f){
                Quad old=q;
                for(int k=0;k<4;++k){q.xy[k*2]=old.xy[((k+3)%4)*2];q.xy[k*2+1]=old.xy[((k+3)%4)*2+1];}
            }
            const float qw=hypotf(q.xy[2]-q.xy[0],q.xy[3]-q.xy[1]),qh=hypotf(q.xy[6]-q.xy[0],q.xy[7]-q.xy[1]);
            if(qw>=2 && qh>=2)comps[i].score=q.score;
        }
    }
    __syncthreads();
}
__global__ void boxesFromRoots(const float* map,const int* labels,Component* comps,int w,int h,int sw,int sh,bool curved,bool tree,const int* root_list,int root_cap) {
    const int cnt=root_list[root_cap];
    const int lane=threadIdx.x&31,warp=threadIdx.x>>5;
    if(cnt<=root_cap){
        __shared__ double warp_partial[8];
        __shared__ int warp_number[8];
        if(cnt<=gridDim.x){
            for(int idx=blockIdx.x;idx<cnt;idx+=gridDim.x){
                const int i=root_list[idx];
                if(comps[i].n<9)continue;
                const auto c=comps[i];
                const float bw=c.u1-c.u0+1,bh=c.v1-c.v0+1;
                if(bw<3 || bh<3)continue;
                if(!tree){
                    if(!warp)boxesOrdered(i,map,labels,comps,w,h,sw,sh,curved,false);
                    __syncthreads();
                    continue;
                }
                boxesCoop(i,map,comps,w,h,sw,sh,curved,lane,warp,warp_partial,warp_number);
            }
        }else{
            __shared__ int big_roots[256];
            __shared__ int big_count;
            if(!threadIdx.x)big_count=0;
            __syncthreads();
            for(int idx=blockIdx.x*8+warp;idx<cnt;idx+=gridDim.x*8){
                const int i=root_list[idx];
                if(comps[i].n<9)continue;
                const auto c=comps[i];
                const float bw=c.u1-c.u0+1,bh=c.v1-c.v0+1;
                if(bw<3 || bh<3)continue;
                float minx=1e20f,miny=1e20f,maxx=-1e20f,maxy=-1e20f;
                for(int k=0;k<4;++k){
                    const float u=(k==0||k==3)?c.u0:c.u1,v=k<2?c.v0:c.v1;
                    const float x=u*c.c-v*c.s,y=u*c.s+v*c.c;
                    minx=fminf(minx,x);maxx=fmaxf(maxx,x);miny=fminf(miny,y);maxy=fmaxf(maxy,y);
                }
                const int x0=max(0,int(floorf(minx))),x1=min(w-1,int(ceilf(maxx)));
                const int y0=max(0,int(floorf(miny))),y1=min(h-1,int(ceilf(maxy)));
                const int width=x1-x0+1,total=width*(y1-y0+1);
                if(tree && total>2048){
                    int slot=256;
                    if(!lane)slot=atomicAdd(&big_count,1);
                    slot=__shfl_sync(0xffffffffu,slot,0);
                    if(slot<256){
                        if(!lane)big_roots[slot]=i;
                        continue;
                    }
                }
                float score=0;int samples=0;
                if(tree){
                    double partial=0;int number=0;
                    for(int index=lane;index<total;index+=32){
                        const int x=x0+index%width,y=y0+index/width;
                        const float u=x*c.c+y*c.s,v=-x*c.s+y*c.c;
                        if(u>=c.u0 && u<=c.u1 && v>=c.v0 && v<=c.v1){partial+=map[y*w+x];++number;}
                    }
                    for(int step=16;step;step/=2){
                        partial+=__shfl_down_sync(0xffffffffu,partial,step);
                        number+=__shfl_down_sync(0xffffffffu,number,step);
                    }
                    score=static_cast<float>(partial);samples=number;
                }else{
                    for(int base=0;base<total;base+=32){
                        const int index=base+lane,x=x0+index%width,y=y0+index/width;
                        const float u=x*c.c+y*c.s,v=-x*c.s+y*c.c;
                        const bool accepted=index<total && u>=c.u0 && u<=c.u1 && v>=c.v0 && v<=c.v1;
                        const float value=accepted?map[y*w+x]:0;
                        for(int k=0;k<32 && base+k<total;++k){
                            const int take=__shfl_sync(0xffffffffu,int(accepted),k);
                            const float next=__shfl_sync(0xffffffffu,value,k);
                            if(!lane && take){score+=next;++samples;}
                        }
                    }
                }
                if(!lane && samples && isfinite(score) && (curved || score/samples>=.4f)){
                    const float d=bw*bh*1.4f/(2*(bw+bh));
                    Quad q{};q.score=score/samples;
                    for(int k=0;k<4;++k){
                        const float u=(k==0||k==3)?c.u0-d:c.u1+d,v=k<2?c.v0-d:c.v1+d;
                        q.xy[k*2]=fminf(fmaxf((u*c.c-v*c.s)*sw/w,0),static_cast<float>(sw));
                        q.xy[k*2+1]=fminf(fmaxf((u*c.s+v*c.c)*sh/h,0),static_cast<float>(sh));
                    }
                    if(bh>bw*1.5f){
                        Quad old=q;
                        for(int k=0;k<4;++k){q.xy[k*2]=old.xy[((k+3)%4)*2];q.xy[k*2+1]=old.xy[((k+3)%4)*2+1];}
                    }
                    const float qw=hypotf(q.xy[2]-q.xy[0],q.xy[3]-q.xy[1]),qh=hypotf(q.xy[6]-q.xy[0],q.xy[7]-q.xy[1]);
                    if(qw>=2 && qh>=2)comps[i].score=q.score;
                }
            }
            __syncthreads();
            const int nb=min(big_count,256);
            for(int b=0;b<nb;++b)
                boxesCoop(big_roots[b],map,comps,w,h,sw,sh,curved,lane,warp,warp_partial,warp_number);
        }
    }else{
        __shared__ int s_roots[256];
        __shared__ int s_count;
        const int total_pixels=w*h;
        for(int base=blockIdx.x*256;base<total_pixels;base+=gridDim.x*256){
            if(!threadIdx.x)s_count=0;
            __syncthreads();
            const int i=base+threadIdx.x;
            if(i<total_pixels && labels[i]==i && comps[i].n>=9)s_roots[atomicAdd(&s_count,1)]=i;
            __syncthreads();
            for(int j=warp;j<s_count;j+=8)
                boxesOrdered(s_roots[j],map,labels,comps,w,h,sw,sh,curved,tree);
            __syncthreads();
        }
    }
}
__device__ void writeQuad(const Component& comp,int i,int w,int h,int sw,int sh,Quad& dst) {
    const Component c=comp;
    const float bw=c.u1-c.u0+1,bh=c.v1-c.v0+1;
    const float d=bw*bh*1.4f/(2*(bw+bh));
    Quad q{};q.score=c.score;
    for(int k=0;k<4;++k){
        const float u=(k==0||k==3)?c.u0-d:c.u1+d,v=k<2?c.v0-d:c.v1+d;
        const float x_proj=__fsub_rn(__fmul_rn(u,c.c),__fmul_rn(v,c.s));
        const float y_proj=fmaf(v,c.c,__fmul_rn(u,c.s));
        q.xy[k*2]=fminf(fmaxf(x_proj*sw/w,0),static_cast<float>(sw));
        q.xy[k*2+1]=fminf(fmaxf(y_proj*sh/h,0),static_cast<float>(sh));
    }
    if(bh>bw*1.5f){
        const auto old=q;
        for(int k=0;k<4;++k){q.xy[k*2]=old.xy[((k+3)%4)*2];q.xy[k*2+1]=old.xy[((k+3)%4)*2+1];}
    }
    const float qw=hypotf(q.xy[2]-q.xy[0],q.xy[3]-q.xy[1]),qh=hypotf(q.xy[6]-q.xy[0],q.xy[7]-q.xy[1]);
    q.validWidth=max(1,static_cast<int>(ceilf(48*qw/fmaxf(qh,1))));
    q.componentRoot=i;
    dst=q;
}
__global__ void emitFromRoots(const Component* comps,int w,int h,int sw,int sh,const int* root_list,int root_cap,Quad* quads,int* count) {
    const int cnt=root_list[root_cap];
    const int t=threadIdx.x;
    if(cnt<=root_cap){
        __shared__ int elig[4096];
        __shared__ int num_elig;
        if(!t)num_elig=0;
        __syncthreads();
        for(int idx=t;idx<cnt;idx+=256){
            const int r=root_list[idx];
            if(comps[r].score>0)elig[atomicAdd(&num_elig,1)]=r;
        }
        __syncthreads();
        const int n=num_elig;
        if(!t)*count=n;
        if(!n)return;
        int pow2=1;while(pow2<n)pow2<<=1;
        for(int idx=n+t;idx<pow2;idx+=256)elig[idx]=0x7fffffff;
        __syncthreads();
        for(int k=2;k<=pow2;k<<=1){
            for(int j=k>>1;j>0;j>>=1){
                for(int idx=t;idx<pow2;idx+=256){
                    const int ixj=idx^j;
                    if(ixj>idx){
                        const int a=elig[idx],b=elig[ixj];
                        const bool asc=(idx & k)==0;
                        if(asc?(a>b):(a<b)){elig[idx]=b;elig[ixj]=a;}
                    }
                }
                __syncthreads();
            }
        }
        if(t<min(n,128))writeQuad(comps[elig[t]],elig[t],w,h,sw,sh,quads[t]);
    }else{
        __shared__ int warpCounts[8],s_next;
        int total=0;
        const int n=w*h;
        for(int base=0;base<n;base+=256){
            const int i=base+t;
            const bool eligible=i<n && comps[i].score>0;
            const int mask=__ballot_sync(0xffffffffu,eligible);
            const int lane=t&31,warp=t>>5;
            if(!lane)warpCounts[warp]=__popc(mask);
            __syncthreads();
            int rank=__popc(mask & ((1u<<lane)-1u));
            for(int wi=0;wi<warp;++wi)rank+=warpCounts[wi];
            const int idx=total+rank;
            if(eligible && idx<128)writeQuad(comps[i],i,w,h,sw,sh,quads[idx]);
            if(t==255)s_next=total+rank+eligible;
            __syncthreads();
            total=s_next;
        }
        if(!t)*count=total;
    }
}


'''

def refine_fitted_edges(ink: str) -> str:
    # After every gate has passed on the sample grid, refine Fitted word edges
    # in parallel across boundary samples:
    # 1. Exact 4-corner local Jacobian mapping for every orientation and small
    #    warp, removing orientedPixel's floor-phase inset on leading edges and
    #    mapping trailing edges consistently across all fits (so clean binary
    #    glyphs stay bit-identical under strict foreground-band retries).
    # 2. For step>1 grids, march outward at full resolution through contiguous
    #    midpoint ink (at most step-1 pixels), guarded by inkBits/reach against
    #    entering rejected exterior components.
    # 3. For fits without an explicit strict_foreground_fit request
    #    (!strict_requested, covering both polarities, bright_core, and clean
    #    reading_fallback fits), extend each side by 1 px when a 4-adjacent
    #    >=25% contrast, colour-validated (linear bg..fg blend or horizontal
    #    ClearType subpixel fringe), non-exterior AA fringe pixel touches a
    #    retained anchor (inkAt, or under bright_core a retained >=50% contrast
    #    stroke pixel).
    # 4. For step==1 bright_core fits without strict_foreground_fit, reclaim
    #    retained midpoint-contrast anti-aliased stroke pixels that color_policy::Compatible
    #    dropped (horizontal walk bridging <=2-px inter-letter gaps, then vertical walk
    #    with strictly contiguous top and <=1-px descender gap when detached marks are allowed).
    # Trailing edges use exact Jacobian pixel boundary + fixed outward allowance (0.4 px).
    # Edges that cleared the one-pixel vertical clip margin preserve it.
    replacements = (
        ("    __shared__ int coreTop,coreBottom,", "    __shared__ int refineFit,edgeL,edgeR,edgeT,edgeB;\n    __shared__ int coreTop,coreBottom,"),
        ("        out[i] = {0, 0, 0, 0, 0};\n", "        out[i] = {0, 0, 0, 0, 0};\n        refineFit = 0;\n"),
        ("            out[i].reason = OrientedFitReason::Fitted;\n", "            out[i].reason = OrientedFitReason::Fitted;\n"
         "            refineFit = 1; edgeL = edgeT = 0x7fffffff; edgeR = edgeB = -0x7fffffff;\n"),
    )
    for old, new in replacements:
        if ink.count(old) != 1:
            raise RuntimeError("Fitted-edge refinement guard changed: " + old[:64])
        ink = ink.replace(old, new, 1)
    tail = r'''
    __syncthreads();
    if (!refineFit) return;
    {
        constexpr double fixed = 256.0;
        constexpr double trailingPad = 0.4;
        const int fl = (77 * c.foreground[0] + 150 * c.foreground[1] + 29 * c.foreground[2]) / 256;
        const int bl = (77 * c.background[0] + 150 * c.background[1] + 29 * c.background[2]) / 256;
        const int delta = polarity ? (bl - fl) : (fl - bl);
        const color_policy::Rgb foreground{{c.foreground[0], c.foreground[1], c.foreground[2]}};
        const auto inside = [&](int du, int dv) { return du >= 0 && dv >= 0 && du < a.width && dv < a.height; };
        const auto retainedBit = [&](int gu, int gv) {
            const int k = gv * columns + gu;
            if (!(inkBits[k / 32] & (1u << (k % 32)))) return false;
            const unsigned labels = (reach[k / 5] >> ((k % 5) * 6)) & 63u;
            const unsigned sides = labels & 15u;
            return ((labels & 16u) || sides == 0) && (sides & 3) != 3 && (sides & 12) != 12;
        };
        const auto exteriorCell = [&](int gu, int gv) {
            if (gu < 0 || gv < 0 || gu >= columns || gv >= count) return false;
            const int k = gv * columns + gu;
            return (inkBits[k / 32] & (1u << (k % 32))) && !retainedBit(gu, gv);
        };
        const auto contrastAtLeast = [&](const unsigned char* px, int denom) {
            const int v = luma(px);
            const int dv = polarity ? (bl - v) : (v - bl);
            return delta > 0 && dv * denom >= delta;
        };
        const auto colorOk = [&](const unsigned char* px, bool allowClearType) {
            if (fl == bl) return false;
            for (int ch = 0; ch < 3; ++ch) {
                const int lo = min(c.background[ch], c.foreground[ch]) - 24;
                const int hi = max(c.background[ch], c.foreground[ch]) + 24;
                const int pv = int(px[2 - ch]);
                if (pv < lo || pv > hi) return false;
            }
            const int v = luma(px);
            const double alpha = fmax(0.0, fmin(1.0, double(v - bl) / double(fl - bl)));
            const double d0 = double(c.foreground[0] - c.background[0]);
            const double d1 = double(c.foreground[1] - c.background[1]);
            const double d2 = double(c.foreground[2] - c.background[2]);
            const double e0 = double(px[2]) - (double(c.background[0]) + alpha * d0);
            const double e1 = double(px[1]) - (double(c.background[1]) + alpha * d1);
            const double e2 = double(px[0]) - (double(c.background[2]) + alpha * d2);
            if (fabs(e0) <= 32.0 && fabs(e1) <= 32.0 && fabs(e2) <= 32.0) return true;
            if (!allowClearType || fabs(e1) > 28.0) return false;
            // ClearType LCD subpixel fringe model on screen-horizontal edges:
            // R and B shift symmetrically (+s, -s) around G coverage with |s| <= 0.38.
            const double denom = d0 * d0 + d2 * d2;
            if (denom < 1.0) return false;
            const double s = fmax(-0.38, fmin(0.38, (e0 * d0 - e2 * d2) / denom));
            const double ag = fmax(0.0, fmin(1.0, alpha - s * (77.0 * d0 - 29.0 * d2) / (256.0 * double(fl - bl))));
            const double ar = fmax(0.0, fmin(1.0, ag + s));
            const double ab = fmax(0.0, fmin(1.0, ag - s));
            return fabs(double(px[2]) - (double(c.background[0]) + ar * d0)) <= 28.0 &&
                   fabs(double(px[1]) - (double(c.background[1]) + ag * d1)) <= 28.0 &&
                   fabs(double(px[0]) - (double(c.background[2]) + ab * d2)) <= 28.0;
        };
        const auto anchor = [&](int iu, int iv, bool allowClearType) {
            if (inkAt(iu, iv)) return true;
            if (strict_requested || !strict_foreground || !retainedBit(iu, iv)) return false;
            const auto px = orientedPixel(image, a, double(iu) * step, double(iv) * step);
            return px && contrastAtLeast(px, 2) && colorOk(px, allowClearType);
        };
        const auto fullInk = [&](int du, int dv) {
            if (!inside(du, dv)) return false;
            if (du % step == 0 && dv % step == 0) {
                const int gu = du / step, gv = dv / step;
                if (gu < columns && gv < count && exteriorCell(gu, gv)) return false;
            }
            const auto px = orientedPixel(image, a, double(du), double(dv));
            if (!px) return false;
            const int v = luma(px);
            if (!(polarity ? v < threshold : v > threshold)) return false;
            return !strict_foreground || color_policy::Compatible(px, foreground);
        };
        const auto fringeAt = [&](int du, int dv, bool allowClearType) {
            if (strict_requested || chromatic_outlined || !inside(du, dv)) return false;
            if (du % step == 0 && dv % step == 0) {
                const int gu = du / step, gv = dv / step;
                if (gu >= 0 && gv >= 0 && gu < columns && gv < count) {
                    const int k = gv * columns + gu;
                    if (inkBits[k / 32] & (1u << (k % 32))) {
                        if (!strict_foreground || !retainedBit(gu, gv)) return false;
                    }
                }
            }
            const auto px = orientedPixel(image, a, double(du), double(dv));
            return px && contrastAtLeast(px, 4) && colorOk(px, allowClearType);
        };
        if (bright_core && !strict_requested && step == 1) {
            const bool allowCtH = fabs(a.ux) >= fabs(a.uy);
            const bool allowCtV = fabs(a.vx) >= fabs(a.vy);
            const auto brightMid = [&](int iu, int iv, bool allowClearType) {
                if (!retainedBit(iu, iv)) return false;
                const auto px = orientedPixel(image, a, double(iu), double(iv));
                return px && (color_policy::Compatible(px, foreground) || colorOk(px, allowClearType));
            };
            const int hlim = min(64, max(3, bottom - top + 1));
            const int lSpan = min(hlim, left), rSpan = min(hlim, columns - 1 - right);
            if (lSpan > 0 || rSpan > 0) {
                if (t < 128) rows[t] = 0;
                __syncthreads();
                const int bodyH = bottom - top + 1;
                for (int k = t; k < (lSpan + rSpan) * bodyH; k += 256) {
                    const int strip = k / bodyH, iv = top + k % bodyH;
                    const int iu = strip < lSpan ? (left - 1 - strip) : (right + 1 + (strip - lSpan));
                    const int slot = strip < lSpan ? strip : (64 + strip - lSpan);
                    if (brightMid(iu, iv, allowCtH)) atomicOr(rows + slot, 1);
                }
                __syncthreads();
                if (!t) {
                    int gap = 0, nl = left, nr = right;
                    for (int d = 0; d < lSpan; ++d) {
                        if (rows[d]) { nl = left - 1 - d; gap = 0; }
                        else if (++gap > 2) break;
                    }
                    gap = 0;
                    for (int d = 0; d < rSpan; ++d) {
                        if (rows[64 + d]) { nr = right + 1 + d; gap = 0; }
                        else if (++gap > 2) break;
                    }
                    left = nl; right = nr;
                }
                __syncthreads();
            }
            const int vlim = min(64, max(2, (bottom - top + 1) / 2));
            const int tSpan = min(vlim, top), bSpan = min(vlim, count - 1 - bottom);
            if (tSpan > 0 || bSpan > 0) {
                if (t < 128) rows[t] = 0;
                __syncthreads();
                const int bodyW = right - left + 1;
                for (int k = t; k < (tSpan + bSpan) * bodyW; k += 256) {
                    const int strip = k / bodyW, iu = left + k % bodyW;
                    const int iv = strip < tSpan ? (top - 1 - strip) : (bottom + 1 + (strip - tSpan));
                    const int slot = strip < tSpan ? strip : (64 + strip - tSpan);
                    if (brightMid(iu, iv, allowCtV)) atomicOr(rows + slot, 1);
                }
                __syncthreads();
                if (!t) {
                    int nt = top, nb = bottom;
                    for (int d = 0; d < tSpan; ++d) {
                        if (rows[d]) nt = top - 1 - d;
                        else break;
                    }
                    int gap = 0;
                    const int maxGapB = a.detached ? 1 : 0;
                    for (int d = 0; d < bSpan; ++d) {
                        if (rows[64 + d]) { nb = bottom + 1 + d; gap = 0; }
                        else if (++gap > maxGapB) break;
                    }
                    top = nt; bottom = nb;
                }
                __syncthreads();
            }
        }
        const int rowsSpan = bottom - top + 1, colsSpan = right - left + 1;
        for (int k = t; k < 2 * (rowsSpan + colsSpan); k += 256) {
            int edge, iu, iv;
            if (k < rowsSpan) { edge = 0; iu = left; iv = top + k; }
            else if (k < 2 * rowsSpan) { edge = 1; iu = right; iv = top + k - rowsSpan; }
            else if (k < 2 * rowsSpan + colsSpan) { edge = 2; iu = left + k - 2 * rowsSpan; iv = top; }
            else { edge = 3; iu = left + k - 2 * rowsSpan - colsSpan; iv = bottom; }
            const bool allowClearType = (edge < 2) ? (fabs(a.ux) >= fabs(a.uy)) : (fabs(a.vx) >= fabs(a.vy));
            if (!anchor(iu, iv, allowClearType)) continue;
            const int ddu = edge == 0 ? -1 : edge == 1 ? 1 : 0, ddv = edge == 2 ? -1 : edge == 3 ? 1 : 0;
            const bool neighborExterior = exteriorCell(iu + ddu, iv + ddv);
            int du = iu * step, dv = iv * step;
            if (step > 1 && !neighborExterior) {
                for (int m = 1; m < step && fullInk(du + ddu, dv + ddv); ++m) { du += ddu; dv += ddv; }
            }
            if (!neighborExterior && fringeAt(du + ddu, dv + ddv, allowClearType)) { du += ddu; dv += ddv; }
            // The reached pixel, exactly as orientedPixel samples it.
            const double u = du, v = dv;
            const double f = __dmul_rn(__ddiv_rn(u, a.width), __ddiv_rn(v, a.height));
            const double px = __dadd_rn(__dadd_rn(__dadd_rn(a.ox, __dmul_rn(u, a.ux)), __dmul_rn(v, a.vx)), __dmul_rn(a.warpX, f));
            const double py = __dadd_rn(__dadd_rn(__dadd_rn(a.oy, __dmul_rn(u, a.uy)), __dmul_rn(v, a.vy)), __dmul_rn(a.warpY, f));
            if (!(px >= 0 && py >= 0 && px < image.width && py < image.height)) continue;
            const double jxu = a.ux + a.warpX * v / (a.width * a.height), jxv = a.vx + a.warpX * u / (a.width * a.height);
            const double jyu = a.uy + a.warpY * v / (a.width * a.height), jyv = a.vy + a.warpY * u / (a.width * a.height);
            const double det = jxu * jyv - jxv * jyu;
            if (!(fabs(det) >= .5)) continue;
            double low = 1e300, high = -1e300;
            for (int corner = 0; corner < 4; ++corner) {
                const double ex = floor(px) + (corner & 1) - px, ey = floor(py) + (corner >> 1) - py;
                const double cu = u + (jyv * ex - jxv * ey) / det, cv = v + (-jyu * ex + jxu * ey) / det;
                const double along = edge < 2 ? cu : cv;
                low = fmin(low, along); high = fmax(high, along);
            }
            if (edge == 0) atomicMin(&edgeL, int(floor(low * fixed)));
            else if (edge == 1) atomicMax(&edgeR, int(ceil(high * fixed)));
            else if (edge == 2) atomicMin(&edgeT, int(floor(low * fixed)));
            else atomicMax(&edgeB, int(ceil(high * fixed)));
        }
        __syncthreads();
        if (!t) {
            const double s = step, v0 = out[i].v0, v1 = out[i].v1;
            const double bu0 = double(left) * s, bu1 = fmin(a.width, double(right) * s + s);
            const double bv0 = double(top) * s, bv1 = fmin(a.height, double(bottom) * s + s);
            double nu0 = edgeL != 0x7fffffff ? fmin(bu0, fmax(bu0 - s - 2.0, edgeL / fixed)) : bu0;
            double nu1 = edgeR != -0x7fffffff ? fmax(bu1 - s, fmin(bu1 + 2.0 + trailingPad, edgeR / fixed + trailingPad)) : bu1;
            double nv0 = edgeT != 0x7fffffff ? fmin(bv0, fmax(bv0 - s - 2.0, edgeT / fixed)) : bv0;
            double nv1 = edgeB != -0x7fffffff ? fmax(bv1 - s, fmin(bv1 + 2.0 + trailingPad, edgeB / fixed + trailingPad)) : bv1;
            nu0 = fmax(0.0, nu0); nu1 = fmin(a.width, nu1);
            nv0 = v0 >= 1.0 ? fmax(1.0, nv0) : fmax(0.0, nv0);
            nv1 = v1 <= a.height - 1.0 ? fmin(a.height - 1.0, nv1) : fmin(a.height, nv1);
            if (nu1 > nu0 && nv1 > nv0) { out[i].u0 = nu0; out[i].u1 = nu1; out[i].v0 = nv0; out[i].v1 = nv1; }
        }
        // Measure retained ink mass and 4-neighbour boundary transitions inside
        // the fitted word frame using shared-memory cell bits only.
        __syncthreads();
        const int spanW = right - left + 1, spanH = bottom - top + 1;
        const int ncells = spanW * spanH;
        const int flags=SearchFlags(search[i]);
        auto& fit=out[i];
        const int expectedLetters = SearchLetterCount(flags);
        const double fitHeight = fit.v1-fit.v0;
        // At body-text sizes a few shadow pixels destabilize the area/edge
        // weight estimate. Small chromatic cores still distinguish title ink.
        // If paper and rim sit within one growth radius plus the separation
        // margin, a soft text shadow is indistinguishable from an outline.
        int rimPaperDistance=0;
        for(int ch=0;ch<3;++ch)
            rimPaperDistance=max(rimPaperDistance,abs(c.background[ch]-c.outline[ch]));
        const bool display = c.has_outline ? (rimPaperDistance>84 && (fg_chroma>=60 || fitHeight>=25)) :
                             (expectedLetters>=2 && fitHeight>=38 && (polarity || fg_chroma>=60));
        const bool eligible=display && spanH>=8 && spanW>=4;
        // Preserve both of the geometry fit's predicates. Strict ink anchors
        // the seeds/letter columns; the original stroke supplies fallback mass.
        const int words=(ncells+31)/32;
        const int offset=search[i].componentRoot;
        if(pool && offset<=-2){
            if(!t)fit.maskOffset=offset;
            return;
        }
        const bool save=pool && offset>=0 && int(sizeof(SavedInkTile)/sizeof(unsigned))+2*words<=search[i].validWidth;
        unsigned* planes=save?reinterpret_cast<unsigned*>(reinterpret_cast<SavedInkTile*>(pool+offset)+1):
                              reinterpret_cast<unsigned*>(rows);
        for(int base=0;base<words*32;base+=blockDim.x){
            const int k=base+t,x=left+k%spanW,y=top+k/spanW;
            const bool anchor=k<ncells && inkAt(x,y);
            const bool stroke=k<ncells && (strict_requested?anchor:retainedBit(x,y));
            const auto strokes=__ballot_sync(0xffffffffu,stroke);
            const auto anchors=__ballot_sync(0xffffffffu,anchor);
            if(!(t&31) && k<ncells){planes[k/32]=strokes;planes[words+k/32]=anchors;}
        }
        if(save){
            if(!t){
                *reinterpret_cast<SavedInkTile*>(pool+offset)={a,left,top,spanW,spanH,columns,step,flags,eligible};
                fit.maskOffset=offset;
            }
            return;
        }
        // Standalone diagnostics and selected overflow replays use block scratch.
        __syncthreads();
        for(int k=t;k<ncells;k+=blockDim.x){
            const unsigned bit=1u<<(k%32);
            cell[k]=((planes[k/32]&bit)!=0) | (((planes[words+k/32]&bit)!=0)<<1);
        }
        __syncthreads();
        const auto sample=[&](int x,int y){return orientedPixel(image,a,(left+x)*step,(top+y)*step);};
        measureWordMask(left,top,spanW,spanH,columns,step,flags,eligible,c,sample,cell,spanW,rows,fit);
    }
}'''
    ink = ink.rstrip()
    if not ink.endswith("}"):
        raise RuntimeError("Fitted-edge refinement boundary changed.")
    return ink[:-1] + tail.lstrip(chr(10))

def retain_detached_marks(ink: str) -> str:
    """Keep the dot of an i or j and accents above a body with no tall letter.

    Recognized text does not change. A retained mark only enlarges the fitted
    box: its top moves up and, for a solid run, its left and right edges may
    move out. The size gates read that larger box, so a word the shrink guard
    refused (reason ShrinkGuard, not fitted) can become Fitted. No gate reads
    a retained mark as a reason to refuse a fit.

    A solid candidate is judged on its own rows only. The clear rows under it
    and the anti-aliased top row of the body are not its pixels: read as the
    mark, a body's top fringe under several dots is one long run and refused
    them. Nothing between a candidate and the body is skipped over instead: a
    run the rules refuse there drops the candidate, and so does ink of a
    component they exclude.
    """
    replacements = (
        (r'''    __shared__ int coreTop,coreBottom,coreLeft,coreRight,coreSupported,coreMargin,inkLeft,inkRight;''',
         r'''    __shared__ int coreTop,coreBottom,coreLeft,coreRight,coreSupported,coreMargin,inkLeft,inkRight;
    __shared__ int bodyTop,bodyRows,bodyMass,markRows,markFirst,markLast,markLeft,markRight,markRun,markBlocked,checkLeft,checkRight,tint[8];'''),
        (r'''        top = mt;
        bottom = mb;
''', r'''        top = mt;
        bottom = mb;
        bodyTop = mt; bodyRows = mb - mt + 1; bodyMass = mass;
        markFirst = markLast = -1; markLeft = 1 << 30; markRight = -1; markRun = markBlocked = 0;
        for (int k = 0; k < 8; ++k) tint[k] = 0;
'''),
        # The dot of an i sits about a fifth of the x-height above its stem. On
        # a body of 8 to 20 rows with no tall letter, one rounded row puts that
        # past the 0.3-body limit below, and under ten rows the limit is two
        # row indices, which the run builder has already joined. A compact run
        # above the body may reach half the body height, when it is no taller
        # than that and lies wholly inside the search frame: a run on the first
        # row may be a neighbouring line cut by the frame and keeps the old limit.
        # Such a run is only a candidate here; the check below decides. The
        # candidate is its own rows, first to last: a second such run under
        # the first extends it. Any other run between a candidate and the body
        # (taller than the limit here, or too heavy to be detached ink in the
        # replacement after this one) is not skipped over: it drops the
        # candidate, and a run under it may be a candidate again.
        (r'''                    if (gap <= fmax(2.0, (mb-mt+1) * step * .3)) { top = min(top, rt); bottom = max(bottom, rb); }''',
         r'''                    const int limit = max(2, (mb - mt + 1) / 2);
                    if (gap <= fmax(2.0, (mb-mt+1) * step * .3)) { top = min(top, rt); bottom = max(bottom, rb); }
                    else if (rb < mt && rt > 0 && rb - rt + 1 <= limit && top - rb - 1 <= limit) { if (markFirst < 0) markFirst = rt; markLast = rb; }
                    else if (rb < mt) markFirst = -1;'''),
        (r'''                if (rt >= 0 && rt != mt && rm <= mass * .3)
''', r'''                if (rt >= 0 && rb < mt && rm > mass * .3) markFirst = -1;
                if (rt >= 0 && rt != mt && rm <= mass * .3)
'''),
        # The candidate's rows are scanned with the body's, but apart: the body
        # alone gives the fitted columns until the candidate proves to be a mark.
        (r'''    for (int k = t; k < columns * (bottom - top + 1); k += 256)
    {
        const int iu = k % columns, iv = top + k / columns;
        if (!inkAt(iu, iv))
            continue;
        atomicMin(&left, iu);
        atomicMax(&right, iu);
    }
''', r'''    const int scanTop = markFirst >= 0 ? markFirst : top;
    for (int k = t; k < columns * (bottom - scanTop + 1); k += 256)
    {
        const int iu = k % columns, iv = scanTop + k / columns;
        if (!inkAt(iu, iv))
            continue;
        if (iv < top) { atomicMin(&markLeft, iu); atomicMax(&markRight, iu); continue; }
        atomicMin(&left, iu);
        atomicMax(&right, iu);
    }
'''),
        (r'''    if (!t && right >= left)
    {
''', r'''    // A mark that never reaches the luma midpoint (the dot of a small
    // anti-aliased i, a faint accent) has no ink row, so no run above can
    // retain it; neither has a mark of bright text whose pixels are off the
    // colour-bound core. When no run above is a candidate, look once above
    // the body, in the fitted columns only, for rows with ink at least a
    // quarter of the way from background to foreground. One compact mark is
    // a candidate: after at most one fringe row and at most `limit` clear
    // rows, at most `limit` rows tall, with a clear row above it inside the
    // search frame, and no heavier than a detached run may be. A row that
    // fills the fitted width is a rule line, not a mark. Ink the run rules
    // above already refused, and ink of a component they exclude, refuses the
    // mark. So does a noisy neighbourhood: pixels between an eighth and a
    // quarter of the contrast, in the mark rows and the clear rows around
    // them, may number at most twice the mark plus two (its own halo), or
    // textured backgrounds would supply marks. Literals without detached
    // marks, sampled (step > 1) fits and requested strict-foreground retries
    // get no faint mark.
    if (!t)
    {
        markRows = 0;
        if (markFirst >= 0)
        {
            // A solid candidate: check its own rows, markFirst to markLast, one
            // column wider for its fringe. Not the clear rows under it, and
            // not the body's anti-aliased top row.
            if (right < left || markRight < markLeft) markFirst = -1;
            else { checkLeft = max(0, markLeft - 1); checkRight = min(columns - 1, markRight + 1); }
        }
        else if (a.detached && step == 1 && !strict_requested && right >= left && top == bodyTop && top > 1)
            markRows = min(top, 2 * max(2, bodyRows / 2) + 2);
    }
    __syncthreads();
    // No retained run lies between a solid candidate and the body. Ink there
    // of a component the run rules exclude (a rule across the frame, scenery
    // from an edge), in the columns the fit would cover, refuses the mark.
    if (markFirst >= 0)
    {
        const int gapLeft = min(left, markLeft), gapWide = max(right, markRight) - gapLeft + 1;
        for (int k = t; k < gapWide * (top - 1 - markLast); k += 256)
        {
            const int cell = (markLast + 1 + k / gapWide) * columns + gapLeft + k % gapWide;
            if (!(inkBits[cell / 32] & (1u << (cell % 32)))) continue;
            const unsigned labels = (reach[cell / 5] >> ((cell % 5) * 6)) & 63u, sides = labels & 15u;
            if (!(((labels & 16u) || sides == 0) && (sides & 3) != 3 && (sides & 12) != 12)) atomicExch(&markBlocked, 1);
        }
    }
    if (markRows > 0)
    {
        // Per row: marked pixels in the low 15 bits, noise pixels above them.
        const int foreign = 1 << 30, counted = (1 << 15) - 1;
        for (int y = t; y < markRows; y += 256) rows[top - 1 - y] = 0;
        __syncthreads();
        const int fl = (77 * c.foreground[0] + 150 * c.foreground[1] + 29 * c.foreground[2]) / 256;
        const int bl = (77 * c.background[0] + 150 * c.background[1] + 29 * c.background[2]) / 256;
        const int quarter = (3 * bl + fl) / 4, eighth = (7 * bl + fl) / 8, span = right - left + 1;
        for (int k = t; k < span * markRows; k += 256)
        {
            const int iu = left + k % span, iv = top - 1 - k / span, cell = iv * columns + iu;
            if (inkBits[cell / 32] & (1u << (cell % 32)))
            {
                const unsigned labels = (reach[cell / 5] >> ((cell % 5) * 6)) & 63u, sides = labels & 15u;
                const bool kept = ((labels & 16u) || sides == 0) && (sides & 3) != 3 && (sides & 12) != 12;
                if (!strict_foreground || !kept || inkAt(iu, iv)) { atomicOr(rows + iv, foreign); continue; }
            }
            const auto px = orientedPixel(image, a, double(iu), double(iv));
            if (!px) continue;
            const int v = luma(px);
            if (polarity ? v <= quarter : v >= quarter) atomicAdd(rows + iv, 1);
            else if (polarity ? v <= eighth : v >= eighth) atomicAdd(rows + iv, 1 << 15);
        }
        __syncthreads();
        if (!t)
        {
            const int limit = max(2, bodyRows / 2), lowest = top - markRows;
            const auto marked = [&](int y) { return (rows[y] & (foreign | counted)) != 0; };
            int y = top - 1, clear = 0, noise = 0;
            bool own = true;
            // The row touching the body may hold its anti-aliased fringe.
            if (marked(y)) { own = !(rows[y] & foreign); --y; }
            while (y >= lowest && !marked(y) && clear <= limit) { if (y < top - 1) noise += (rows[y] >> 15) & counted; --y; ++clear; }
            if (own && y >= lowest && marked(y) && clear <= limit)
            {
                const int last = y;
                int first = y, weight = 0, widest = 0;
                while (y >= lowest && marked(y))
                {
                    own = own && !(rows[y] & foreign);
                    weight += rows[y] & counted; widest = max(widest, rows[y] & counted);
                    noise += (rows[y] >> 15) & counted; first = y; --y;
                }
                if (y >= lowest) noise += (rows[y] >> 15) & counted;
                if (own && y >= lowest && last - first + 1 <= limit && weight <= bodyMass * .3 && widest * 10 < span * 9 && noise <= 2 * weight + 2)
                { markFirst = first; markLast = last; checkLeft = left; checkRight = right; }
            }
        }
    }
    __syncthreads();
    // A candidate, solid or faint, must still look like a mark of this word,
    // judged on its own rows, markFirst to markLast.
    // Its longest unbroken row may be as long as the body is tall plus two
    // cells: an accent is about as wide as a letter, a rule segment is longer
    // (a rule across the whole frame is exterior and never gets here). And
    // its pixels must be the word's own colours: every pixel at least an
    // eighth of the way to the foreground adds its offset from the surface,
    // read in its own column in the clear row above the candidate (the
    // measured background can be another hue than the surface under one
    // word). For a blend of surface and foreground the sum lies along the
    // line between the two, whatever the anti-aliasing (ClearType fringes
    // cancel over a mark). A coloured dot or badge leaves the line: the part
    // off it may reach half the part along it, or eight levels a pixel. And
    // the mark must stand out from that surface as its pixels had to from
    // the measured background: the part along the line is at least a quarter
    // of the way to the foreground for each pixel that far from the measured
    // background. Where the surface itself is that far, a patch of it
    // enclosed by lighter texture is retained ink, and a lighter patch of a
    // textured surface is marked rows, but neither is a mark.
    if (markFirst >= 0)
    {
        const int fl = (77 * c.foreground[0] + 150 * c.foreground[1] + 29 * c.foreground[2]) / 256;
        const int bl = (77 * c.background[0] + 150 * c.background[1] + 29 * c.background[2]) / 256;
        const int quarter = (3 * bl + fl) / 4, eighth = (7 * bl + fl) / 8, wide = checkRight - checkLeft + 1;
        const auto strong = [&](int iu, int iv) {
            const auto px = orientedPixel(image, a, double(iu) * step, double(iv) * step);
            if (!px) return false;
            const int v = luma(px);
            return polarity ? v <= quarter : v >= quarter;
        };
        for (int k = t; k < wide * (markLast - markFirst + 1); k += 256)
        {
            const int iu = checkLeft + k % wide, iv = markFirst + k / wide;
            const auto px = orientedPixel(image, a, double(iu) * step, double(iv) * step);
            if (!px) continue;
            const unsigned char* bgra = px;
            const int v = luma(bgra);
            if (polarity ? v > eighth : v < eighth) continue;
            const auto above = orientedPixel(image, a, double(iu) * step, double(markFirst - 1) * step);
            const unsigned char* surface = above;
            for (int channel = 0; channel < 3; ++channel)
            {
                const int paper = above ? int(surface[2 - channel]) : c.background[channel];
                atomicAdd(tint + channel, int(bgra[2 - channel]) - paper); atomicAdd(tint + 4 + channel, paper);
            }
            atomicAdd(tint + 3, 1);
            if (!(polarity ? v <= quarter : v >= quarter)) continue;
            atomicAdd(tint + 7, 1);
            if (iu > checkLeft && strong(iu - 1, iv)) continue;
            int run = 1;
            while (iu + run <= checkRight && strong(iu + run, iv)) ++run;
            atomicMax(&markRun, run);
        }
        __syncthreads();
        if (!t)
        {
            double along = 0, norm = 0, off = 0, reached = 0, line[3];
            for (int channel = 0; channel < 3; ++channel)
            {
                line[channel] = c.foreground[channel] - double(tint[4 + channel]) / max(1, tint[3]);
                along += tint[channel] * line[channel]; norm += line[channel] * line[channel];
            }
            along = norm > 0 ? along / norm : 0;
            for (int channel = 0; channel < 3; ++channel)
            {
                off = fmax(off, fabs(tint[channel] - along * line[channel])); reached = fmax(reached, fabs(along * line[channel]));
            }
            if (!markBlocked && markRun <= bodyRows + 2 && along > 0 && along * 4 >= tint[7] && off <= fmax(8.0 * tint[3], .5 * reached))
            {
                top = markFirst;
                if (markRight >= markLeft) { left = min(left, markLeft); right = max(right, markRight); }
            }
        }
    }
    if (!t && right >= left)
    {
'''),
    )
    for old, new in replacements:
        if ink.count(old) != 1:
            raise RuntimeError("Detached-mark extraction guard changed: " + old[:64])
        ink = ink.replace(old, new, 1)
    return ink

def optimize_oriented_ink(ink: str) -> str:
    """Use byte-addressed shared cell state (ink + compat + 6 reach bits) and
    exact 2x2-block union-find in the 16 KiB row scratch (total 48 KiB smem)
    so every valid grid (up to 8192x4096, <=32768 cells, <=8192 2x2 blocks)
    completes in one deterministic pass with bounded worst-case work."""
    replacements = (
        (r'''    __shared__ unsigned inkBits[1024], reach[6554];
    __shared__ int rows[4096], changed, total, top, bottom, left, right, threshold, polarity, step, usable, columns, count;''',
         r'''    extern __shared__ unsigned char smem[];
    unsigned char* cell = smem;
    int* rows = reinterpret_cast<int*>(smem + 32768);
    __shared__ int total, top, bottom, left, right, threshold, polarity, step, usable, columns, count;'''),
        (r'''    for (int k = t; k < 1024; k += 256) inkBits[k] = 0;
    for (int k = t; k < 6554; k += 256) reach[k] = 0;
    __syncthreads();
    for (int k = t; k < columns * count; k += 256) {
        const int iu = k % columns, iv = k / columns;
        if (!orientedInkAt(image,a, step, iu, iv, threshold, polarity)) continue;
        atomicOr(inkBits + k / 32, 1u << (k % 32));
        const unsigned sides = (!iu ? 1u : 0u) | (iu == columns - 1 ? 2u : 0u) |
                               (!iv ? 4u : 0u) | (iv == count - 1 ? 8u : 0u);
        const auto px=orientedPixel(image,a,double(iu)*step,double(iv)*step);
        const color_policy::Rgb ink{{c.foreground[0], c.foreground[1], c.foreground[2]}};
        const unsigned labels = sides | (color_policy::Compatible(px, ink) ? 16u : 0u) |
                                (iu && iv && iu < columns - 1 && iv < count - 1 ? 32u : 0u);
        atomicOr(reach + k / 5, labels << ((k % 5) * 6));
    }''',
         r'''    const color_policy::Rgb ink_color{{c.foreground[0], c.foreground[1], c.foreground[2]}};
    const int total_cells = columns * count;
    const int padded_cells = (total_cells + 3) & ~3;
    for (int k = t; k < padded_cells; k += 256) {
        if (k >= total_cells) { cell[k] = 0u; continue; }
        const int iu = k % columns, iv = k / columns;
        const double du = __dmul_rn(double(iu), double(step)), dv = __dmul_rn(double(iv), double(step));
        const auto px = orientedPixel(image, a, du, dv);
        const bool is_compat = px && color_policy::Compatible(px, ink_color);
        const bool is_ink = px && (polarity ? luma(px) < threshold : luma(px) > threshold);
        bool cell_compat = is_compat, cell_ink = is_ink;
        if (chromatic_outlined && px) {
            const int r = int(px[2]), g = int(px[1]), bl = int(px[0]);
            const int p_chroma = max(r, max(g, bl)) - min(r, min(g, bl));
            const auto d2 = [&](const int ref[3]) {
                const int dr = r - ref[0], dg = g - ref[1], db = bl - ref[2];
                return dr * dr + dg * dg + db * db;
            };
            const int df = d2(c.foreground), dout = d2(c.outline), dbg = d2(c.background);
            cell_ink = p_chroma >= 45 && df < dout && df < dbg;
            cell_compat = cell_ink && df <= 3 * 56 * 56;
        }
        unsigned char val = cell_compat ? 0x40u : 0u;
        if (cell_ink) {
            const unsigned sides = (!iu ? 1u : 0u) | (iu == columns - 1 ? 2u : 0u) |
                                   (!iv ? 4u : 0u) | (iv == count - 1 ? 8u : 0u);
            const unsigned labels = sides | (cell_compat ? 16u : 0u) |
                                    (iu && iv && iu < columns - 1 && iv < count - 1 ? 32u : 0u);
            val |= static_cast<unsigned char>(0x80u | labels);
        }
        cell[k] = val;
    }'''),
        (r'''    const int propagation_limit=bright_core?min(kOrientedInkMaxPropagationPasses,max(64,count*2)):64;
    for (int pass = 0; pass < propagation_limit; ++pass) {
        if (!t) changed = 0;
        __syncthreads();
        for (int iv = t; iv < count; iv += 256) {
            int iu = 0;
            while (iu < columns) {
                const int start = iu;
                unsigned sides = 0;
                while (iu < columns) {
                    const int k = iv * columns + iu;
                    if (!(inkBits[k / 32] & (1u << (k % 32)))) break;
                    sides |= (atomicOr(reach + k / 5, 0u) >> ((k % 5) * 6)) & 63u;
                    for (int dy = -1; dy <= 1; dy += 2) for (int dx = -1; dx <= 1; ++dx) {
                        const int x = iu + dx, y = iv + dy;
                        if (x < 0 || y < 0 || x >= columns || y >= count) continue;
                        const int n = y * columns + x;
                        sides |= (atomicOr(reach + n / 5, 0u) >> ((n % 5) * 6)) & 63u;
                    }
                    ++iu;
                }
                if (sides) for (int x = start; x < iu; ++x) {
                    const int k = iv * columns + x;
                    const unsigned bits = sides << ((k % 5) * 6);
                    if ((atomicOr(reach + k / 5, bits) & bits) != bits) atomicExch(&changed, 1);
                }
                ++iu;
            }
        }
        __syncthreads();
        const bool again = changed != 0;
        __syncthreads(); // Every thread reads before thread zero resets it.
        if (!t) {
            out[i].propagationPasses = pass + 1;
            out[i].propagationComplete = !again;
        }
        if (!again) break;
    }''',
         r'''    const int lane = t & 31;
    const int bw = (columns + 1) >> 1;
    const int bh = (count + 1) >> 1;
    const int nblocks = bw * bh;
    if (nblocks <= 4096) {
        inkUfPropagate<unsigned>(cell, reinterpret_cast<unsigned*>(rows), columns, count, bw, nblocks, t);
    } else if (nblocks <= 8192) {
        inkUfPropagate<unsigned short>(cell, reinterpret_cast<unsigned short*>(rows), columns, count, bw, nblocks, t);
    }
    if (!t && nblocks <= 8192) {
        out[i].propagationPasses = 1;
        out[i].propagationComplete = 1;
    }'''),
        (r'''        for(int k=t;k<columns*count;k+=256) {
            if(!(inkBits[k/32]&(1u<<(k%32))))continue;
            const unsigned labels=(reach[k/5]>>((k%5)*6))&63u;
            const unsigned sides=labels&15u;
            if((sides&3)==3 || (sides&12)==12)continue;
            const auto px=orientedPixel(image,a,double(k%columns)*step,double(k/columns)*step);
            const color_policy::Rgb fg{{c.foreground[0],c.foreground[1],c.foreground[2]}};
            if(px && color_policy::Compatible(px,fg)){atomicAdd(rows+k/columns,1);atomicAdd(&total,1);}
        }''',
         r'''        {
            int local_total=0;
            for(int k=t;k<columns*count;k+=256) {
                const unsigned cv=cell[k];
                if(!(cv&0x80u))continue;
                const unsigned labels=cv&63u;
                const unsigned sides=labels&15u;
                if((sides&3)==3 || (sides&12)==12)continue;
                if(cv&0x40u){atomicAdd(rows+k/columns,1);++local_total;}
            }
            for(int d=16;d;d>>=1)local_total+=__shfl_down_sync(0xffffffffu,local_total,d);
            if(!lane && local_total)atomicAdd(&total,local_total);
        }'''),
        (r'''        if(coreSupported)for(int k=t;k<columns*count;k+=256) {
            const int y=k/columns;if(y<coreTop || y>coreBottom || !(inkBits[k/32]&(1u<<(k%32))))continue;
            const auto px=orientedPixel(image,a,double(k%columns)*step,double(y)*step);
            const color_policy::Rgb fg{{c.foreground[0],c.foreground[1],c.foreground[2]}};
            if(px && color_policy::Compatible(px,fg)){atomicMin(&coreLeft,k%columns);atomicMax(&coreRight,k%columns);}
        }''',
         r'''        if(coreSupported){
            int cl=columns,cr=-1;
            for(int k=t;k<columns*count;k+=256) {
                const int y=k/columns;if(y<coreTop || y>coreBottom)continue;
                const unsigned cv=cell[k];if(!(cv&0x80u))continue;
                if(cv&0x40u){const int x=k%columns;if(x<cl)cl=x;if(x>cr)cr=x;}
            }
            for(int d=16;d;d>>=1){
                cl=min(cl,__shfl_down_sync(0xffffffffu,cl,d));
                cr=max(cr,__shfl_down_sync(0xffffffffu,cr,d));
            }
            if(!lane){if(cl<columns)atomicMin(&coreLeft,cl);if(cr>=0)atomicMax(&coreRight,cr);}
        }'''),
        (r'''    for (int k = t; k < columns * count; k += 256)
    {
        if (!inkAt(k % columns, k / columns))
            continue;
        atomicAdd(rows + k / columns, 1);
        atomicAdd(&total, 1);
    }''',
         r'''    {
        int local_total = 0;
        for (int k = t; k < columns * count; k += 256)
        {
            if (!inkAt(k % columns, k / columns))
                continue;
            atomicAdd(rows + k / columns, 1);
            ++local_total;
        }
        for (int d = 16; d; d >>= 1) local_total += __shfl_down_sync(0xffffffffu, local_total, d);
        if (!lane && local_total) atomicAdd(&total, local_total);
    }'''),
        (r'''    for (int k = t; k < columns * count; k += 256) {
        if (!(inkBits[k / 32] & (1u << (k % 32)))) continue;
        const unsigned labels = (reach[k / 5] >> ((k % 5) * 6)) & 63u;''',
         r'''    for (int k = t; k < columns * count && usable; k += 256) {
        const unsigned cv = cell[k];
        if (!(cv & 0x80u)) continue;
        const unsigned labels = cv & 63u;'''),
        (r'''substantialInkComponent(inkBits, columns, count, k)''',
         r'''substantialInkComponent(cell, columns, count, k)'''),
        (r'''    const auto inkAt = [&](int iu, int iv) {
        const int k = iv * columns + iu;
        const unsigned bit = 1u << (k % 32);
        const unsigned labels = (reach[k / 5] >> ((k % 5) * 6)) & 63u;
        const unsigned sides = labels & 15u;
        const bool retained=(inkBits[k / 32] & bit) && ((labels & 16u) || sides == 0) &&
                            (sides & 3) != 3 && (sides & 12) != 12;
        if(!retained || !strict_foreground)return retained;
        // A bright/dark scene patch connected to a glyph can inherit its
        // component's foreground label. A flat recovery uses actual ink-core
        // pixels for bounds, not every thresholded pixel in that component.
        const auto px=orientedPixel(image,a,double(iu)*step,double(iv)*step);
        const color_policy::Rgb foreground{{c.foreground[0],c.foreground[1],c.foreground[2]}};
        if(!px || !color_policy::Compatible(px,foreground))return false;
        if(recover_edge_background && coreSupported && (iv<coreTop || iv>coreBottom)) {
            // A detached real foreground mark has source-pixel support of
            // its own. A solitary scene highlight outside the dominant band
            // cannot enlarge a recovered word. Near rows already belong to
            // the band (gaps <= 2), preserving small adjacent dot accents.
            bool supported=false;
            for(int dy=-1;dy<=1;++dy)for(int dx=-1;dx<=1;++dx) {
                if(!dx && !dy)continue;const int x=iu+dx,y=iv+dy;
                if(x<0 || y<0 || x>=columns || y>=count)continue;
                const auto neighbour=orientedPixel(image,a,double(x)*step,double(y)*step);
                supported=supported || (neighbour && color_policy::Compatible(neighbour,foreground));
            }
            if(!supported)return false;
        }
        return true;
    };''',
         r'''    const auto inkAt = [&](int iu, int iv) {
        const int k = iv * columns + iu;
        const unsigned cv = cell[k];
        const unsigned labels = cv & 63u;
        const unsigned sides = labels & 15u;
        const bool retained=(cv & 0x80u) && ((labels & 16u) || sides == 0) &&
                            (sides & 3) != 3 && (sides & 12) != 12;
        if(!retained || !strict_foreground)return retained;
        // A bright/dark scene patch connected to a glyph can inherit its
        // component's foreground label. A flat recovery uses actual ink-core
        // pixels for bounds, not every thresholded pixel in that component.
        if(!(cv & 0x40u))return false;
        if(recover_edge_background && coreSupported && (iv<coreTop || iv>coreBottom)) {
            // A detached real foreground mark has source-pixel support of
            // its own. A solitary scene highlight outside the dominant band
            // cannot enlarge a recovered word. Near rows already belong to
            // the band (gaps <= 2), preserving small adjacent dot accents.
            bool supported=false;
            for(int dy=-1;dy<=1;++dy)for(int dx=-1;dx<=1;++dx) {
                if(!dx && !dy)continue;const int x=iu+dx,y=iv+dy;
                if(x<0 || y<0 || x>=columns || y>=count)continue;
                supported=supported || ((cell[y * columns + x] & 0x40u) != 0);
            }
            if(!supported)return false;
        }
        return true;
    };'''),
        (r'''            const int cell = (markLast + 1 + k / gapWide) * columns + gapLeft + k % gapWide;
            if (!(inkBits[cell / 32] & (1u << (cell % 32)))) continue;
            const unsigned labels = (reach[cell / 5] >> ((cell % 5) * 6)) & 63u, sides = labels & 15u;''',
         r'''            const int idx = (markLast + 1 + k / gapWide) * columns + gapLeft + k % gapWide;
            const unsigned cv = cell[idx];
            if (!(cv & 0x80u)) continue;
            const unsigned labels = cv & 63u, sides = labels & 15u;'''),
        (r'''            const int iu = left + k % span, iv = top - 1 - k / span, cell = iv * columns + iu;
            if (inkBits[cell / 32] & (1u << (cell % 32)))
            {
                const unsigned labels = (reach[cell / 5] >> ((cell % 5) * 6)) & 63u, sides = labels & 15u;''',
         r'''            const int iu = left + k % span, iv = top - 1 - k / span, idx = iv * columns + iu;
            const unsigned cv = cell[idx];
            if (cv & 0x80u)
            {
                const unsigned labels = cv & 63u, sides = labels & 15u;'''),
        (r'''        const auto retainedBit = [&](int gu, int gv) {
            const int k = gv * columns + gu;
            if (!(inkBits[k / 32] & (1u << (k % 32)))) return false;
            const unsigned labels = (reach[k / 5] >> ((k % 5) * 6)) & 63u;
            const unsigned sides = labels & 15u;
            return ((labels & 16u) || sides == 0) && (sides & 3) != 3 && (sides & 12) != 12;
        };
        const auto exteriorCell = [&](int gu, int gv) {
            if (gu < 0 || gv < 0 || gu >= columns || gv >= count) return false;
            const int k = gv * columns + gu;
            return (inkBits[k / 32] & (1u << (k % 32))) && !retainedBit(gu, gv);
        };''',
         r'''        const auto retainedBit = [&](int gu, int gv) {
            const int k = gv * columns + gu;
            const unsigned cv = cell[k];
            if (!(cv & 0x80u)) return false;
            const unsigned labels = cv & 63u;
            const unsigned sides = labels & 15u;
            return ((labels & 16u) || sides == 0) && (sides & 3) != 3 && (sides & 12) != 12;
        };
        const auto exteriorCell = [&](int gu, int gv) {
            if (gu < 0 || gv < 0 || gu >= columns || gv >= count) return false;
            const int k = gv * columns + gu;
            return (cell[k] & 0x80u) && !retainedBit(gu, gv);
        };'''),
        (r'''                    if (inkBits[k / 32] & (1u << (k % 32))) {
                        if (!strict_foreground || !retainedBit(gu, gv)) return false;
                    }''',
         r'''                    if (cell[k] & 0x80u) {
                        if (!strict_foreground || !retainedBit(gu, gv)) return false;
                    }'''),
    )
    for old, new in replacements:
        if ink.count(old) != 1:
            raise RuntimeError("Oriented-ink optimization anchor changed: " + old[:64])
        ink = ink.replace(old, new, 1)
    return ink


INK_UF_HELPERS = r'''template <typename T>
__device__ __forceinline__ unsigned inkUfLoad(T* p, unsigned i);
template <>
__device__ __forceinline__ unsigned inkUfLoad<unsigned>(unsigned* p, unsigned i) {
    return atomicOr(p + i, 0u);
}
template <>
__device__ __forceinline__ unsigned inkUfLoad<unsigned short>(unsigned short* p, unsigned i) {
    return atomicCAS(p + i, static_cast<unsigned short>(0xffffu), static_cast<unsigned short>(0xffffu));
}
template <typename T>
__device__ __forceinline__ void inkUfLower(T* p, unsigned i, unsigned old_v, unsigned new_v);
template <>
__device__ __forceinline__ void inkUfLower<unsigned>(unsigned* p, unsigned i, unsigned, unsigned new_v) {
    atomicMin(p + i, new_v);
}
template <>
__device__ __forceinline__ void inkUfLower<unsigned short>(unsigned short* p, unsigned i, unsigned old_v, unsigned new_v) {
    atomicCAS(p + i, static_cast<unsigned short>(old_v), static_cast<unsigned short>(new_v));
}
template <typename T>
__device__ __forceinline__ unsigned inkUfRoot(T* p, unsigned i) {
    unsigned next = inkUfLoad(p, i);
    while (next != i) {
        const unsigned anc = inkUfLoad(p, next);
        if (anc < next) inkUfLower(p, i, next, anc);
        i = next;
        next = anc;
    }
    return i;
}
template <typename T>
__device__ __forceinline__ void inkUfJoin(T* p, unsigned a, unsigned b) {
    for (;;) {
        a = inkUfRoot(p, a);
        b = inkUfRoot(p, b);
        if (a == b) return;
        const unsigned hi = a > b ? a : b;
        const unsigned lo = a > b ? b : a;
        if (atomicCAS(p + hi, static_cast<T>(hi), static_cast<T>(lo)) == static_cast<T>(hi)) return;
    }
}
template <typename T>
__device__ void inkUfPropagate(unsigned char* cell, T* parent, int columns, int count, int bw, int nblocks, int t) {
    const int lane = t & 31;
    // Phase 1: 2x2 block init, intra-warp horizontal run compression, and
    // per-block 6-bit label union stored in bits 0..5 of each block's top-left anchor.
    for (int base = (t & ~31); base < nblocks; base += 256) {
        const int b = base + lane;
        const bool active_b = b < nblocks;
        int bx = 0, by = 0, bk = 0;
        unsigned m = 0u, blab = 0u;
        if (active_b) {
            bx = b % bw;
            by = b / bw;
            const int x0 = bx * 2, y0 = by * 2;
            const bool rx = x0 + 1 < columns, ry = y0 + 1 < count;
            bk = y0 * columns + x0;
            const unsigned c00 = cell[bk];
            if (c00 & 0x80u) { m |= 1u; blab |= (c00 & 63u); }
            if (rx) {
                const unsigned c10 = cell[bk + 1];
                if (c10 & 0x80u) { m |= 2u; blab |= (c10 & 63u); }
            }
            if (ry) {
                const unsigned c01 = cell[bk + columns];
                if (c01 & 0x80u) { m |= 4u; blab |= (c01 & 63u); }
                if (rx) {
                    const unsigned c11 = cell[bk + columns + 1];
                    if (c11 & 0x80u) { m |= 8u; blab |= (c11 & 63u); }
                }
            }
        }
        const unsigned prev_m = __shfl_up_sync(0xffffffffu, m, 1);
        const bool link_left = active_b && lane > 0 && bx > 0 && (m & 0x5u) && (prev_m & 0xAu);
        const unsigned heads = __ballot_sync(0xffffffffu, !link_left);
        const unsigned low_mask = lane == 31 ? 0xffffffffu : ((1u << (lane + 1)) - 1u);
        const int run_start_lane = 31 - __clz(heads & low_mask);
        if (active_b) {
            parent[b] = m ? static_cast<T>(base + run_start_lane) : static_cast<T>(0xffffu);
            if (m) cell[bk] = static_cast<unsigned char>((cell[bk] & 0xc0u) | blab);
        }
    }
    __syncthreads();
    // Phase 2: Exact inter-block 8-connected union-find over the 2x2 block graph.
    for (int b = t; b < nblocks; b += 256) {
        const int bx = b % bw, by = b / bw;
        const int x0 = bx * 2, y0 = by * 2;
        const bool rx = x0 + 1 < columns, ry = y0 + 1 < count;
        const unsigned char* r0 = cell + y0 * columns;
        const unsigned char* r1 = ry ? (r0 + columns) : nullptr;
        const unsigned m = ((r0[x0] & 0x80u) ? 1u : 0u) |
                           (rx && (r0[x0 + 1] & 0x80u) ? 2u : 0u) |
                           (ry && (r1[x0] & 0x80u) ? 4u : 0u) |
                           (rx && ry && (r1[x0 + 1] & 0x80u) ? 8u : 0u);
        if (!m) continue;
        bool l0 = false;
        if (bx > 0) {
            l0 = (r0[x0 - 1] & 0x80u) != 0u;
            if ((b & 31) == 0 && (m & 0x5u)) {
                const bool l1 = ry && ((r1[x0 - 1] & 0x80u) != 0u);
                if (l0 || l1) inkUfJoin(parent, static_cast<unsigned>(b), static_cast<unsigned>(b - 1));
            }
        }
        if (by > 0) {
            const unsigned char* ru = r0 - columns;
            const bool u0 = (ru[x0] & 0x80u) != 0u;
            const bool u1 = rx && ((ru[x0 + 1] & 0x80u) != 0u);
            if ((m & 0x3u) && (u0 || u1))
                inkUfJoin(parent, static_cast<unsigned>(b), static_cast<unsigned>(b - bw));
            if (bx > 0 && (m & 1u) && !u0 && !l0 && (ru[x0 - 1] & 0x80u))
                inkUfJoin(parent, static_cast<unsigned>(b), static_cast<unsigned>(b - bw - 1));
            if (bx + 1 < bw && (m & 2u) && !u1 && (ru[x0 + 2] & 0x80u))
                inkUfJoin(parent, static_cast<unsigned>(b), static_cast<unsigned>(b - bw + 1));
        }
    }
    __syncthreads();
    // Phase 3: Flatten every active block directly to its exact component root.
    for (int b = t; b < nblocks; b += 256) {
        unsigned cur = inkUfLoad(parent, static_cast<unsigned>(b));
        if (cur == 0xffffu) continue;
        const unsigned r = inkUfRoot(parent, cur);
        while (cur > r) {
            const unsigned prev = atomicCAS(parent + b, static_cast<T>(cur), static_cast<T>(r));
            if (prev == cur) break;
            cur = prev;
        }
    }
    __syncthreads();
    // Phase 4a: Merge each non-root block's 6-bit labels into its root's anchor byte
    // via warp-segmented reduction + 32-bit atomicOr (all reads/writes on cell are atomic).
    for (int base = (t & ~31); base < nblocks; base += 256) {
        const int b = base + lane;
        const unsigned r = (b < nblocks) ? static_cast<unsigned>(parent[b]) : 0xffffu;
        unsigned lab = 0u;
        if (r != 0xffffu && r != static_cast<unsigned>(b)) {
            const int bx = b % bw, by = b / bw;
            const int bk = (by * 2) * columns + (bx * 2);
            lab = (atomicOr(reinterpret_cast<unsigned*>(cell + (bk & ~3)), 0u) >> ((bk & 3) * 8)) & 63u;
        }
        const unsigned prev_r = __shfl_up_sync(0xffffffffu, r, 1);
        const unsigned heads = __ballot_sync(0xffffffffu, lane == 0 || r != prev_r);
        const unsigned low_mask = lane == 31 ? 0xffffffffu : ((1u << (lane + 1)) - 1u);
        const int seg_start = 31 - __clz(heads & low_mask);
        const unsigned heads_gt = heads & ~low_mask;
        const int seg_end = heads_gt ? (__ffs(heads_gt) - 1) : 32;
        const int k = lane - seg_start;
        for (int d = 1; d < 32; d <<= 1) {
            const unsigned nlab = __shfl_down_sync(0xffffffffu, lab, d);
            if ((k & ((d << 1) - 1)) == 0 && lane + d < seg_end) lab |= nlab;
        }
        if (r != 0xffffu && k == 0 && lab != 0u) {
            const int rx = static_cast<int>(r) % bw, ry = static_cast<int>(r) / bw;
            const int rk = (ry * 2) * columns + (rx * 2);
            atomicOr(reinterpret_cast<unsigned*>(cell + (rk & ~3)), lab << ((rk & 3) * 8));
        }
    }
    __syncthreads();
    // Phase 4b: Copy each active block's final component label from its root anchor into parent[b].
    for (int b = t; b < nblocks; b += 256) {
        const unsigned r = static_cast<unsigned>(parent[b]);
        if (r == 0xffffu) continue;
        const int rx = static_cast<int>(r) % bw, ry = static_cast<int>(r) / bw;
        const int rk = (ry * 2) * columns + (rx * 2);
        parent[b] = static_cast<T>(cell[rk] & 63u);
    }
    __syncthreads();
    // Phase 4c: Scatter final component labels to all ink cells and clear non-ink anchors.
    for (int b = t; b < nblocks; b += 256) {
        const unsigned lab = static_cast<unsigned>(parent[b]);
        if (lab == 0xffffu) continue;
        const int bx = b % bw, by = b / bw;
        const int x0 = bx * 2, y0 = by * 2;
        const bool rx = x0 + 1 < columns, ry = y0 + 1 < count;
        const int bk = y0 * columns + x0;
        const auto put = [&](int idx) {
            const unsigned cv = cell[idx];
            cell[idx] = static_cast<unsigned char>((cv & 0x80u) ? ((cv & 0xc0u) | lab) : (cv & 0xc0u));
        };
        put(bk);
        if (rx) put(bk + 1);
        if (ry) {
            put(bk + columns);
            if (rx) put(bk + columns + 1);
        }
    }
}'''


OUTLINE_FILLS = r'''// Outlined display text: white letters in a dark outline over a picture as
// bright as the letters. Count the light regions of a word frame that dark
// ink encloses and that are at least io[i] source pixels tall; the count
// replaces io[i]. Each outlined letter encloses its own tall fill, while
// plain dark text encloses tall light only in counters (O, D, 0). Cells are
// point samples, at most outline_fill_cells including a one-cell ring of
// light cells around the frame: every region touching the frame joins that
// ring, whose root is cell 0, so every other root is an enclosed region.
// Union-find links a root only to a smaller index, so a region's root is
// its first cell and its top row; its bottom row is gathered by atomicMax.
constexpr int outline_fill_cells=6400;
__global__ void outlineFills(Image image,const Quad* frames,const Colors* cs,int* io)
{
    const int i=blockIdx.x,t=threadIdx.x;
    __shared__ unsigned short parent[outline_fill_cells];
    __shared__ unsigned bottom[outline_fill_cells];
    __shared__ int columns,rows,step,threshold,tall,usable,count;
    const auto a=color_frame(frames[i]);
    if(!t) {
        const auto& c=cs[i];
        const int fg=(77*c.foreground[0]+150*c.foreground[1]+29*c.foreground[2])/256;
        const int bg=(77*c.background[0]+150*c.background[1]+29*c.background[2])/256;
        threshold=(fg+bg)/2;tall=io[i];step=1;columns=rows=count=0;
        usable=c.valid && fg-bg>=24 && tall>0 && a.width>=1 && a.height>=1 && isfinite(a.width) && isfinite(a.height) &&
               a.width<=65536 && a.height<=65536;
        if(usable) {
            step=max(1,int(ceil(sqrt(a.width*a.height/double(outline_fill_cells)))));
            while((int(ceil(a.width/step))+2)*(int(ceil(a.height/step))+2)>outline_fill_cells)++step;
            columns=int(ceil(a.width/step))+2;rows=int(ceil(a.height/step))+2;
        }
    }
    __syncthreads();
    if(!usable){if(!t)io[i]=0;return;}
    const int cells=columns*rows;
    constexpr unsigned short dark=0xffffu;
    for(int k=t;k<cells;k+=blockDim.x) {
        const int x=k%columns,y=k/columns;
        bool light=true;
        if(x && y && x<columns-1 && y<rows-1) {
            const auto px=orientedPixel(image,a,__dmul_rn(double(x-1),double(step)),__dmul_rn(double(y-1),double(step)));
            light=px && luma(px)>threshold;
        }
        parent[k]=light?static_cast<unsigned short>(k):dark;
        bottom[k]=0u;
    }
    __syncthreads();
    // Eight-connected light regions, as the fit kernels join ink. A light
    // cell's parent changes during joins but never becomes `dark`.
    for(int k=t;k<cells;k+=blockDim.x) {
        if(parent[k]==dark)continue;
        const int x=k%columns,y=k/columns;
        const auto join=[&](int n){if(parent[n]!=dark)inkUfJoin(parent,static_cast<unsigned>(k),static_cast<unsigned>(n));};
        if(x)join(k-1);
        if(y){join(k-columns);if(x)join(k-columns-1);if(x<columns-1)join(k-columns+1);}
    }
    __syncthreads();
    for(int k=t;k<cells;k+=blockDim.x)
        if(parent[k]!=dark)atomicMax(bottom+inkUfRoot(parent,static_cast<unsigned>(k)),static_cast<unsigned>(k/columns));
    __syncthreads();
    for(int k=t;k<cells;k+=blockDim.x)
        if(k && parent[k]==k && (int(bottom[k])-k/columns+1)*step>=tall)atomicAdd(&count,1);
    __syncthreads();
    if(!t)io[i]=count;
}'''


def _slice_section(text: str, start_anchor: str, end_anchor: str | None = None) -> str:
    start = text.index(start_anchor)
    end = text.index(end_anchor, start) if end_anchor is not None else len(text)
    return text[start:end].strip("\n")


def _banner() -> str:
    return (
        f"// Derived from OkuFlow {SOURCE} at {PIN}.\n"
        "// Retains its GPL-3.0-only / commercial notice and NVIDIA linking exception;\n"
        "// see third_party/okuflow/LICENSE. Surface extraction, ABI v2.\n"
        "// Surface sampling, explicit padding/privacy and owned-image lifetime differ.\n"
        "// Generated by tools/generate_ocr_port.py; review sampling changes separately.\n"
    )


def _unit(includes: str, anon_parts: list[str], public_parts: list[str]) -> str:
    anon_body = "\n\n".join(p.strip("\n") for p in anon_parts if p and p.strip())
    public_body = "\n\n".join(p.strip("\n") for p in public_parts if p and p.strip())
    return (
        _banner()
        + includes.rstrip("\n")
        + "\nnamespace okuread::prototype::gpu {\nnamespace {\n"
        + anon_body
        + "\n} // namespace\n"
        + public_body
        + "\n} // namespace okuread::prototype::gpu\n"
    )


def _header(includes: str, anon_parts: list[str]) -> str:
    anon_body = "\n\n".join(p.strip("\n") for p in anon_parts if p and p.strip())
    return (
        "#pragma once\n"
        + _banner()
        + includes.rstrip("\n")
        + "\nnamespace okuread::prototype::gpu {\nnamespace {\n"
        + anon_body
        + "\n} // namespace\n} // namespace okuread::prototype::gpu\n"
    )


def build_outputs() -> dict[str, str]:
    original=(ROOT/"third_party/okuflow"/SOURCE).read_bytes()
    provenance=json.loads((ROOT/"third_party/okuflow/provenance.json").read_text())
    if hashlib.sha256(original).hexdigest()!=provenance["files"][SOURCE]["sha256"]:
        raise RuntimeError("Pristine OCR source changed.")
    text=original.decode()
    detect_pieces=[]
    recognize_pieces=[]
    for function in FUNCTIONS:
        piece=extract(text,function)
        if function=="init":
            # Background cells are not component roots. Downstream axes reads
            # n, while countBoxes/emitBoxes read score without consulting labels.
            # Reset both guards before skipping the remaining background fields.
            piece=piece.replace("    Component c{};", "    if(labels[i]<0){comps[i].n=0;comps[i].score=0;return;}\n    Component c{};",1)
        if function=="root":
            # Preserve minimum-raster-root union semantics while shortening
            # long concurrent forests. Only ancestors are installed, and
            # atomicMin cannot undo another thread's shorter parent link.
            piece=r'''__device__ int root(int *labels, int i)
{
    int next=atomicOr(labels+i,0);
    while(next!=i){
        const int ancestor=atomicOr(labels+next,0);
        atomicMin(labels+i,ancestor);
        i=next;next=ancestor;
    }
    return i;
}'''
        if function=="boxes":
            piece=piece.replace("int sh)\n", "int sh,bool curved)\n",1)
            piece=piece.replace("!isfinite(score) || score / samples < .4f","!isfinite(score) || (!curved && score / samples < .4f)")
        if function=="boxes":
            # Exact cooperative scoring and fixed-tree reduction are owned here.
            piece += "\n" + COOPERATIVE_BOXES
        if function=="fitRibbons":
            piece=piece.replace("fitRibbons(const int* labels", "fitRibbons(const float* map,const int* labels",1)
            piece=piece.replace("const int root=quads[index].componentRoot;","auto& q=quads[index];const bool straight_eligible=q.score>=.4f;\n    // Preserve rectangle qualification before ribbon scoring replaces score.\n    // The host consumes this bit before recognition-window edge flags exist.\n    SetDetectorEligibility(q,straight_eligible);\n    if(!straight_eligible)q.score=0;\n    const int root=q.componentRoot;",1)
            piece=piece.replace("ribbon::Bin mine[ribbon::kBins]{};","ribbon::Bin mine[ribbon::kBins]{};double quality=0;int quality_count=0;",1)
            piece=piece.replace("if(labels[y*w+x]!=root) continue;","if(labels[y*w+x]!=root) continue;\n        quality+=double(map[y*w+x]);++quality_count;",1)
            piece=piece.replace("__shared__ int counts[256];","__shared__ double quality_sums[256];__shared__ int quality_counts[256];\n    quality_sums[threadIdx.x]=quality;quality_counts[threadIdx.x]=quality_count;\n    __shared__ int counts[256];",1)
            piece=piece.replace("auto& q=quads[index];\n    q.ribbon=", "q.ribbon=",1)
            piece=piece.replace("if(q.ribbon.unsupported) {", "double quality_sum=0;int samples=0;for(int t=0;t<256;++t) { quality_sum+=quality_sums[t];samples+=quality_counts[t]; }\n    if(q.ribbon.valid) {\n        if(samples!=c.n || samples<1 || quality_sum/samples<.4) { q.ribbon.valid=false;q.ribbon.unsupported=true;if(!straight_eligible)q.score=0; }\n        else q.score=float(quality_sum/samples);\n    }\n    if(q.ribbon.unsupported) {",1)
        if function in ("connect","moments","extents"):
            piece="[[maybe_unused]] "+piece
        if function=="fitRibbons":
            parallel=piece.replace("void fitRibbons(","void fitRibbonsParallel(",1)
            parallel=parallel.replace("__shared__ int counts[256]", "__shared__ int counts[4][256]").replace("lows[256],highs[256],sums[256]", "lows[4][256],highs[4][256],sums[4][256]")
            begin=parallel.index("    for(int bin=0;bin<ribbon::kBins;++bin) {")
            end=parallel.index("    if(threadIdx.x) return;",begin)
            parallel=parallel[:begin]+r'''    const int thread=threadIdx.x;
    const int warp=thread/32,lane=thread%32;
    // Four bin reductions share this tile of scratch. Each warp reads one
    // bin contiguously and combines the partials in a fixed order.
    static_assert(ribbon::kBins%4==0);
    for(int base=0;base<ribbon::kBins;base+=4) {
        for(int slot=0;slot<4;++slot) {
            const auto& bin=mine[base+slot];
            counts[slot][thread]=bin.count;lows[slot][thread]=bin.low;
            highs[slot][thread]=bin.high;sums[slot][thread]=bin.sumU;
        }
        __syncthreads();
        if(warp<4) {
            ribbon::Bin merged{};
            for(int source=lane;source<256;source+=32) {
                merged.count+=counts[warp][source];merged.sumU+=sums[warp][source];
                merged.low=fmin(merged.low,lows[warp][source]);
                merged.high=fmax(merged.high,highs[warp][source]);
            }
            for(int step=16;step>0;step/=2) {
                merged.count+=__shfl_down_sync(0xffffffffu,merged.count,step);
                merged.sumU+=__shfl_down_sync(0xffffffffu,merged.sumU,step);
                merged.low=fmin(merged.low,__shfl_down_sync(0xffffffffu,merged.low,step));
                merged.high=fmax(merged.high,__shfl_down_sync(0xffffffffu,merged.high,step));
            }
            if(lane==0) {
                const int bin=base+warp;
                mergedCounts[bin]=merged.count;mergedLows[bin]=merged.low;
                mergedHighs[bin]=merged.high;mergedSums[bin]=merged.sumU;
            }
        }
        __syncthreads();
    }
'''+parallel[end:]
            piece+="\n"+parallel
        if function=="argmaxBatch":
            # Replace the pinned block-wide tree with one warp reduction
            # per group and a single shared-memory barrier.
            piece=r"""// One 256-thread block per timestep. Positive IEEE-754 float bits are
// ordered as unsigned integers. Canonicalize both zeros for comparison
// only. All other negative values, infinities and NaNs sort above 1.0001f
// so a bad class still invalidates the whole row, even outside its prefix.
__device__ __forceinline__ unsigned maxInWarp(unsigned x)
{
#if __CUDA_ARCH__ >= 800
    return __reduce_max_sync(0xffffffffu,x);
#else
    for(int d=16;d;d>>=1)x=max(x,__shfl_xor_sync(0xffffffffu,x,d));
    return x;
#endif
}

__global__ void argmaxBatch(const float *probabilities, int steps, int classes, int *ids, float *scores)
{
    const auto t=static_cast<std::size_t>(blockIdx.y)*steps+blockIdx.x;
    const auto* p=probabilities+t*classes;
    unsigned bits=0,index=threadIdx.x;
    for(int c=threadIdx.x;c<classes;c+=blockDim.x) {
        const auto value=p[c];
        const unsigned key=value==0.f?0u:__float_as_uint(value);
        if(key>bits) {bits=key;index=c;}
    }
    // Invert the index for the second reduction so the lowest class wins
    // ties. Lanes without a class cannot win against a real zero at index 0.
    __shared__ unsigned maxima[8],indices[8];
    const unsigned warp=threadIdx.x/32,lane=threadIdx.x%32;
    auto best=maxInWarp(bits);
    auto winner=~maxInWarp(bits==best?~index:0u);
    if(lane==0) {maxima[warp]=best;indices[warp]=winner;}
    __syncthreads();
    if(warp==0) {
        bits=lane<8?maxima[lane]:0u;
        index=lane<8?indices[lane]:0xffffffffu;
        best=maxInWarp(bits);
        winner=~maxInWarp(bits==best?~index:0u);
        if(lane==0) {
            ids[t]=static_cast<int>(winner);
            scores[t]=best>__float_as_uint(1.0001f)?NAN:p[winner];
        }
    }
}"""
        if function=="compactBatch":
            # The two paths share a CTC implementation and validate the entire
            # input, including unused suffixes, before publishing any tokens.
            piece=r"""__global__ void compactBatch(const float* p,int classes,bool compact,bool recover_spaces,
                             const int* ids,const float* scores,int steps,const Quad* quads,int first,
                             int cropWidth,Token* tokens,int* counts) {
    __shared__ Timesteps row;
    const int r=blockIdx.x;const auto offset=static_cast<std::size_t>(r)*steps;
    const bool finite=fetchSteps(p,classes,compact,ids,scores,offset,steps,row);
    if(threadIdx.x)return;
    if(!finite) { counts[r]=-1;return; }
    const int width=min(cropWidth,quads[first+r].validWidth);
    const int limit=min(steps,static_cast<int>(ceilf(steps*width/static_cast<float>(cropWidth))));
    counts[r]=compactTokens(row,0,limit,classes,recover_spaces,tokens+offset);
}"""
        if function in ("argmaxBatch","compactBatch"):
            recognize_pieces.append(piece)
        else:
            detect_pieces.append(piece)
    validation_path="src/cuda/uct_validation_kernels.cuh"
    validation=(ROOT/"third_party/okuflow"/validation_path).read_bytes()
    if hashlib.sha256(validation).hexdigest()!=provenance["files"][validation_path]["sha256"]:raise RuntimeError("Pristine validation source changed.")
    validation=validation.decode()
    luma_fn=extract(validation,"luma")
    colors=extract(validation,"colors")
    colors="__global__ void colors(Image image,const Quad* words,Colors* out)\n"+colors[colors.index("{"):]
    colors=colors.replace("const OrientedInk frame = frames ? frames[index] : OrientedInk{};","const auto frame=color_frame(words[index]);\n    const int w=image.width,h=image.height;\n    if(!isfinite(frame.width) || !isfinite(frame.height) || frame.width<1 || frame.height<1 || frame.width>65536 || frame.height>65536) { if(!t)out[index]=Colors{};return; }")
    colors=colors.replace("const auto b = oriented ? Rect{0, 0, int(ceil(frame.width)), int(ceil(frame.height))} : rects[index];","const ColorRect b{0,0,int(ceil(frame.width)),int(ceil(frame.height))};")
    colors=re.sub(r"    const auto pixel =.*?\n    };", "    const auto pixel = [&](int x,int y) { return orientedPixel(image,frame,double(x),double(y)); };",colors,flags=re.S)
    colors=colors.replace("const auto* px", "const auto px").replace("const auto *px", "const auto px").replace("const Rect ","const ColorRect ")
    colors=colors.replace("out[index] = measured;\n    }","measured.valid=ringCounts[0]>0;\n        out[index] = measured;\n    }")
    if colors.count("\n}") != 1:
        raise RuntimeError("Source palette extraction boundary changed.")
    colors=colors.replace("\n}",OUTLINED_SOURCE_PALETTE+"\n}",1)
    ink_at=extract(validation,"orientedInkAt")
    ink_at="[[maybe_unused]] __device__ bool orientedInkAt(Image image,const OrientedInk& a,int step,int iu,int iv,int threshold,int polarity)\n"+ink_at[ink_at.index("{"):]
    ink_at=ink_at.replace("const auto* px = orientedPixel(p, pitch, w, h, a, du, dv);","const auto px=orientedPixel(image,a,du,dv);")
    substantial=extract(validation,"substantialInkComponent")
    substantial=substantial.replace("const unsigned* ink","const unsigned char* cell",1).replace("if (!(ink[index / 32] & (1u << (index % 32)))) continue;","if (!(cell[index] & 0x80u)) continue;",1)
    ink=extract(validation,"orientedInk")
    ink="__global__ void orientedInk(Image image,const Quad* search,const Quad* detected,const Colors* cs,OrientedFit* out,unsigned* pool)\n"+ink[ink.index("{"):]
    ink=ink.replace("const auto a = words[i];","auto a=color_frame(search[i]);a.detectedWidth=color_frame(detected[i]).width;")
    ink=ink.replace("const auto c = cs[lines[i]];","const auto c=cs[i];")
    ink=ink.replace("const auto c=cs[i];","const auto c=cs[i];\n    const bool strict_foreground=HasSearchFlag(search[i],strict_foreground_fit);")
    ink=ink.replace("return (inkBits[k / 32] & bit) && ((labels & 16u) || sides == 0) &&\n               (sides & 3) != 3 && (sides & 12) != 12;", "const bool retained=(inkBits[k / 32] & bit) && ((labels & 16u) || sides == 0) &&\n                            (sides & 3) != 3 && (sides & 12) != 12;\n        if(!retained || !strict_foreground)return retained;\n        // A bright/dark scene patch connected to a glyph can inherit its\n        // component\'s foreground label. A flat recovery uses actual ink-core\n        // pixels for bounds, not every thresholded pixel in that component.\n        const auto px=orientedPixel(image,a,double(iu)*step,double(iv)*step);\n        const color_policy::Rgb foreground{{c.foreground[0],c.foreground[1],c.foreground[2]}};\n        return px && color_policy::Compatible(px,foreground);")
    ink=ink.replace("usable = abs(fg - bg)", "usable = c.valid && (chromatic_outlined || abs(fg - bg)")
    ink=ink.replace("usable = c.valid && (chromatic_outlined || abs(fg - bg) >= 24", "usable = c.valid && (chromatic_outlined || abs(fg - bg) >= 24)")
    ink=ink.replace("orientedInkAt(p, pitch, w, h, a,", "orientedInkAt(image,a,")
    ink=ink.replace("const auto* px = orientedPixel(p, pitch, w, h, a, double(iu) * step, double(iv) * step);","const auto px=orientedPixel(image,a,double(iu)*step,double(iv)*step);")
    ink=optimize_oriented_ink(refine_fitted_edges(retain_detached_marks(fit_source_cores(recover_crop_edge_ink(ink)))))
    ink=ink.replace(
        "    const bool recover_peripheral=recover_edge_background && HasSearchFlag(search[i],peripheral_scene_fit);",
        "    const bool recover_peripheral=recover_edge_background && HasSearchFlag(search[i],peripheral_scene_fit);\n"
        "    const bool outline_fill=recover_edge_background && HasSearchFlag(search[i],outline_fill_fit);", 1)
    ink=ink.replace("if(foreign_body)atomicExch", "if(foreign_body && !outline_fill)atomicExch", 1)
    ink=ink.replace("if (!exterior && !compatible && (sides != 0 || recover_peripheral)",
                    "if (!outline_fill && !exterior && !compatible && (sides != 0 || recover_peripheral)", 1)
    at=ink.index("__global__ void orientedInk(")
    oriented_ink_block=ink[:at]+OUTLINE_FILLS+"\n\n"+ink[at:]

    preprocess_post=_slice_section(PREPROCESS,"__global__ void cropBorder(","__device__ float3 pixel(")
    sampling_body=_slice_section(PREPROCESS,"__device__ float3 pixel(","__global__ void normalize(")
    preprocess_detect_input=_slice_section(PREPROCESS,"__global__ void normalize(","// Only for short, straight UI text.")
    preprocess_recognize=_slice_section(PREPROCESS,"// Only for short, straight UI text.")

    wrap_normalize=_slice_section(WRAPPERS,"void Normalize(","__global__ void clockLoad(")
    wrap_clock_and_gate=_slice_section(WRAPPERS,"__global__ void clockLoad(","void AtlasSlot(")
    wrap_atlas=_slice_section(WRAPPERS,"void AtlasSlot(","__global__ void proposalUnion(")
    wrap_proposal_and_gate=_slice_section(WRAPPERS,"__global__ void proposalUnion(","__global__ void textGate(")
    wrap_text_gate=_slice_section(WRAPPERS,"__global__ void textGate(","void ClockLoad(")
    wrap_detect_post=_slice_section(WRAPPERS,"void ClockLoad(","void RectifyBatch(")
    wrap_recognize=_slice_section(WRAPPERS,"void RectifyBatch(","void LineColors(")
    wrap_palette=_slice_section(WRAPPERS,"void LineColors(","void InkMasks(")
    wrap_ink_cover=_slice_section(WRAPPERS,"void InkMasks(","void InkFits(")
    wrap_ink_fit=_slice_section(WRAPPERS,"void InkFits(","} // namespace okuread::prototype::gpu")

    return {
        "cuda/ocr_sampling.cuh": _header(
            "#include <okuread/prototype/gpu.hpp>\n"
            "#include <okuread/analysis/color.hpp>\n"
            "#include <cuda_runtime.h>\n"
            "#include <cuda_fp16.h>\n"
            "#include <cmath>\n",
            [sampling_body],
        ),
        "cuda/ocr_color_sampling.cuh": _header(
            '#include "ocr_sampling.cuh"\n',
            [COLOR_SAMPLER, luma_fn],
        ),
        "cuda/ocr_detect_input.cu": _unit(
            "#include <okuread/prototype/gpu.hpp>\n"
            '#include "ocr_sampling.cuh"\n'
            "#include <stdexcept>\n",
            [preprocess_detect_input],
            [wrap_normalize, wrap_atlas, wrap_text_gate],
        ),
        "cuda/ocr_detect_post.cu": _unit(
            "#include <okuread/prototype/gpu.hpp>\n"
            "#include <cuda_runtime.h>\n"
            "#include <algorithm>\n"
            "#include <cmath>\n"
            "#include <cstdlib>\n"
            "#include <stdexcept>\n"
            '#include "isolated_desktop.hpp"\n'
            '#include "gpu_runtime.hpp"\n',
            [preprocess_post, *detect_pieces],
            [wrap_clock_and_gate, wrap_proposal_and_gate, wrap_detect_post],
        ),
        "cuda/ocr_recognize.cu": _unit(
            "#include <okuread/prototype/gpu.hpp>\n"
            '#include "ocr_sampling.cuh"\n'
            '#include "compact_retries.hpp"\n'
            '#include <okuread/prototype/model_ops.hpp>\n'
            "#include <cmath>\n"
            "#include <stdexcept>\n",
            [preprocess_recognize, *recognize_pieces],
            [wrap_recognize],
        ),
        "cuda/ocr_palette.cu": _unit(
            "#include <okuread/prototype/gpu.hpp>\n"
            "#include <okuread/prototype/color_policy.hpp>\n"
            '#include "ocr_color_sampling.cuh"\n'
            "#include <cmath>\n"
            "#include <stdexcept>\n",
            [PAPER_RING, colors],
            [wrap_palette],
        ),
        "cuda/ocr_ink_cover.cu": _unit(
            "#include <okuread/prototype/gpu.hpp>\n"
            "#include <okuread/prototype/color_policy.hpp>\n"
            '#include "ocr_color_sampling.cuh"\n'
            "#include <algorithm>\n"
            "#include <cmath>\n"
            "#include <stdexcept>\n"
            '#include "gpu_runtime.hpp"\n',
            [INK_MASK],
            [wrap_ink_cover],
        ),
        "cuda/ocr_ink_fit.cu": _unit(
            "#include <okuread/prototype/gpu.hpp>\n"
            "#include <okuread/prototype/color_policy.hpp>\n"
            '#include "ocr_color_sampling.cuh"\n'
            '#include "display_core.cuh"\n'
            "#include <algorithm>\n"
            "#include <atomic>\n"
            "#include <cmath>\n"
            "#include <stdexcept>\n"
            '#include "gpu_runtime.hpp"\n',
            [WORD_MEASUREMENT, ink_at, substantial, INK_UF_HELPERS, oriented_ink_block],
            [wrap_ink_fit],
        ),
    }


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="Verify generated CUDA files match without writing.")
    args = parser.parse_args()

    outputs = build_outputs()
    retired = ROOT / "cuda/prototype_ocr.cu"
    if args.check:
        mismatches = []
        if retired.exists():
            mismatches.append("cuda/prototype_ocr.cu (retired monolith still present)")
        for rel, expected in sorted(outputs.items()):
            path = ROOT / rel
            expected_bytes = expected.encode("utf-8")
            if not path.is_file() or path.read_bytes() != expected_bytes:
                mismatches.append(rel)
        if mismatches:
            print(json.dumps({"event": "ocr_cuda_check_failed", "mismatches": mismatches}), file=sys.stderr)
            sys.exit(1)
        digests = {rel: hashlib.sha256(text.encode("utf-8")).hexdigest() for rel, text in sorted(outputs.items())}
        print(json.dumps({"event": "ocr_cuda_check_passed", "files": digests}))
        return

    written = []
    digests = {}
    for rel, content in sorted(outputs.items()):
        target = ROOT / rel
        target.parent.mkdir(exist_ok=True)
        encoded = content.encode("utf-8")
        digests[rel] = hashlib.sha256(encoded).hexdigest()
        if not target.is_file() or target.read_bytes() != encoded:
            target.write_bytes(encoded)
            written.append(rel)
    print(json.dumps({"event": "ocr_cuda_extracted", "functions": FUNCTIONS, "written": written, "files": digests}))

if __name__=="__main__":
    main()
