// OkuRead's own network operations against the layers that they replace, one
// layer after another in double precision.
#include "gpu_runtime.hpp"
#include "encoder_weights.hpp"
#include "pyramid_weights.hpp"
#include "stem_weights.hpp"
#include "tiny_weights.hpp"
#include "unit_weights.hpp"
#include <cuda_fp16.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <numbers>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

void model_operations(okuread::prototype::Stream& stream);

namespace {
using namespace okuread::prototype;
namespace gpu=okuread::prototype::gpu;
using gpu::Dense;
void require(bool value,const std::string& message) { if(!value)throw std::runtime_error(message); }

// One image: [channel][row][column].
struct Map {
    int channels{},height{},width{};
    std::vector<double> values;
    Map()=default;
    Map(int c,int h,int w):channels(c),height(h),width(w),values(static_cast<std::size_t>(c)*h*w) {}
    [[nodiscard]] std::size_t area() const { return static_cast<std::size_t>(height)*width; }
    double& at(int c,int y,int x) { return values[(static_cast<std::size_t>(c)*height+y)*width+x]; }
    [[nodiscard]] double at(int c,int y,int x) const { return values[(static_cast<std::size_t>(c)*height+y)*width+x]; }
};
template<class Work> void parallel(int count,const Work& work) {
    const int workers=std::clamp(static_cast<int>(std::thread::hardware_concurrency()/2),1,8);
    std::vector<std::jthread> threads;
    for(int k=0;k<workers;++k)threads.emplace_back([&work,count,workers,k] { for(int i=k;i<count;i+=workers)work(i); });
}

// The inputs of one output, how far they reach up and left of its own place,
// and the distances between outputs.
struct Window { int rows{1},columns{1},above{},before{},down{1},across{1}; };
constexpr Window single{},corner{2,2};
constexpr Window square(int side,int stride=1) { return {side,side,side/2,side/2,stride,stride}; }
// Weights are [outputs][inputs][rows][columns], with one input for depthwise layers.
Map convolution(const Map& in,const Dense& layer,const Window& w,bool depthwise=false) {
    const int inputs=depthwise?1:in.channels,outputs=static_cast<int>(layer.weights.size()/(static_cast<std::size_t>(inputs)*w.rows*w.columns));
    Map out(outputs,(in.height+w.down-1)/w.down,(in.width+w.across-1)/w.across);
    parallel(outputs,[&](int o) {
        auto* const sums=out.values.data()+o*out.area();
        std::fill_n(sums,out.area(),layer.bias.empty()?0.:layer.bias[o]);
        for(int i=0;i<inputs;++i)for(int v=0;v<w.rows;++v)for(int u=0;u<w.columns;++u) {
            const double weight=layer.weights[((static_cast<std::size_t>(o)*inputs+i)*w.rows+v)*w.columns+u];
            for(int y=0;y<out.height;++y) {
                const int row=y*w.down+v-w.above;
                if(row<0 || row>=in.height)continue;
                for(int x=0;x<out.width;++x) {
                    const int column=x*w.across+u-w.before;
                    if(column>=0 && column<in.width)sums[static_cast<std::size_t>(y)*out.width+x]+=weight*in.at(depthwise?o:i,row,column);
                }
            }
        }
    });
    return out;
}
// A transposed 2x2 layer with stride 2. Weights are [inputs][outputs][2][2].
Map doubled(const Map& in,const Dense& layer) {
    const int outputs=static_cast<int>(layer.bias.size());Map out(outputs,2*in.height,2*in.width);
    parallel(outputs,[&](int o) {
        for(int y=0;y<out.height;++y)for(int x=0;x<out.width;++x) {
            double sum=layer.bias[o];
            for(int i=0;i<in.channels;++i)sum+=in.at(i,y/2,x/2)*layer.weights[(static_cast<std::size_t>(i)*outputs+o)*4+y%2*2+x%2];
            out.at(o,y,x)=sum;
        }
    });
    return out;
}
double relu(double v) { return std::max(v,0.); }
double silu(double v) { return v/(1+std::exp(-v)); }
double gelu(double v) { return v*.5*std::erfc(-v/std::numbers::sqrt2); }
double sigmoid(double v) { return 1/(1+std::exp(-v)); }
Map apply(double (*function)(double),Map map) { for(auto& v:map.values)v=function(v);return map; }
Map sum(Map a,const Map& b) { std::transform(a.values.begin(),a.values.end(),b.values.begin(),a.values.begin(),std::plus<>());return a; }
Map repeated(const Map& in,int times) {
    Map out(in.channels,in.height*times,in.width*times);
    for(int c=0;c<out.channels;++c)for(int y=0;y<out.height;++y)for(int x=0;x<out.width;++x)out.at(c,y,x)=in.at(c,y/times,x/times);
    return out;
}
Map joined(const std::vector<Map>& parts) {
    Map out;out.height=parts[0].height;out.width=parts[0].width;
    for(const auto& part:parts) { out.channels+=part.channels;out.values.insert(out.values.end(),part.values.begin(),part.values.end()); }
    return out;
}
// Each channel times a factor, which two dense layers make from the means of all channels.
Map scaled(Map map,const Dense& inner,const Dense& outer,double slope,double offset,double least) {
    Map means(map.channels,1,1);
    for(int c=0;c<map.channels;++c)for(std::size_t i=0;i<map.area();++i)means.values[c]+=map.values[c*map.area()+i]/static_cast<double>(map.area());
    const auto made=convolution(apply(relu,convolution(means,inner,single)),outer,single);
    for(int c=0;c<map.channels;++c) {
        const double factor=least+std::clamp(slope*made.values[c]+offset,0.,1.);
        for(std::size_t i=0;i<map.area();++i)map.values[c*map.area()+i]*=factor;
    }
    return map;
}

Map stem(const gpu::stem::Model& m,const Map& image) {
    const auto first=apply(relu,convolution(image,m.first,square(3,2)));auto highest=first;
    for(int c=0;c<first.channels;++c)for(int y=0;y<first.height;++y)for(int x=0;x<first.width;++x)for(int p=1;p<4;++p)
        if(y+p/2<first.height && x+p%2<first.width)highest.at(c,y,x)=std::max(highest.at(c,y,x),first.at(c,y+p/2,x+p%2));
    const auto wide=apply(relu,convolution(apply(relu,convolution(first,m.narrow,corner)),m.wide,corner));
    return apply(relu,convolution(apply(relu,convolution(joined({highest,wide}),m.joined,square(3,2))),m.last,single));
}
// Only for each `every`-th pixel, which makes real map sizes affordable: the
// 1x1 layers have nearly all of the work.
Map backbone_unit(const gpu::unit::Model& m,const Map& in,int every) {
    const auto& unit=m.unit;auto map=convolution(in,m.depthwise,{3,3,1,1,unit.down,unit.across},true);
    if(unit.scaled)map=scaled(std::move(map),m.reduce,m.restore,m.slope,m.offset,0);
    Map some(map.channels,1,static_cast<int>((map.area()+every-1)/every));
    for(int c=0;c<some.channels;++c)for(int x=0;x<some.width;++x)some.at(c,0,x)=map.values[c*map.area()+static_cast<std::size_t>(x)*every];
    if(!unit.outputs)return some;
    auto out=convolution(apply(gelu,convolution(some,m.expand,single)),m.project,single);
    return unit.inputs==unit.outputs?sum(std::move(out),some):out;
}
Map probability(const Map& map,const Dense& join,const Dense& enlarge,const Dense& last) {
    return apply(sigmoid,doubled(apply(relu,doubled(apply(relu,convolution(map,join,square(3))),enlarge)),last));
}
Map pyramid_head(const gpu::pyramid::Model& m,const std::vector<Map>& in) {
    std::vector<Map> sums(4),parts(4),made(4);
    for(int l=3;l>=0;--l) { sums[l]=convolution(in[l],m.lateral[l],single);if(l<3)sums[l]=sum(std::move(sums[l]),repeated(sums[l+1],2)); }
    for(int l=0;l<4;++l) {
        parts[l]=convolution(convolution(sums[l],m.reduce9[l],square(9),true),m.reduce[l],single);
        if(l)parts[l]=sum(std::move(parts[l]),convolution(parts[l-1],m.down[l-1],square(3,2)));
    }
    for(int l=0;l<4;++l) {
        const auto kept=convolution(convolution(parts[l],m.refine9[l],square(9),true),m.refine[l],single);
        auto slim=convolution(convolution(kept,m.slim_down[l],single),m.seven[l],square(7));
        slim=convolution(convolution(slim,m.five[l],square(5)),m.three[l],square(3));
        made[3-l]=repeated(sum(apply(relu,convolution(slim,m.widen[l],single)),kept),1<<l);
    }
    return probability(joined(made),m.join,m.enlarge,m.last);
}
Map tiny_head(const gpu::tiny::Model& m,const std::vector<Map>& in) {
    const auto factors=[](Map map,const gpu::tiny::Factors& f) { return scaled(std::move(map),f.inner,f.outer,f.slope,f.offset,1); };
    std::vector<Map> sums(4),made(4);
    for(int l=3;l>=0;--l) {
        sums[l]=factors(convolution(in[l],m.lateral[l],single),m.wide_factors[l]);
        if(l<3)sums[l]=sum(std::move(sums[l]),repeated(sums[l+1],2));
        made[3-l]=repeated(factors(convolution(convolution(sums[l],m.spread[l],square(5),true),m.reduce[l],single),m.narrow_factors[l]),1<<l);
    }
    return probability(joined(made),m.join,m.enlarge,m.last);
}
// Tokens are the pixels of a map with one row.
Map normalized(Map tokens,const gpu::encoder::Norm& norm,double epsilon) {
    for(int t=0;t<tokens.width;++t) {
        double mean=0,variance=0;
        for(int c=0;c<tokens.channels;++c)mean+=tokens.at(c,0,t)/tokens.channels;
        for(int c=0;c<tokens.channels;++c)variance+=std::pow(tokens.at(c,0,t)-mean,2)/tokens.channels;
        for(int c=0;c<tokens.channels;++c)tokens.at(c,0,t)=(tokens.at(c,0,t)-mean)/std::sqrt(variance+epsilon)*norm.factor[c]+norm.offset[c];
    }
    return tokens;
}
// The channels are those of all queries, then of all keys, then of all values.
Map attention(const Map& offer,double scale) {
    const int channels=offer.channels/3,each=channels/gpu::encoder::heads,tokens=offer.width;Map out(channels,1,tokens);
    parallel(gpu::encoder::heads,[&](int head) {
        std::vector<double> share(tokens);
        for(int query=0;query<tokens;++query) {
            for(int key=0;key<tokens;++key) {
                share[key]=0;
                for(int c=head*each;c<(head+1)*each;++c)share[key]+=offer.at(c,0,query)*offer.at(channels+c,0,key)*scale;
            }
            const double most=*std::max_element(share.begin(),share.end());double total=0;
            for(auto& v:share)total+=v=std::exp(v-most);
            for(int c=head*each;c<(head+1)*each;++c)for(int key=0;key<tokens;++key)out.at(c,0,query)+=share[key]/total*offer.at(2*channels+c,0,key);
        }
    });
    return out;
}
Map text_encoder(const gpu::encoder::Model& m,const Map& in) {
    namespace e=gpu::encoder;Map pooled(in.channels,1,in.width/2);
    for(int c=0;c<in.channels;++c)for(int y=0;y<in.height;++y)for(int x=0;x<in.width;++x)pooled.at(c,0,x/2)+=in.at(c,y,x)/(2*in.height);
    const auto side=apply(silu,convolution(pooled,m.side,single)),line=apply(silu,convolution(pooled,m.line,single));
    auto tokens=sum(apply(silu,convolution(line,m.filter,{1,e::taps,0,e::taps/2},true)),line);
    for(const auto& block:m.blocks) {
        tokens=sum(convolution(attention(convolution(normalized(tokens,block.first,e::epsilon),block.offer,single),block.scale),block.join,single),tokens);
        tokens=sum(convolution(apply(silu,convolution(normalized(tokens,block.second,e::epsilon),block.widen,single)),block.narrow,single),tokens);
    }
    return sum(normalized(std::move(tokens),m.last,e::last_epsilon),side);
}

std::uint16_t to_half(float value) { return std::bit_cast<std::uint16_t>(__float2half(value)); }
double to_double(std::uint16_t bits) { return __half2float(std::bit_cast<__half>(bits)); }
double to_double(float value) { return value; }
// Random weights that keep the values of every map around one.
class Weights {
public:
    explicit Weights(unsigned seed):random_(seed) {}
    Dense layer(int inputs,int outputs,int taps,double gain,bool biased=true) {
        return {draw(static_cast<std::size_t>(inputs)*outputs*taps,0,gain/std::sqrt(double(inputs)*taps)),biased?draw(outputs,0,.2):std::vector<float>{}};
    }
    std::vector<float> draw(std::size_t count,double mean,double deviation) {
        std::normal_distribution<double> normal(mean,deviation);std::vector<float> values(count);
        for(auto& v:values)v=static_cast<float>(__half2float(__float2half(static_cast<float>(normal(random_)))));
        return values;
    }
private:
    std::mt19937 random_;
};
// FP16 maps, [images][rows][columns][channels]. Channels have different means.
struct Input {
    int images{},channels{},height{},width{};
    std::vector<std::uint16_t> values;
    Input(int n,int c,int h,int w):images(n),channels(c),height(h),width(w),values(static_cast<std::size_t>(n)*c*h*w) {
        std::mt19937 random(static_cast<unsigned>(c*1000+h*10+w));std::normal_distribution<float> normal(0,.6F);
        // Drawing and rounding each value would take most of the test's time.
        constexpr std::size_t choices=256;std::vector<std::uint16_t> table(channels*choices);
        for(int k=0;k<channels;++k) { const float mean=normal(random);for(std::size_t i=0;i<choices;++i)table[k*choices+i]=to_half(normal(random)+mean); }
        for(std::size_t i=0;i<values.size();i+=channels)for(int k=0;k<channels;++k)values[i+k]=table[k*choices+random()%choices];
    }
    [[nodiscard]] Map image(int n) const {
        Map map(channels,height,width);const auto* at=values.data()+n*map.values.size();
        for(int y=0;y<height;++y)for(int x=0;x<width;++x)for(int c=0;c<channels;++c)map.at(c,y,x)=to_double(*at++);
        return map;
    }
};
template<class T> struct Source {
    DeviceBuffer<T> buffer;
    Source(Stream& stream,const std::vector<T>& values) {
        check(cudaMemcpyAsync(buffer.reserve(values.size()),values.data(),values.size()*sizeof(T),cudaMemcpyHostToDevice,stream.get()),"operation_input");
        stream.wait();
    }
    const T* get() const { return buffer.get(); }
};
// Memory that an operation writes. It starts as an invalid value everywhere,
// and nothing behind its end may change.
template<class T> class Target {
public:
    Target(Stream& stream,std::size_t count):count_(count) { check(cudaMemsetAsync(buffer_.reserve(count+guard),mark,(count+guard)*sizeof(T),stream.get()),"operation_target"); }
    T* get() const { return buffer_.get(); }
    [[nodiscard]] std::vector<T> read(Stream& stream) const {
        std::vector<T> values(count_+guard);
        check(cudaMemcpyAsync(values.data(),buffer_.get(),values.size()*sizeof(T),cudaMemcpyDeviceToHost,stream.get()),"operation_output");stream.wait();
        const auto* const end=reinterpret_cast<const unsigned char*>(values.data()+count_);
        require(std::all_of(end,end+guard*sizeof(T),[](unsigned char v) { return v==mark; }),"An operation wrote behind its tensor.");
        values.resize(count_);return values;
    }
private:
    static constexpr std::size_t guard=2048;static constexpr unsigned char mark=0x7e;
    DeviceBuffer<T> buffer_;std::size_t count_;
};
// Errors relative to the root mean square of the expected values.
class Errors {
public:
    void add(std::size_t channel,double value,double expected) {
        const double error=std::abs(value-expected);
        if(!(error<=worst_))worst_=error;
        if(channels_.size()<=channel)channels_.resize(channel+1);
        channels_[channel]+=error*error;squares_+=expected*expected;count_+=1;
    }
    // A fault in a single channel hardly changes the mean of all.
    void require_small(const std::string& name,double usual,double worst) const {
        const double scale=std::sqrt(squares_/count_),largest=worst_/scale;double sum=0,most=0;
        for(const double errors:channels_) { sum+=errors;if(!(errors<=most))most=errors; }
        const double mean=std::sqrt(sum/count_)/scale,channel=std::sqrt(most/count_*channels_.size())/scale;
        require(mean<=usual && channel<=2*usual && largest<=worst,"An operation differs from its layers. "+name+": relative error "+std::to_string(mean)+", in one channel "+std::to_string(channel)+", at most "+std::to_string(largest));
    }
private:
    double worst_{},squares_{},count_{};std::vector<double> channels_;
};
// `values` are [rows][columns][channels] of one image; the reference may have
// only every n-th pixel.
template<class T> void compare(Errors& errors,const T* values,const Map& expected,int every=1) {
    for(std::size_t p=0;p<expected.area();++p)for(int c=0;c<expected.channels;++c)
        errors.add(static_cast<std::size_t>(c),to_double(values[p*every*expected.channels+c]),expected.values[c*expected.area()+p]);
}
void run(int result,const char* operation) { check(static_cast<cudaError_t>(result),operation); }
std::string text(const char* name,std::initializer_list<int> sizes) { std::string all(name);for(const int size:sizes)all+=' '+std::to_string(size);return all; }

void stems(Stream& stream) {
    struct Case { int channels,images,height,width; };
    for(const auto& [C,images,height,width]:{Case{16,3,4,4},Case{16,2,96,160},Case{48,2,48,1024},Case{48,1,48,260},Case{64,2,48,512},Case{64,1,160,288},Case{64,1,36,20}}) {
        Weights weights(C);const gpu::stem::Model model{C,weights.layer(3,C,9,1.4),weights.layer(C,C/2,4,1.4),weights.layer(C/2,C,4,1.4),weights.layer(2*C,C,9,1.4),weights.layer(C,2*C,1,1.4)};
        const Input pixels(images,3,height,width);std::vector<Map> image;std::vector<float> planes;
        for(int n=0;n<images;++n) { image.push_back(pixels.image(n));for(const double v:image[n].values)planes.push_back(static_cast<float>(v)); }
        const Source<float> in(stream,planes);const Source<std::uint16_t> packed(stream,gpu::stem::pack(model,to_half));
        const std::size_t each=static_cast<std::size_t>(height/4)*(width/4)*2*C;Target<std::uint16_t> out(stream,each*images);
        run(gpu::Stem(in.get(),packed.get(),out.get(),C,images,height,width,stream.get()),"stem");
        const auto values=out.read(stream);Errors errors;
        for(int n=0;n<images;++n)compare(errors,values.data()+n*each,stem(model,image[n]));
        errors.require_small(text("Stem",{C,images,height,width}),.003,.03);
        const auto refused=[&](const float* a,const void* b,void* c,int width_,int n,int h,int w) { return gpu::Stem(a,b,c,width_,n,h,w,stream.get())==cudaErrorInvalidValue; };
        require(refused(nullptr,packed.get(),out.get(),C,1,4,4) && refused(in.get(),nullptr,out.get(),C,1,4,4) && refused(in.get(),packed.get(),nullptr,C,1,4,4) &&
                refused(in.get(),packed.get(),out.get(),32,1,4,4) && refused(in.get(),packed.get(),out.get(),C,0,4,4) &&
                refused(in.get(),packed.get(),out.get(),C,1,6,4) && refused(in.get(),packed.get(),out.get(),C,1,4,2),"A stem accepted unsupported tensors.");
    }
}
void backbone_units(Stream& stream) {
    // Each kind of unit in the four networks, on the largest map it gets.
    struct Case { gpu::unit::Unit unit;int images,height,width; };
    const std::vector<Case> cases{
        // Medium detector
        {{128,128,1,1,true},1,240,240},{{128,128},1,136,240},{{128,256,2,2},1,240,240},{{256,256,1,1,true},1,120,120},{{256,256},1,68,120},{{256,512,2,2},1,120,120},
        {{512,512,1,1,true},1,60,60},{{512,512},1,60,60},{{512,896,2,2},1,60,60},{{896,896,1,1,true},1,30,30},{{896,896},1,17,30},
        // Tiny detector
        {{32,32,1,1,true},3,240,240},{{32,32},2,136,240},{{32,48,2,2},3,240,240},{{48,48,1,1,true},6,120,120},{{48,48},1,120,120},{{48,64,2,2},6,120,120},
        {{64,64,1,1,true},6,60,60},{{64,64},1,60,60},{{64,160,2,2},6,60,60},{{160,160,1,1,true},6,30,30},{{160,160},1,30,30},
        // Medium recognizer
        {{128,256},8,12,256},{{256,512,2,1},8,12,256},{{512,768,2,1},8,6,256},{{768,768,1,1,true},8,3,256},{{768,768},1,3,256},
        // Small recognizer
        {{96,96,1,1,true},16,12,256},{{96,96},16,12,256},{{96,192,2,1},16,12,256},{{192,192,1,1,true},16,6,256},{{192,192},2,6,256},
        {{192,384,2,1},16,6,256},{{384,384,1,1,true},16,3,256},{{384,384},1,3,256},
        // The depthwise layer alone
        {{48,0,1,1,true},2,37,61},{{512,0,2,1},1,24,64},{{16,0,1,2},2,9,7},
    };
    for(const auto& given:cases)for(const bool small:{true,false}) {
        // Odd sizes below a kernel's tile, then the real ones.
        const auto& unit=given.unit;const int images=small?2:given.images,height=small?13:given.height,width=small?21:given.width;
        Weights weights(static_cast<unsigned>(unit.inputs*7+unit.outputs));gpu::unit::Model model;model.unit=unit;model.slope=.2F;model.offset=.5F;
        model.depthwise=weights.layer(1,unit.inputs,9,1);
        if(unit.outputs) { model.expand=weights.layer(unit.inputs,unit.hidden(),1,1);model.project=weights.layer(unit.hidden(),unit.outputs,1,1); }
        if(unit.scaled) { model.reduce=weights.layer(unit.inputs,unit.inputs/4,1,3);model.restore=weights.layer(unit.inputs/4,unit.inputs,1,3); }
        const Input input(images,unit.inputs,height,width);const Source<std::uint16_t> in(stream,input.values),packed(stream,gpu::unit::pack(model,to_half));
        const int channels=unit.outputs?unit.outputs:unit.inputs;
        const std::size_t each=static_cast<std::size_t>(gpu::unit::reduced(height,unit.down))*gpu::unit::reduced(width,unit.across)*channels;
        Target<std::byte> work(stream,gpu::unit::workspace(unit,images,height,width));Target<std::uint16_t> out(stream,each*images);
        run(gpu::BackboneUnit(in.get(),packed.get(),work.get(),out.get(),unit,images,height,width,stream.get()),"backbone_unit");
        const auto values=out.read(stream);(void)work.read(stream);Errors errors;const int every=!small?61:unit.inputs<256?1:3;
        for(int n=0;n<images;n+=std::max(1,images-1))compare(errors,values.data()+n*each,backbone_unit(model,input.image(n),every),every);
        errors.require_small(text("Backbone unit",{unit.inputs,unit.outputs,unit.down,unit.across,unit.scaled,images,height,width}),.004,.05);
        if(!small && unit.inputs==160 && images>1) {
            Target<std::uint16_t> one(stream,each);
            for(int n=0;n<images;++n) {
                run(gpu::BackboneUnit(in.get()+n*each,packed.get(),work.get(),one.get(),unit,1,height,width,stream.get()),"backbone_single");
                require(std::equal(values.begin()+n*each,values.begin()+(n+1)*each,one.read(stream).begin()),"Backbone output depends on the batch slot.");
            }
        }
        if(!small)continue;
        const auto refused=[&](const void* a,const void* b,void* c,void* d,const gpu::unit::Unit& u,int n,int h) { return gpu::BackboneUnit(a,b,c,d,u,n,h,width,stream.get())==cudaErrorInvalidValue; };
        auto wrong=unit;wrong.inputs+=8;auto steep=unit;steep.down=3;
        require(refused(nullptr,packed.get(),work.get(),out.get(),unit,1,height) && refused(in.get(),nullptr,work.get(),out.get(),unit,1,height) &&
                refused(in.get(),packed.get(),nullptr,out.get(),unit,1,height) && refused(in.get(),packed.get(),work.get(),nullptr,unit,1,height) &&
                refused(in.get(),packed.get(),work.get(),out.get(),wrong,1,height) && refused(in.get(),packed.get(),work.get(),out.get(),steep,1,height) &&
                refused(in.get(),packed.get(),work.get(),out.get(),unit,0,height) && refused(in.get(),packed.get(),work.get(),out.get(),unit,1,0),"A backbone unit accepted unsupported tensors.");
    }
}
// The four maps of a detector's backbone, from a quarter of the image size on.
struct Levels {
    std::vector<Input> maps;std::vector<std::unique_ptr<Source<std::uint16_t>>> sources;std::array<const void*,4> pointers{};
    Levels(Stream& stream,const int* features,int images,int height,int width) {
        for(int l=0;l<4;++l) {
            maps.emplace_back(images,features[l],height>>l,width>>l);
            sources.push_back(std::make_unique<Source<std::uint16_t>>(stream,maps[l].values));pointers[l]=sources[l]->get();
        }
    }
    [[nodiscard]] std::vector<Map> image(int n) const { std::vector<Map> all;for(const auto& map:maps)all.push_back(map.image(n));return all; }
};
void pyramid_heads(Stream& stream) {
    namespace p=gpu::pyramid;Weights weights(5);p::Model model;
    for(int l=0;l<4;++l) {
        model.lateral[l]=weights.layer(p::features[l],256,1,1,false);model.reduce9[l]=weights.layer(1,256,81,1);model.reduce[l]=weights.layer(256,64,1,1);
        if(l<3)model.down[l]=weights.layer(64,64,9,1,false);
        model.refine9[l]=weights.layer(1,64,81,1);model.refine[l]=weights.layer(64,64,1,1);model.slim_down[l]=weights.layer(64,32,1,1);
        model.seven[l]=weights.layer(32,32,49,1);model.five[l]=weights.layer(32,32,25,1);model.three[l]=weights.layer(32,32,9,1);model.widen[l]=weights.layer(32,64,1,1);
    }
    // One output of a transposed layer sees one tap of each input.
    model.join=weights.layer(256,64,9,1);model.enlarge=weights.layer(64,64,4,2);model.last=weights.layer(64,1,4,2);
    const Source<std::uint16_t> packed(stream,p::pack(model,to_half));
    for(const auto& [height,width]:{std::pair{8,8},std::pair{40,56},std::pair{56,120}}) {
        const Levels levels(stream,p::features,1,height,width);
        Target<std::byte> work(stream,p::workspace(height,width));Target<float> out(stream,static_cast<std::size_t>(height)*width*16);
        run(gpu::PyramidHead(levels.pointers.data(),packed.get(),work.get(),out.get(),height,width,stream.get()),"pyramid_head");
        const auto values=out.read(stream);(void)work.read(stream);Errors errors;
        compare(errors,values.data(),pyramid_head(model,levels.image(0)));
        errors.require_small(text("Pyramid head",{height,width}),.002,.015);
        auto missing=levels.pointers;missing[2]=nullptr;
        const auto refused=[&](const void* const* a,const void* b,void* c,float* d,int h,int w) { return gpu::PyramidHead(a,b,c,d,h,w,stream.get())==cudaErrorInvalidValue; };
        require(refused(nullptr,packed.get(),work.get(),out.get(),8,8) && refused(missing.data(),packed.get(),work.get(),out.get(),8,8) &&
                refused(levels.pointers.data(),nullptr,work.get(),out.get(),8,8) && refused(levels.pointers.data(),packed.get(),nullptr,out.get(),8,8) &&
                refused(levels.pointers.data(),packed.get(),work.get(),nullptr,8,8) && refused(levels.pointers.data(),packed.get(),work.get(),out.get(),4,8) &&
                refused(levels.pointers.data(),packed.get(),work.get(),out.get(),8,0),"The Medium detector's head accepted unsupported tensors.");
    }
}
void tiny_heads(Stream& stream) {
    namespace p=gpu::tiny;Weights weights(5);p::Model model;
    for(int l=0;l<4;++l) {
        model.lateral[l]=weights.layer(p::features[l],64,1,1,false);model.spread[l]=weights.layer(1,64,25,1);model.reduce[l]=weights.layer(64,16,1,1,false);
        model.wide_factors[l]={weights.layer(64,16,1,4),weights.layer(16,64,1,3),.2F,.5F};model.narrow_factors[l]={weights.layer(16,4,1,4),weights.layer(4,16,1,3),.2F,.5F};
    }
    model.join=weights.layer(64,16,9,1);model.enlarge=weights.layer(16,16,4,2);model.last=weights.layer(16,1,4,2);
    const Source<std::uint16_t> packed(stream,p::pack(model,to_half));
    struct Case { int images,height,width; };
    for(const auto& [images,height,width]:{Case{1,8,8},Case{3,16,24},Case{8,40,56},Case{2,72,136},Case{5,240,240}}) {
        const Levels levels(stream,p::features,images,height,width);const std::size_t each=static_cast<std::size_t>(height)*width*16;
        Target<std::byte> work(stream,p::largest_workspace(images,height,width));Target<float> out(stream,each*images),one(stream,each);
        run(gpu::TinyHead(levels.pointers.data(),packed.get(),work.get(),out.get(),images,height,width,stream.get()),"tiny_head");
        const auto values=out.read(stream);(void)work.read(stream);
        if(height<240) {
            Errors errors;for(int n=0;n<images;++n)compare(errors,values.data()+n*each,tiny_head(model,levels.image(n)));
            errors.require_small(text("Tiny head",{images,height,width}),.0016,.016);
        }else for(int n=0;n<images;++n) {
            // Large tiles take turns. Each must come out as if it were alone.
            require(p::group(images,height,width)<images,"The Tiny detector's tiles no longer take turns.");auto alone=levels.pointers;
            for(int l=0;l<4;++l)alone[l]=levels.sources[l]->get()+static_cast<std::size_t>(n)*p::features[l]*(height>>l)*(width>>l);
            run(gpu::TinyHead(alone.data(),packed.get(),work.get(),one.get(),1,height,width,stream.get()),"tiny_head_alone");
            require(std::equal(values.begin()+n*each,values.begin()+(n+1)*each,one.read(stream).begin()),"A tile of the Tiny detector depends on its batch.");
        }
        auto missing=levels.pointers;missing[3]=nullptr;
        const auto refused=[&](const void* const* a,const void* b,void* c,float* d,int n,int h,int w) { return gpu::TinyHead(a,b,c,d,n,h,w,stream.get())==cudaErrorInvalidValue; };
        require(refused(nullptr,packed.get(),work.get(),out.get(),1,8,8) && refused(missing.data(),packed.get(),work.get(),out.get(),1,8,8) &&
                refused(levels.pointers.data(),nullptr,work.get(),out.get(),1,8,8) && refused(levels.pointers.data(),packed.get(),nullptr,out.get(),1,8,8) &&
                refused(levels.pointers.data(),packed.get(),work.get(),nullptr,1,8,8) && refused(levels.pointers.data(),packed.get(),work.get(),out.get(),0,8,8) &&
                refused(levels.pointers.data(),packed.get(),work.get(),out.get(),1,12,8) && refused(levels.pointers.data(),packed.get(),work.get(),out.get(),1,8,4),"The Tiny detector's head accepted unsupported tensors.");
    }
}
void text_encoders(Stream& stream) {
    namespace e=gpu::encoder;
    for(const auto& shape:{e::small_shape,e::medium_shape}) {
        const int C=shape.width;Weights weights(static_cast<unsigned>(C));e::Model model;model.shape=shape;
        const auto norm=[&] { return e::Norm{weights.draw(C,1,.3),weights.draw(C,0,.2)}; };
        model.side=weights.layer(shape.inputs,C,1,2);model.line=weights.layer(shape.inputs,C,1,2);model.filter=weights.layer(1,C,e::taps,1.5);
        for(auto& block:model.blocks) {
            block.first=norm();block.second=norm();block.scale=static_cast<float>(1/std::sqrt(double(C)/e::heads));
            block.offer=weights.layer(C,3*C,1,1.6);block.join=weights.layer(C,C,1,1);block.widen=weights.layer(C,shape.hidden,1,1.5);block.narrow=weights.layer(shape.hidden,C,1,1);
        }
        model.last=norm();const Source<std::uint16_t> packed(stream,e::pack(model,to_half));
        for(const auto& [images,tokens]:{std::pair{2,128},std::pair{1,32},std::pair{3,64},std::pair{1,96},std::pair{C==120?16:8,128}}) {
            const Input input(images,shape.inputs,e::map_rows,2*tokens);const Source<std::uint16_t> in(stream,input.values);
            const std::size_t each=static_cast<std::size_t>(tokens)*C;const e::Sizes sizes{shape};
            Target<std::byte> work(stream,e::workspace(sizes,images,tokens));Target<std::uint16_t> out(stream,each*images);
            run(gpu::TextEncoder(in.get(),packed.get(),work.get(),out.get(),shape.inputs,images,tokens,stream.get()),"text_encoder");
            const auto values=out.read(stream);(void)work.read(stream);Errors errors;
            for(int n=0;n<images;++n)if(images<4 || n%7==0)compare(errors,values.data()+n*each,text_encoder(model,input.image(n)));
            errors.require_small(text("Text encoder",{C,images,tokens}),.0035,.04);
            const auto refused=[&](const void* a,const void* b,void* c,void* d,int inputs,int n,int t) { return gpu::TextEncoder(a,b,c,d,inputs,n,t,stream.get())==cudaErrorInvalidValue; };
            require(refused(nullptr,packed.get(),work.get(),out.get(),shape.inputs,1,32) && refused(in.get(),nullptr,work.get(),out.get(),shape.inputs,1,32) &&
                    refused(in.get(),packed.get(),nullptr,out.get(),shape.inputs,1,32) && refused(in.get(),packed.get(),work.get(),nullptr,shape.inputs,1,32) &&
                    refused(in.get(),packed.get(),work.get(),out.get(),512,1,32) && refused(in.get(),packed.get(),work.get(),out.get(),shape.inputs,0,32) &&
                    refused(in.get(),packed.get(),work.get(),out.get(),shape.inputs,1,16) && refused(in.get(),packed.get(),work.get(),out.get(),shape.inputs,1,160),"The text encoder accepted unsupported tensors.");
        }
    }
}
}

void model_operations(Stream& stream) {
    cudaDeviceProp device{};int id{};check(cudaGetDevice(&id),"operation_device");check(cudaGetDeviceProperties(&device,id),"operation_device_properties");
    if(device.major<8)return; // Such GPUs keep the FP32 plan with TensorRT's own layers.
    stems(stream);backbone_units(stream);pyramid_heads(stream);tiny_heads(stream);text_encoders(stream);
}
