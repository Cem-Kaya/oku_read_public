#include "gpu_runtime.hpp"
#include "pipeline.hpp"
#include "protocol.hpp"
#include "detection_merge.hpp"
#include "isolated_desktop.hpp"
#include <okuread/prototype/gpu.hpp>
#include <okuread/prototype/model_ops.hpp>
#include <cuda_fp16.h>
#include <random>
#include <okuread/prototype/color_policy.hpp>
#include <okuread/analysis/color.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <numeric>
#include <set>
#include <stdexcept>
#include <tuple>
#include <vector>

void model_operations(okuread::prototype::Stream& stream);

namespace {
using namespace okuread::prototype;
namespace gpu=okuread::prototype::gpu;
void require(bool value,const char* message) { if(!value)throw std::runtime_error(message); }
void preprocessing(Stream& stream,bool fp16) {
    { // Check every internal edge and the detector's exact threshold.
        DeviceBuffer<float> map;DeviceBuffer<int> touched;
        std::array<float,256> values{};
        for(const int edges:{0,1,2,4,8,15})for(const float value:{.2F,.2001F}) {
            values.fill(0);values[0]=value;values[255]=value;
            check(cudaMemcpyAsync(map.reserve(256),values.data(),sizeof(values),cudaMemcpyHostToDevice,stream.get()),"border_fixture");
            gpu::CropBorder(map.get(),16,16,edges,touched.reserve(1),stream.get());int actual{};
            check(cudaMemcpyAsync(&actual,touched.get(),sizeof(int),cudaMemcpyDeviceToHost,stream.get()),"border_flag");stream.wait();
            require(bool(actual)==(edges!=0 && value>.2F),"Crop border guard threshold or edge mask differs.");
        }
    }

    { // Slot-local guards ignore neighbour slots and real-image borders.
        DeviceBuffer<float> map;DeviceBuffer<int> touched;
        DeviceBuffer<gpu::SlotBorderRequest> batch_requests;DeviceBuffer<int> batch_touched;
        std::array<float,1024> values{};
        for(int px:{3,8,11,12,19,20,23,27})for(int edges:{0,1,4,15})for(float v:{.2F,.2001F}){
            values.fill(0);values[16*32+px]=v;
            check(cudaMemcpyAsync(map.reserve(values.size()),values.data(),sizeof(values),cudaMemcpyHostToDevice,stream.get()),"slot_fixture");
            gpu::SlotBorder(map.get(),32,32,64,64,{16,16,32,32},edges,touched.reserve(1),stream.get());int actual{};
            check(cudaMemcpyAsync(&actual,touched.get(),sizeof(int),cudaMemcpyDeviceToHost,stream.get()),"slot_flag");stream.wait();
            const bool expected=v>.2F && px>=8 && px<24 && (((edges&1)&&px<12)||((edges&4)&&px>=20));
            require(bool(actual)==expected,"Slot guard differs from independent map-pixel reference.");
            const std::array<gpu::SlotBorderRequest,3> reqs{{{{0,0,16,16},15},{{16,16,32,32},edges},{{48,48,16,16},15}}};
            check(cudaMemcpyAsync(batch_requests.reserve(reqs.size()),reqs.data(),sizeof(reqs),cudaMemcpyHostToDevice,stream.get()),"slot_batch_reqs");
            gpu::SlotBorders(map.get(),32,32,64,64,batch_requests.get(),static_cast<int>(reqs.size()),batch_touched.reserve(reqs.size()),stream.get());
            std::array<int,3> batch_actual{{-1,-1,-1}};
            check(cudaMemcpyAsync(batch_actual.data(),batch_touched.get(),sizeof(batch_actual),cudaMemcpyDeviceToHost,stream.get()),"slot_batch_flags");stream.wait();
            require(batch_actual[0]==0 && bool(batch_actual[1])==expected && batch_actual[2]==0,"Batched slot-border guard differs from single-slot reference.");
        }
    }
    { // Exact component height, strict threshold boundary, capacity signalling.
        DeviceBuffer<float> map;DeviceBuffer<int> labels,count;DeviceBuffer<gpu::Region> bounds,regions;
        std::array<float,1024> values{};
        for(int y=3;y<13;++y)for(int x=2;x<5;++x)values[y*32+x]=.15F;
        values[25*32+25]=.09F;
        check(cudaMemcpyAsync(map.reserve(values.size()),values.data(),sizeof(values),cudaMemcpyHostToDevice,stream.get()),"tall_fixture");
        for(int height:{19,20,21})for(int capacity:{0,1}){
            check(cudaMemsetAsync(count.reserve(1),0,sizeof(int),stream.get()),"tall_clear");
            gpu::TallComponents(map.get(),32,32,64,64,{{100,200,64,64},1},.1F,height,labels.reserve(1024),bounds.reserve(1024),count.get(),regions.reserve(1),capacity,stream.get());
            int n{};check(cudaMemcpyAsync(&n,count.get(),sizeof(int),cudaMemcpyDeviceToHost,stream.get()),"tall_count_test");stream.wait();require(n==(height<20),"Tall component threshold or connectivity changed.");
            if(n && capacity){gpu::Region b;check(cudaMemcpyAsync(&b,regions.get(),sizeof(b),cudaMemcpyDeviceToHost,stream.get()),"tall_bounds_test");stream.wait();require(b.x==104 && b.y==206 && b.width==6 && b.height==20,"Tall component source mapping differs.");}
        }
    }
    { // Scale-routing height evidence: exact source mapping, cell minimum, internal-edge clipping.
        DeviceBuffer<float> map;DeviceBuffer<int> labels,count,heights;DeviceBuffer<gpu::Region> bounds,regions;
        const auto run=[&](const std::array<float,1024>& values,gpu::Region tile,int image_height,int floor=0){
            check(cudaMemcpyAsync(map.reserve(values.size()),values.data(),sizeof(values),cudaMemcpyHostToDevice,stream.get()),"height_fixture");
            check(cudaMemsetAsync(heights.reserve(80),0x7f,80*sizeof(int),stream.get()),"height_reset");check(cudaMemsetAsync(count.reserve(1),0,sizeof(int),stream.get()),"height_count");
            gpu::TallComponents(map.get(),32,32,64,64,{tile,1},.1F,64,labels.reserve(1024),bounds.reserve(1024),count.get(),regions.reserve(1),1,stream.get());
            gpu::ProposalHeights(labels.get(),bounds.get(),32,32,64,64,{tile,1},image_height,8,10,floor,heights.get(),stream.get());check(cudaGetLastError(),"proposal_heights");
            std::array<int,80> cells{};check(cudaMemcpyAsync(cells.data(),heights.get(),sizeof(cells),cudaMemcpyDeviceToHost,stream.get()),"height_read");stream.wait();return cells;};
        constexpr int none=0x7f7f7f7f;
        std::array<float,1024> values{};
        for(int y=3;y<13;++y)for(int x=2;x<5;++x)values[y*32+x]=.15F;   // source x 104..109, y 206..225: height 20
        for(int y=4;y<6;++y)for(int x=7;x<9;++x)values[y*32+x]=.5F;     // source x 114..117, y 208..211: height 4, same cells
        values[30*32+30]=.09F;                                           // below threshold: no evidence
        auto cells=run(values,{100,200,64,64},1000);
        for(int i=0;i<80;++i){const int expected=i==6*8+3?4:i==7*8+3?20:none;require(cells[i]==expected,"Proposer height cell minimum or source mapping differs.");}
        for(const int floor:{4,5}){cells=run(values,{100,200,64,64},1000,floor);require(cells[6*8+3]==(floor<=4?4:20) && cells[7*8+3]==20,"Proposer height floor boundary differs.");}
        values={};for(int y=0;y<10;++y)for(int x=2;x<5;++x)values[y*32+x]=.15F;  // touches the tile top
        cells=run(values,{100,200,64,64},1000);require(std::all_of(cells.begin(),cells.end(),[&](int v){return v==none;}),"An internally clipped top fragment became height evidence.");
        cells=run(values,{100,0,64,64},1000);require(cells[0*8+3]==20,"A screen-edge fragment lost its height evidence.");
        values={};for(int y=22;y<32;++y)for(int x=2;x<5;++x)values[y*32+x]=.15F; // touches the tile bottom
        cells=run(values,{100,200,64,64},1000);require(std::all_of(cells.begin(),cells.end(),[&](int v){return v==none;}),"An internally clipped bottom fragment became height evidence.");
        cells=run(values,{100,200,64,64},264);require(cells[7*8+3]==20 && cells[8*8+3]==20,"A screen-bottom fragment lost its height evidence.");
    }
    { // Stream-ordered tile accumulation, overflow sentinel and early drain.
        DeviceBuffer<float> map;DeviceBuffer<int> labels,count;
        DeviceBuffer<gpu::Region> bounds,regions;
        std::array<float,1024> values{};
        for(int y=3;y<13;++y)for(int x=2;x<5;++x)values[y*32+x]=.15F;
        check(cudaMemcpyAsync(map.reserve(values.size()),values.data(),sizeof(values),cudaMemcpyHostToDevice,stream.get()),"level_fixture");
        labels.reserve(1024);bounds.reserve(1024);regions.reserve(5);count.reserve(1);
        for(int tiles:{1,2,4})for(int capacity:{0,1,4}){
            std::array<gpu::Region,5> sentinel{};sentinel[capacity]={-7,-7,-7,-7};
            check(cudaMemcpyAsync(regions.get(),sentinel.data(),sizeof(sentinel),cudaMemcpyHostToDevice,stream.get()),"level_sentinel");
            check(cudaMemsetAsync(count.get(),0,sizeof(int),stream.get()),"level_reset");
            const auto before=stream.wait_count();
            for(int tile=0;tile<tiles;++tile)
                gpu::TallComponents(map.get(),32,32,64,64,{{tile*64,200,64,64},1},.1F,19,labels.get(),bounds.get(),count.get(),regions.get(),capacity,stream.get());
            require(stream.wait_count()==before,"Tall tile enqueue unexpectedly waited.");
            // This is also the cancellation drain contract: after any submitted
            // prefix, scratch and input remain alive until this one wait.
            int n{};std::array<gpu::Region,5> actual{};
            check(cudaMemcpyAsync(&n,count.get(),sizeof(int),cudaMemcpyDeviceToHost,stream.get()),"level_count");
            check(cudaMemcpyAsync(actual.data(),regions.get(),sizeof(actual),cudaMemcpyDeviceToHost,stream.get()),"level_regions");stream.wait();
            require(n==tiles,"Tall accumulation reset or lost a tile.");
            require(actual[capacity].x==-7,"Tall overflow wrote past capacity.");
            for(int tile=0;tile<std::min(tiles,capacity);++tile)
                require(actual[tile].x==tile*64+4 && actual[tile].y==206 && actual[tile].height==20,"Tall accumulation mapping changed.");
        }
    }
    // Overlap, dilation and clipped screen-edge cells have exact binary union.
    {
        const std::array<gpu::Region,3> rects{{{0,0,1,1},{31,33,34,30},{159,127,1,1}}};
        DeviceBuffer<gpu::Region> regions;DeviceBuffer<int> mask;
        check(cudaMemcpyAsync(regions.reserve(rects.size()),rects.data(),sizeof(rects),cudaMemcpyHostToDevice,stream.get()),"union_fixture");
        for(int dilation=0;dilation<=2;++dilation){
            check(cudaMemsetAsync(mask.reserve(20),0,20*sizeof(int),stream.get()),"union_clear");
            gpu::ProposalUnion(regions.get(),int(rects.size()),5,4,dilation,mask.get(),stream.get());
            std::array<int,20> cells{};check(cudaMemcpyAsync(cells.data(),mask.get(),sizeof(cells),cudaMemcpyDeviceToHost,stream.get()),"union_read");stream.wait();
            for(int y=0;y<4;++y)for(int x=0;x<5;++x){
                bool expected=false;for(const auto r:rects)expected|=x>=std::max(0,r.x/32-dilation) && x<std::min(5,(r.x+r.width+31)/32+dilation) && y>=std::max(0,r.y/32-dilation) && y<std::min(4,(r.y+r.height+31)/32+dilation);
                require(cells[y*5+x]==int(expected),"GPU proposal union differs from exact reference.");
            }
        }
    }
    constexpr int w=9,h=7,ow=32,oh=32;
    std::vector<std::uint16_t> data(w*h*(fp16?4:2));auto* raw=reinterpret_cast<unsigned char*>(data.data());
    std::array<okuread::color::Bgra,w*h> canonical;
    for(int i=0;i<w*h;++i) {
        if(fp16) {
            for(int c=0;c<4;++c)data[i*4+c]=c==3?0x3c00:static_cast<std::uint16_t>(0x3000+(i*17+c*31)%256);
            const auto linear=[&](int c) { return std::bit_cast<float>((static_cast<std::uint32_t>(data[i*4+c])<<13)+0x38000000U); };
            canonical[i]=okuread::color::canonical_scrgb({linear(0),linear(1),linear(2),linear(3)},{});
        } else {
            for(int c=0;c<4;++c)raw[i*4+c]=c==3?255:static_cast<unsigned char>((i*17+c*31)%256);
            canonical[i]={raw[i*4],raw[i*4+1],raw[i*4+2],255};
        }
    }
    const cudaChannelFormatDesc format=fp16?cudaChannelFormatDesc{16,16,16,16,cudaChannelFormatKindFloat}:
        cudaChannelFormatDesc{8,8,8,8,cudaChannelFormatKindUnsigned};
    cudaArray_t array{};check(cudaMallocArray(&array,&format,w,h,cudaArraySurfaceLoadStore),"fixture_array");
    const size_t pitch=w*(fp16?8U:4U);
    check(cudaMemcpy2DToArrayAsync(array,0,0,data.data(),pitch,pitch,h,cudaMemcpyHostToDevice,stream.get()),"upload_generated_fixture");
    cudaResourceDesc desc{};desc.resType=cudaResourceTypeArray;desc.res.array.array=array;
    cudaSurfaceObject_t surface{};check(cudaCreateSurfaceObject(&surface,&desc),"fixture_surface");
    DeviceBuffer<gpu::Region> masks;const gpu::Region masked{1,1,3,2};
    check(cudaMemcpyAsync(masks.reserve(1),&masked,sizeof(masked),cudaMemcpyHostToDevice,stream.get()),"fixture_privacy_rectangle");
    DeviceBuffer<float> tensor;HostBuffer<float> observed;
    const gpu::Image image{surface,w,h,fp16?1:0,80,masks.get(),1};
    for(const int divisor:{1,2,4}) {
    const int test_scale=divisor==1?2:1;
    const int rw=(w+divisor-1)/divisor*test_scale,rh=(h+divisor-1)/divisor*test_scale;
    for(const auto roi:{gpu::Region{0,0,rw,rh},gpu::Region{1,1,rw-1,rh-1}}) {
    gpu::Normalize(image,{roi,test_scale},tensor.reserve(3*ow*oh),ow,oh,stream.get(),divisor);check(cudaGetLastError(),"normalize_fixture");
    check(cudaMemcpyAsync(observed.reserve(3*ow*oh),tensor.get(),3*ow*oh*sizeof(float),cudaMemcpyDeviceToHost,stream.get()),"synthetic_tensor_reference");stream.wait();
    auto channel=[&](int x,int y,int c) {
        if(x>=masked.x && y>=masked.y && x<masked.x+masked.width && y<masked.y+masked.height)return 255.0F;
        const auto pixel=canonical[y*w+x];return static_cast<float>(c==0?pixel.b:c==1?pixel.g:pixel.r);
    };
    double worst=0;
    for(int y=0;y<oh;++y)for(int x=0;x<ow;++x)for(int c=0;c<3;++c) {
        float value=255;
        if(x<roi.width && y<roi.height) {
            const float sx=std::clamp((roi.x+x+.5F)*divisor/test_scale-.5F,0.0F,w-1.0F),sy=std::clamp((roi.y+y+.5F)*divisor/test_scale-.5F,0.0F,h-1.0F);
            const int ix=static_cast<int>(sx),iy=static_cast<int>(sy),jx=std::min(ix+1,w-1),jy=std::min(iy+1,h-1);
            const float u=sx-ix,v=sy-iy;
            value=(channel(ix,iy,c)*(1-u)+channel(jx,iy,c)*u)*(1-v)+(channel(ix,jy,c)*(1-u)+channel(jx,jy,c)*u)*v;
        }
        const float mean[3]{.485F,.456F,.406F},dev[3]{.229F,.224F,.225F};
        const auto expected=(value/255-mean[c])/dev[c];
        worst=std::max(worst,static_cast<double>(std::abs(observed.get()[c*ow*oh+y*ow+x]-expected)));
    }
    require(worst<0.00001,"Surface normalization, padding or privacy differs from CPU reference.");
    }
    }
    // Several windows in one tensor: each slot repeats Normalize's sampling at
    // its own divisor, privacy included; every other pixel is white.
    {
        gpu::WindowSheet sheet{};sheet.count=3;
        sheet.slot[0]={1,1,8,4,6,5,1};sheet.slot[1]={0,0,16,20,4,3,2};sheet.slot[2]={4,0,0,12,2,2,4};
        check(cudaMemsetAsync(tensor.get(),0x7f,3*ow*oh*sizeof(float),stream.get()),"window_sheet_sentinel");
        gpu::NormalizeWindows(image,sheet,tensor.get(),ow,oh,stream.get());check(cudaGetLastError(),"window_sheet_fixture");
        check(cudaMemcpyAsync(observed.get(),tensor.get(),3*ow*oh*sizeof(float),cudaMemcpyDeviceToHost,stream.get()),"window_sheet_reference");stream.wait();
        double worst=0;
        for(int y=0;y<oh;++y)for(int x=0;x<ow;++x)for(int c=0;c<3;++c) {
            const auto channel=[&](int xx,int yy){
                if(xx>=masked.x && yy>=masked.y && xx<masked.x+masked.width && yy<masked.y+masked.height)return 255.F;
                const auto v=canonical[yy*w+xx];return float(c==0?v.b:c==1?v.g:v.r);
            };
            float value=255;
            for(int k=0;k<sheet.count;++k) {
                const auto& slot=sheet.slot[k];
                if(x<slot.x || y<slot.y || x>=slot.x+slot.columns || y>=slot.y+slot.rows)continue;
                const float sx=std::clamp(slot.source_x+(x-slot.x+.5F)*slot.divisor-.5F,0.0F,w-1.0F),sy=std::clamp(slot.source_y+(y-slot.y+.5F)*slot.divisor-.5F,0.0F,h-1.0F);
                const int ix=static_cast<int>(sx),iy=static_cast<int>(sy),jx=std::min(ix+1,w-1),jy=std::min(iy+1,h-1);
                const float u=sx-ix,v=sy-iy;
                value=(channel(ix,iy)*(1-u)+channel(jx,iy)*u)*(1-v)+(channel(ix,jy)*(1-u)+channel(jx,jy)*u)*v;
            }
            const float means[3]{.485F,.456F,.406F},dev[3]{.229F,.224F,.225F};
            worst=std::max(worst,double(std::abs(observed.get()[c*ow*oh+y*ow+x]-(value/255-means[c])/dev[c])));
        }
        require(worst<.00001,"Window sheet sampling, padding or privacy differs from CPU reference.");
        // One window at the origin is Normalize's own tensor, bit for bit.
        for(const int divisor:{1,2,4}) {
            const int columns=(w+divisor-1)/divisor,rows=(h+divisor-1)/divisor;
            gpu::WindowSheet one{};one.count=1;one.slot[0]={0,0,0,0,columns,rows,divisor};
            HostBuffer<float> reference;
            gpu::Normalize(image,{{0,0,columns,rows},1},tensor.get(),ow,oh,stream.get(),divisor);check(cudaGetLastError(),"window_sheet_normalize");
            check(cudaMemcpyAsync(reference.reserve(3*ow*oh),tensor.get(),3*ow*oh*sizeof(float),cudaMemcpyDeviceToHost,stream.get()),"window_sheet_normalize_copy");
            gpu::NormalizeWindows(image,one,tensor.get(),ow,oh,stream.get());check(cudaGetLastError(),"window_sheet_single");
            check(cudaMemcpyAsync(observed.get(),tensor.get(),3*ow*oh*sizeof(float),cudaMemcpyDeviceToHost,stream.get()),"window_sheet_single_copy");stream.wait();
            require(!std::memcmp(reference.get(),observed.get(),3*ow*oh*sizeof(float)),"A single window differs from Normalize.");
        }
        const auto refused=[&](gpu::WindowSheet bad){try{gpu::NormalizeWindows(image,bad,tensor.get(),ow,oh,stream.get());}catch(const std::invalid_argument&){return true;}return false;};
        auto overlap=sheet;overlap.slot[1].x=9;overlap.slot[1].y=5;
        auto outside=sheet;outside.slot[0].x=ow-5;
        auto beyond=sheet;beyond.slot[1].source_x=3;
        auto scale=sheet;scale.slot[2].divisor=3;
        auto none=sheet;none.count=0;
        auto many=sheet;many.count=gpu::window_slot_capacity+1;
        require(refused(overlap) && refused(outside) && refused(beyond) && refused(scale) && refused(none) && refused(many),"An invalid window sheet was accepted.");
    }
    // Atlas placement, ROI edge replication and privacy use an independent
    // CPU bilinear reference in both source formats, including padded gutter.
    // Scale-1 slots (detector scale routing) sample each source pixel centre once.
    for(const int slot_scale:{2,1}){
        const gpu::Region source{1,1,5,4},slot=slot_scale==2?gpu::Region{4,3,16,14}:gpu::Region{4,3,9,8};
        gpu::AtlasSlot(image,source,slot,tensor.get(),ow,oh,stream.get(),slot_scale);
        check(cudaGetLastError(),"atlas_fixture");
        check(cudaMemcpyAsync(observed.get(),tensor.get(),3*ow*oh*sizeof(float),cudaMemcpyDeviceToHost,stream.get()),"atlas_reference");stream.wait();
        double worst=0;
        for(int y=0;y<slot.height;++y)for(int x=0;x<slot.width;++x)for(int c=0;c<3;++c){
            const float sx=std::clamp(source.x+(x+.5F)/slot_scale-.5F,float(source.x),float(source.x+source.width-1));
            const float sy=std::clamp(source.y+(y+.5F)/slot_scale-.5F,float(source.y),float(source.y+source.height-1));
            const int ix=int(sx),iy=int(sy),jx=std::min(ix+1,source.x+source.width-1),jy=std::min(iy+1,source.y+source.height-1);
            const auto channel=[&](int xx,int yy){
                if(xx>=masked.x && yy>=masked.y && xx<masked.x+masked.width && yy<masked.y+masked.height)return 255.F;
                const auto v=canonical[yy*w+xx];return float(c==0?v.b:c==1?v.g:v.r);
            };
            const float u=sx-ix,v=sy-iy;
            const float value=(channel(ix,iy)*(1-u)+channel(jx,iy)*u)*(1-v)+(channel(ix,jy)*(1-u)+channel(jx,jy)*u)*v;
            const float means[3]{.485F,.456F,.406F},dev[3]{.229F,.224F,.225F};
            worst=std::max(worst,double(std::abs(observed.get()[c*ow*oh+(slot.y+y)*ow+slot.x+x]-(value/255-means[c])/dev[c])));
        }
        require(worst<.00001,"Atlas placement, halo replication or privacy differs from CPU reference.");
    }
    { // One batched launch writes the same bits as one launch per slot, and nothing outside the slots.
        const std::array<gpu::AtlasSlotRequest,5> requests{{{{1,1,5,4},{0,0,16,14},2,0},{{0,0,9,7},{16,0,9,7},1,0},
            {{3,2,4,5},{0,14,8,10},2,0},{{2,3,6,3},{16,16,13,11},2,0},{{8,6,1,1},{25,0,7,3},1,0}}};
        auto batch=requests;int blocks=0;for(auto& r:batch){r.first_block=blocks;blocks+=(r.atlas.width*r.atlas.height+255)/256;}
        DeviceBuffer<gpu::AtlasSlotRequest> device_requests;HostBuffer<float> sequential;
        check(cudaMemsetAsync(tensor.get(),0x7f,3*ow*oh*sizeof(float),stream.get()),"atlas_sequential_sentinel");
        for(const auto& r:requests)gpu::AtlasSlot(image,r.source,r.atlas,tensor.get(),ow,oh,stream.get(),r.scale);
        check(cudaMemcpyAsync(sequential.reserve(3*ow*oh),tensor.get(),3*ow*oh*sizeof(float),cudaMemcpyDeviceToHost,stream.get()),"atlas_sequential_read");
        check(cudaMemsetAsync(tensor.get(),0x7f,3*ow*oh*sizeof(float),stream.get()),"atlas_batch_sentinel");
        check(cudaMemcpyAsync(device_requests.reserve(batch.size()),batch.data(),sizeof(batch),cudaMemcpyHostToDevice,stream.get()),"atlas_batch_requests");
        gpu::AtlasSlots(image,device_requests.get(),static_cast<int>(batch.size()),blocks,tensor.get(),ow,oh,stream.get());check(cudaGetLastError(),"atlas_batch");
        check(cudaMemcpyAsync(observed.get(),tensor.get(),3*ow*oh*sizeof(float),cudaMemcpyDeviceToHost,stream.get()),"atlas_batch_read");stream.wait();
        require(std::memcmp(observed.get(),sequential.get(),3*ow*oh*sizeof(float))==0,"Batched atlas slots differ from per-slot launches.");
    }
    // Independent synthetic tensor reference covers the original curved map,
    // the valid crop prefix and privacy before bilinear sampling in both formats.
    constexpr int rw=1024,rh=48,samples=2;
    std::array<gpu::Quad,samples> crops{};
    crops[0].validWidth=19;const std::array<float,8> corners{.5F,.5F,8.5F,.8F,8.F,6.5F,.8F,6.2F};std::copy(corners.begin(),corners.end(),crops[0].xy);
    crops[1].validWidth=27;auto& curve=crops[1].ribbon;
    curve.ox=.3;curve.oy=2;curve.ux=7.3;curve.uy=.2;curve.vx=0;curve.vy=1;
    curve.a=.5;curve.b=-2;curve.c=2;curve.h0=1.2;curve.h1=.1;curve.start=.1;curve.end=.9;curve.valid=true;
    require(curve.Inside(w,h),"Synthetic ribbon left the generated source.");
    DeviceBuffer<gpu::Quad> device_crops;
    check(cudaMemcpyAsync(device_crops.reserve(samples),crops.data(),sizeof(crops),cudaMemcpyHostToDevice,stream.get()),"upload_generated_rectification_geometry");
    constexpr size_t tensor_count=samples*3*rw*rh;
    gpu::RectifyBatch(image,device_crops.get(),0,samples,tensor.reserve(tensor_count),rw,stream.get());check(cudaGetLastError(),"rectification_fixture");
    check(cudaMemcpyAsync(observed.reserve(tensor_count),tensor.get(),tensor_count*sizeof(float),cudaMemcpyDeviceToHost,stream.get()),"synthetic_rectification_tensor_reference");stream.wait();
    double rectify_error{};
    for(int s=0;s<samples;++s)for(int y=0;y<rh;++y)for(int x=0;x<rw;++x) {
        const auto& q=crops[s];const float u=(x+.5F)/q.validWidth,v=(y+.5F)/rh;float sx{},sy{};
        if(q.ribbon.valid) { const auto p=q.ribbon.At(u,v);sx=static_cast<float>(p.x)-.5F;sy=static_cast<float>(p.y)-.5F; }
        else { sx=q.xy[0]*(1-u)*(1-v)+q.xy[2]*u*(1-v)+q.xy[4]*u*v+q.xy[6]*(1-u)*v-.5F;
               sy=q.xy[1]*(1-u)*(1-v)+q.xy[3]*u*(1-v)+q.xy[5]*u*v+q.xy[7]*(1-u)*v-.5F; }
        sx=std::clamp(sx,0.0F,w-1.0F);sy=std::clamp(sy,0.0F,h-1.0F);
        const int ix=static_cast<int>(sx),iy=static_cast<int>(sy),jx=std::min(ix+1,w-1),jy=std::min(iy+1,h-1);const float a=sx-ix,b=sy-iy;
        for(int c=0;c<3;++c) {
            const auto channel=[&](int px,int py) {
                if(px>=masked.x && py>=masked.y && px<masked.x+masked.width && py<masked.y+masked.height)return 255.0F;
                const auto p=canonical[py*w+px];return static_cast<float>(c==0?p.b:c==1?p.g:p.r);
            };
            const auto value=(channel(ix,iy)*(1-a)+channel(jx,iy)*a)*(1-b)+(channel(ix,jy)*(1-a)+channel(jx,jy)*a)*b;
            const auto expected=x>=q.validWidth?0.0F:(value/255-.5F)*2;
            rectify_error=std::max(rectify_error,static_cast<double>(std::abs(observed.get()[((s*3+c)*rh+y)*rw+x]-expected)));
        }
    }
    require(rectify_error<0.00002,"Curved/quad rectification, valid-prefix padding or privacy differs from the CPU tensor reference.");
    // Packed rows repeat each crop's rectified columns bit for bit at its
    // slot offset (twice for the curve, in two rows) and the unpacked grey
    // padding everywhere else, including the seam gaps.
    gpu::PackLayout layout{};layout.rows=2;layout.slots=3;layout.rowFirst[0]=0;layout.rowFirst[1]=2;layout.rowFirst[2]=3;
    layout.slot[0]={0,0,0,19};layout.slot[1]={1,0,64,27};layout.slot[2]={1,1,8,27};
    DeviceBuffer<float> packed_tensor;HostBuffer<float> packed;
    gpu::RectifyPacked(image,device_crops.get(),layout,packed_tensor.reserve(tensor_count),stream.get());check(cudaGetLastError(),"packed_rectification_fixture");
    check(cudaMemcpyAsync(packed.reserve(tensor_count),packed_tensor.get(),tensor_count*sizeof(float),cudaMemcpyDeviceToHost,stream.get()),"packed_rectification_tensor");stream.wait();
    size_t packed_differences{};
    for(int r=0;r<2;++r)for(int c=0;c<3;++c)for(int y=0;y<rh;++y)for(int x=0;x<rw;++x) {
        int sample=-1,column=0;
        for(int k=layout.rowFirst[r];k<layout.rowFirst[r+1];++k)if(x>=layout.slot[k].offset && x<layout.slot[k].offset+layout.slot[k].width){sample=layout.slot[k].crop;column=x-layout.slot[k].offset;}
        const float expected=sample<0?observed.get()[((0*3+c)*rh+y)*rw+rw-1]:observed.get()[((sample*3+c)*rh+y)*rw+column];
        const float actual=packed.get()[((r*3+c)*rh+y)*rw+x];
        packed_differences+=std::memcmp(&expected,&actual,sizeof(float))!=0;
    }
    require(packed_differences==0,"Packed rectification differs from the unpacked crop columns or padding.");
    gpu::PackLayout overlapping=layout;overlapping.slot[1].offset=16;bool refused=false;
    try{gpu::RectifyPacked(image,device_crops.get(),overlapping,packed_tensor.get(),stream.get());}catch(const std::invalid_argument&){refused=true;}
    require(refused,"Overlapping packed slots were accepted.");
    check(cudaDestroySurfaceObject(surface),"release_fixture_surface");check(cudaFreeArray(array),"release_fixture_array");
    std::cout << "{\"event\":\"prototype_sampler_reference\",\"fp16\":" << (fp16?"true":"false") << ",\"scaled_odd_origin_checked\":true,\"curved_rectification_reference\":true}\n";
}
void detector(Stream& stream) {
    constexpr int w=256,h=256;std::vector<float> map(w*h);
    for(int y=0;y<h;y+=8)for(int x=0;x<w;x+=8)for(int dy=0;dy<4;++dy)for(int dx=0;dx<4;++dx)map[(y+dy)*w+x+dx]=.8F;
    DeviceBuffer<float> probability;DeviceBuffer<int> labels;DeviceBuffer<gpu::DetectionStatus> count;
    DeviceBuffer<gpu::Component> components;DeviceBuffer<gpu::Quad> quads;
    HostBuffer<gpu::DetectionStatus> observed;HostBuffer<gpu::Quad> output;
    const gpu::Quad guard{{-7,-7,-7,-7,-7,-7,-7,-7},-7,-7,gpu::QuadEncoding{-7},-7};
    check(cudaMemcpyAsync(probability.reserve(map.size()),map.data(),map.size()*sizeof(float),cudaMemcpyHostToDevice,stream.get()),"upload_generated_probability_map");
    check(cudaMemcpyAsync(quads.reserve(129)+128,&guard,sizeof(guard),cudaMemcpyHostToDevice,stream.get()),"detector_guard");
    gpu::Detect(probability.get(),w,h,w,h,labels.reserve(map.size()),components.reserve(map.size()),quads.get(),count.reserve(1),stream.get());
    check(cudaGetLastError(),"generated_dense_detector");
    check(cudaMemcpyAsync(observed.reserve(1),count.get(),sizeof(gpu::DetectionStatus),cudaMemcpyDeviceToHost,stream.get()),"eligible_component_count");
    check(cudaMemcpyAsync(output.reserve(129),quads.get(),129*sizeof(gpu::Quad),cudaMemcpyDeviceToHost,stream.get()),"synthetic_quad_metadata");stream.wait();
    require(observed.get()->eligible==1024 && !observed.get()->invalid_probability,"Detector silently lost overflow count.");
    require(observed.get()->above_threshold==16384 && observed.get()->maximum==.8F,"Detector statistics changed during reduction.");
    require(std::memcmp(output.get()+128,&guard,sizeof(guard))==0,"Detector exceeded bounded output.");
    for(int i=0;i<128;++i)require(output.get()[i].componentRoot==(i/32)*8*w+(i%32)*8,"Detector order is not stable raster order.");
    const auto bad=std::numeric_limits<float>::quiet_NaN();
    check(cudaMemcpyAsync(probability.get()+7,&bad,sizeof(bad),cudaMemcpyHostToDevice,stream.get()),"corrupt_detector_probability");
    gpu::Detect(probability.get(),w,h,w,h,labels.get(),components.get(),quads.get(),count.get(),stream.get());
    check(cudaMemcpyAsync(observed.get(),count.get(),sizeof(gpu::DetectionStatus),cudaMemcpyDeviceToHost,stream.get()),"detector_invalid_probability_flag");stream.wait();
    require(observed.get()->invalid_probability==1,"Detector accepted a non-finite output probability.");
    // Partial warps/blocks, threshold equality and invalid lanes must not add
    // padding pixels or discard the valid maximum in their reduction group.
    for(const int size:{1,31,32,33,255,256,257,513}){
        std::vector<float> values(size,.2F);values.back()=.91F;
        if(size>1)values[0]=std::numeric_limits<float>::quiet_NaN();
        if(size>2)values[1]=-.1F;
        if(size>3)values[2]=1.01F;
        check(cudaMemcpyAsync(probability.get(),values.data(),values.size()*sizeof(float),cudaMemcpyHostToDevice,stream.get()),"partial_detector_statistics_input");
        gpu::Detect(probability.get(),size,1,size,1,labels.get(),components.get(),quads.get(),count.get(),stream.get());
        check(cudaMemcpyAsync(observed.get(),count.get(),sizeof(gpu::DetectionStatus),cudaMemcpyDeviceToHost,stream.get()),"partial_detector_statistics_output");stream.wait();
        require(observed.get()->above_threshold==1 && observed.get()->maximum==.91F && observed.get()->invalid_probability==(size>1),"Partial detector statistics or invalid lanes changed.");
    }
    std::cout << "{\"event\":\"prototype_dense_detector\",\"eligible\":1024,\"emitted\":128,\"overflow_preserved\":true}\n";
}
void detector_root_emission(Stream& stream) {
    constexpr int columns=96,w=4*columns+1,capacity=gpu::detection_capacity;
    constexpr int scratch_size=3600;
    const gpu::Quad guard{{-7,-7,-7,-7,-7,-7,-7,-7},-7,-7,gpu::QuadEncoding{-7},-7};
    std::array<gpu::Quad,capacity+1> guarded;
    guarded.fill(guard);
    DeviceBuffer<float> probability;
    DeviceBuffer<int> labels,scratch;
    DeviceBuffer<gpu::Component> components;
    DeviceBuffer<gpu::DetectionStatus> status;
    DeviceBuffer<gpu::Quad> quads;
    HostBuffer<int> roots;
    HostBuffer<gpu::DetectionStatus> count;
    HostBuffer<gpu::Quad> output;
    for(const int total:{4,1025,scratch_size-1,scratch_size}){
        const int h=4*((total+columns-1)/columns)+1;
        std::vector<float> map(w*h);
        std::vector<int> expected(map.size(),-1);
        const auto root=[](int i){return (i/columns)*4*w+(i%columns)*4;};
        for(int i=0;i<total;++i){
            for(int y=0;y<3;++y)for(int x=0;x<3;++x){
                const int pixel=root(i)+y*w+x;
                map[pixel]=.875F;expected[pixel]=root(i);
            }
        }
        check(cudaMemcpyAsync(probability.reserve(map.size()),map.data(),map.size()*sizeof(float),
                              cudaMemcpyHostToDevice,stream.get()),"root_emit_probability");
        std::array<gpu::Quad,capacity> reference;
        const int emitted=std::min(total,capacity);
        // Null scratch uses the R2 count/offset/emit kernels. These square
        // components qualify in both modes and do not need a ribbon.
        for(const bool compact:{false,true}){
            check(cudaMemcpyAsync(quads.reserve(guarded.size()),guarded.data(),sizeof(guarded),
                                  cudaMemcpyHostToDevice,stream.get()),"root_emit_guard");
            auto* compact_scratch=compact?scratch.reserve(scratch_size):nullptr;
            gpu::Detect(probability.get(),w,h,w,h,labels.reserve(map.size()),components.reserve(map.size()),
                        quads.get(),status.reserve(1),stream.get(),compact_scratch);
            check(cudaGetLastError(),"root_emit_detect");
            check(cudaMemcpyAsync(count.reserve(1),status.get(),sizeof(gpu::DetectionStatus),
                                  cudaMemcpyDeviceToHost,stream.get()),"root_emit_status");
            check(cudaMemcpyAsync(output.reserve(guarded.size()),quads.get(),sizeof(guarded),
                                  cudaMemcpyDeviceToHost,stream.get()),"root_emit_quads");
            int observed_roots=0;
            if(compact){
                check(cudaMemcpyAsync(&observed_roots,compact_scratch+scratch_size-1,sizeof(int),
                                      cudaMemcpyDeviceToHost,stream.get()),"root_emit_scratch_count");
                check(cudaMemcpyAsync(roots.reserve(map.size()),labels.get(),map.size()*sizeof(int),
                                      cudaMemcpyDeviceToHost,stream.get()),"root_emit_labels");
            }
            stream.wait();
            require(count.get()->eligible==total && count.get()->above_threshold==9*total &&
                    !count.get()->invalid_probability && count.get()->maximum==.875F,"Detector emission lost qualifying roots or statistics.");
            if(compact)require(observed_roots==total && std::equal(expected.begin(),expected.end(),roots.get()),
                               "Detector compact-list boundary changed raster roots.");
            for(int i=0;i<emitted;++i){
                const auto& q=output.get()[i];
                require(q.componentRoot==root(i),"Detector emission changed stable raster order.");
                if(!compact)reference[i]=q;
                else {
                    const auto& ref=reference[i];
                    require(std::equal(std::begin(q.xy),std::end(q.xy),std::begin(ref.xy)) &&
                            q.score==ref.score && q.validWidth==ref.validWidth,
                            "Detector compact or overflow box differs from the R2 emitter.");
                }
            }
            for(int i=emitted;i<=capacity;++i)
                require(std::memcmp(output.get()+i,&guard,sizeof(guard))==0,"Detector emission overwrote its output guard.");
        }
        std::cout << "{\"event\":\"prototype_root_emission\",\"roots\":" << total
                  << ",\"emitted\":" << emitted << ",\"r2_boxes_match\":true}\n";
    }
}
void detector_connectivity(Stream& stream) {
    DeviceBuffer<float> probability;DeviceBuffer<int> labels,offsets;DeviceBuffer<gpu::Component> components;
    DeviceBuffer<gpu::Quad> quads;DeviceBuffer<gpu::DetectionStatus> status;HostBuffer<int> observed;
    unsigned cases{};std::uint32_t random=0x10473U;
    for(const auto size:{std::array{33,31},std::array{257,17},std::array{960,64},std::array{32,255},std::array{960,960}})for(unsigned pattern=0;pattern<6;++pattern){
        const auto w=size[0],h=size[1];std::vector<float> map(static_cast<size_t>(w)*h);
        for(int y=0;y<h;++y)for(int x=0;x<w;++x){random=random*1664525U+1013904223U;
            const bool ink=pattern==0 || (pattern==1?(y%7<3 || x%11==0):
                pattern==2?random%5<2:pattern==3?(x==y%w || x+1==y%w):
                pattern==4?(y%4==0 || x==(y/4%2?w-1:0)):
                (std::min({x,y,w-1-x,h-1-y})%4==0 || x==y));
            map[static_cast<size_t>(y)*w+x]=ink?.85F:0;
        }
        std::vector<int> expected(map.size(),-1),pending;
        for(int first=0;first<w*h;++first)if(map[first]>.2F && expected[first]<0){
            pending.clear();pending.push_back(first);expected[first]=first;
            for(size_t k=0;k<pending.size();++k){const auto x=pending[k]%w,y=pending[k]/w;
                for(int dy=-1;dy<=1;++dy)for(int dx=-1;dx<=1;++dx){const auto nx=x+dx,ny=y+dy;
                    if(nx<0 || ny<0 || nx>=w || ny>=h)continue;const auto next=ny*w+nx;
                    if(map[next]>.2F && expected[next]<0){expected[next]=first;pending.push_back(next);}
                }
            }
        }
        check(cudaMemcpyAsync(probability.reserve(map.size()),map.data(),map.size()*sizeof(float),cudaMemcpyHostToDevice,stream.get()),"connected_component_fixture");
        gpu::Detect(probability.get(),w,h,w,h,labels.reserve(map.size()),components.reserve(map.size()),quads.reserve(gpu::detection_capacity),status.reserve(1),stream.get(),offsets.reserve(3600));
        check(cudaGetLastError(),"connected_component_detect");
        check(cudaMemcpyAsync(observed.reserve(map.size()),labels.get(),map.size()*sizeof(int),cudaMemcpyDeviceToHost,stream.get()),"connected_component_roots");stream.wait();
        require(std::equal(expected.begin(),expected.end(),observed.get()),"Concurrent detector union changed eight-connected raster roots.");++cases;
    }
    std::cout << "{\"event\":\"prototype_component_roots\",\"passed\":true,\"cases\":" << cases << ",\"independent_cpu_oracle\":true,\"capture_used\":false}\n";
}
void detector_background_reuse(Stream& stream) {
    constexpr int w=32,h=32,n=w*h,root=10*w+10;
    std::vector<float> map(n);
    DeviceBuffer<float> probability;DeviceBuffer<int> labels;DeviceBuffer<gpu::Component> components;
    DeviceBuffer<gpu::Quad> quads;DeviceBuffer<gpu::DetectionStatus> status;
    HostBuffer<gpu::DetectionStatus> counts;HostBuffer<gpu::Component> observed;
    probability.reserve(n);labels.reserve(n);components.reserve(n);quads.reserve(gpu::detection_capacity);status.reserve(1);counts.reserve(1);observed.reserve(n);
    // Positive stale n and score make either omitted background guard visible.
    // The input is generated probabilities; readback is component metadata only.
    check(cudaMemsetAsync(components.get(),0x3f,n*sizeof(gpu::Component),stream.get()),"poison_component_metadata");
    unsigned cases{};
    for(int iteration=0;iteration<6;++iteration){
        const bool foreground=iteration%2!=0;std::fill(map.begin(),map.end(),0.F);
        if(foreground)for(int y=10;y<13;++y)for(int x=10;x<13;++x)map[y*w+x]=.8F;
        check(cudaMemcpyAsync(probability.get(),map.data(),n*sizeof(float),cudaMemcpyHostToDevice,stream.get()),"background_reuse_map");
        gpu::Detect(probability.get(),w,h,w,h,labels.get(),components.get(),quads.get(),status.get(),stream.get());
        check(cudaGetLastError(),"background_reuse_detect");
        check(cudaMemcpyAsync(counts.get(),status.get(),sizeof(gpu::DetectionStatus),cudaMemcpyDeviceToHost,stream.get()),"background_reuse_counts");
        check(cudaMemcpyAsync(observed.get(),components.get(),n*sizeof(gpu::Component),cudaMemcpyDeviceToHost,stream.get()),"background_reuse_metadata");stream.wait();
        require(counts.get()->eligible==int(foreground) && !counts.get()->invalid_probability,"Stale background score became a detection.");
        for(int i=0;i<n;++i)if(map[i]==0)require(observed.get()[i].n==0 && observed.get()[i].score==0,"Background component guards were not reset.");
        if(foreground)require(observed.get()[root].n==9 && observed.get()[root].score>0,"Reused foreground component lost its initialized moments.");
        ++cases;
    }
    std::cout << "{\"event\":\"prototype_background_component_reuse\",\"passed\":true,\"cases\":" << cases << ",\"poisoned_metadata\":true,\"capture_used\":false}\n";
}
void worker_metrics_contract(){
    using namespace okuread::prototype::ipc;WorkerTiming good;good.monitors=2;good.detector_calls=48;good.recognizer_calls=17;
    for(unsigned k=0;k<good.milliseconds.size();++k)good.milliseconds[k]=k*.125;
    const auto decode=[](const Writer& value){Reader reader{value.bytes};require(reader.token()==okuread::RequestToken{1,2},"Worker timing token changed.");return WorkerTiming::decode(reader);};
    const auto valid=good.encode_for({1,2});const auto result=decode(valid);
    require(result.milliseconds==good.milliseconds && result.monitors==2 && result.detector_calls==48 && result.recognizer_calls==17,"Worker timing round trip changed.");
    unsigned rejected{};
    const auto refuse=[&](const Writer& value){try{(void)decode(value);}catch(const std::exception&){++rejected;}};
    for(const double bad:{-1.,std::numeric_limits<double>::quiet_NaN(),std::numeric_limits<double>::infinity(),900001.}){auto changed=good;changed.milliseconds[0]=bad;refuse(changed.encode_for({1,2}));}
    auto changed=good;changed.monitors=0;refuse(changed.encode_for({1,2}));changed.monitors=33;refuse(changed.encode_for({1,2}));
    changed=good;changed.detector_calls=131073;refuse(changed.encode_for({1,2}));changed=good;changed.recognizer_calls=262145;refuse(changed.encode_for({1,2}));
    auto short_packet=valid;short_packet.bytes.pop_back();refuse(short_packet);auto extra=valid;extra.bytes.push_back(std::byte{});refuse(extra);
    require(rejected==10,"Invalid worker timings were accepted.");
    std::cout << "{\"event\":\"prototype_worker_metrics\",\"passed\":true,\"negative_cases\":10,\"capture_used\":false}\n";
}
// Compare the warp reduction to a serial maximum, including ties between
// lanes, warps and iterations. Invalid suffixes must veto the entire row.
void ctc_reduction(Stream& stream) {
    constexpr int samples=8, steps=8, classes=18710, total=samples*steps;
    std::vector<float> input(total*classes);
    std::array<gpu::Quad,samples> regions{};
    for(auto& region:regions)region.validWidth=512;
    for(int i=0;i<total;++i) {
        auto* p=input.data()+size_t(i)*classes;
        p[(i*131+31)%classes]=.9F;
        p[classes-1]=.9F;
        p[256+i%32]=.9F;
    }
    std::fill_n(input.data(),classes,0.F);input[0]=-0.F;
    input[classes+513]=1.0001F;
    input[2*classes+32]=input[2*classes+256]=.97F;
    input[3*classes+255]=input[3*classes+512]=.97F;
    input[4*classes+classes-1]=1.F;
    constexpr std::array invalid{-.01F,1.0002F,std::numeric_limits<float>::infinity(),
                                 -std::numeric_limits<float>::infinity(),std::numeric_limits<float>::quiet_NaN()};
    for(size_t i=0;i<invalid.size();++i)
        input[((i+1)*steps+steps-1)*classes+classes-1-i*33]=invalid[i];
    DeviceBuffer<float> values,scores;DeviceBuffer<int> ids,counts;
    DeviceBuffer<gpu::Token> tokens;DeviceBuffer<gpu::Quad> quads;
    HostBuffer<int> winners,observed;HostBuffer<float> maxima;
    check(cudaMemcpyAsync(values.reserve(input.size()),input.data(),input.size()*sizeof(float),cudaMemcpyHostToDevice,stream.get()),"ctc_max_input");
    check(cudaMemcpyAsync(quads.reserve(samples),regions.data(),sizeof(regions),cudaMemcpyHostToDevice,stream.get()),"ctc_max_regions");
    gpu::DecodeBatch(values.get(),samples,steps,classes,quads.get(),0,1024,ids.reserve(total),scores.reserve(total),
                     tokens.reserve(total),counts.reserve(samples),stream.get());
    check(cudaMemcpyAsync(winners.reserve(total),ids.get(),total*sizeof(int),cudaMemcpyDeviceToHost,stream.get()),"ctc_max_indices");
    check(cudaMemcpyAsync(maxima.reserve(total),scores.get(),total*sizeof(float),cudaMemcpyDeviceToHost,stream.get()),"ctc_max_scores");
    check(cudaMemcpyAsync(observed.reserve(samples),counts.get(),samples*sizeof(int),cudaMemcpyDeviceToHost,stream.get()),"ctc_max_counts");
    stream.wait();
    for(int i=0;i<total;++i) {
        const auto* p=input.data()+size_t(i)*classes;
        if(std::any_of(p,p+classes,[](float v){return !std::isfinite(v) || v<0 || v>1.0001F;})) {
            require(std::isnan(maxima.get()[i]),"Invalid class hidden by CTC reduction.");
            continue;
        }
        const auto* best=std::max_element(p,p+classes);
        require(winners.get()[i]==best-p && std::bit_cast<unsigned>(maxima.get()[i])==std::bit_cast<unsigned>(*best),
                "CTC changed a winner or its exact confidence.");
    }
    for(size_t i=0;i<samples;++i)
        require((observed.get()[i]<0)==(i>0 && i<=invalid.size()),"Incorrect CTC suffix rejection.");
}
void ctc_spaces(Stream& stream) {
    constexpr int steps=16,classes=4;
    const int winners[steps]={0,1,1,0,0,1,0,3,0,2,0,1,0,2,0,1};
    const float spaces[steps]={.1F,0,0,.02F,.3F,0,.1F,0,.2F,0,.009F,0,.3F,0,.4F,0};
    std::array<float,steps*classes> input{};
    for(int i=0;i<steps;++i) {
        input[i*classes+3]=spaces[i];
        input[i*classes+winners[i]]=1.F-spaces[i];
    }
    gpu::Quad region{};region.validWidth=13*64;
    gpu::PackLayout layout{};layout.rows=1;layout.slots=2;layout.rowFirst[1]=2;
    layout.slot[0]={0,0,0,13*64};layout.slot[1]={1,0,14*64,2*64};
    DeviceBuffer<gpu::Quad> quads;
    DeviceBuffer<float> values,scores;DeviceBuffer<int> ids,counts;DeviceBuffer<gpu::Token> tokens;
    HostBuffer<int> observed;HostBuffer<gpu::Token> emitted;
    check(cudaMemcpyAsync(quads.reserve(1),&region,sizeof(region),cudaMemcpyHostToDevice,stream.get()),"space_region");
    // A native FP16 plan hands over three scores per step instead of all classes.
    bool compact=false;
    const auto decode=[&](bool packed,bool recover) {
        check(cudaMemcpyAsync(values.reserve(input.size()),input.data(),sizeof(input),cudaMemcpyHostToDevice,stream.get()),"space_input");
        std::array<float,steps*gpu::class_scores> chosen{};
        for(int t=0;t<steps;++t) {
            const auto* row=input.data()+t*classes;const auto* best=std::max_element(row,row+classes);
            const bool valid=std::all_of(row,row+classes,[](float v){return std::isfinite(v);});
            chosen[t*gpu::class_scores]=float(best-row);
            chosen[t*gpu::class_scores+1]=valid?*best:std::numeric_limits<float>::quiet_NaN();
            chosen[t*gpu::class_scores+2]=row[classes-1];
        }
        if(compact)check(cudaMemcpyAsync(values.get(),chosen.data(),sizeof(chosen),cudaMemcpyHostToDevice,stream.get()),"space_scores");
        if(packed)gpu::DecodePacked(values.get(),steps,classes,layout,ids.reserve(steps),scores.reserve(steps),
                                     tokens.reserve(steps),counts.reserve(4),stream.get(),recover,compact);
        else gpu::DecodeBatch(values.get(),1,steps,classes,quads.get(),0,1024,ids.reserve(steps),scores.reserve(steps),
                             tokens.reserve(steps),counts.reserve(1),stream.get(),recover,compact);
        check(cudaMemcpyAsync(observed.reserve(4),counts.get(),(packed?4:1)*sizeof(int),cudaMemcpyDeviceToHost,stream.get()),"space_counts");
        check(cudaMemcpyAsync(emitted.reserve(steps),tokens.get(),steps*sizeof(gpu::Token),cudaMemcpyDeviceToHost,stream.get()),"space_tokens");
        stream.wait();
    };
    for(const int form:{0,1,2,3}) {
        const bool packed=form&1;compact=form&2;
        decode(packed,false);
        require(observed.get()[0]==5,"Ordinary CTC synthesized a space.");
        decode(packed,true);
        const auto* out=emitted.get();
        require(observed.get()[0]==6 && out[0].id==1 && out[0].last==2 &&
                out[1].id==3 && out[1].first==4 && out[1].last==4 && out[1].confidence==.3F &&
                out[2].id==1 && out[3].id==3 && out[3].first==7 && out[4].id==2 && out[5].id==1,
                "Recovered space changed a repeated glyph, a real space or the valid prefix.");
        if(packed)require(observed.get()[1]==1 && observed.get()[2]==1 && out[14].id==1 && out[14].first==1,
                          "Recovered a space across a slot boundary.");
    }
    input.back()=std::numeric_limits<float>::quiet_NaN();
    for(const bool form:{false,true}) {
        compact=form;
        decode(true,true);
        require(observed.get()[0]==-1 && observed.get()[1]==-1,"Invalid suffix survived packed space recovery.");
        decode(false,true);
        require(observed.get()[0]==-1,"Invalid suffix survived space recovery.");
    }
}
// OkuRead's own class scores against plain reference arithmetic.
void class_scores(Stream& stream) {
    cudaDeviceProp device{};int id{};check(cudaGetDevice(&id),"class_device");check(cudaGetDeviceProperties(&device,id),"class_device_properties");
    if(device.major<8)return; // Such GPUs keep the FP32 plan with its full output.
    std::mt19937 random(12);std::normal_distribution<float> normal(0,1);constexpr int classes=18710;
    // Many different winners and a space class that matters, then equal winners.
    std::set<std::ptrdiff_t> winners;int compared=0,spaces=0;
    for(const auto& [channels,steps,tied]:{std::tuple{120,300,false},std::tuple{192,129,false},std::tuple{120,8,false},std::tuple{120,40,true},std::tuple{120,1,false},std::tuple{192,2,false},std::tuple{120,3,false}}) {
        const int columns=gpu::class_columns(channels),rows=gpu::class_rows(classes);
        std::vector<__half> features(size_t(steps)*channels),weights(size_t(rows)*columns,__float2half(0));std::vector<float> bias(classes);
        for(auto& v:features)v=__float2half(normal(random)*1.5F);
        for(int k=0;k<classes;++k) { bias[k]=normal(random);for(int c=0;c<channels;++c)weights[size_t(k)*columns+c]=__float2half(normal(random)*.4F); }
        if(tied) {
            // Equal classes in different ranges, lanes and warps: the first wins.
            const auto twin=[&](int from,int to) { bias[to]=bias[from];std::copy_n(weights.begin()+size_t(from)*columns,columns,weights.begin()+size_t(to)*columns); };
            bias[700]=60;twin(700,701);twin(700,703);twin(700,9001);
            // Range 32 maps to lane zero, before class 700 in lane one.
            twin(700,16384);
        }else bias[classes-1]+=25;
        if(steps<=3) {
            std::fill(features.begin(),features.end(),__float2half(0));
            std::fill(bias.begin(),bias.end(),-100.F);
            if(steps==1)bias.back()=125.F;
            if(steps==3)bias[17]=-std::numeric_limits<float>::infinity();
        }
        const bool broken=steps>200;
        if(broken) {
            features[size_t(150)*channels+3]=__float2half(std::numeric_limits<float>::infinity());
            features[size_t(151)*channels+5]=__float2half(std::numeric_limits<float>::quiet_NaN());
        }
        DeviceBuffer<__half> f,w;DeviceBuffer<float> b,out;DeviceBuffer<std::byte> parts;HostBuffer<float> result;const size_t count=size_t(steps)*gpu::class_scores;
        check(cudaMemcpyAsync(f.reserve(features.size()),features.data(),features.size()*2,cudaMemcpyHostToDevice,stream.get()),"class_features");
        check(cudaMemcpyAsync(w.reserve(weights.size()),weights.data(),weights.size()*2,cudaMemcpyHostToDevice,stream.get()),"class_weights");
        check(cudaMemcpyAsync(b.reserve(bias.size()),bias.data(),bias.size()*4,cudaMemcpyHostToDevice,stream.get()),"class_bias");
        const float guard=-7;check(cudaMemcpyAsync(out.reserve(count+1)+count,&guard,4,cudaMemcpyHostToDevice,stream.get()),"class_guard");
        check(static_cast<cudaError_t>(gpu::ScoreClasses(f.get(),w.get(),b.get(),parts.reserve(gpu::class_workspace(steps,classes)),out.get(),steps,channels,classes,stream.get())),"class_launch");
        check(cudaMemcpyAsync(result.reserve(count+1),out.get(),(count+1)*4,cudaMemcpyDeviceToHost,stream.get()),"class_output");stream.wait();
        require(result.get()[count]==guard,"Class scores exceeded their tensor.");
        std::vector<float> wide(weights.size());std::transform(weights.begin(),weights.end(),wide.begin(),__half2float);
        for(int t=0;t<steps;++t) {
            const auto* got=result.get()+size_t(t)*gpu::class_scores;
            if(steps==3 || (broken && (t==150 || t==151))) { require(!std::isfinite(got[1]),"A non-finite class score was accepted.");continue; }
            std::vector<double> logits(bias.begin(),bias.end()),row(channels);
            std::transform(features.begin()+size_t(t)*channels,features.begin()+size_t(t+1)*channels,row.begin(),__half2float);
            for(int k=0;k<classes;++k)logits[k]=std::inner_product(row.begin(),row.end(),wide.begin()+size_t(k)*columns,logits[k]);
            const auto best=std::max_element(logits.begin(),logits.end())-logits.begin();double sum=0;
            for(const auto v:logits)sum+=std::exp(v-logits[best]);
            const double space=std::exp(logits[classes-1]-logits[best])/sum;
            if(tied)require(best==700,"The lowest of equal classes must win.");
            else if(steps>3) { winners.insert(best);++compared;spaces+=space>.01; }
            require(int(got[0])==best && std::abs(got[1]-1/sum)<1e-4,"A class score differs from its reference.");
            require(std::abs(got[2]-space)<1e-4,"The space score differs from its reference.");
        }
    }
    // With one winner or no space, most faults of the kernel would go unnoticed.
    require(int(winners.size())*3>compared && spaces*3>compared,"The class scores test lost its variety.");
}

void ctc(Stream& stream) {
    ctc_reduction(stream);
    ctc_spaces(stream);
    constexpr int samples=2,steps=8,classes=4;std::array<float,samples*steps*classes> probabilities{};
    const std::array<int,samples*steps> sequence{0,1,1,0,2,2,0,0,3,3,0,3,0,0,0,0};
    for(size_t i=0;i<sequence.size();++i)for(int c=0;c<classes;++c)probabilities[i*classes+c]=c==sequence[i]?.9F:.01F;
    std::array<gpu::Quad,2> quad{};quad[0].validWidth=1024;quad[1].validWidth=512;
    DeviceBuffer<float> values,scores;DeviceBuffer<int> ids,counts;DeviceBuffer<gpu::Token> tokens;DeviceBuffer<gpu::Quad> quads;
    HostBuffer<int> observed;HostBuffer<gpu::Token> result;
    check(cudaMemcpyAsync(values.reserve(probabilities.size()),probabilities.data(),sizeof(probabilities),cudaMemcpyHostToDevice,stream.get()),"upload_synthetic_ctc");
    check(cudaMemcpyAsync(quads.reserve(2),quad.data(),sizeof(quad),cudaMemcpyHostToDevice,stream.get()),"upload_synthetic_ctc_geometry");
    gpu::DecodeBatch(values.get(),samples,steps,classes,quads.get(),0,1024,ids.reserve(samples*steps),scores.reserve(samples*steps),tokens.reserve(samples*steps),counts.reserve(samples),stream.get());
    check(cudaGetLastError(),"ctc_reference");
    check(cudaMemcpyAsync(observed.reserve(samples),counts.get(),samples*sizeof(int),cudaMemcpyDeviceToHost,stream.get()),"ctc_counts");
    check(cudaMemcpyAsync(result.reserve(samples*steps),tokens.get(),samples*steps*sizeof(gpu::Token),cudaMemcpyDeviceToHost,stream.get()),"ctc_tokens");stream.wait();
    require(observed.get()[0]==2 && observed.get()[1]==2,"CTC blank/repeat semantics differ.");
    require(result.get()[0].id==1 && result.get()[0].first==1 && result.get()[0].last==2 && result.get()[1].id==2 &&
        result.get()[steps].id==3 && result.get()[steps+1].id==3,"CTC token order/positions differ.");
    // Exercise every experiment width at the new maximum batch, including
    // a half-width valid prefix. Every slot must retain its own CTC packet.
    for(const int width:{256,512,1024}) {
        std::vector<float> batch(32*steps*classes);
        std::vector<gpu::Quad> geometry(32);
        for(int sample=0;sample<32;++sample) {
            geometry[sample].validWidth=sample%2?width/2:width;
            for(int t=0;t<steps;++t)for(int c=0;c<classes;++c)
                batch[(sample*steps+t)*classes+c]=c==sequence[(sample%2)*steps+t]?.9F:.01F;
        }
        DeviceBuffer<float> bp,bs;DeviceBuffer<int> bi,bc;DeviceBuffer<gpu::Token> bt;DeviceBuffer<gpu::Quad> bq;
        HostBuffer<int> hc;HostBuffer<gpu::Token> ht;
        check(cudaMemcpyAsync(bp.reserve(batch.size()),batch.data(),batch.size()*sizeof(float),cudaMemcpyHostToDevice,stream.get()),"bucket_test_probabilities");
        check(cudaMemcpyAsync(bq.reserve(32),geometry.data(),geometry.size()*sizeof(gpu::Quad),cudaMemcpyHostToDevice,stream.get()),"bucket_test_geometry");
        gpu::DecodeBatch(bp.get(),32,steps,classes,bq.get(),0,width,bi.reserve(32*steps),bs.reserve(32*steps),bt.reserve(32*steps),bc.reserve(32),stream.get());
        check(cudaMemcpyAsync(hc.reserve(32),bc.get(),32*sizeof(int),cudaMemcpyDeviceToHost,stream.get()),"bucket_test_counts");
        check(cudaMemcpyAsync(ht.reserve(32*steps),bt.get(),32*steps*sizeof(gpu::Token),cudaMemcpyDeviceToHost,stream.get()),"bucket_test_tokens");stream.wait();
        for(int sample=0;sample<32;++sample)require(hc.get()[sample]==2 && ht.get()[sample*steps].id==(sample%2?3:1),"Bucket batch mixed CTC sample slots.");
    }
    // The second crop has four valid timesteps. Padding has a weaker blank
    // score and must not influence the retry decision.
    for(int t=0;t<steps;++t) {
        auto* row=probabilities.data()+(steps+t)*classes;
        std::fill_n(row,classes,.01F);
        row[0]=t==2?.91F:t<4?.99F:.51F;
    }
    check(cudaMemcpyAsync(values.get(),probabilities.data(),sizeof(probabilities),cudaMemcpyHostToDevice,stream.get()),"upload_blank_ctc");
    gpu::DecodeBatch(values.get(),samples,steps,classes,quads.get(),0,1024,ids.get(),scores.get(),tokens.get(),counts.get(),stream.get());
    check(cudaMemcpyAsync(observed.get(),counts.get(),samples*sizeof(int),cudaMemcpyDeviceToHost,stream.get()),"blank_ctc_counts");
    check(cudaMemcpyAsync(result.get(),tokens.get(),samples*steps*sizeof(gpu::Token),cudaMemcpyDeviceToHost,stream.get()),"blank_ctc_scores");stream.wait();
    require(observed.get()[1]==0 && result.get()[steps].confidence==.91F,"Blank confidence must cover the valid prefix.");
    probabilities[(steps+7)*classes+2]=std::numeric_limits<float>::quiet_NaN();
    check(cudaMemcpyAsync(values.get(),probabilities.data(),sizeof(probabilities),cudaMemcpyHostToDevice,stream.get()),"ctc_corrupt_suffix");
    gpu::DecodeBatch(values.get(),samples,steps,classes,quads.get(),0,1024,ids.get(),scores.get(),tokens.get(),counts.get(),stream.get());
    check(cudaMemcpyAsync(observed.get(),counts.get(),samples*sizeof(int),cudaMemcpyDeviceToHost,stream.get()),"corrupt_ctc_counts");stream.wait();
    require(observed.get()[0]==2 && observed.get()[1]==-1,"CTC accepted a non-finite unused suffix.");
    // Packed CTC: slots decode only their own spans with positions relative to
    // the span; a repeated id across a seam is two tokens; gap ids are counted
    // and never decoded; a non-finite row invalidates only its own slots.
    {
        constexpr int ps=128,pc=4,rows=2;std::vector<float> batch(rows*ps*pc);std::vector<int> id(rows*ps,0);
        // Row 0: slot A [0,8) columns 0..63, slot B at offset 96 -> steps [12,20).
        id[1]=2;id[2]=2;id[7]=3;id[9]=1;id[10]=1;id[12]=3;id[13]=0;id[15]=2;id[127]=1;
        // Row 1: one slot at offset 0 width 1024 sees the whole row.
        id[ps+0]=1;id[ps+127]=2;
        for(int i=0;i<rows*ps;++i)for(int c=0;c<pc;++c)batch[i*pc+c]=c==id[i]?.875F:.0416F;
        gpu::PackLayout layout{};layout.rows=rows;layout.slots=3;layout.rowFirst[1]=2;layout.rowFirst[2]=3;
        layout.slot[0]={0,0,0,64};layout.slot[1]={1,0,96,64};layout.slot[2]={2,1,0,1024};
        DeviceBuffer<float> bp,bs;DeviceBuffer<int> bi,bc;DeviceBuffer<gpu::Token> bt;HostBuffer<int> hc;HostBuffer<gpu::Token> ht;
        check(cudaMemcpyAsync(bp.reserve(batch.size()),batch.data(),batch.size()*sizeof(float),cudaMemcpyHostToDevice,stream.get()),"packed_ctc_probabilities");
        const auto decode=[&]{
            check(cudaMemsetAsync(bt.reserve(rows*ps),0,rows*ps*sizeof(gpu::Token),stream.get()),"packed_ctc_clear");
            gpu::DecodePacked(bp.get(),ps,pc,layout,bi.reserve(rows*ps),bs.reserve(rows*ps),bt.get(),bc.reserve(6),stream.get());check(cudaGetLastError(),"packed_ctc");
            check(cudaMemcpyAsync(hc.reserve(6),bc.get(),6*sizeof(int),cudaMemcpyDeviceToHost,stream.get()),"packed_ctc_counts");
            check(cudaMemcpyAsync(ht.reserve(rows*ps),bt.get(),rows*ps*sizeof(gpu::Token),cudaMemcpyDeviceToHost,stream.get()),"packed_ctc_tokens");stream.wait();
        };
        decode();
        const auto* a=ht.get();const auto* b=ht.get()+12;const auto* w=ht.get()+ps;
        require(hc.get()[0]==2 && a[0].id==2 && a[0].first==1 && a[0].last==2 && a[1].id==3 && a[1].first==7,"Packed CTC slot A differs.");
        require(hc.get()[1]==2 && b[0].id==3 && b[0].first==0 && b[1].id==2 && b[1].first==3 && std::abs(b[0].confidence-.875F)<1e-6F,"Packed CTC slot B differs or bled across its seam.");
        require(hc.get()[3]==2,"Packed CTC gap tokens between slots were not counted.");
        require(hc.get()[4]==0,"Packed CTC counted padding after a row's last slot as a seam gap.");
        require(hc.get()[2]==2 && w[0].id==1 && w[1].id==2 && w[1].first==127,"Packed CTC full-width slot differs.");
        for(int t=12;t<20;++t) {
            std::fill_n(batch.data()+t*pc,pc,.01F);
            batch[t*pc]=t==17?.94F:.99F;
        }
        check(cudaMemcpyAsync(bp.get(),batch.data(),batch.size()*sizeof(float),cudaMemcpyHostToDevice,stream.get()),"packed_ctc_blank");
        decode();
        require(hc.get()[1]==0 && b[0].confidence==.94F && hc.get()[0]==2,"Packed blank confidence escaped its slot.");
        batch[(5*pc)+1]=std::numeric_limits<float>::quiet_NaN();
        check(cudaMemcpyAsync(bp.get(),batch.data(),batch.size()*sizeof(float),cudaMemcpyHostToDevice,stream.get()),"packed_ctc_corrupt");
        decode();
        require(hc.get()[0]==-1 && hc.get()[1]==-1 && hc.get()[2]==2,"Packed CTC non-finite rows were not isolated to their own slots.");
    }
    std::cout << "{\"event\":\"prototype_ctc_reference\",\"passed\":true}\n";
}
void rectangle_fallback_eligibility(Stream& stream) {
    constexpr int w=256,h=160;
    std::vector<float> map(w*h);
    for(int y=15;y<35;++y)for(int x=20;x<100;++x)map[y*w+x]=.8F;
    for(int x=20;x<230;++x) {
        const double centre=80+(x-125.0)*(x-125.0)/400;
        for(int y=0;y<h;++y)if(std::abs(y-centre)<3.5)map[y*w+x]=.9F;
    }
    DeviceBuffer<float> probability;DeviceBuffer<int> labels,offsets;
    DeviceBuffer<gpu::Component> components;DeviceBuffer<gpu::Quad> quads;DeviceBuffer<gpu::DetectionStatus> status;
    HostBuffer<gpu::DetectionStatus> count;HostBuffer<gpu::Quad> output;
    check(cudaMemcpyAsync(probability.reserve(map.size()),map.data(),map.size()*sizeof(float),cudaMemcpyHostToDevice,stream.get()),"upload_fallback_eligibility_fixture");
    const auto detect=[&](bool curved) {
        gpu::Detect(probability.get(),w,h,w,h,labels.reserve(map.size()),components.reserve(map.size()),quads.reserve(128),status.reserve(1),stream.get(),curved?offsets.reserve(3600):nullptr);
        check(cudaGetLastError(),"fallback_eligibility_components");
        check(cudaMemcpyAsync(count.reserve(1),status.get(),sizeof(gpu::DetectionStatus),cudaMemcpyDeviceToHost,stream.get()),"fallback_eligibility_count");stream.wait();
        const auto n=count.get()->eligible;
        require(n>=1 && n<=128 && !count.get()->invalid_probability,"Fallback qualification fixture lost its bounded components.");
        check(cudaMemcpyAsync(output.reserve(128),quads.get(),static_cast<size_t>(n)*sizeof(gpu::Quad),cudaMemcpyDeviceToHost,stream.get()),"fallback_eligibility_metadata");stream.wait();
        return std::vector<gpu::Quad>(output.get(),output.get()+n);
    };
    const auto flat=detect(false),curved=detect(true);unsigned qualified{},curved_only{};
    for(const auto& q:curved) {
        const auto found=std::find_if(flat.begin(),flat.end(),[&](const auto& original){return original.componentRoot==q.componentRoot;});
        const bool was_qualified=found!=flat.end();
        require(gpu::StraightEligible(q)==was_qualified,"Ribbon scoring changed original rectangle eligibility.");
        if(was_qualified) {
            ++qualified;
            for(unsigned i=0;i<8;++i)require(q.xy[i]==found->xy[i],"Ribbon fitting replaced the original fallback rectangle.");
        }else ++curved_only;
    }
    require(qualified>=1 && curved_only>=1,"Fallback test did not include both rectangle-qualified and curved-only hypotheses.");
    std::cout << "{\"event\":\"prototype_flat_fallback_eligibility\",\"passed\":true,\"qualified_rectangles\":" << qualified
              << ",\"curved_only_hypotheses\":" << curved_only << ",\"windows_created\":false,\"capture_used\":false}\n";
}
void flat_fallback_drawing_guards() {
    Word word;word.reading_fallback=true;word.confidence=.9F;word.ink_fitted=true;word.colors.valid=1;
    word.quad={10,12,140,8,142,52,12,56};
    gpu::OrientedFit fit{0,130,0,44,1,4,1,gpu::OrientedFitReason::Fitted};
    require(qualified_flat_fallback(word,fit,200,100),"Complete independent flat ink fit remained reading-only.");
    auto primary=word;primary.reading_fallback=false;primary.geometry_valid=false;
    require(qualified_unwarped_ink(primary,fit,200,100) && !qualified_flat_fallback(primary,fit,200,100),
            "A qualified primary rectangle cannot recover independently of a rejected ribbon.");
    unsigned rejected{};
    const auto refuse=[&](const Word& candidate,const gpu::OrientedFit& ink){
        require(!qualified_flat_fallback(candidate,ink,200,100),"An unqualified flat fallback acquired drawing authority.");++rejected;
        if(candidate.reading_fallback)
            require(!qualified_unwarped_ink(candidate,ink,200,100),"An unqualified primary rectangle acquired drawing authority.");
    };
    for(unsigned mode=0;mode<10;++mode){
        auto candidate=word;auto ink=fit;
        switch(mode){
        case 0:candidate.reading_fallback=false;break;
        case 1:candidate.from_curve=true;break;
        case 2:candidate.needs_verification=true;break;
        case 3:candidate.confidence=.79F;break;
        case 4:candidate.ink_fitted=false;break;
        case 5:candidate.colors.valid=0;break;
        case 6:ink.fitted=0;break;
        case 7:ink.propagationComplete=0;break;
        case 8:ink.reason=gpu::OrientedFitReason::AmbiguousBands;break;
        case 9:ink.u1=ink.u0;break;
        }
        refuse(candidate,ink);
    }
    for(const float value:{-1.F,201.F,std::numeric_limits<float>::quiet_NaN()}){auto invalid=word;invalid.quad[0]=value;refuse(invalid,fit);}
    auto folded=word;std::swap(folded.quad[2],folded.quad[6]);std::swap(folded.quad[3],folded.quad[7]);refuse(folded,fit);
    std::cout << "{\"event\":\"prototype_flat_fallback_drawing_guards\",\"passed\":true,\"negative_cases\":" << rejected << ",\"windows_created\":false}\n";
}
void detection_seam_guards() {
    const auto quad=[](std::array<float,8> points){gpu::Quad q;std::copy(points.begin(),points.end(),q.xy);return q;};
    const auto complete=quad({801.19635F,450.74979F,1028.79004F,450.59296F,1028.80371F,470.29016F,801.2099F,470.44702F});
    const auto fragment=quad({800.61023F,446.38242F,824.F,450.12189F,824.F,474.76025F,797.20935F,471.02075F});
    require(complete_detection_covers_fragment(complete,false,fragment,true),"A complete small row did not supersede its tilted seam fragment.");
    require(!complete_detection_covers_fragment(fragment,true,complete,false),"A seam fragment superseded the complete row.");
    unsigned rejected=1;
    for(unsigned mode=0;mode<9;++mode){
        auto c=complete,f=fragment;bool ce=false,fe=true;
        switch(mode){
        case 0:ce=true;break;
        case 1:fe=false;break;
        case 2:c.ribbon.valid=true;break;
        case 3:f.ribbon.unsupported=true;break;
        case 4:for(unsigned i=0;i<4;++i)f.xy[2*i+1]+=30;break;
        case 5:for(unsigned i=0;i<4;++i)f.xy[2*i]-=100;break;
        case 6:f.xy[0]=std::numeric_limits<float>::quiet_NaN();break;
        case 7:c=f;break;
        case 8:f=quad({780,450,880,450,880,470,780,470});break;
        }
        require(!complete_detection_covers_fragment(c,ce,f,fe),"An unrelated, partial or invalid frame suppressed a text region.");++rejected;
    }
    std::cout << "{\"event\":\"prototype_detection_seam_guards\",\"passed\":true,\"negative_cases\":" << rejected << ",\"windows_created\":false,\"capture_used\":false}\n";
}
void large_source_word(Stream& stream) {
    constexpr int w=1024,h=384;
    std::vector<unsigned char> pixels(static_cast<size_t>(w)*h*4,32);
    for(int y=0;y<h;++y)for(int x=0;x<w;++x){
        const bool ink=y>=80 && y<300 && x>=100 && x<900 && (x-100)%160<120;
        const auto i=static_cast<size_t>(y*w+x)*4;for(unsigned c=0;c<3;++c)pixels[i+c]=ink?240:(x>=850 && y>=200?150:32);pixels[i+3]=255;
    }
    for(const auto dimensions:{std::array{64,64},std::array{1024,256},std::array{1024,384},std::array{8192,8192},std::array{65536,8}}){
        const auto step=color_policy::BodySampleStep(dimensions[0],dimensions[1]);
        const auto samples=((static_cast<long long>(dimensions[0])+step-1)/step)*((static_cast<long long>(dimensions[1])+step-1)/step);
        require(samples<=65536,"Large source color sampling exceeded the fixed body-sample budget.");
    }
    require(color_policy::BodySampleStep(64,64)==1 && color_policy::BodySampleStep(1024,256)==2,"Ordinary source color grids changed.");
    cudaArray_t array{};const cudaChannelFormatDesc format{8,8,8,8,cudaChannelFormatKindUnsigned};
    check(cudaMallocArray(&array,&format,w,h,cudaArraySurfaceLoadStore),"large_generated_source_array");
    check(cudaMemcpy2DToArrayAsync(array,0,0,pixels.data(),w*4,w*4,h,cudaMemcpyHostToDevice,stream.get()),"upload_large_generated_word");
    cudaResourceDesc resource{};resource.resType=cudaResourceTypeArray;resource.res.array.array=array;
    cudaSurfaceObject_t surface{};check(cudaCreateSurfaceObject(&surface,&resource),"large_generated_source_surface");
    const gpu::Image image{surface,w,h,0,80,nullptr,0};gpu::Quad quad;gpu::SetSearchFlags(quad,gpu::strict_foreground_fit);
    const std::array<float,8> box{10,10,w-10,10,w-10,h-10,10,h-10};std::copy(box.begin(),box.end(),quad.xy);
    DeviceBuffer<gpu::Quad> quads;DeviceBuffer<gpu::Colors> colors;DeviceBuffer<gpu::OrientedFit> fits;HostBuffer<gpu::Colors> measured;HostBuffer<gpu::OrientedFit> fitted;
    check(cudaMemcpyAsync(quads.reserve(1),&quad,sizeof(quad),cudaMemcpyHostToDevice,stream.get()),"large_generated_word_geometry");
    gpu::LineColors(image,quads.get(),1,colors.reserve(1),stream.get());gpu::InkFits(image,quads.get(),quads.get(),1,colors.get(),fits.reserve(1),stream.get());
    check(cudaMemcpyAsync(measured.reserve(1),colors.get(),sizeof(gpu::Colors),cudaMemcpyDeviceToHost,stream.get()),"large_generated_word_colors");
    check(cudaMemcpyAsync(fitted.reserve(1),fits.get(),sizeof(gpu::OrientedFit),cudaMemcpyDeviceToHost,stream.get()),"large_generated_word_fit");stream.wait();
    require(measured.get()->valid==1,"A source word above the former pixel-area limit lost its palette.");
    for(unsigned c=0;c<3;++c)require(measured.get()->foreground[c]==240 && measured.get()->background[c]==32,"Large source word color polarity changed.");
    require(fitted.get()->fitted && fitted.get()->propagationComplete && fitted.get()->reason==gpu::OrientedFitReason::Fitted,"Large source word failed its complete ink fit.");
    require(fitted.get()->u0+10>=95 && fitted.get()->u1+10<=865 && fitted.get()->v0+10>=75 && fitted.get()->v1+10<=305,"Connected scene background inflated a fallback's glyph bounds.");
    check(cudaDestroySurfaceObject(surface),"release_large_generated_surface");check(cudaFreeArray(array),"release_large_generated_array");
    std::cout << "{\"event\":\"prototype_large_source_word\",\"passed\":true,\"source_pixels\":" << w*h << ",\"body_samples_bounded\":true,\"windows_created\":false,\"capture_used\":false}\n";
}
void long_ink_propagation(Stream& stream) {
    // Serpentine exterior stroke with ~600 vertical hops (>64 and >256 passes)
    // beside a wide multi-warp interior word (step == 1 since w*h <= 16384).
    // Race-free red-black propagation must run to completion, exclude the
    // top-to-bottom snake and fit the word tightly.
    constexpr int w=220,h=72;
    std::vector<unsigned char> pixels(static_cast<size_t>(w)*h*4,245);
    const auto paint=[&](int x,int y,unsigned char v){
        const auto i=(static_cast<size_t>(y)*w+x)*4;
        pixels[i]=pixels[i+1]=pixels[i+2]=v;pixels[i+3]=255;
    };
    // Interior word spanning x in [80, 200) across 4 warp chunks, y in [20, 52).
    for(int y=20;y<52;++y)for(int x=80;x<200;++x)
        if((x-80)%24<16 || (y>=34 && y<40))paint(x,y,20);
    // Serpentine vertical-zigzag bar in x in [6, 42], spanning y=0 to y=h-1.
    // 10 columns alternating up/down over 60 rows => ~600 vertical hops!
    for(int c=0;c<10;++c){
        const int x=6+c*4;
        for(int y=6;y<66;++y)paint(x,y,20);
        if(c==0)for(int y=0;y<6;++y)paint(x,y,20);
        if(c==9)for(int y=66;y<h;++y)paint(x,y,20);
        if(c<9){
            const int bridge_y=(c%2==0)?65:6;
            for(int bx=x;bx<=x+4;++bx)paint(bx,bridge_y,20);
        }
    }
    cudaArray_t array{};const cudaChannelFormatDesc format{8,8,8,8,cudaChannelFormatKindUnsigned};
    check(cudaMallocArray(&array,&format,w,h,cudaArraySurfaceLoadStore),"long_ink_array");
    check(cudaMemcpy2DToArrayAsync(array,0,0,pixels.data(),w*4,w*4,h,cudaMemcpyHostToDevice,stream.get()),"long_ink_upload");
    cudaResourceDesc resource{};resource.resType=cudaResourceTypeArray;resource.res.array.array=array;
    cudaSurfaceObject_t surface{};check(cudaCreateSurfaceObject(&surface,&resource),"long_ink_surface");
    const gpu::Image image{surface,w,h,0,80,nullptr,0};
    gpu::Quad quad{};const std::array<float,8> box{0,0,float(w),0,float(w),float(h),0,float(h)};
    std::copy(box.begin(),box.end(),quad.xy);
    gpu::Colors color{};color.valid=1;for(int c=0;c<3;++c){color.foreground[c]=20;color.background[c]=245;}
    DeviceBuffer<gpu::Quad> quads;DeviceBuffer<gpu::Colors> colors;DeviceBuffer<gpu::OrientedFit> fits;
    HostBuffer<gpu::OrientedFit> fitted;
    check(cudaMemcpyAsync(quads.reserve(1),&quad,sizeof(quad),cudaMemcpyHostToDevice,stream.get()),"long_ink_quad");
    check(cudaMemcpyAsync(colors.reserve(1),&color,sizeof(color),cudaMemcpyHostToDevice,stream.get()),"long_ink_color");
    gpu::InkFits(image,quads.get(),quads.get(),1,colors.get(),fits.reserve(1),stream.get());
    check(cudaGetLastError(),"long_ink_kernel");
    check(cudaMemcpyAsync(fitted.reserve(1),fits.get(),sizeof(gpu::OrientedFit),cudaMemcpyDeviceToHost,stream.get()),"long_ink_result");
    stream.wait();
    const auto& fit=*fitted.get();
    require(fit.propagationComplete==1 && fit.fitted==1 && fit.reason==gpu::OrientedFitReason::Fitted,
            "Long serpentine ink propagation failed to complete and fit cleanly.");
    require(fit.propagationPasses==1,"2x2-block union-find ink propagation did not finish in one pass.");
    require(fit.u0>=79.5 && fit.u0<=80.5 && fit.u1>=191.5 && fit.u1<=201.0 && fit.v0>=19.5 && fit.v0<=20.5 && fit.v1>=51.5 && fit.v1<=53.0,
            "Long serpentine exterior stroke distorted fitted word bounds.");
    check(cudaDestroySurfaceObject(surface),"release_long_ink_surface");check(cudaFreeArray(array),"release_long_ink_array");
    std::cout << "{\"event\":\"prototype_long_ink_propagation\",\"passed\":true,\"passes\":" << fit.propagationPasses << ",\"windows_created\":false,\"capture_used\":false}\n";
}
void ink_union_find_adversarial_and_oracle(Stream& stream) {
    // 1. Adversarial shapes covering both 32-bit (nblocks <= 4096) and 16-bit
    //    (4096 < nblocks <= 8192) shared-memory union-find paths:
    //    - 8192x2 diagonal chain (R4 worst case: 4096 cap Incomplete, 821 ms)
    //    - 8192x3 max-block wave (nblocks == 8192, 16-bit path boundary)
    //    - 4096x4 tall vertical zigzag (nblocks == 4096, bw == 2, bh == 2048)
    //    - 255x65 odd-by-odd spiral + interior word (nblocks == 4224, 16-bit path)
    auto run_case=[&](int img_w,int img_h,float qw,float qh,const std::vector<unsigned char>& pixels){
        cudaArray_t array{};const cudaChannelFormatDesc format{8,8,8,8,cudaChannelFormatKindUnsigned};
        check(cudaMallocArray(&array,&format,img_w,img_h,cudaArraySurfaceLoadStore),"ink_uf_array");
        check(cudaMemcpy2DToArrayAsync(array,0,0,pixels.data(),static_cast<size_t>(img_w)*4,static_cast<size_t>(img_w)*4,img_h,cudaMemcpyHostToDevice,stream.get()),"ink_uf_upload");
        cudaResourceDesc resource{};resource.resType=cudaResourceTypeArray;resource.res.array.array=array;
        cudaSurfaceObject_t surface{};check(cudaCreateSurfaceObject(&surface,&resource),"ink_uf_surface");
        const gpu::Image image{surface,img_w,img_h,0,80,nullptr,0};
        gpu::Quad quad{};const std::array<float,8> box{0,0,qw,0,qw,qh,0,qh};std::copy(box.begin(),box.end(),quad.xy);
        gpu::Colors color{};color.valid=1;for(int c=0;c<3;++c){color.foreground[c]=20;color.background[c]=245;}
        DeviceBuffer<gpu::Quad> quads;DeviceBuffer<gpu::Colors> colors;DeviceBuffer<gpu::OrientedFit> fits;HostBuffer<gpu::OrientedFit> host;
        check(cudaMemcpyAsync(quads.reserve(1),&quad,sizeof(quad),cudaMemcpyHostToDevice,stream.get()),"ink_uf_quad");
        check(cudaMemcpyAsync(colors.reserve(1),&color,sizeof(color),cudaMemcpyHostToDevice,stream.get()),"ink_uf_color");
        gpu::InkFits(image,quads.get(),quads.get(),1,colors.get(),fits.reserve(1),stream.get());
        check(cudaGetLastError(),"ink_uf_kernel");
        check(cudaMemcpyAsync(host.reserve(1),fits.get(),sizeof(gpu::OrientedFit),cudaMemcpyDeviceToHost,stream.get()),"ink_uf_result");
        stream.wait();
        const auto result=*host.get();
        check(cudaDestroySurfaceObject(surface),"ink_uf_free_surface");check(cudaFreeArray(array),"ink_uf_free_array");
        return result;
    };
    const auto make_bg=[](int w,int h){
        std::vector<unsigned char> p(static_cast<size_t>(w)*h*4,245);
        for(size_t i=3;i<p.size();i+=4)p[i]=255;
        return p;
    };
    const auto put=[](std::vector<unsigned char>& p,int w,int x,int y,unsigned char r,unsigned char g,unsigned char b){
        const size_t i=(static_cast<size_t>(y)*w+x)*4;
        p[i]=b;p[i+1]=g;p[i+2]=r;p[i+3]=255;
    };
    { // 8192x2 diagonal chain: left-to-right + top-to-bottom exterior chain -> complete, TooFewSamples.
        auto px=make_bg(8192,2);
        for(int x=0;x<8192;++x)put(px,8192,x,x&1,20,20,20);
        const auto fit=run_case(8192,2,8192.0f,2.0f,px);
        require(fit.propagationComplete==1 && fit.propagationPasses==1 && !fit.fitted && fit.reason==gpu::OrientedFitReason::TooFewSamples,
                "8192x2 adversarial diagonal chain did not complete cleanly.");
    }
    { // 8192x3 max 2x2-block boundary (nblocks == 8192, 16-bit path): 3-row diagonal wave left-to-right.
        auto px=make_bg(8192,3);
        for(int x=0;x<8192;++x){const int m=x%4;const int y=m==0?0:(m==2?2:1);put(px,8192,x,y,20,20,20);}
        const auto fit=run_case(8192,3,8191.5f,2.0001f,px);
        require(fit.propagationComplete==1 && fit.propagationPasses==1 && !fit.fitted && fit.reason==gpu::OrientedFitReason::TooFewSamples,
                "8192x3 max-block 16-bit union-find wave did not complete cleanly.");
    }
    { // 4x4096 tall vertical diagonal snake (bw=2, bh=2048, nblocks=4096): top-to-bottom exterior.
        auto px=make_bg(4,4096);
        for(int y=0;y<4096;++y)put(px,4,(y%4==0)?0:((y%4==2)?2:1),y,20,20,20);
        const auto fit=run_case(4,4096,4.0f,4096.0f,px);
        require(fit.propagationComplete==1 && fit.propagationPasses==1 && !fit.fitted && fit.reason==gpu::OrientedFitReason::TooFewSamples,
                "4x4096 vertical diagonal snake did not complete cleanly.");
    }
    { // 255x65 (bw=128, bh=33, nblocks=4224 -> 16-bit path): long top-to-bottom serpentine + clean interior word.
        auto px=make_bg(255,65);
        for(int y=18;y<48;++y)for(int x=100;x<230;++x)if((x-100)%20<14 || (y>=30 && y<36))put(px,255,x,y,20,20,20);
        for(int c=0;c<12;++c){
            const int x=4+c*4;
            for(int y=5;y<60;++y)put(px,255,x,y,20,20,20);
            if(c==0)for(int y=0;y<5;++y)put(px,255,x,y,20,20,20);
            if(c==11)for(int y=60;y<65;++y)put(px,255,x,y,20,20,20);
            if(c<11){const int by=(c%2==0)?59:5;for(int bx=x;bx<=x+4;++bx)put(px,255,bx,by,20,20,20);}
        }
        const auto fit=run_case(255,65,255.0f,64.25f,px);
        require(fit.propagationComplete==1 && fit.propagationPasses==1 && fit.fitted==1 && fit.reason==gpu::OrientedFitReason::Fitted,
                "255x65 16-bit path serpentine + interior word failed to fit cleanly.");
        require(fit.u0>=99.0 && fit.u0<=101.0 && fit.u1>=223.0 && fit.u1<=231.0 && fit.v0>=17.0 && fit.v0<=19.0 && fit.v1>=47.0 && fit.v1<=49.0,
                "255x65 16-bit path serpentine distorted interior word bounds.");
    }
    { // Diagonal-only single-pixel 2x2-block boundary bridges (top-left & top-right) + interior incompatible veto:
      // Red (non-fg) diagonal line from top edge (y=0) via UL/UR single-pixel bridges into interior must veto (UnanchoredInk)
      // when touching only one edge, and be excluded as exterior when bridging top-to-bottom.
        auto px=make_bg(97,35);
        for(int y=10;y<26;++y)for(int x=36;x<86;++x)put(px,97,x,y,20,20,20);
        // 1-pixel diagonal red line from (15,0) going down-left (tests top-right 2x2 bridge!) to (3,12), then down-right (tests top-left 2x2 bridge!) to (15,24).
        for(int k=0;k<=12;++k)put(px,97,15-k,k,20,20,200);
        for(int k=1;k<=12;++k)put(px,97,3+k,12+k,20,20,200);
        const auto veto=run_case(97,35,97.0f,35.0f,px);
        require(veto.propagationComplete==1 && !veto.fitted && veto.reason==gpu::OrientedFitReason::UnanchoredInk,
                "Diagonal single-edge incompatible stroke across 2x2 block corners failed to propagate and veto.");
        // Extend the same diagonal line down-right to bottom edge y=34 -> now top-to-bottom exterior -> must be excluded and word fits!
        for(int k=1;k<=10;++k)put(px,97,15+k,24+k,20,20,200);
        const auto fitted=run_case(97,35,97.0f,35.0f,px);
        require(fitted.propagationComplete==1 && fitted.fitted==1 && fitted.reason==gpu::OrientedFitReason::Fitted,
                "Top-to-bottom diagonal stroke across 2x2 block corners failed to propagate both edges.");
        require(fitted.u0>=35.0 && fitted.u0<=37.0 && fitted.u1>=85.0 && fitted.u1<=87.0,
                "Top-to-bottom diagonal stroke distorted word horizontal bounds.");
    }
    std::cout << "{\"event\":\"prototype_ink_union_find_adversarial\",\"passed\":true,\"cases\":6,\"windows_created\":false,\"capture_used\":false}\n";
}
void ribbon_fast_and_fused_status_oracle(Stream& stream) {
    // 1. Multi-shape curved, tilted, negative-v and unsupported-ribbon bit identity
    //    between statusAndConnectLocal and the legacy kernels with poisoned Component buffers,
    //    including overflow above root_cap == 3599.
    constexpr int w=384,h=224;
    std::vector<float> map(static_cast<size_t>(w)*h,0.F);
    // Curved arch #1 (valid ribbon, mixed positive/negative transverse v)
    for(int x=24;x<340;++x){
        const double cy=52.0+(x-182.0)*(x-182.0)/900.0;
        for(int y=8;y<110;++y)if(std::abs(y-cy)<=4.2)map[static_cast<size_t>(y)*w+x]=.91F-.15F*static_cast<float>((x+y)%3);
    }
    // Tilted curve #2 (steep angle so v spans negative and positive coordinates)
    for(int t=0;t<220;++t){
        const double u=(t-110.0),bend=(u*u)/1200.0;
        const double cx=190.0+0.82*u-0.57*bend,cy=155.0+0.35*u+0.82*bend;
        for(int dy=-5;dy<=5;++dy)for(int dx=-5;dx<=5;++dx){
            const int px=static_cast<int>(std::lround(cx+dx)),py=static_cast<int>(std::lround(cy+dy));
            if(px>=4 && px<w-4 && py>=105 && py<h-4 && dx*dx+dy*dy<=14)
                map[static_cast<size_t>(py)*w+px]=.86F;
        }
    }
    // Straight rectangle #3 (no curve) + gapped long shape #4 (unsupported ribbon)
    for(int y=14;y<28;++y)for(int x=20;x<96;++x)map[static_cast<size_t>(y)*w+x]=.78F;
    for(int x=20;x<160;++x){
        for(int y=198;y<212;++y)if(x<75 || x>95 || y==205)map[static_cast<size_t>(y)*w+x]=.82F;
    }
    DeviceBuffer<float> probability;DeviceBuffer<int> labels,offsets;
    DeviceBuffer<gpu::Component> components;DeviceBuffer<gpu::Quad> quads;DeviceBuffer<gpu::DetectionStatus> status;
    HostBuffer<gpu::DetectionStatus> host_status;HostBuffer<gpu::Quad> host_quads;
    check(cudaMemcpyAsync(probability.reserve(map.size()),map.data(),map.size()*sizeof(float),cudaMemcpyHostToDevice,stream.get()),"ribbon_oracle_map");
    const auto run_detect=[&](const char* legacy_val){
        _putenv_s("OKUREAD_TEST_LEGACY_DETECTOR_POST",legacy_val);
        check(cudaMemsetAsync(components.reserve(map.size()),0x3f,map.size()*sizeof(gpu::Component),stream.get()),"poison_ribbon_comps");
        check(cudaMemsetAsync(quads.reserve(gpu::detection_capacity),0,gpu::detection_capacity*sizeof(gpu::Quad),stream.get()),"clear_ribbon_quads");
        gpu::Detect(probability.get(),w,h,w*2,h*2,labels.reserve(map.size()),components.get(),quads.get(),status.reserve(1),stream.get(),offsets.reserve(3600));
        check(cudaGetLastError(),"ribbon_oracle_detect");
        check(cudaMemcpyAsync(host_status.reserve(1),status.get(),sizeof(gpu::DetectionStatus),cudaMemcpyDeviceToHost,stream.get()),"ribbon_oracle_status");
        check(cudaMemcpyAsync(host_quads.reserve(gpu::detection_capacity),quads.get(),gpu::detection_capacity*sizeof(gpu::Quad),cudaMemcpyDeviceToHost,stream.get()),"ribbon_oracle_quads");
        stream.wait();
        return std::pair{*host_status.get(),std::vector<gpu::Quad>(host_quads.get(),host_quads.get()+host_status.get()->eligible)};
    };
    const auto [st_fast,q_fast]=run_detect("0");
    const auto [st_leg,q_leg]=run_detect("1");
    _putenv_s("OKUREAD_TEST_LEGACY_DETECTOR_POST","");
    require(st_fast.eligible>=3 && st_fast.eligible==st_leg.eligible && st_fast.above_threshold==st_leg.above_threshold &&
            st_fast.invalid_probability==st_leg.invalid_probability && st_fast.maximum==st_leg.maximum,
            "Fused statusAndConnectLocal statistics differ from legacy reference.");
    const auto quad_bits_equal=[](const gpu::Quad& a,const gpu::Quad& b){
        for(int k=0;k<8;++k)if(std::bit_cast<std::uint32_t>(a.xy[k])!=std::bit_cast<std::uint32_t>(b.xy[k]))return false;
        if(std::bit_cast<std::uint32_t>(a.score)!=std::bit_cast<std::uint32_t>(b.score) ||
           a.validWidth!=b.validWidth || a.encoding!=b.encoding || a.componentRoot!=b.componentRoot)return false;
        const auto& ra=a.ribbon;const auto& rb=b.ribbon;
        if(ra.valid!=rb.valid || ra.unsupported!=rb.unsupported)return false;
        const double da[]{ra.ox,ra.oy,ra.ux,ra.uy,ra.vx,ra.vy,ra.a,ra.b,ra.c,ra.h0,ra.h1,ra.start,ra.end,ra.protectLeft,ra.protectTop,ra.protectRight,ra.protectBottom};
        const double db[]{rb.ox,rb.oy,rb.ux,rb.uy,rb.vx,rb.vy,rb.a,rb.b,rb.c,rb.h0,rb.h1,rb.start,rb.end,rb.protectLeft,rb.protectTop,rb.protectRight,rb.protectBottom};
        for(size_t k=0;k<std::size(da);++k)if(std::bit_cast<std::uint64_t>(da[k])!=std::bit_cast<std::uint64_t>(db[k]))return false;
        return true;
    };
    unsigned curved_valid=0,curved_unsupported=0;
    for(size_t i=0;i<q_fast.size();++i){
        curved_valid+=q_fast[i].ribbon.valid;
        curved_unsupported+=q_fast[i].ribbon.unsupported;
        require(quad_bits_equal(q_fast[i],q_leg[i]),
                "Fused-detector Quad or ribbon::Geometry differs from the legacy kernels.");
    }
    require(curved_valid>=1,"Ribbon fast oracle did not exercise a valid curved ribbon.");
    // Poisoned Component buffer with >3599 roots (3600 > root_cap) must ignore stale non-root fields.
    constexpr int cols=96,ow=4*cols+1,total_roots=3600,oh=4*((total_roots+cols-1)/cols)+1;
    std::vector<float> dense_map(static_cast<size_t>(ow)*oh,0.F);
    for(int i=0;i<total_roots;++i){
        const int base=(i/cols)*4*ow+(i%cols)*4;
        for(int dy=0;dy<3;++dy)for(int dx=0;dx<3;++dx)dense_map[static_cast<size_t>(base+dy*ow+dx)]=.85F;
    }
    check(cudaMemcpyAsync(probability.reserve(dense_map.size()),dense_map.data(),dense_map.size()*sizeof(float),cudaMemcpyHostToDevice,stream.get()),"overflow_poison_map");
    check(cudaMemsetAsync(components.reserve(dense_map.size()),0x3f,dense_map.size()*sizeof(gpu::Component),stream.get()),"overflow_poison_comps");
    gpu::Detect(probability.get(),ow,oh,ow,oh,labels.reserve(dense_map.size()),components.get(),quads.reserve(gpu::detection_capacity),status.reserve(1),stream.get(),offsets.reserve(3600));
    check(cudaGetLastError(),"overflow_poison_detect");
    check(cudaMemcpyAsync(host_status.reserve(1),status.get(),sizeof(gpu::DetectionStatus),cudaMemcpyDeviceToHost,stream.get()),"overflow_poison_status");
    stream.wait();
    require(host_status.get()->eligible==total_roots && !host_status.get()->invalid_probability,
            "Fused statusAndConnectLocal overflow fallback accepted poisoned non-root components.");
    std::cout << "{\"event\":\"prototype_ribbon_fast_and_fused_status_oracle\",\"passed\":true,\"quads\":" << q_fast.size()
              << ",\"curved\":" << curved_valid << ",\"unsupported\":" << curved_unsupported << ",\"overflow_roots\":" << total_roots
              << ",\"windows_created\":false,\"capture_used\":false}\n";
}
// Random maps with block-straddling blobs and speckle, below and above the
// 3,599-root list: the fused kernels must reproduce the legacy labels,
// status, quads (bitwise) and tall-component output. The legacy switch only
// takes effect on the private desktop; elsewhere both arms run fused.
void detector_fused_random_parity(Stream& stream) {
    std::uint32_t state=0x2545F491u;
    const auto next=[&]{state^=state<<13;state^=state>>17;state^=state<<5;return state;};
    const auto uniform=[&]{return static_cast<float>(next()>>8)/16777216.F;};
    DeviceBuffer<float> probability;DeviceBuffer<int> labels,offsets,count;
    DeviceBuffer<gpu::Component> components;DeviceBuffer<gpu::Quad> quads;DeviceBuffer<gpu::DetectionStatus> status;
    DeviceBuffer<gpu::Region> bounds,regions;
    unsigned cases=0,overflow_cases=0;
    const struct { int w,h,blobs,speckle; } shapes[]{{97,41,12,40},{333,97,60,300},{640,320,140,9000},{64,64,0,0}};
    for(const auto shape:shapes)for(int repeat=0;repeat<2;++repeat){
        const int w=shape.w,h=shape.h;const size_t n=static_cast<size_t>(w)*h;
        std::vector<float> map(n,0.F);
        for(auto& v:map)v=uniform()*.19F;
        for(int b=0;b<shape.blobs;++b){
            const int cx=static_cast<int>(next()%w),cy=static_cast<int>(next()%h),rx=2+static_cast<int>(next()%40),ry=1+static_cast<int>(next()%9);
            const float value=.21F+.78F*uniform();const bool ring=next()%4==0;
            for(int y=std::max(0,cy-ry);y<std::min(h,cy+ry+1);++y)for(int x=std::max(0,cx-rx);x<std::min(w,cx+rx+1);++x){
                const float d=float(x-cx)*(x-cx)/float(rx*rx)+float(y-cy)*(y-cy)/float(ry*ry);
                if(d<=1.F && (!ring || d>=.45F))map[static_cast<size_t>(y)*w+x]=value-.1F*uniform();
            }
        }
        for(int s=0;s<shape.speckle;++s)map[next()%n]=.2001F+.5F*uniform();
        if(repeat)map[0]=.2F,map[n-1]=1.F;
        check(cudaMemcpyAsync(probability.reserve(n),map.data(),n*sizeof(float),cudaMemcpyHostToDevice,stream.get()),"parity_map");
        struct Arm { gpu::DetectionStatus status;std::vector<gpu::Quad> quads;std::vector<int> labels,tall_labels;int tall_count;std::vector<gpu::Region> tall; };
        const auto run=[&](const char* legacy){
            _putenv_s("OKUREAD_TEST_LEGACY_DETECTOR_POST",legacy);
            Arm arm{};
            check(cudaMemsetAsync(components.reserve(n),0x3f,n*sizeof(gpu::Component),stream.get()),"parity_poison");
            check(cudaMemsetAsync(quads.reserve(gpu::detection_capacity),0,gpu::detection_capacity*sizeof(gpu::Quad),stream.get()),"parity_quads");
            gpu::Detect(probability.get(),w,h,w*2,h*2,labels.reserve(n),components.get(),quads.get(),status.reserve(1),stream.get(),offsets.reserve(3600));
            check(cudaGetLastError(),"parity_detect");
            arm.labels.resize(n);
            check(cudaMemcpyAsync(&arm.status,status.get(),sizeof(arm.status),cudaMemcpyDeviceToHost,stream.get()),"parity_status");
            check(cudaMemcpyAsync(arm.labels.data(),labels.get(),n*sizeof(int),cudaMemcpyDeviceToHost,stream.get()),"parity_labels");stream.wait();
            arm.quads.resize(static_cast<size_t>(std::clamp(arm.status.eligible,0,gpu::detection_capacity)));
            if(!arm.quads.empty()){check(cudaMemcpyAsync(arm.quads.data(),quads.get(),arm.quads.size()*sizeof(gpu::Quad),cudaMemcpyDeviceToHost,stream.get()),"parity_read_quads");stream.wait();}
            check(cudaMemsetAsync(count.reserve(1),0,sizeof(int),stream.get()),"parity_tall_reset");
            check(cudaMemsetAsync(bounds.reserve(n),0x3f,n*sizeof(gpu::Region),stream.get()),"parity_bounds_poison");
            gpu::TallComponents(probability.get(),w,h,w*2,h*2,{{6,4,w*2-11,h*2-7},1},.15F,9,labels.get(),bounds.get(),count.get(),regions.reserve(4096),4096,stream.get());
            check(cudaGetLastError(),"parity_tall");
            arm.tall_labels.resize(n);
            check(cudaMemcpyAsync(&arm.tall_count,count.get(),sizeof(int),cudaMemcpyDeviceToHost,stream.get()),"parity_tall_count");
            check(cudaMemcpyAsync(arm.tall_labels.data(),labels.get(),n*sizeof(int),cudaMemcpyDeviceToHost,stream.get()),"parity_tall_labels");stream.wait();
            // proposalBounds compresses paths only partially, in thread order: compare roots.
            for(auto& label:arm.tall_labels){int r=label;while(r>=0 && arm.tall_labels[static_cast<size_t>(r)]!=r)r=arm.tall_labels[static_cast<size_t>(r)];label=r;}
            arm.tall.resize(static_cast<size_t>(std::clamp(arm.tall_count,0,4096)));
            if(!arm.tall.empty()){check(cudaMemcpyAsync(arm.tall.data(),regions.get(),arm.tall.size()*sizeof(gpu::Region),cudaMemcpyDeviceToHost,stream.get()),"parity_tall_regions");stream.wait();}
            return arm;
        };
        const auto fused=run("0"),legacy=run("1");
        _putenv_s("OKUREAD_TEST_LEGACY_DETECTOR_POST","");
        require(std::memcmp(&fused.status,&legacy.status,sizeof(fused.status))==0,"Fused detector status differs from the legacy kernels.");
        require(fused.labels==legacy.labels,"Fused detector labels differ from the legacy kernels.");
        require(fused.quads.size()==legacy.quads.size() && (fused.quads.empty() || std::memcmp(fused.quads.data(),legacy.quads.data(),fused.quads.size()*sizeof(gpu::Quad))==0),
            "Fused detector quads differ bitwise from the legacy kernels.");
        require(fused.tall_labels==legacy.tall_labels && fused.tall_count==legacy.tall_count,"Fused proposal labels or tall count differ from the legacy kernels.");
        // Tall regions are appended by atomics: compare them as a multiset.
        auto a=fused.tall,b=legacy.tall;const auto key=[](const gpu::Region& r){return std::tuple(r.x,r.y,r.width,r.height);};
        std::sort(a.begin(),a.end(),[&](auto& l,auto& r){return key(l)<key(r);});std::sort(b.begin(),b.end(),[&](auto& l,auto& r){return key(l)<key(r);});
        require(a.size()==b.size() && std::equal(a.begin(),a.end(),b.begin(),[&](auto& l,auto& r){return key(l)==key(r);}),"Fused tall regions differ from the legacy kernels.");
        int roots=0;for(size_t i=0;i<n;++i)roots+=fused.labels[i]==static_cast<int>(i);
        ++cases;overflow_cases+=roots>3599;
    }
    require(overflow_cases>0,"Random parity did not exercise the root-list overflow path.");
    std::cout << "{\"event\":\"prototype_detector_fused_random_parity\",\"passed\":true,\"cases\":" << cases << ",\"overflow_cases\":" << overflow_cases
              << ",\"legacy_reference\":" << (on_isolated_test_desktop()?"true":"false") << ",\"windows_created\":false,\"capture_used\":false}\n";
}
}
// Round 8, decision 0026 amended: the seeded ink mask on generated boxes.
// Flat paper, a gradient behind dark strokes with anti-aliased edges, light
// letters with a dark outline on grey, a box filled with ink-coloured picture
// (leak -> two-class split or none) and a low-contrast box (none).
void ink_mask_kernel(Stream& stream) {
    constexpr int w=400,h=60;
    std::vector<unsigned char> pixels(static_cast<size_t>(w)*h*4,0);
    const auto put=[&](int x,int y,int r,int g,int b){const auto i=(static_cast<size_t>(y)*w+x)*4;pixels[i]=static_cast<unsigned char>(b);pixels[i+1]=static_cast<unsigned char>(g);pixels[i+2]=static_cast<unsigned char>(r);pixels[i+3]=255;};
    const auto stroke=[](int x,int y,int x0){return y>=14 && y<46 && ((x-x0)%12<4);};
    for(int y=0;y<h;++y)for(int x=0;x<w;++x){
        if(x<80){ // 0: flat white paper, dark strokes, one grey anti-aliased column each side
            const bool ink=x>=8 && x<72 && stroke(x,y,8),edge=x>=8 && x<72 && y>=14 && y<46 && ((x-8)%12==4);
            const int v=ink?20:edge?130:245;put(x,y,v,v,v);
        } else if(x<160){ // 1: horizontal gradient paper 120..200 (blue-ish), dark strokes
            const int paper=120+(x-80);const bool ink=x>=88 && x<152 && stroke(x,y,88);
            ink?put(x,y,15,15,25):put(x,y,paper/2,paper/2+20,paper);
        } else if(x<240){ // 2: white letters (6 px) with a 2 px black outline on mid grey
            const int local=(x-168)%16;const bool core=x>=168 && x<232 && y>=16 && y<44 && local>=2 && local<8;
            const bool rim=x>=168 && x<232 && y>=14 && y<46 && local<10 && !core;
            core?put(x,y,250,250,250):rim?put(x,y,10,10,10):put(x,y,128,128,128);
        } else if(x<320){ // 3: nearly all ink-coloured: a leak
            const bool hole=y<6 || x>=314;
            hole?put(x,y,240,240,240):put(x,y,30,30,30);
        } else { // 4: low contrast
            put(x,y,(x/4)%2?140:150,140,140);
        }
    }
    cudaArray_t array{};const cudaChannelFormatDesc format{8,8,8,8,cudaChannelFormatKindUnsigned};
    check(cudaMallocArray(&array,&format,w,h,cudaArraySurfaceLoadStore),"ink_mask_array");
    check(cudaMemcpy2DToArrayAsync(array,0,0,pixels.data(),w*4,w*4,h,cudaMemcpyHostToDevice,stream.get()),"ink_mask_upload");
    cudaResourceDesc resource{};resource.resType=cudaResourceTypeArray;resource.res.array.array=array;
    cudaSurfaceObject_t surface{};check(cudaCreateSurfaceObject(&surface,&resource),"ink_mask_surface");
    const gpu::Image image{surface,w,h,0,80,nullptr,0};
    std::array<gpu::Colors,5> palettes{};
    const auto palette=[&](int i,std::array<int,3> ink,std::array<int,3> paper){for(int c=0;c<3;++c){palettes[i].foreground[c]=ink[c];palettes[i].background[c]=paper[c];}palettes[i].valid=1;};
    palette(0,{20,20,20},{245,245,245});palette(1,{15,15,25},{80,100,160});palette(2,{250,250,250},{128,128,128});
    palettes[2].has_outline=1;palettes[2].outline_width=2;for(int c=0;c<3;++c)palettes[2].outline[c]=10;
    palette(3,{30,30,30},{240,240,240});palette(4,{150,140,140},{140,140,140});
    std::vector<gpu::InkMaskRequest> requests;int state{},output{};
    for(int i=0;i<5;++i){const int bw=80,bh=h,cell=std::clamp((bh+2)/4,3,12);
        requests.push_back({i*80,0,bw,bh,cell,state,output,i});state+=bw*bh;
        output+=static_cast<int>((gpu::ink_mask_header+((bw+7)/8)*bh+((bw+cell-1)/cell)*((bh+cell-1)/cell)*3+3)&~3);}
    requests[0].innerWidth=80; requests[0].innerHeight=h;
    DeviceBuffer<gpu::InkMaskRequest> device_requests;DeviceBuffer<gpu::Colors> colors;DeviceBuffer<unsigned char> scratch,records;HostBuffer<unsigned char> host;
    check(cudaMemcpyAsync(device_requests.reserve(requests.size()),requests.data(),requests.size()*sizeof(gpu::InkMaskRequest),cudaMemcpyHostToDevice,stream.get()),"ink_mask_requests");
    check(cudaMemcpyAsync(colors.reserve(palettes.size()),palettes.data(),sizeof(palettes),cudaMemcpyHostToDevice,stream.get()),"ink_mask_colors");
    gpu::InkMasks(image,device_requests.get(),5,colors.get(),scratch.reserve(static_cast<size_t>(state)),records.reserve(static_cast<size_t>(output)),stream.get());
    check(cudaMemcpyAsync(host.reserve(static_cast<size_t>(output)),records.get(),static_cast<size_t>(output),cudaMemcpyDeviceToHost,stream.get()),"ink_mask_records");stream.wait();
    constexpr int header=gpu::ink_mask_header;
    const auto masked=[&](int i,int x,int y){const auto* r=host.get()+requests[i].output;return ((r[header+y*10+(x>>3)]>>(x&7))&1)!=0;};
    const auto cell_rgb=[&](int i,int cx,int cy,int c){const auto& q=requests[i];const auto* r=host.get()+q.output;const int columns=(q.width+q.cell-1)/q.cell;
        return int(r[header+10*q.height+(cy*columns+cx)*3+c]);};
    for(int i=0;i<5;++i){const auto* r=host.get()+requests[i].output;
        require((r[0]|(r[1]<<8))==80 && (r[2]|(r[3]<<8))==h && r[4]==requests[i].cell && r[6]<=1 && r[7]==(i==0?0x88:0) && !r[8] && !r[9] && !r[10] && !r[11] &&
                (r[12]|(r[13]<<8))==80 && (r[14]|(r[15]<<8))==h,"Ink mask header changed.");}
    // 0: every stroke and edge pixel, plus at most one fringe pixel, nothing far away.
    require(host.get()[requests[0].output+5]==1,"Flat dark text was not grown from seeds.");
    // The box is 60 px tall, so the fringe is two pixels (one below 40 px).
    const auto letter=[](int x,int y){return x>=8 && x<72 && y>=14 && y<46 && ((x-8)%12<5);};
    unsigned stray{};for(int y=0;y<h;++y)for(int x=0;x<80;++x){
        if(letter(x,y))require(masked(0,x,y),"Flat text left an ink or edge pixel unmasked.");
        bool close=false;for(int dy=-2;dy<=2;++dy)for(int dx=-2;dx<=2;++dx)close=close || letter(x+dx,y+dy);
        stray+=!close && masked(0,x,y);
    }
    require(!stray,"The flat mask reached past its fringe.");
    require(std::abs(cell_rgb(0,0,0,0)-245)<=1 && std::abs(cell_rgb(0,3,2,1)-245)<=1,"Flat paper grid is not the paper colour.");
    // 1: strokes masked; the grid follows the gradient where it was measured.
    require(host.get()[requests[1].output+5]==1,"Dark text on a gradient was not grown.");
    for(int y=14;y<46;++y)for(int x=88;x<152;++x)if(stroke(x,y,88))require(masked(1,x-80,y),"Gradient text left a stroke pixel unmasked.");
    for(int y=0;y<12;++y)for(int x=80;x<160;++x)require(!masked(1,x-80,y),"The gradient mask reached the paper above the text.");
    const int left=cell_rgb(1,0,0,2),right=cell_rgb(1,(80+requests[1].cell-1)/requests[1].cell-1,0,2);
    require(left>=118 && left<=134 && right>=186 && right<=200,"The background grid lost the gradient.");
    // Round 9: neither the flat paper nor this gentle gradient (cells vary by
    // about two levels) asks for the per-pixel fill; the grid follows them.
    require(host.get()[requests[1].output+6]==0 && host.get()[requests[0].output+6]==0,"The per-pixel fill flag is wrong.");
    // 2: outline and core both masked, grey paper between letters not.
    require(host.get()[requests[2].output+5]==1,"Outlined light text was not grown.");
    for(int y=14;y<46;++y)for(int x=168;x<232;++x){const int local=(x-168)%16;
        if(local<10)require(masked(2,x-160,y),"An outlined letter left its outline or core unmasked.");
        if(local>=12 && local<=13 && x+3<232)require(!masked(2,x-160,y),"The outlined mask covered the grey paper between letters.");}
    // 3: leak: the region and the two-class split are both too large, and round 9's
    // thinning leaves nothing of a solid area: no mask.
    require(host.get()[requests[3].output+5]==0,"A box of ink-coloured picture produced a mask.");
    // 4: low contrast: no mask.
    require(host.get()[requests[4].output+5]==0,"A low-contrast box produced a mask.");
    check(cudaDestroySurfaceObject(surface),"release_ink_mask_surface");check(cudaFreeArray(array),"release_ink_mask_array");
    std::cout << "{\"event\":\"prototype_ink_mask\",\"passed\":true,\"boxes\":5,\"windows_created\":false,\"capture_used\":false}\n";
}
// Round 9 (cover completion): a padded rectangle around a tight box with a
// neighbour's ink in the padding; white letters with a black outline over a
// dark picture whose rows are outline-coloured; white strokes leaving a white
// shirt (a leak thinned to the strokes); dark strokes on a vertical gradient
// with the per-pixel fill.
void ink_cover_completion_kernel(Stream& stream) {
    constexpr int w=560,h=60;
    std::vector<unsigned char> pixels(static_cast<size_t>(w)*h*4,0);
    const auto put=[&](int x,int y,int v){const auto i=(static_cast<size_t>(y)*w+x)*4;pixels[i]=pixels[i+1]=pixels[i+2]=static_cast<unsigned char>(v);pixels[i+3]=255;};
    const auto strokeA=[](int x,int y){return x>=10 && x<110 && y>=14 && y<46 && (x-10)%12<4;};
    const auto blobA=[](int x,int y){return x>=113 && x<115 && y>=20 && y<30;};
    const auto coreB=[](int x,int y){const int l=(x-128)%16;return x>=128 && x<224 && y>=16 && y<44 && l>=2 && l<8;};
    const auto rimB=[&](int x,int y){const int l=(x-128)%16;return x>=128 && x<224 && y>=14 && y<46 && l<10 && !coreB(x,y);};
    const auto strokeC=[](int x,int y){return x>=244 && x<400 && y>=14 && y<46 && (x-244)%8<4;};
    const auto strokeD=[](int x,int y){return x>=408 && x<552 && y>=14 && y<46 && (x-408)%12<4;};
    for(int y=0;y<h;++y)for(int x=0;x<w;++x){
        if(x<120)put(x,y,strokeA(x,y) || blobA(x,y)?20:245);
        else if(x<240)put(x,y,coreB(x,y)?250:rimB(x,y)?10:(y%2?12:70));
        else if(x<400)put(x,y,strokeC(x,y) || x<370?250:128);
        else put(x,y,strokeD(x,y)?10:60+2*y);
    }
    cudaArray_t array{};const cudaChannelFormatDesc format{8,8,8,8,cudaChannelFormatKindUnsigned};
    check(cudaMallocArray(&array,&format,w,h,cudaArraySurfaceLoadStore),"cover_completion_array");
    check(cudaMemcpy2DToArrayAsync(array,0,0,pixels.data(),w*4,w*4,h,cudaMemcpyHostToDevice,stream.get()),"cover_completion_upload");
    cudaResourceDesc resource{};resource.resType=cudaResourceTypeArray;resource.res.array.array=array;
    cudaSurfaceObject_t surface{};check(cudaCreateSurfaceObject(&surface,&resource),"cover_completion_surface");
    const gpu::Image image{surface,w,h,0,80,nullptr,0};
    std::array<gpu::Colors,4> palettes{};
    const auto palette=[&](int i,int ink,int paper){for(int c=0;c<3;++c){palettes[i].foreground[c]=ink;palettes[i].background[c]=paper;}palettes[i].valid=1;};
    palette(0,20,245);palette(1,250,40);palettes[1].has_outline=1;palettes[1].outline_width=2;for(int c=0;c<3;++c)palettes[1].outline[c]=10;
    palette(2,250,128);palette(3,10,120);
    // Rectangles: A is the tight box x 12..108, y 16..44 padded by 6 and 6.
    struct Box { int x,y,width,height,ix,iy,iw,ih; };
    const std::array<Box,4> boxes{{{6,10,110,40,6,6,96,28},{120,0,120,h,0,0,0,0},{240,0,160,h,0,0,0,0},{400,0,160,h,0,0,0,0}}};
    std::vector<gpu::InkMaskRequest> requests;int state{},output{};
    for(int i=0;i<4;++i){const auto& b=boxes[static_cast<size_t>(i)];const int cell=std::clamp((h+2)/4,3,12);
        requests.push_back({b.x,b.y,b.width,b.height,cell,state,output,i,-1,b.ix,b.iy,b.iw,b.ih,-1});state+=b.width*b.height;
        output+=static_cast<int>((gpu::ink_mask_header+((b.width+7)/8)*b.height+((b.width+cell-1)/cell)*((b.height+cell-1)/cell)*3+3)&~3);}
    DeviceBuffer<gpu::InkMaskRequest> device_requests;DeviceBuffer<gpu::Colors> colors;DeviceBuffer<unsigned char> scratch,records,packed;
    DeviceBuffer<int> offsets;HostBuffer<int> host_offsets;HostBuffer<unsigned char> host,host_packed;
    check(cudaMemcpyAsync(device_requests.reserve(requests.size()),requests.data(),requests.size()*sizeof(gpu::InkMaskRequest),cudaMemcpyHostToDevice,stream.get()),"cover_completion_requests");
    check(cudaMemcpyAsync(colors.reserve(palettes.size()),palettes.data(),sizeof(palettes),cudaMemcpyHostToDevice,stream.get()),"cover_completion_colors");
    gpu::InkMasks(image,device_requests.get(),4,colors.get(),scratch.reserve(static_cast<size_t>(state)),records.reserve(static_cast<size_t>(output)),stream.get());
    check(cudaMemcpyAsync(host.reserve(static_cast<size_t>(output)),records.get(),static_cast<size_t>(output),cudaMemcpyDeviceToHost,stream.get()),"cover_completion_records");
    stream.wait();
    constexpr int header=gpu::ink_mask_header;
    const auto record=[&](int i){return host.get()+requests[static_cast<size_t>(i)].output;};
    const auto masked=[&](int i,int x,int y){const auto& b=boxes[static_cast<size_t>(i)];const int lx=x-b.x,ly=y-b.y,stride=(b.width+7)/8;
        return lx>=0 && ly>=0 && lx<b.width && ly<b.height && ((record(i)[header+ly*stride+(lx>>3)]>>(lx&7))&1)!=0;};
    // A: header offset (-6,-6) and box 96x28; ink past the tight box masked; the neighbour's blob not.
    const auto* ra=record(0);
    require(ra[5]==1 && static_cast<std::int16_t>(ra[8]|(ra[9]<<8))==-6 && static_cast<std::int16_t>(ra[10]|(ra[11]<<8))==-6 &&
            (ra[12]|(ra[13]<<8))==96 && (ra[14]|(ra[15]<<8))==28,"The padded rectangle's header is wrong.");
    for(int y=10;y<50;++y)for(int x=6;x<116;++x){
        if(strokeA(x,y))require(masked(0,x,y),"Ink past a tight box was left unmasked.");
        if(blobA(x,y))require(!masked(0,x,y),"A neighbour's ink in the padding was masked.");
    }
    // B: outline support within its width + 1 of the core, plus the fringe and one soft pixel.
    require(record(1)[5]==1,"Outlined letters over a dark picture were not grown.");
    unsigned distant{},rim{};
    for(int y=0;y<h;++y)for(int x=120;x<240;++x){
        if(rimB(x,y)){rim+=masked(1,x,y);continue;}
        if(!masked(1,x,y))continue;
        bool close_core=false;for(int dy=-6;dy<=6 && !close_core;++dy)for(int dx=-6;dx<=6;++dx)close_core=close_core || coreB(x+dx,y+dy);
        distant+=!close_core;
    }
    require(!distant && rim>500,"The outline support ran on into the dark picture.");
    // C: the white shirt leaks; thinning keeps the strokes on the grey side.
    require(record(2)[5]==3,"A white word leaving a white shirt was not thinned.");
    for(int y=14;y<46;++y)for(int x=384;x<400;++x)if(strokeC(x,y))require(masked(2,x,y),"A thinned stroke on grey lost its mask.");
    for(int y=0;y<h;++y)for(int x=240;x<350;++x)require(!masked(2,x,y),"The white shirt kept a mask.");
    // D: on a gradient the record asks for the per-pixel fill; each masked pixel
    // then takes the paper around it: close to its row's paper, and at the
    // patch edge the unmasked neighbour itself within rounding.
    const auto* rd=record(3);
    const std::uint32_t counted=rd[16]|(rd[17]<<8)|(rd[18]<<16)|(static_cast<std::uint32_t>(rd[19])<<24);
    require(rd[5]==1 && rd[6]==1 && counted>1000,"The per-pixel fill was not asked for on a gradient.");
    // The plan gives offsets in request order while the capacity lasts.
    int capacity{};for(const auto& b:boxes)capacity+=3*b.width*b.height;
    gpu::InkFills(image,device_requests.get(),4,(h+3)/4,colors.get(),records.get(),offsets.reserve(4),packed.reserve(static_cast<size_t>(capacity)),capacity,stream.get());
    check(cudaMemcpyAsync(host_offsets.reserve(4),offsets.get(),4*sizeof(int),cudaMemcpyDeviceToHost,stream.get()),"cover_completion_offsets");
    check(cudaMemcpyAsync(host_packed.reserve(static_cast<size_t>(capacity)),packed.get(),static_cast<size_t>(capacity),cudaMemcpyDeviceToHost,stream.get()),"cover_completion_packed");
    stream.wait();
    int expected_offset{};
    for(int i=0;i<4;++i){
        const auto* r=record(i);const int n=r[5] && r[6]==1?3*int(r[16]|(r[17]<<8)|(r[18]<<16)|(r[19]<<24)):0;
        require(host_offsets.get()[i]==(n?expected_offset:-1),"The fill plan is not in request order.");expected_offset+=n;
    }
    gpu::InkFills(image,device_requests.get(),4,(h+3)/4,colors.get(),records.get(),offsets.get(),packed.get(),host_offsets.get()[3]+3*int(counted)-1,stream.get());
    check(cudaMemcpyAsync(host_offsets.get(),offsets.get(),4*sizeof(int),cudaMemcpyDeviceToHost,stream.get()),"cover_completion_capacity");
    stream.wait();
    require(host_offsets.get()[3]==-1,"A fill past the capacity was planned.");
    gpu::InkFills(image,device_requests.get(),4,(h+3)/4,colors.get(),records.get(),offsets.get(),packed.get(),capacity,stream.get());
    check(cudaMemcpyAsync(host_offsets.get(),offsets.get(),4*sizeof(int),cudaMemcpyDeviceToHost,stream.get()),"cover_completion_replan");
    stream.wait();
    int worst{},edge_worst{};unsigned count{};
    for(int y=0;y<h;++y)for(int x=400;x<560;++x)if(masked(3,x,y)){
        const auto* f=host_packed.get()+host_offsets.get()[3]+3*count;++count;
        require(f[0]==f[1] && f[1]==f[2],"A grey fill changed its hue.");
        worst=std::max(worst,std::abs(int(f[0])-(60+2*y)));
        for(const auto [dx,dy]:{std::pair{-1,0},{1,0}})
            if(x+dx>=400 && x+dx<560 && !masked(3,x+dx,y) && !strokeD(x+dx,y))edge_worst=std::max(edge_worst,std::abs(int(f[0])-(60+2*y)));
    }
    require(count==counted && worst<=6 && edge_worst<=2,"A per-pixel fill is far from the paper around it.");
    check(cudaDestroySurfaceObject(surface),"release_cover_completion_surface");check(cudaFreeArray(array),"release_cover_completion_array");
    std::cout << "{\"event\":\"prototype_cover_completion\",\"passed\":true,\"boxes\":4,\"fill_pixels\":" << count << ",\"fill_worst_levels\":" << worst << ",\"edge_worst_levels\":" << edge_worst << ",\"windows_created\":false,\"capture_used\":false}\n";
}
// Round 10: outlined red letters over a textured sky whose tops touch the
// picture's edge, with the near-black page above it (the red thumbnail title).
// The per-pixel fill of the masked pixels inside the drawn box takes the sky,
// not the page beyond the box that looks like the letters' outline.
void ink_cover_picture_edge_kernel(Stream& stream) {
    constexpr int w=200,h=56,page_rows=12;
    std::vector<unsigned char> pixels(static_cast<size_t>(w)*h*4,0);
    const auto put=[&](int x,int y,int r,int g,int b){const auto i=(static_cast<size_t>(y)*w+x)*4;pixels[i]=static_cast<unsigned char>(b);pixels[i+1]=static_cast<unsigned char>(g);pixels[i+2]=static_cast<unsigned char>(r);pixels[i+3]=255;};
    const auto core=[](int x,int y){return x>=40 && x<144 && y>=14 && y<40 && (x-40)%24<8;};
    const auto rim=[&](int x,int y){
        if(core(x,y) || y<page_rows)return false;
        for(int dy=-2;dy<=2;++dy)for(int dx=-2;dx<=2;++dx)if(core(x+dx,y+dy))return true;
        return false;
    };
    for(int y=0;y<h;++y)for(int x=0;x<w;++x){
        if(y<page_rows)put(x,y,15,15,15);
        else if(core(x,y))put(x,y,215,25,30);
        else if(rim(x,y))put(x,y,20,5,10);
        else put(x,y,40+(x*7+y*13)%61,120+((x+y)%3)*20,170+y);
    }
    cudaArray_t array{};const cudaChannelFormatDesc format{8,8,8,8,cudaChannelFormatKindUnsigned};
    check(cudaMallocArray(&array,&format,w,h,cudaArraySurfaceLoadStore),"picture_edge_array");
    check(cudaMemcpy2DToArrayAsync(array,0,0,pixels.data(),w*4,w*4,h,cudaMemcpyHostToDevice,stream.get()),"picture_edge_upload");
    cudaResourceDesc resource{};resource.resType=cudaResourceTypeArray;resource.res.array.array=array;
    cudaSurfaceObject_t surface{};check(cudaCreateSurfaceObject(&surface,&resource),"picture_edge_surface");
    const gpu::Image image{surface,w,h,0,80,nullptr,0};
    gpu::Colors palette{};
    const int ink[3]{215,25,30},paper[3]{70,140,195},outline[3]{20,5,10};
    for(int c=0;c<3;++c){palette.foreground[c]=ink[c];palette.background[c]=paper[c];palette.outline[c]=outline[c];}
    palette.valid=1;palette.has_outline=1;palette.outline_width=2;
    // The tight box x 40..144, y 14..40, padded by 3 and the outline width 2.
    const int bx=40,by=14,bw=104,bh=26,pad=5,cell=std::clamp((bh+2)/4,3,12);
    const gpu::InkMaskRequest request{bx-pad,by-pad,bw+2*pad,bh+2*pad,cell,0,0,0,-1,pad,pad,bw,bh,-1};
    const int rw=request.width,rh=request.height,stride=(rw+7)/8;
    const int record_bytes=static_cast<int>((gpu::ink_mask_header+stride*rh+((rw+cell-1)/cell)*((rh+cell-1)/cell)*3+3)&~3);
    DeviceBuffer<gpu::InkMaskRequest> device_request;DeviceBuffer<gpu::Colors> colors;DeviceBuffer<unsigned char> scratch,records,packed;
    DeviceBuffer<int> offsets;HostBuffer<int> host_offsets;HostBuffer<unsigned char> host,host_packed;
    check(cudaMemcpyAsync(device_request.reserve(1),&request,sizeof(request),cudaMemcpyHostToDevice,stream.get()),"picture_edge_request");
    check(cudaMemcpyAsync(colors.reserve(1),&palette,sizeof(palette),cudaMemcpyHostToDevice,stream.get()),"picture_edge_colors");
    gpu::InkMasks(image,device_request.get(),1,colors.get(),scratch.reserve(static_cast<size_t>(rw)*rh),records.reserve(static_cast<size_t>(record_bytes)),stream.get());
    const int capacity=3*rw*rh;
    gpu::InkFills(image,device_request.get(),1,(rh+3)/4,colors.get(),records.get(),offsets.reserve(1),packed.reserve(static_cast<size_t>(capacity)),capacity,stream.get());
    check(cudaMemcpyAsync(host.reserve(static_cast<size_t>(record_bytes)),records.get(),static_cast<size_t>(record_bytes),cudaMemcpyDeviceToHost,stream.get()),"picture_edge_record");
    check(cudaMemcpyAsync(host_offsets.reserve(1),offsets.get(),sizeof(int),cudaMemcpyDeviceToHost,stream.get()),"picture_edge_offsets");
    check(cudaMemcpyAsync(host_packed.reserve(static_cast<size_t>(capacity)),packed.get(),static_cast<size_t>(capacity),cudaMemcpyDeviceToHost,stream.get()),"picture_edge_packed");
    stream.wait();
    const auto* r=host.get();
    require(r[5]!=0 && r[6]==1 && host_offsets.get()[0]==0,("Outlined letters at a picture's edge got no per-pixel fill (kind "+std::to_string(r[5])+", fill "+std::to_string(r[6])+", offset "+std::to_string(host_offsets.get()[0])+").").c_str());
    const auto masked=[&](int lx,int ly){return ((r[gpu::ink_mask_header+ly*stride+(lx>>3)]>>(lx&7))&1)!=0;};
    unsigned count{},top{},dark{};int darkest=255;
    for(int ly=0;ly<rh;++ly)for(int lx=0;lx<rw;++lx){
        if(!masked(lx,ly))continue;
        const auto* f=host_packed.get()+3*count;++count;
        const int x=request.x+lx,y=request.y+ly;
        if(!(x>=bx && x<bx+bw && y>=by && y<by+6))continue;
        // The top rows of the letters inside the box: sky, never the page's 15.
        const int luma=(299*f[0]+587*f[1]+114*f[2])/1000;
        ++top;darkest=std::min(darkest,luma);dark+=luma<80;
    }
    require(top>100 && !dark,"The fill at the top of the letters took the page beyond the picture's edge.");
    check(cudaDestroySurfaceObject(surface),"release_picture_edge_surface");check(cudaFreeArray(array),"release_picture_edge_array");
    std::cout << "{\"event\":\"prototype_cover_picture_edge\",\"passed\":true,\"top_fill_pixels\":" << top << ",\"darkest_top_luma\":" << darkest << ",\"windows_created\":false,\"capture_used\":false}\n";
}
// Round 11: dense dark-mode rows. Word 0's padding holds the row above's
// descenders (foreign ink) on top and a table gridline at the bottom; its three
// flat sides vote the paper flat, so the grid is the measured paper and no
// per-pixel fill is asked for. Word 1 is the same row with a picture inside
// its box, which vetoes the vote. Word 2 is a compact word over striped paper
// with the next row's white ink just past its rectangle: a masked pixel above
// the box skips that plain ink when it fills.
void ink_cover_flat_vote(Stream& stream) {
    constexpr int w=320,h=60,paper=30,white=235;
    std::vector<unsigned char> pixels(static_cast<size_t>(w)*h*4,0);
    const auto put=[&](int x,int y,int v){const auto i=(static_cast<size_t>(y)*w+x)*4;pixels[i]=pixels[i+1]=pixels[i+2]=static_cast<unsigned char>(v);pixels[i+3]=255;};
    const auto stem=[](int x,int x0,int x1){return x>=x0 && x<x1 && (x-x0)%8==0;};
    for(int y=0;y<h;++y)for(int x=0;x<w;++x){
        int v=paper;
        if(x<240){
            const int base=x<120?0:120,lx=x-base;
            if(y>=26 && y<38 && stem(lx,14,106))v=white;
            else if(y>=22 && y<26 && lx>=18 && lx<106 && (lx-18)%16==0)v=white; // descenders of the row above
            else if(y==39)v=70;                                                  // gridline
            else if(base && y>=26 && y<38 && lx>=14 && lx<106 && (lx-14)%8>=3 && (lx-14)%8<=5)v=40+((lx*37+y*91)%61);
        } else {
            v=y%2?40:80;
            if(y>=30 && y<42 && stem(x,254,306))v=white;
            else if(y==28 && stem(x,254,306))v=150;                              // soft top above each stem
            else if(y>=18 && y<28 && stem(x,254,306))v=white;                    // next row's ink
        }
        put(x,y,v);
    }
    cudaArray_t array{};const cudaChannelFormatDesc format{8,8,8,8,cudaChannelFormatKindUnsigned};
    check(cudaMallocArray(&array,&format,w,h,cudaArraySurfaceLoadStore),"flat_vote_array");
    check(cudaMemcpy2DToArrayAsync(array,0,0,pixels.data(),w*4,w*4,h,cudaMemcpyHostToDevice,stream.get()),"flat_vote_upload");
    cudaResourceDesc resource{};resource.resType=cudaResourceTypeArray;resource.res.array.array=array;
    cudaSurfaceObject_t surface{};check(cudaCreateSurfaceObject(&surface,&resource),"flat_vote_surface");
    const gpu::Image image{surface,w,h,0,80,nullptr,0};
    std::array<gpu::Colors,3> palettes{};
    for(int i=0;i<3;++i)for(int c=0;c<3;++c){palettes[i].foreground[c]=white;palettes[i].background[c]=i<2?paper:60;palettes[i].valid=1;}
    // Boxes: x 10..110 / 130..230, y 26..38 padded by 2; x 250..310, y 30..42 padded by 2.
    struct Box { int x,y,ix,iy,iw,ih,flat; };
    const std::array<Box,3> boxes{{{8,24,2,2,100,12,6},{128,24,2,2,100,12,6},{248,28,2,2,60,12,-1}}};
    std::vector<gpu::InkMaskRequest> requests;int state{},output{};
    for(int i=0;i<3;++i){const auto& b=boxes[static_cast<size_t>(i)];const int rw=b.iw+4,rh=b.ih+4,cell=std::clamp((b.ih+2)/4,3,12);
        requests.push_back({b.x,b.y,rw,rh,cell,state,output,i,-1,b.ix,b.iy,b.iw,b.ih,b.flat});state+=rw*rh;
        output+=static_cast<int>((gpu::ink_mask_header+((rw+7)/8)*rh+((rw+cell-1)/cell)*((rh+cell-1)/cell)*3+3)&~3);}
    DeviceBuffer<gpu::InkMaskRequest> device_requests;DeviceBuffer<gpu::Colors> colors;DeviceBuffer<unsigned char> scratch,records,packed;
    DeviceBuffer<int> offsets;HostBuffer<int> host_offsets;HostBuffer<unsigned char> host,host_packed;
    check(cudaMemcpyAsync(device_requests.reserve(requests.size()),requests.data(),requests.size()*sizeof(gpu::InkMaskRequest),cudaMemcpyHostToDevice,stream.get()),"flat_vote_requests");
    check(cudaMemcpyAsync(colors.reserve(palettes.size()),palettes.data(),sizeof(palettes),cudaMemcpyHostToDevice,stream.get()),"flat_vote_colors");
    gpu::InkMasks(image,device_requests.get(),3,colors.get(),scratch.reserve(static_cast<size_t>(state)),records.reserve(static_cast<size_t>(output)),stream.get());
    int capacity{};for(const auto& r:requests)capacity+=3*r.width*r.height;
    gpu::InkFills(image,device_requests.get(),3,(16+3)/4,colors.get(),records.get(),offsets.reserve(3),packed.reserve(static_cast<size_t>(capacity)),capacity,stream.get());
    check(cudaMemcpyAsync(host.reserve(static_cast<size_t>(output)),records.get(),static_cast<size_t>(output),cudaMemcpyDeviceToHost,stream.get()),"flat_vote_records");
    check(cudaMemcpyAsync(host_offsets.reserve(3),offsets.get(),3*sizeof(int),cudaMemcpyDeviceToHost,stream.get()),"flat_vote_offsets");
    check(cudaMemcpyAsync(host_packed.reserve(static_cast<size_t>(capacity)),packed.get(),static_cast<size_t>(capacity),cudaMemcpyDeviceToHost,stream.get()),"flat_vote_packed");
    stream.wait();
    constexpr int header=gpu::ink_mask_header;
    const auto record=[&](int i){return host.get()+requests[static_cast<size_t>(i)].output;};
    const auto masked=[&](int i,int lx,int ly){const auto& q=requests[static_cast<size_t>(i)];
        return lx>=0 && ly>=0 && lx<q.width && ly<q.height && ((record(i)[header+ly*((q.width+7)/8)+(lx>>3)]>>(lx&7))&1)!=0;};
    // Worst distance of a grid cell from the paper.
    const auto grid_off=[&](int i){const auto& q=requests[static_cast<size_t>(i)];
        const int cells=((q.width+q.cell-1)/q.cell)*((q.height+q.cell-1)/q.cell);const auto* g=record(i)+header+((q.width+7)/8)*q.height;int worst{};
        for(int k=0;k<3*cells;++k)worst=std::max(worst,std::abs(int(g[k])-palettes[static_cast<size_t>(i)].background[k%3]));return worst;};
    require(record(0)[5]==1 && record(1)[5]==1 && record(2)[5]==1,"A dense row lost its mask.");
    require(grid_off(0)<=1 && record(0)[6]==0,("A dense row's neighbours and gridline tinted its flat cover (grid off by "+std::to_string(grid_off(0))+").").c_str());
    require(grid_off(1)>6,"A picture inside the box was flattened to the paper.");
    // Word 2: the masked pixel just above the first stem's top fills from the
    // stripes around it. The row above (white, two steps up) is skipped.
    require(record(2)[6]==1 && host_offsets.get()[2]>=0,"Striped paper did not ask for the per-pixel fill.");
    unsigned order{};int above=-1;const int sx=254-boxes[2].x,sy=29-boxes[2].y;
    for(int ly=0;ly<requests[2].height;++ly)for(int lx=0;lx<requests[2].width;++lx){
        if(!masked(2,lx,ly))continue;
        if(lx==sx && ly==sy)above=int(order);
        ++order;
    }
    require(above>=0,"The pixel above the stem was not masked.");
    const int fill=host_packed.get()[host_offsets.get()[2]+3*above];
    require(fill<=72,("A fill above a compact word took the next row's ink ("+std::to_string(fill)+").").c_str());
    check(cudaDestroySurfaceObject(surface),"release_flat_vote_surface");check(cudaFreeArray(array),"release_flat_vote_array");
    std::cout << "{\"event\":\"prototype_cover_flat_vote\",\"passed\":true,\"flat_grid_worst\":" << grid_off(0) << ",\"picture_grid_worst\":" << grid_off(1) << ",\"compact_fill\":" << fill << ",\"windows_created\":false,\"capture_used\":false}\n";
}
// Round 11: measured masks that under-cover a stroke. Word 0, black on white:
// a stroke three pixels wide whose mask is its left column, then a ClearType
// fringe; the fringe beside the stroke's last ink column joins the cover. A
// fringe two pixels from the mask beside a neutral anti-aliased pixel does not.
// Word 1: an outlined palette whose mask holds only outline-coloured bars and
// no letter core gives no mask.
void ink_cover_fringe_and_core(Stream& stream) {
    constexpr int w=200,h=40;
    std::vector<unsigned char> pixels(static_cast<size_t>(w)*h*4,0);
    std::vector<std::uint8_t> mask(static_cast<size_t>(w)*h);
    const auto put=[&](int x,int y,std::array<int,3> rgb){const auto i=(static_cast<size_t>(y)*w+x)*4;pixels[i]=static_cast<unsigned char>(rgb[2]);pixels[i+1]=static_cast<unsigned char>(rgb[1]);pixels[i+2]=static_cast<unsigned char>(rgb[0]);pixels[i+3]=255;};
    const std::array<int,3> fringe{110,200,222};
    for(int y=0;y<h;++y)for(int x=0;x<w;++x){
        std::array<int,3> v=x<100?std::array<int,3>{245,245,245}:std::array<int,3>{128,128,128};
        const bool rows=y>=12 && y<28;
        if(x<100 && rows && x>=14 && x<86){
            const int m=(x-14)%12;const bool covered=(x-14)/12%2==0;
            if(covered){if(m<3)v={20,20,20};else if(m==3)v=fringe;}       // stroke, fringe past its last ink column
            else {if(m==0)v={20,20,20};else if(m==1)v={200,200,200};else if(m==2)v=fringe;}
            if(m==0)mask[static_cast<size_t>(y)*w+x]=1;
        }
        if(x>=100 && rows && x>=114 && x<186 && (x-114)%8<2){v={10,10,10};mask[static_cast<size_t>(y)*w+x]=1;}
        put(x,y,v);
    }
    cudaArray_t array{};const cudaChannelFormatDesc format{8,8,8,8,cudaChannelFormatKindUnsigned};
    check(cudaMallocArray(&array,&format,w,h,cudaArraySurfaceLoadStore),"fringe_core_array");
    check(cudaMemcpy2DToArrayAsync(array,0,0,pixels.data(),w*4,w*4,h,cudaMemcpyHostToDevice,stream.get()),"fringe_core_upload");
    cudaResourceDesc resource{};resource.resType=cudaResourceTypeArray;resource.res.array.array=array;
    cudaSurfaceObject_t surface{};check(cudaCreateSurfaceObject(&surface,&resource),"fringe_core_surface");
    const gpu::Image image{surface,w,h,0,80,nullptr,0};
    // One measured tile over the whole image: identity frame, one pixel per sample.
    static_assert(sizeof(gpu::SavedInkTile)%sizeof(unsigned)==0);
    std::vector<unsigned> pool(sizeof(gpu::SavedInkTile)/sizeof(unsigned)+(static_cast<size_t>(w)*h+31)/32);
    gpu::SavedInkTile tile{};tile.frame.ux=1;tile.frame.vy=1;tile.frame.width=w;tile.frame.height=h;tile.frame.detectedWidth=w;
    tile.width=w;tile.height=h;tile.columns=w;tile.step=1;
    std::memcpy(pool.data(),&tile,sizeof(tile));
    auto* bits=pool.data()+sizeof(tile)/sizeof(unsigned);
    for(size_t k=0;k<mask.size();++k)if(mask[k])bits[k/32]|=1u<<(k%32);
    std::array<gpu::Colors,2> palettes{};
    for(int c=0;c<3;++c){palettes[0].foreground[c]=20;palettes[0].background[c]=245;palettes[1].foreground[c]=250;palettes[1].background[c]=128;palettes[1].outline[c]=10;}
    palettes[0].valid=palettes[1].valid=1;palettes[1].has_outline=1;palettes[1].outline_width=2;
    // Boxes x 10..90, y 10..30 padded by 3; x 110..190, y 10..30 padded by 2 + the outline.
    const std::array<gpu::InkMaskRequest,2> requests{{{7,7,86,26,5,0,0,0,0,3,3,80,20,-1},{106,6,88,28,5,86*26,0,1,0,4,4,80,20,-1}}};
    std::array<gpu::InkMaskRequest,2> placed=requests;
    const auto record_bytes=[](const gpu::InkMaskRequest& q){return static_cast<int>((gpu::ink_mask_header+((q.width+7)/8)*q.height+((q.width+q.cell-1)/q.cell)*((q.height+q.cell-1)/q.cell)*3+3)&~3);};
    placed[1].output=record_bytes(placed[0]);
    DeviceBuffer<gpu::InkMaskRequest> device_requests;DeviceBuffer<gpu::Colors> colors;DeviceBuffer<unsigned char> scratch,records;DeviceBuffer<unsigned> device_pool;HostBuffer<unsigned char> host;
    const int output=placed[1].output+record_bytes(placed[1]);
    check(cudaMemcpyAsync(device_requests.reserve(2),placed.data(),sizeof(placed),cudaMemcpyHostToDevice,stream.get()),"fringe_core_requests");
    check(cudaMemcpyAsync(colors.reserve(2),palettes.data(),sizeof(palettes),cudaMemcpyHostToDevice,stream.get()),"fringe_core_colors");
    check(cudaMemcpyAsync(device_pool.reserve(pool.size()),pool.data(),pool.size()*sizeof(unsigned),cudaMemcpyHostToDevice,stream.get()),"fringe_core_pool");
    gpu::InkMasks(image,device_requests.get(),2,colors.get(),scratch.reserve(static_cast<size_t>(86*26+88*28)),records.reserve(static_cast<size_t>(output)),stream.get(),device_pool.get());
    check(cudaMemcpyAsync(host.reserve(static_cast<size_t>(output)),records.get(),static_cast<size_t>(output),cudaMemcpyDeviceToHost,stream.get()),"fringe_core_records");
    stream.wait();
    const auto* r0=host.get();
    const auto masked=[&](int x,int y){const auto& q=placed[0];const int lx=x-q.x,ly=y-q.y;
        return lx>=0 && ly>=0 && lx<q.width && ly<q.height && ((r0[gpu::ink_mask_header+ly*((q.width+7)/8)+(lx>>3)]>>(lx&7))&1)!=0;};
    require(r0[5]==1,"Under-covered strokes lost their mask.");
    unsigned joined{},beside_ink{},kept_out{},beside_grey{};
    for(int y=12;y<28;++y)for(int x=14;x<86;++x){
        const int m=(x-14)%12;const bool covered=(x-14)/12%2==0;
        if(covered && m<3)require(masked(x,y),"An under-covered stroke's ink stayed unmasked.");
        if(covered && m==3){++beside_ink;joined+=masked(x,y);}
        if(!covered && m==2){++beside_grey;kept_out+=!masked(x,y);}
    }
    require(joined==beside_ink && beside_ink>0,("A ClearType fringe beside the stroke's ink stayed unmasked ("+std::to_string(joined)+" of "+std::to_string(beside_ink)+").").c_str());
    require(kept_out==beside_grey && beside_grey>0,"A fringe that only touches an anti-aliased pixel joined the cover.");
    require(host.get()[placed[1].output+5]==0,"An outline with no letter core kept a mask.");
    check(cudaDestroySurfaceObject(surface),"release_fringe_core_surface");check(cudaFreeArray(array),"release_fringe_core_array");
    std::cout << "{\"event\":\"prototype_cover_fringe_and_core\",\"passed\":true,\"fringe_pixels\":" << joined << ",\"windows_created\":false,\"capture_used\":false}\n";
}
// Pass 2 of the source palette (saturated third colour inside a dark outline):
// ClearType sub-pixel fringes of plain text in dark and light mode are not a
// caption's colour; a real outlined caption over a sky still is, whether the
// dark outline measures as the ink or as the paper. Hue sectors are exact.
void outlined_palette_passes(Stream& stream) {
    using color_policy::HueBin12;
    require(HueBin12(255,0,0)==0 && HueBin12(200,100,0)==1 && HueBin12(255,128,0)==1 && HueBin12(255,255,0)==2 &&
            HueBin12(100,255,0)==3 && HueBin12(0,255,0)==4 && HueBin12(0,255,255)==6 && HueBin12(0,0,255)==8 &&
            HueBin12(255,0,255)==10 && HueBin12(255,0,128)==10 && HueBin12(255,0,60)==11 && HueBin12(90,90,90)==-1,"Hue sectors moved.");
    for(int r=0;r<256;r+=15)for(int g=0;g<256;g+=15)for(int b=0;b<256;b+=15){
        if(r==g && g==b)continue;
        const double angle=std::fmod(std::atan2(std::sqrt(3.0)*(g-b),double(2*r-g-b))*180.0/3.14159265358979323846+360.0,360.0);
        const int bin=HueBin12(r,g,b),expected=static_cast<int>(angle/30.0)%12;
        // Away from a boundary the comparison sectors equal the angle's.
        if(std::fabs(angle/30.0-std::round(angle/30.0))>1e-6)require(bin==expected,"Hue sector differs from its angle.");
    }
    {unsigned bins[12]{};bins[11]=5;bins[0]=5;bins[4]=6;unsigned hits{};require(color_policy::BestHuePair(bins,hits)==11 && hits==10,"Hue pairs do not wrap.");}
    constexpr int w=640,h=40;
    std::vector<unsigned char> pixels(static_cast<size_t>(w)*h*4,0);
    const auto put=[&](int x,int y,std::array<int,3> rgb){const auto i=(static_cast<size_t>(y)*w+x)*4;pixels[i]=static_cast<unsigned char>(rgb[2]);pixels[i+1]=static_cast<unsigned char>(rgb[1]);pixels[i+2]=static_cast<unsigned char>(rgb[0]);pixels[i+3]=255;};
    // Word 0 (x 0..160): white ClearType letters on black. Word 1 (160..320):
    // the same letters inverted (black on white). Dense 1 px stems every 4 px
    // carry a saturated fringe on one side only and a dim grey one on the
    // other, so every saturated fringe has dark on both sides, like a core
    // inside an outline.
    const std::array<int,3> orange{179,95,0};
    for(int word=0;word<2;++word)for(int y=0;y<h;++y)for(int x=0;x<160;++x){
        std::array<int,3> v{0,0,0};
        const int lx=x-16,ly=y-10;
        if(lx>=0 && lx<128 && ly>=0 && ly<20){
            const int m=lx%4;
            if(m==0)v=orange;else if(m==1)v={255,255,255};else if(m==2)v={70,70,70};
            if((ly==0 || ly==19) && m<3)v={255,255,255};
        }
        if(word==1)for(auto& c:v)c=255-c;
        put(word*160+x,y,v);
    }
    // Word 2 (320..480): red letters (3 px cores) in a 2 px near-black outline
    // over a sky. Word 3 (480..640): the same caption, box cut into the outline.
    const std::array<int,3> sky{76,176,208},red{200,30,36},rim{16,16,16};
    for(int word=2;word<4;++word)for(int y=0;y<h;++y)for(int x=0;x<160;++x){
        std::array<int,3> v=sky;
        const int lx=x-16,ly=y-10;
        if(lx>=-2 && lx<130 && ly>=-2 && ly<22){
            const int m=(lx+2)%12;
            if(m<7)v=rim;
            if(m>=2 && m<5 && ly>=0 && ly<20)v=red;
            if(m>=7)v=sky;
        }
        put(word*160+x,y,v);
    }
    cudaArray_t array{};const cudaChannelFormatDesc format{8,8,8,8,cudaChannelFormatKindUnsigned};
    check(cudaMallocArray(&array,&format,w,h,cudaArraySurfaceLoadStore),"outlined_palette_array");
    check(cudaMemcpy2DToArrayAsync(array,0,0,pixels.data(),w*4,w*4,h,cudaMemcpyHostToDevice,stream.get()),"outlined_palette_upload");
    cudaResourceDesc resource{};resource.resType=cudaResourceTypeArray;resource.res.array.array=array;
    cudaSurfaceObject_t surface{};check(cudaCreateSurfaceObject(&surface,&resource),"outlined_palette_surface");
    const gpu::Image image{surface,w,h,0,80,nullptr,0};
    std::array<gpu::Quad,4> quads{};
    const std::array<std::array<float,4>,4> boxes{{{16,10,144,30},{176,10,304,30},{334,8,466,32},{336,10,464,30}}};
    for(size_t i=0;i<4;++i){
        auto b=boxes[i];if(i==3){b[0]+=160;b[2]+=160;}
        const std::array<float,8> q{b[0],b[1],b[2],b[1],b[2],b[3],b[0],b[3]};std::copy(q.begin(),q.end(),quads[i].xy);
    }
    DeviceBuffer<gpu::Quad> device_quads;DeviceBuffer<gpu::Colors> colors;HostBuffer<gpu::Colors> measured;
    check(cudaMemcpyAsync(device_quads.reserve(4),quads.data(),sizeof(quads),cudaMemcpyHostToDevice,stream.get()),"outlined_palette_quads");
    gpu::LineColors(image,device_quads.get(),4,colors.reserve(4),stream.get());
    check(cudaMemcpyAsync(measured.reserve(4),colors.get(),4*sizeof(gpu::Colors),cudaMemcpyDeviceToHost,stream.get()),"outlined_palette_colors");stream.wait();
    const auto describe=[&](int i){const auto& c=measured.get()[i];std::string s="word "+std::to_string(i)+": fg";
        for(int k=0;k<3;++k)s+=" "+std::to_string(c.foreground[k]);s+=" bg";for(int k=0;k<3;++k)s+=" "+std::to_string(c.background[k]);
        s+=" outline "+std::to_string(c.has_outline);return s;};
    for(int i=0;i<2;++i){
        const auto& c=measured.get()[i];
        const int chroma=std::max({c.foreground[0],c.foreground[1],c.foreground[2]})-std::min({c.foreground[0],c.foreground[1],c.foreground[2]});
        require(c.valid==1 && c.has_outline==0 && chroma<48,("ClearType fringes read as a caption colour: "+describe(i)).c_str());
    }
    for(int i=2;i<4;++i){
        const auto& c=measured.get()[i];
        require(c.valid==1 && c.has_outline==1 && std::abs(c.foreground[0]-red[0])<=24 && std::abs(c.foreground[1]-red[1])<=24 && std::abs(c.foreground[2]-red[2])<=24 &&
                std::abs(c.background[0]-sky[0])<=24 && std::abs(c.background[1]-sky[1])<=24 && std::abs(c.background[2]-sky[2])<=24,
                ("An outlined caption lost its colour: "+describe(i)).c_str());
    }
    check(cudaDestroySurfaceObject(surface),"release_outlined_palette_surface");check(cudaFreeArray(array),"release_outlined_palette_array");
    std::cout << "{\"event\":\"prototype_outlined_palette\",\"passed\":true,\"cleartype_words\":2,\"captions\":2,\"windows_created\":false,\"capture_used\":false}\n";
}
int main() {
    try { flat_fallback_drawing_guards();detection_seam_guards();worker_metrics_contract();select_device(0);Stream stream;preprocessing(stream,false);preprocessing(stream,true);detector(stream);class_scores(stream);model_operations(stream);detector_root_emission(stream);detector_connectivity(stream);detector_background_reuse(stream);ctc(stream);rectangle_fallback_eligibility(stream);large_source_word(stream);long_ink_propagation(stream);ink_mask_kernel(stream);ink_cover_completion_kernel(stream);ink_cover_picture_edge_kernel(stream);ink_cover_flat_vote(stream);ink_cover_fringe_and_core(stream);outlined_palette_passes(stream);ink_union_find_adversarial_and_oracle(stream);ribbon_fast_and_fused_status_oracle(stream);detector_fused_random_parity(stream);return 0; }
    catch(const std::exception& error) { std::cerr << error.what() << '\n';return 1; }
}
