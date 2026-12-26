#include "model_plugins.hpp"
#include "encoder_weights.hpp"
#include "native_precision.hpp"
#include "pyramid_weights.hpp"
#include "stem_weights.hpp"
#include "tiny_weights.hpp"
#include "unit_weights.hpp"
#include <okuread/prototype/model_ops.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <utility>

namespace okuread::prototype::model_plugins {
namespace {
using namespace nvinfer1;
constexpr char version[]="1",space_name[]="okuread",head_name[]="OkuReadClassHead",pyramid_name[]="OkuReadPyramidHead",tiny_name[]="OkuReadTinyHead",stem_name[]="OkuReadStem",unit_name[]="OkuReadBackboneUnit",encoder_name[]="OkuReadTextEncoder",settings_name[]="settings";

// The operations keep no state. One that is `configured` has a few numbers that
// are fixed when the network is made.
using Settings=std::array<std::int32_t,4>;
template<class Self>
class Plugin : public IPluginV3,public IPluginV3OneCore,public IPluginV3OneBuild,public IPluginV3OneRuntime {
public:
    IPluginCapability* getCapabilityInterface(PluginCapabilityType type) noexcept override {
        switch(type) {
        case PluginCapabilityType::kCORE:return static_cast<IPluginV3OneCore*>(this);
        case PluginCapabilityType::kBUILD:return static_cast<IPluginV3OneBuild*>(this);
        case PluginCapabilityType::kRUNTIME:return static_cast<IPluginV3OneRuntime*>(this);
        default:return nullptr;
        }
    }
    Settings settings{};
    IPluginV3* clone() noexcept override {
        try { auto copy=std::make_unique<Self>();copy->settings=settings;return copy.release(); }
        catch(...) { return nullptr; }
    }
    const char* getPluginName() const noexcept override { return Self::name; }
    const char* getPluginVersion() const noexcept override { return version; }
    const char* getPluginNamespace() const noexcept override { return space_name; }
    int32_t getNbOutputs() const noexcept override { return 1; }
    int32_t configurePlugin(const DynamicPluginTensorDesc*,int32_t,const DynamicPluginTensorDesc*,int32_t) noexcept override { return 0; }
    int32_t onShapeChange(const PluginTensorDesc*,int32_t,const PluginTensorDesc*,int32_t) noexcept override { return 0; }
    IPluginV3* attachToContext(IPluginResourceContext*) noexcept override { return clone(); }
    const PluginFieldCollection* getFieldsToSerialize() noexcept override {
        field_=PluginField(settings_name,settings.data(),PluginFieldType::kINT32,static_cast<int32_t>(settings.size()));
        return &fields_;
    }
private:
    PluginField field_{};
    PluginFieldCollection fields_{Self::configured?1:0,&field_};
};

// Inputs: the image and the packed weights.
struct Stem final : Plugin<Stem> {
    static constexpr const char* name=stem_name;
    static constexpr bool configured=true;
    static Settings settings_of(int width) noexcept { return {width,0,0,0}; }
    int32_t getOutputDataTypes(DataType* out,int32_t,const DataType*,int32_t) const noexcept override { out[0]=DataType::kHALF;return 0; }
    int32_t getOutputShapes(const DimsExprs* in,int32_t inputs,const DimsExprs*,int32_t,DimsExprs* out,int32_t,IExprBuilder& builder) noexcept override {
        if(inputs!=2 || in[0].nbDims!=4)return -1;
        out[0].nbDims=4;out[0].d[0]=in[0].d[0];out[0].d[1]=builder.constant(2*settings[0]);
        for(int i=2;i<4;++i)out[0].d[i]=builder.operation(DimensionOperation::kCEIL_DIV,*in[0].d[i],*builder.constant(4));
        return 0;
    }
    bool supportsFormatCombination(int32_t position,const DynamicPluginTensorDesc* all,int32_t,int32_t) noexcept override {
        return all[position].desc.type==(position==0?DataType::kFLOAT:DataType::kHALF) && all[position].desc.format==(position==2?TensorFormat::kHWC8:TensorFormat::kLINEAR);
    }
    size_t getWorkspaceSize(const DynamicPluginTensorDesc*,int32_t,const DynamicPluginTensorDesc*,int32_t) const noexcept override { return 0; }
    int32_t enqueue(const PluginTensorDesc* in,const PluginTensorDesc*,const void* const* inputs,void* const* outputs,void*,cudaStream_t stream) noexcept override {
        const auto& d=in[0].dims;
        return gpu::Stem(static_cast<const float*>(inputs[0]),inputs[1],outputs[0],settings[0],static_cast<int>(d.d[0]),static_cast<int>(d.d[2]),static_cast<int>(d.d[3]),stream);
    }
};

// Inputs: a feature map and the packed weights.
struct BackboneUnit final : Plugin<BackboneUnit> {
    static constexpr const char* name=unit_name;
    static constexpr bool configured=true;
    static Settings settings_of(const gpu::unit::Unit& unit) noexcept { return {unit.outputs,unit.down,unit.across,unit.scaled?1:0}; }
    gpu::unit::Unit unit(const Dims& in) const noexcept { return {static_cast<int>(in.d[1]),settings[0],settings[1],settings[2],settings[3]!=0}; }
    int32_t getOutputDataTypes(DataType* out,int32_t,const DataType*,int32_t) const noexcept override { out[0]=DataType::kHALF;return 0; }
    int32_t getOutputShapes(const DimsExprs* in,int32_t inputs,const DimsExprs*,int32_t,DimsExprs* out,int32_t,IExprBuilder& builder) noexcept override {
        if(inputs!=2 || in[0].nbDims!=4)return -1;
        out[0].nbDims=4;out[0].d[0]=in[0].d[0];out[0].d[1]=settings[0]?builder.constant(settings[0]):in[0].d[1];
        for(int i=2;i<4;++i)out[0].d[i]=builder.operation(DimensionOperation::kCEIL_DIV,*in[0].d[i],*builder.constant(settings[static_cast<size_t>(i)-1]));
        return 0;
    }
    bool supportsFormatCombination(int32_t position,const DynamicPluginTensorDesc* all,int32_t,int32_t) noexcept override {
        return all[position].desc.type==DataType::kHALF && all[position].desc.format==(position==1?TensorFormat::kLINEAR:TensorFormat::kHWC8);
    }
    size_t getWorkspaceSize(const DynamicPluginTensorDesc* in,int32_t,const DynamicPluginTensorDesc*,int32_t) const noexcept override {
        const auto& d=in[0].max;return gpu::unit::workspace(unit(d),static_cast<int>(d.d[0]),static_cast<int>(d.d[2]),static_cast<int>(d.d[3]));
    }
    int32_t enqueue(const PluginTensorDesc* in,const PluginTensorDesc*,const void* const* inputs,void* const* outputs,void* workspace,cudaStream_t stream) noexcept override {
        const auto& d=in[0].dims;
        return gpu::BackboneUnit(inputs[0],inputs[1],workspace,outputs[0],unit(d),static_cast<int>(d.d[0]),static_cast<int>(d.d[2]),static_cast<int>(d.d[3]),stream);
    }
};

// What the two detector heads have in common: feature maps with channels last,
// each half as large as the one before, and a map of probabilities.
int32_t enlarged_shape(const DimsExprs& in,DimsExprs& out,IExprBuilder& builder) noexcept {
    if(in.nbDims!=4)return -1;
    out.nbDims=4;out.d[0]=in.d[0];out.d[1]=builder.constant(1);
    for(int i=2;i<4;++i)out.d[i]=builder.operation(DimensionOperation::kPROD,*in.d[i],*builder.constant(4));
    return 0;
}
bool head_format(int32_t position,int32_t maps,const PluginTensorDesc& desc) noexcept {
    return desc.type==(position<=maps?DataType::kHALF:DataType::kFLOAT) && desc.format==(position<maps?TensorFormat::kHWC8:TensorFormat::kLINEAR);
}
bool is_level(const Dims& dims,const Dims& finest,int level,int channels) noexcept {
    return dims.d[0]==finest.d[0] && dims.d[1]==channels && dims.d[2]==finest.d[2]>>level && dims.d[3]==finest.d[3]>>level;
}
// Inputs: the four feature maps of the backbone and the packed weights.
struct PyramidHead final : Plugin<PyramidHead> {
    static constexpr const char* name=pyramid_name;
    static constexpr bool configured=false;
    static constexpr int maps=gpu::pyramid::levels;
    int32_t getOutputDataTypes(DataType* out,int32_t,const DataType*,int32_t) const noexcept override { out[0]=DataType::kFLOAT;return 0; }
    int32_t getOutputShapes(const DimsExprs* in,int32_t inputs,const DimsExprs*,int32_t,DimsExprs* out,int32_t,IExprBuilder& builder) noexcept override {
        return inputs==maps+1?enlarged_shape(in[0],out[0],builder):-1;
    }
    bool supportsFormatCombination(int32_t position,const DynamicPluginTensorDesc* all,int32_t,int32_t) noexcept override { return head_format(position,maps,all[position].desc); }
    size_t getWorkspaceSize(const DynamicPluginTensorDesc* in,int32_t,const DynamicPluginTensorDesc*,int32_t) const noexcept override {
        return gpu::pyramid::workspace(static_cast<int>(in[0].max.d[2]),static_cast<int>(in[0].max.d[3]));
    }
    int32_t enqueue(const PluginTensorDesc* in,const PluginTensorDesc*,const void* const* inputs,void* const* outputs,void* workspace,cudaStream_t stream) noexcept override {
        const auto& d=in[0].dims;const auto height=d.d[2],width=d.d[3];
        for(int level=0;level<maps;++level)if(!is_level(in[level].dims,d,level,gpu::pyramid::features[level]))return cudaErrorInvalidValue;
        for(std::int64_t image=0;image<d.d[0];++image) {
            const void* features[maps];
            for(int level=0;level<maps;++level)
                features[level]=static_cast<const std::uint16_t*>(inputs[level])+image*(height>>level)*(width>>level)*gpu::pyramid::features[level];
            if(const int error=gpu::PyramidHead(features,inputs[maps],workspace,static_cast<float*>(outputs[0])+image*16*height*width,
                                                static_cast<int>(height),static_cast<int>(width),stream))return error;
        }
        return cudaSuccess;
    }
};

// Inputs: the four feature maps of the backbone and the packed weights.
struct TinyHead final : Plugin<TinyHead> {
    static constexpr const char* name=tiny_name;
    static constexpr bool configured=false;
    static constexpr int maps=gpu::tiny::levels;
    int32_t getOutputDataTypes(DataType* out,int32_t,const DataType*,int32_t) const noexcept override { out[0]=DataType::kFLOAT;return 0; }
    int32_t getOutputShapes(const DimsExprs* in,int32_t inputs,const DimsExprs*,int32_t,DimsExprs* out,int32_t,IExprBuilder& builder) noexcept override {
        return inputs==maps+1?enlarged_shape(in[0],out[0],builder):-1;
    }
    bool supportsFormatCombination(int32_t position,const DynamicPluginTensorDesc* all,int32_t,int32_t) noexcept override { return head_format(position,maps,all[position].desc); }
    size_t getWorkspaceSize(const DynamicPluginTensorDesc* in,int32_t,const DynamicPluginTensorDesc*,int32_t) const noexcept override {
        const auto& d=in[0].max;return gpu::tiny::largest_workspace(static_cast<int>(d.d[0]),static_cast<int>(d.d[2]),static_cast<int>(d.d[3]));
    }
    int32_t enqueue(const PluginTensorDesc* in,const PluginTensorDesc*,const void* const* inputs,void* const* outputs,void* workspace,cudaStream_t stream) noexcept override {
        const auto& d=in[0].dims;
        for(int level=0;level<maps;++level)if(!is_level(in[level].dims,d,level,gpu::tiny::features[level]))return cudaErrorInvalidValue;
        return gpu::TinyHead(inputs,inputs[maps],workspace,static_cast<float*>(outputs[0]),static_cast<int>(d.d[0]),static_cast<int>(d.d[2]),static_cast<int>(d.d[3]),stream);
    }
};

// Inputs: the last feature map of a recognizer's backbone and the packed weights.
struct TextEncoder final : Plugin<TextEncoder> {
    static constexpr const char* name=encoder_name;
    static constexpr bool configured=false;
    int32_t getOutputDataTypes(DataType* out,int32_t,const DataType*,int32_t) const noexcept override { out[0]=DataType::kHALF;return 0; }
    int32_t getOutputShapes(const DimsExprs* in,int32_t inputs,const DimsExprs*,int32_t,DimsExprs* out,int32_t,IExprBuilder& builder) noexcept override {
        if(inputs!=2 || in[0].nbDims!=4 || !in[0].d[1]->isConstant())return -1;
        const auto shape=gpu::encoder::shape_of(static_cast<int>(in[0].d[1]->getConstantValue()));if(!gpu::encoder::supported(shape))return -1;
        out[0].nbDims=3;out[0].d[0]=in[0].d[0];out[0].d[1]=builder.operation(DimensionOperation::kFLOOR_DIV,*in[0].d[3],*builder.constant(2));out[0].d[2]=builder.constant(shape.width);
        return 0;
    }
    bool supportsFormatCombination(int32_t position,const DynamicPluginTensorDesc* all,int32_t,int32_t) noexcept override {
        return all[position].desc.type==DataType::kHALF && all[position].desc.format==(position==0?TensorFormat::kHWC8:TensorFormat::kLINEAR);
    }
    size_t getWorkspaceSize(const DynamicPluginTensorDesc* in,int32_t,const DynamicPluginTensorDesc*,int32_t) const noexcept override {
        const auto& d=in[0].max;const auto shape=gpu::encoder::shape_of(static_cast<int>(d.d[1]));
        return gpu::encoder::supported(shape)?gpu::encoder::workspace(gpu::encoder::Sizes{shape},static_cast<int>(d.d[0]),static_cast<int>(d.d[3]/2)):0;
    }
    int32_t enqueue(const PluginTensorDesc* in,const PluginTensorDesc*,const void* const* inputs,void* const* outputs,void* workspace,cudaStream_t stream) noexcept override {
        const auto& d=in[0].dims;if(d.d[2]!=gpu::encoder::map_rows || d.d[3]%2)return cudaErrorInvalidValue;
        return gpu::TextEncoder(inputs[0],inputs[1],workspace,outputs[0],static_cast<int>(d.d[1]),static_cast<int>(d.d[0]),static_cast<int>(d.d[3]/2),stream);
    }
};

// Inputs: features [N,T,C], weights [K,C] with both sides rounded up, bias [K].
struct ClassHead final : Plugin<ClassHead> {
    static constexpr const char* name=head_name;
    static constexpr bool configured=false;
    static int classes(const Dims& bias) noexcept { return static_cast<int>(bias.d[0]); }
    int32_t getOutputDataTypes(DataType* out,int32_t,const DataType*,int32_t) const noexcept override { out[0]=DataType::kFLOAT;return 0; }
    int32_t getOutputShapes(const DimsExprs* in,int32_t inputs,const DimsExprs*,int32_t,DimsExprs* out,int32_t,IExprBuilder& builder) noexcept override {
        if(inputs!=3 || in[0].nbDims!=3)return -1;
        out[0].nbDims=3;out[0].d[0]=in[0].d[0];out[0].d[1]=in[0].d[1];out[0].d[2]=builder.constant(gpu::class_scores);return 0;
    }
    bool supportsFormatCombination(int32_t position,const DynamicPluginTensorDesc* all,int32_t,int32_t) noexcept override {
        return all[position].desc.format==TensorFormat::kLINEAR &&
            all[position].desc.type==(position<2?DataType::kHALF:DataType::kFLOAT);
    }
    size_t getWorkspaceSize(const DynamicPluginTensorDesc* in,int32_t,const DynamicPluginTensorDesc*,int32_t) const noexcept override {
        return gpu::class_workspace(static_cast<int>(in[0].max.d[0]*in[0].max.d[1]),classes(in[2].max));
    }
    int32_t enqueue(const PluginTensorDesc* in,const PluginTensorDesc*,const void* const* inputs,void* const* outputs,void* workspace,cudaStream_t stream) noexcept override {
        const auto& d=in[0].dims;
        return gpu::ScoreClasses(inputs[0],inputs[1],inputs[2],workspace,static_cast<float*>(outputs[0]),
                                 static_cast<int>(d.d[0]*d.d[1]),static_cast<int>(d.d[2]),classes(in[2].dims),stream);
    }
};

template<class Self>
struct Creator final : IPluginCreatorV3One {
    IPluginV3* createPlugin(const char*,const PluginFieldCollection* fields,TensorRTPhase) noexcept override {
        try {
            auto plugin=std::make_unique<Self>();auto& settings=plugin->settings;
            if(!Self::configured)return plugin.release();
            for(int32_t i=0;fields && i<fields->nbFields;++i) {
                const auto& field=fields->fields[i];
                if(std::string_view(field.name)!=settings_name)continue;
                if(field.type!=PluginFieldType::kINT32 || field.length!=static_cast<int32_t>(settings.size()))return nullptr;
                std::copy_n(static_cast<const std::int32_t*>(field.data),settings.size(),settings.begin());return plugin.release();
            }
        }
        catch(...) {}
        return nullptr;
    }
    const PluginFieldCollection* getFieldNames() noexcept override { return &fields_; }
    const char* getPluginName() const noexcept override { return Self::name; }
    const char* getPluginVersion() const noexcept override { return version; }
    const char* getPluginNamespace() const noexcept override { return space_name; }
private:
    PluginField field_{settings_name,nullptr,PluginFieldType::kINT32,static_cast<int32_t>(Settings{}.size())};
    PluginFieldCollection fields_{Self::configured?1:0,&field_};
};

// The layers that the output depends on. Those that were replaced stay in the
// network until TensorRT removes them.
struct Links {
    std::vector<ILayer*> layers;std::map<ITensor*,ILayer*> producer;std::map<ITensor*,std::vector<std::pair<ILayer*,int>>> readers;
    explicit Links(INetworkDefinition& net) {
        for(int i=0;i<net.getNbLayers();++i)for(int o=0;o<net.getLayer(i)->getNbOutputs();++o)producer[net.getLayer(i)->getOutput(o)]=net.getLayer(i);
        std::set<ILayer*> used;std::vector<ITensor*> open;
        for(int i=0;i<net.getNbOutputs();++i)open.push_back(net.getOutput(i));
        while(!open.empty()) {
            auto* layer=made_by(open.back());open.pop_back();
            if(layer && used.insert(layer).second)for(int k=0;k<layer->getNbInputs();++k)if(auto* tensor=layer->getInput(k))open.push_back(tensor);
        }
        for(int i=0;i<net.getNbLayers();++i)if(auto* layer=net.getLayer(i);used.contains(layer)) {
            layers.push_back(layer);
            for(int k=0;k<layer->getNbInputs();++k)if(auto* tensor=layer->getInput(k))readers[tensor].push_back({layer,k});
        }
    }
    ILayer* made_by(ITensor* tensor) const { const auto it=producer.find(tensor);return it==producer.end()?nullptr:it->second; }
    static bool passes(const ILayer* layer) { return layer->getType()==LayerType::kIDENTITY || layer->getType()==LayerType::kCAST; }
    // The tensor behind any identity layers and casts, and the layer that made it.
    ITensor* source(ITensor* tensor) const {
        for(auto* layer=made_by(tensor);layer && passes(layer);layer=made_by(tensor))tensor=layer->getInput(0);
        return tensor;
    }
    ILayer* maker(ITensor* tensor) const { return made_by(source(tensor)); }
    ILayer* only_reader(ITensor* tensor) const { const auto it=readers.find(tensor);return it==readers.end() || it->second.size()!=1?nullptr:it->second[0].first; }
    void replace(ITensor* old,ITensor* fresh) const { if(const auto it=readers.find(old);it!=readers.end())for(const auto& [layer,slot]:it->second)layer->setInput(slot,*fresh); }
};
float widen(std::uint16_t half) {
    const int exponent=half>>10&31,mantissa=half&1023;
    const float value=exponent?std::ldexp(1.F+static_cast<float>(mantissa)/1024.F,exponent-15):std::ldexp(static_cast<float>(mantissa)/1024.F,-14);
    return half&0x8000?-value:value;
}
std::vector<float> values(const Weights& weights) {
    std::vector<float> out(static_cast<size_t>(std::max<std::int64_t>(0,weights.count)));
    if(weights.type==DataType::kFLOAT)std::memcpy(out.data(),weights.values,out.size()*sizeof(float));
    else if(weights.type==DataType::kHALF)std::transform(static_cast<const std::uint16_t*>(weights.values),static_cast<const std::uint16_t*>(weights.values)+out.size(),out.begin(),widen);
    else throw std::runtime_error("Unexpected OCR weight type.");
    return out;
}
std::uint16_t to_half(float value) {
    // The product of two weights can leave the range that each of them has.
    if(!(std::abs(value)<65520.F))throw std::runtime_error("Pinned OCR weights exceed FP16.");
    std::uint32_t bits{};std::memcpy(&bits,&value,4);return native_precision::Float16(bits);
}
// A change of shape that leaves all values in their order.
bool keeps_order(const IShuffleLayer& shuffle) {
    const auto first=shuffle.getFirstTranspose(),second=shuffle.getSecondTranspose();
    for(int i=0;i<shuffle.getInput(0)->getDimensions().nbDims;++i)if(first.order[i]!=i)return false;
    for(int i=0;i<shuffle.getOutput(0)->getDimensions().nbDims;++i)if(second.order[i]!=i)return false;
    return true;
}
// The values of a constant behind any casts and changes of its shape.
std::vector<float> constant(const Links& links,ITensor* tensor) {
    for(auto* layer=links.maker(tensor);layer;layer=links.maker(layer->getInput(0))) {
        if(layer->getType()==LayerType::kCONSTANT)return values(static_cast<IConstantLayer*>(layer)->getWeights());
        if(layer->getType()!=LayerType::kSHUFFLE || !keeps_order(*static_cast<IShuffleLayer*>(layer)))break;
    }
    return {};
}
// One value. FP16 keeps only two digits of the smallest constants.
bool scalar(const Links& links,ITensor* tensor,float expected) {
    const auto found=constant(links,tensor);return found.size()==1 && std::abs(found[0]-expected)<=2e-3F*std::abs(expected)+4e-8F;
}
IElementWiseLayer* elementwise(ILayer* layer,ElementWiseOperation operation) {
    if(!layer || layer->getType()!=LayerType::kELEMENTWISE)return nullptr;
    auto* result=static_cast<IElementWiseLayer*>(layer);return result->getOperation()==operation?result:nullptr;
}
ITensor* other_input(ILayer* layer,ITensor* one) { return layer->getInput(0)==one?layer->getInput(1):layer->getInput(0); }
Weights hold(Storage& storage,std::vector<std::uint16_t> data) { auto& kept=storage.halves.emplace_back(std::move(data));return {DataType::kHALF,kept.data(),static_cast<std::int64_t>(kept.size())}; }
Weights hold(Storage& storage,std::vector<float> data) { auto& kept=storage.floats.emplace_back(std::move(data));return {DataType::kFLOAT,kept.data(),static_cast<std::int64_t>(kept.size())}; }

bool dims_are(const Dims& dims,std::initializer_list<std::int64_t> expected) { return dims.nbDims==static_cast<int>(expected.size()) && std::equal(expected.begin(),expected.end(),dims.d); }
// Square or not, with "same" padding for odd kernels.
bool is_centred(const IConvolutionLayer& conv,std::int64_t groups) {
    const auto k=conv.getKernelSizeNd();
    return conv.getNbGroups()==groups && k.nbDims==2 && k.d[0]%2==1 && k.d[1]%2==1 && dims_are(conv.getDilationNd(),{1,1}) && conv.getPaddingMode()==PaddingMode::kEXPLICIT_ROUND_DOWN &&
        dims_are(conv.getPrePadding(),{k.d[0]/2,k.d[1]/2}) && dims_are(conv.getPostPadding(),{k.d[0]/2,k.d[1]/2}) && conv.getKernelWeights().count>0;
}
bool has_shape(const IConvolutionLayer& conv,std::int64_t stride,std::int64_t groups) { return is_centred(conv,groups) && dims_are(conv.getStrideNd(),{stride,stride}); }
// Dense convolutions of one input with stride 1 add up to a single convolution
// with the sum of their centred kernels.
IConvolutionLayer* plain_convolution(ILayer* layer) {
    if(!layer || layer->getType()!=LayerType::kCONVOLUTION)return nullptr;
    auto* conv=static_cast<IConvolutionLayer*>(layer);return has_shape(*conv,1,1)?conv:nullptr;
}
int merge_branches(INetworkDefinition& net,Storage& storage) {
    int merged=0;
    for(bool again=true;again;) {
        again=false;const Links links(net);
        for(auto* layer:links.layers) {
            auto* sum=elementwise(layer,ElementWiseOperation::kSUM);if(!sum)continue;
            auto* a=plain_convolution(links.made_by(sum->getInput(0)));auto* b=plain_convolution(links.made_by(sum->getInput(1)));
            if(!a || !b || a==b || a->getInput(0)!=b->getInput(0) || a->getNbOutputMaps()!=b->getNbOutputMaps() ||
               links.only_reader(a->getOutput(0))!=sum || links.only_reader(b->getOutput(0))!=sum)continue;
            const auto ka=a->getKernelSizeNd(),kb=b->getKernelSizeNd();const std::int64_t outputs=a->getNbOutputMaps();
            const std::int64_t rows=std::max(ka.d[0],kb.d[0]),columns=std::max(ka.d[1],kb.d[1]);
            const std::int64_t inputs=a->getKernelWeights().count/(outputs*ka.d[0]*ka.d[1]);
            std::vector<float> kernel(static_cast<size_t>(outputs*inputs*rows*columns)),bias(static_cast<size_t>(outputs));
            for(auto* conv:{a,b}) {
                const auto k=conv->getKernelSizeNd();const auto w=values(conv->getKernelWeights());
                if(static_cast<std::int64_t>(w.size())!=outputs*inputs*k.d[0]*k.d[1])throw std::runtime_error("Unexpected OCR branch weights.");
                const auto top=(rows-k.d[0])/2,left=(columns-k.d[1])/2;
                for(std::int64_t m=0;m<outputs*inputs;++m)for(std::int64_t y=0;y<k.d[0];++y)for(std::int64_t x=0;x<k.d[1];++x)
                    kernel[static_cast<size_t>((m*rows+top+y)*columns+left+x)]+=w[static_cast<size_t>((m*k.d[0]+y)*k.d[1]+x)];
                const auto offsets=values(conv->getBiasWeights());
                for(size_t i=0;i<offsets.size();++i)bias[i]+=offsets[i];
            }
            std::vector<std::uint16_t> half_kernel(kernel.size()),half_bias(bias.size());
            std::transform(kernel.begin(),kernel.end(),half_kernel.begin(),to_half);std::transform(bias.begin(),bias.end(),half_bias.begin(),to_half);
            auto* fresh=net.addConvolutionNd(*a->getInput(0),outputs,Dims{2,{rows,columns}},hold(storage,std::move(half_kernel)),hold(storage,std::move(half_bias)));
            if(!fresh)throw std::runtime_error("Could not merge OCR branches.");
            fresh->setPaddingNd(Dims{2,{rows/2,columns/2}});links.replace(sum->getOutput(0),fresh->getOutput(0));
            ++merged;again=true;break;
        }
    }
    return merged;
}
// x/sqrt(2), Erf, +1, *x, *0.5 as one activation.
int native_gelu(INetworkDefinition& net) {
    const Links links(net);int count=0;
    for(auto* layer:links.layers) {
        if(layer->getType()!=LayerType::kUNARY || static_cast<IUnaryLayer*>(layer)->getOperation()!=UnaryOperation::kERF)continue;
        auto* scaled=elementwise(links.made_by(layer->getInput(0)),ElementWiseOperation::kDIV);
        if(!scaled || !scalar(links,scaled->getInput(1),1.41421356F))continue;
        auto* x=scaled->getInput(0);auto* erf=layer->getOutput(0);
        auto* plus=elementwise(links.only_reader(erf),ElementWiseOperation::kSUM);
        if(!plus || !scalar(links,other_input(plus,erf),1.F))continue;
        auto* first=elementwise(links.only_reader(plus->getOutput(0)),ElementWiseOperation::kPROD);if(!first)continue;
        auto* last=elementwise(links.only_reader(first->getOutput(0)),ElementWiseOperation::kPROD);if(!last)continue;
        auto* p=other_input(first,plus->getOutput(0));auto* q=other_input(last,first->getOutput(0));
        if(!((p==x && scalar(links,q,.5F)) || (q==x && scalar(links,p,.5F))))continue;
        auto* gelu=net.addActivation(*x,ActivationType::kGELU_ERF);if(!gelu)throw std::runtime_error("Could not add the OCR activation.");
        links.replace(last->getOutput(0),gelu->getOutput(0));++count;
    }
    return count;
}
void replace_output(INetworkDefinition& net,ITensor* fresh) {
    auto* output=net.getOutput(0);const std::string name=output->getName();
    net.unmarkOutput(*output);output->setName("replaced_output");fresh->setName(name.c_str());net.markOutput(*fresh);
}
// Follows the last layers of a model from their outputs back to their inputs
// and collects the weights on the way.
class HeadReader {
public:
    struct Unexpected {};
protected:
    explicit HeadReader(const Links& links):links_(links) {}
    static void need(bool as_expected) { if(!as_expected)throw Unexpected{}; }
    ILayer* made(ITensor* tensor,LayerType type) const {
        auto* layer=links_.made_by(tensor);if(!layer || layer->getType()!=type)layer=links_.maker(tensor);
        need(layer && layer->getType()==type);return layer;
    }
    IElementWiseLayer* made(ITensor* tensor,ElementWiseOperation operation) const { auto* layer=elementwise(links_.maker(tensor),operation);need(layer);return layer; }
    ITensor* activated(ITensor* tensor,ActivationType type) const {
        auto* layer=static_cast<IActivationLayer*>(made(tensor,LayerType::kACTIVATION));need(layer->getActivationType()==type);return layer->getInput(0);
    }
    // The summand made by a layer of this type, then the other one.
    std::pair<ITensor*,ITensor*> added(ITensor* tensor,LayerType type) const {
        auto* sum=made(tensor,ElementWiseOperation::kSUM);
        const auto* first=links_.maker(sum->getInput(0));const int one=first && first->getType()==type?0:1;
        (void)made(sum->getInput(one),type);return {sum->getInput(one),sum->getInput(1-one)};
    }
    ITensor* convolution(ITensor* tensor,gpu::Dense& dense,std::int64_t inputs,std::int64_t outputs,std::int64_t side,
                         std::int64_t stride=1,std::int64_t groups=1,bool biased=true) const {
        auto* conv=static_cast<IConvolutionLayer*>(made(tensor,LayerType::kCONVOLUTION));
        need(has_shape(*conv,stride,groups) && dims_are(conv->getKernelSizeNd(),{side,side}) && conv->getNbOutputMaps()==outputs &&
             conv->getKernelWeights().count==inputs/groups*outputs*side*side && conv->getBiasWeights().count==(biased?outputs:0));
        dense={values(conv->getKernelWeights()),biased?values(conv->getBiasWeights()):std::vector<float>{}};return conv->getInput(0);
    }
    // A 2x2 transposed convolution with stride 2 and its bias.
    ITensor* enlarging(ITensor* tensor,gpu::Dense& dense,std::int64_t inputs,std::int64_t outputs) const {
        const auto [wider,offset]=added(tensor,LayerType::kDECONVOLUTION);auto* layer=static_cast<IDeconvolutionLayer*>(links_.made_by(wider));
        const auto weights=layer->getKernelWeights(),bias=static_cast<IConstantLayer*>(made(offset,LayerType::kCONSTANT))->getWeights();
        need(layer->getNbGroups()==1 && layer->getNbOutputMaps()==outputs && dims_are(layer->getKernelSizeNd(),{2,2}) && dims_are(layer->getStrideNd(),{2,2}) &&
             dims_are(layer->getDilationNd(),{1,1}) && dims_are(layer->getPrePadding(),{0,0}) && dims_are(layer->getPostPadding(),{0,0}) &&
             layer->getBiasWeights().count==0 && weights.count==inputs*outputs*4 && bias.count==outputs);
        dense={values(weights),values(bias)};return layer->getInput(0);
    }
    ITensor* enlarged(ITensor* tensor,float factor) const {
        auto* resize=static_cast<IResizeLayer*>(made(tensor,LayerType::kRESIZE));float scales[4]{};
        need(resize->getNbInputs()==1 && resize->getResizeMode()==InterpolationMode::kNEAREST && resize->getNearestRounding()==ResizeRoundMode::kFLOOR &&
             resize->getCoordinateTransformation()==ResizeCoordinateTransformation::kASYMMETRIC && resize->getScales(4,scales)==4 &&
             scales[0]==1.F && scales[1]==1.F && scales[2]==factor && scales[3]==factor);
        return resize->getInput(0);
    }
    const Links& links_;
};
// The neck and head of the Medium detector, from the output to the four
// feature maps of the backbone.
class PyramidReader : HeadReader {
public:
    using HeadReader::Unexpected;
    using Model=gpu::pyramid::Model;
    static constexpr int maps=gpu::pyramid::levels;
    explicit PyramidReader(const Links& links):HeadReader(links) {}
    void read(ITensor* output,Model& model,ITensor** inputs) const {
        using namespace gpu::pyramid;
        auto* tensor=activated(made(output,LayerType::kCAST)->getInput(0),ActivationType::kSIGMOID);
        tensor=activated(enlarging(tensor,model.last,narrow,1),ActivationType::kRELU);
        tensor=activated(enlarging(tensor,model.enlarge,narrow,narrow),ActivationType::kRELU);
        auto* join=static_cast<IConcatenationLayer*>(made(convolution(tensor,model.join,levels*narrow,narrow,3),LayerType::kCONCATENATION));
        need(join->getNbInputs()==levels && join->getAxis()==1);
        ITensor* reduced[levels];ITensor* sums[levels];
        for(int level=0;level<levels;++level) {
            const auto l=static_cast<std::size_t>(level);tensor=join->getInput(levels-1-level);
            if(level>0)tensor=enlarged(tensor,static_cast<float>(1<<level));
            const auto [raised,kept]=added(tensor,LayerType::kACTIVATION);
            tensor=convolution(activated(raised,ActivationType::kRELU),model.widen[l],slim,narrow,1);
            tensor=convolution(tensor,model.three[l],slim,slim,3);
            tensor=convolution(tensor,model.five[l],slim,slim,5);
            tensor=convolution(tensor,model.seven[l],slim,slim,7);
            need(convolution(tensor,model.slim_down[l],narrow,slim,1)==kept);
            reduced[level]=convolution(convolution(kept,model.refine[l],narrow,narrow,1),model.refine9[l],narrow,narrow,9,1,narrow);
        }
        for(int level=0;level<levels;++level) {
            const auto l=static_cast<std::size_t>(level);tensor=reduced[level];
            if(level>0) {
                auto* sum=elementwise(links_.made_by(tensor),ElementWiseOperation::kSUM);need(sum);
                const int down=static_cast<IConvolutionLayer*>(made(sum->getInput(1),LayerType::kCONVOLUTION))->getKernelSizeNd().d[0]==3?1:0;
                need(convolution(sum->getInput(down),model.down[l-1],narrow,narrow,3,2,1,false)==reduced[level-1]);
                tensor=sum->getInput(1-down);
            }
            sums[level]=convolution(convolution(tensor,model.reduce[l],wide,narrow,1),model.reduce9[l],wide,wide,9,1,wide);
        }
        for(int level=0;level<levels;++level) {
            tensor=sums[level];
            if(level+1<levels) {
                const auto [smaller,lateral]=added(tensor,LayerType::kRESIZE);
                need(enlarged(smaller,2.F)==sums[level+1]);tensor=lateral;
            }
            inputs[level]=convolution(tensor,model.lateral[static_cast<std::size_t>(level)],features[level],wide,1,1,1,false);
        }
    }
};
// The same for the Tiny detector.
class TinyReader : HeadReader {
public:
    using HeadReader::Unexpected;
    using Model=gpu::tiny::Model;
    static constexpr int maps=gpu::tiny::levels;
    explicit TinyReader(const Links& links):HeadReader(links) {}
    void read(ITensor* output,Model& model,ITensor** inputs) const {
        using namespace gpu::tiny;
        auto* tensor=activated(made(output,LayerType::kCAST)->getInput(0),ActivationType::kSIGMOID);
        tensor=activated(enlarging(tensor,model.last,narrow,1),ActivationType::kRELU);
        tensor=activated(enlarging(tensor,model.enlarge,narrow,narrow),ActivationType::kRELU);
        auto* join=static_cast<IConcatenationLayer*>(made(convolution(tensor,model.join,wide,narrow,3),LayerType::kCONCATENATION));
        need(join->getNbInputs()==levels && join->getAxis()==1);
        ITensor* sums[levels];
        for(int level=0;level<levels;++level) {
            const auto l=static_cast<std::size_t>(level);tensor=join->getInput(levels-1-level);
            if(level>0)tensor=enlarged(tensor,static_cast<float>(1<<level));
            tensor=convolution(scaled(tensor,model.narrow_factors[l],narrow,narrow/4),model.reduce[l],wide,narrow,1,1,1,false);
            sums[level]=convolution(tensor,model.spread[l],wide,wide,side,1,wide);
        }
        for(int level=0;level<levels;++level) {
            const auto l=static_cast<std::size_t>(level);tensor=sums[level];
            if(level+1<levels) {
                const auto [smaller,own]=added(tensor,LayerType::kRESIZE);
                need(enlarged(smaller,2.F)==sums[level+1]);tensor=own;
            }
            inputs[level]=convolution(scaled(tensor,model.wide_factors[l],wide,wide_inner),model.lateral[l],features[level],wide,1,1,1,false);
        }
    }
private:
    // x + x*f, where f is made from the channel means of x. Returns x.
    ITensor* scaled(ITensor* tensor,gpu::tiny::Factors& factors,std::int64_t channels,std::int64_t small) const {
        auto* sum=elementwise(links_.made_by(tensor),ElementWiseOperation::kSUM);need(sum);
        const int at=elementwise(links_.made_by(sum->getInput(0)),ElementWiseOperation::kPROD)?0:1;auto* x=sum->getInput(1-at);
        auto* product=elementwise(links_.made_by(sum->getInput(at)),ElementWiseOperation::kPROD);need(product && (product->getInput(0)==x || product->getInput(1)==x));
        auto* limit=static_cast<IActivationLayer*>(made(other_input(product,x),LayerType::kACTIVATION));
        factors.slope=limit->getAlpha();factors.offset=limit->getBeta();
        tensor=activated(convolution(activated(limit->getOutput(0),ActivationType::kHARD_SIGMOID),factors.outer,small,channels,1),ActivationType::kRELU);
        const auto* means=static_cast<IReduceLayer*>(made(convolution(tensor,factors.inner,channels,small,1),LayerType::kREDUCE));
        need(means->getOperation()==ReduceOperation::kAVG && means->getReduceAxes()==12 && means->getKeepDimensions() && means->getInput(0)==x);
        return x;
    }
};
template<class Reader,class Operation>
int detector_head(INetworkDefinition& net,Storage& storage) {
    const Links links(net);typename Reader::Model model;ITensor* inputs[Reader::maps+1]{};
    try { Reader(links).read(net.getOutput(0),model,inputs); }
    catch(const typename Reader::Unexpected&) { return 0; }
    auto packed=pack(model,to_half);const auto count=static_cast<std::int64_t>(packed.size());
    inputs[Reader::maps]=net.addConstant(Dims{1,{count}},hold(storage,std::move(packed)))->getOutput(0);
    const auto plugin=std::make_unique<Operation>();auto* fresh=net.addPluginV3(inputs,Reader::maps+1,nullptr,0,*plugin);
    if(!fresh)throw std::runtime_error("Could not add the OCR detector head.");
    replace_output(net,fresh->getOutput(0));return 1;
}
// Follows layers from their inputs to their outputs and collects weights.
class Reader {
protected:
    explicit Reader(const Links& links):links_(links) {}
    struct Use { ILayer* layer;ITensor* tensor; };
    // Readers of a tensor behind any identity layers, and what they read.
    std::vector<Use> uses(ITensor* tensor) const {
        std::vector<Use> found;const auto it=links_.readers.find(tensor);if(it==links_.readers.end())return found;
        for(const auto& [layer,slot]:it->second) {
            if(!Links::passes(layer)) { found.push_back({layer,tensor});continue; }
            const auto more=uses(layer->getOutput(0));found.insert(found.end(),more.begin(),more.end());
        }
        return found;
    }
    ITensor* source(ITensor* tensor) const { return links_.source(tensor); }
    Use only_use(ITensor* tensor) const { const auto all=uses(tensor);return all.size()==1?all[0]:Use{}; }
    // One value per channel, behind a reshape.
    std::vector<float> per_channel(ITensor* tensor,std::int64_t channels) const {
        auto* layer=links_.made_by(source(tensor));
        if(layer && layer->getType()==LayerType::kSHUFFLE)layer=links_.made_by(source(layer->getInput(0)));
        if(!layer || layer->getType()!=LayerType::kCONSTANT || tensor->getDimensions().nbDims!=4 || tensor->getDimensions().d[1]!=channels)return {};
        const auto weights=static_cast<IConstantLayer*>(layer)->getWeights();return weights.count==channels?values(weights):std::vector<float>{};
    }
    // The weights of a convolution and its bias, which can also be a sum
    // behind it. Returns the tensor behind both.
    ITensor* weighted(IConvolutionLayer* conv,gpu::Dense& dense,std::int64_t inputs,std::int64_t outputs) const {
        const auto side=conv->getKernelSizeNd().d[0];
        if(conv->getNbOutputMaps()!=outputs || conv->getKernelWeights().count!=inputs*outputs*side*side)return nullptr;
        dense.weights=values(conv->getKernelWeights());dense.bias=conv->getBiasWeights().count?values(conv->getBiasWeights()):std::vector<float>(static_cast<size_t>(outputs));
        auto* tensor=conv->getOutput(0);const auto use=only_use(tensor);
        if(auto* sum=elementwise(use.layer,ElementWiseOperation::kSUM))
            if(const auto offsets=per_channel(other_input(sum,use.tensor),outputs);!offsets.empty()) {
                for(size_t i=0;i<offsets.size();++i)dense.bias[i]+=offsets[i];
                tensor=sum->getOutput(0);
            }
        return dense.bias.size()==static_cast<size_t>(outputs)?tensor:nullptr;
    }
    // A dense layer with "same" padding for its odd size.
    ITensor* dense(ILayer* layer,gpu::Dense& weights,std::int64_t inputs,std::int64_t outputs,std::int64_t side,std::int64_t stride) const {
        if(!layer || layer->getType()!=LayerType::kCONVOLUTION)return nullptr;
        auto* conv=static_cast<IConvolutionLayer*>(layer);
        return has_shape(*conv,stride,1) && dims_are(conv->getKernelSizeNd(),{side,side})?weighted(conv,weights,inputs,outputs):nullptr;
    }
    ITensor* point(ILayer* layer,gpu::Dense& weights,std::int64_t inputs,std::int64_t outputs) const { return dense(layer,weights,inputs,outputs,1,1); }
    static ITensor* activated(ILayer* layer,ActivationType type) {
        return layer && layer->getType()==LayerType::kACTIVATION && static_cast<IActivationLayer*>(layer)->getActivationType()==type?layer->getOutput(0):nullptr;
    }
    const Links& links_;
};
// Follows the layers between the image and a quarter of its size.
class StemReader : Reader {
public:
    explicit StemReader(const Links& links):Reader(links) {}
    gpu::stem::Model model;
    ITensor* output{};
    bool read(ITensor* image) {
        const auto shape=image->getDimensions();auto* start=only_use(image).layer;
        if(shape.nbDims!=4 || shape.d[1]!=gpu::stem::channels || image->getType()!=DataType::kFLOAT || !start || start->getType()!=LayerType::kCONVOLUTION)return false;
        const auto width=static_cast<IConvolutionLayer*>(start)->getNbOutputMaps();
        if(!gpu::stem::supported(static_cast<int>(width)))return false;
        model.width=static_cast<int>(width);
        auto* first=rectified(dense(start,model.first,gpu::stem::channels,width,3,2));if(!first)return false;
        const auto readers=uses(first);if(readers.size()!=2)return false;
        const size_t pool=readers[0].layer->getType()==LayerType::kPOOLING?0:1;
        auto* largest=maximum(readers[pool].layer);auto* narrow=rectified(corner(readers[1-pool].layer,model.narrow,width,width/2));
        if(!largest || !narrow)return false;
        auto* wide=rectified(corner(only_use(narrow).layer,model.wide,width/2,width));if(!wide)return false;
        auto* layer=only_use(wide).layer;
        if(!layer || layer->getType()!=LayerType::kCONCATENATION || layer->getNbInputs()!=2 || static_cast<IConcatenationLayer*>(layer)->getAxis()!=1 ||
           only_use(largest).layer!=layer || source(layer->getInput(0))!=largest || source(layer->getInput(1))!=wide)return false;
        auto* joined=rectified(dense(only_use(layer->getOutput(0)).layer,model.joined,2*width,width,3,2));if(!joined)return false;
        output=rectified(point(only_use(joined).layer,model.last,width,2*width));
        return output && output->getType()==DataType::kHALF;
    }
private:
    ITensor* rectified(ITensor* tensor) const { return tensor?activated(only_use(tensor).layer,ActivationType::kRELU):nullptr; }
    // 2x2 with stride 1, padded behind the last row and column.
    ITensor* corner(ILayer* layer,gpu::Dense& weights,std::int64_t inputs,std::int64_t outputs) const {
        if(!layer || layer->getType()!=LayerType::kCONVOLUTION)return nullptr;
        auto* conv=static_cast<IConvolutionLayer*>(layer);
        return conv->getNbGroups()==1 && dims_are(conv->getKernelSizeNd(),{2,2}) && dims_are(conv->getStrideNd(),{1,1}) && dims_are(conv->getDilationNd(),{1,1}) &&
            conv->getPaddingMode()==PaddingMode::kSAME_UPPER?weighted(conv,weights,inputs,outputs):nullptr;
    }
    static ITensor* maximum(ILayer* layer) {
        if(layer->getType()!=LayerType::kPOOLING)return nullptr;
        auto* pool=static_cast<IPoolingLayer*>(layer);
        return pool->getPoolingType()==PoolingType::kMAX && dims_are(pool->getWindowSizeNd(),{2,2}) && dims_are(pool->getStrideNd(),{1,1}) &&
            pool->getPaddingMode()==PaddingMode::kSAME_UPPER?pool->getOutput(0):nullptr;
    }
};
int image_stem(INetworkDefinition& net,Storage& storage) {
    const Links links(net);auto* image=net.getInput(0);StemReader stem(links);if(!stem.read(image))return 0;
    auto packed=gpu::stem::pack(stem.model,to_half);const auto count=static_cast<std::int64_t>(packed.size());
    ITensor* inputs[]{image,net.addConstant(Dims{1,{count}},hold(storage,std::move(packed)))->getOutput(0)};
    const auto plugin=std::make_unique<Stem>();plugin->settings=Stem::settings_of(stem.model.width);
    auto* fresh=net.addPluginV3(inputs,2,nullptr,0,*plugin);if(!fresh)throw std::runtime_error("Could not add the first OCR layers.");
    links.replace(stem.output,fresh->getOutput(0));return 1;
}
// Follows one unit of a backbone from its depthwise layer to its output and
// collects the weights on the way.
class UnitReader : Reader {
public:
    UnitReader(const Links& links,IConvolutionLayer* depthwise):Reader(links),depthwise_(depthwise) {}
    gpu::unit::Model model;
    // The tensors that the unit replaces: its output, or that of its part
    // before the 1x1 layers.
    ITensor *output{},*middle{};
    bool read() {
        const auto channels=depthwise_->getNbOutputMaps();const auto stride=depthwise_->getStrideNd();
        if(!is_centred(*depthwise_,channels) || !dims_are(depthwise_->getKernelSizeNd(),{3,3}) || depthwise_->getInput(0)->getType()!=DataType::kHALF || stride.nbDims!=2)return false;
        auto& unit=model.unit;unit.inputs=static_cast<int>(channels);unit.down=static_cast<int>(stride.d[0]);unit.across=static_cast<int>(stride.d[1]);
        middle=weighted(depthwise_,model.depthwise,1,channels);
        if(!middle || !gpu::unit::supported(unit))return false;
        if(auto* scaled=scales(middle)) { middle=scaled;unit.scaled=true; }
        if(middle->getType()!=DataType::kHALF)return false;
        output=mixed();return true;
    }
private:
    // Channel means, two dense layers, and the product with the map itself.
    ITensor* scales(ITensor* map) {
        const auto readers=uses(map);if(readers.size()!=2)return nullptr;
        const int mean=readers[0].layer->getType()==LayerType::kREDUCE?0:1;auto* reduce=readers[static_cast<size_t>(mean)].layer;
        const auto& last=readers[static_cast<size_t>(1-mean)];auto* scaled=elementwise(last.layer,ElementWiseOperation::kPROD);
        if(!scaled || reduce->getType()!=LayerType::kREDUCE)return nullptr;
        const auto* means=static_cast<IReduceLayer*>(reduce);
        if(means->getOperation()!=ReduceOperation::kAVG || means->getReduceAxes()!=12 || !means->getKeepDimensions())return nullptr;
        const std::int64_t channels=model.unit.inputs,small=channels/4;
        auto* tensor=point(only_use(reduce->getOutput(0)).layer,model.reduce,channels,small);if(!tensor)return nullptr;
        tensor=activated(only_use(tensor).layer,ActivationType::kRELU);if(!tensor)return nullptr;
        tensor=point(only_use(tensor).layer,model.restore,small,channels);if(!tensor)return nullptr;
        auto* limit=only_use(tensor).layer;tensor=activated(limit,ActivationType::kHARD_SIGMOID);
        if(!tensor || only_use(tensor).layer!=scaled || source(other_input(scaled,last.tensor))!=tensor)return nullptr;
        model.slope=static_cast<IActivationLayer*>(limit)->getAlpha();model.offset=static_cast<IActivationLayer*>(limit)->getBeta();
        return scaled->getOutput(0);
    }
    // The output of the 1x1 layers, if the kernels have them for this size.
    ITensor* mixed() {
        const auto readers=uses(middle);const std::int64_t inputs=model.unit.inputs;
        for(const auto& use:readers) {
            if(use.layer->getType()!=LayerType::kCONVOLUTION)continue;
            const std::int64_t hidden=model.unit.hidden();auto* tensor=point(use.layer,model.expand,inputs,hidden);if(!tensor)continue;
            tensor=activated(only_use(tensor).layer,ActivationType::kGELU_ERF);if(!tensor)continue;
            auto* last=only_use(tensor).layer;if(!last || last->getType()!=LayerType::kCONVOLUTION)continue;
            const auto outputs=static_cast<IConvolutionLayer*>(last)->getNbOutputMaps();tensor=point(last,model.project,hidden,outputs);
            if(!tensor || (!gpu::unit::mix_of(static_cast<int>(inputs),static_cast<int>(outputs)) && !gpu::unit::is_wide(static_cast<int>(inputs),static_cast<int>(outputs))))continue;
            if(inputs!=outputs) { if(readers.size()!=1)continue; }
            else {
                const auto next=only_use(tensor);auto* sum=elementwise(next.layer,ElementWiseOperation::kSUM);
                if(readers.size()!=2 || !sum || source(other_input(sum,next.tensor))!=middle)continue;
                tensor=sum->getOutput(0);
            }
            if(tensor->getType()!=DataType::kHALF)continue;
            model.unit.outputs=static_cast<int>(outputs);return tensor;
        }
        return nullptr;
    }
    IConvolutionLayer* depthwise_;
};
// Returns the number of units, and of those that include their 1x1 layers.
std::pair<int,int> backbone_units(INetworkDefinition& net,Storage& storage) {
    const Links links(net);int units=0,mixed=0;
    for(auto* layer:links.layers) {
        if(layer->getType()!=LayerType::kCONVOLUTION)continue;
        auto* conv=static_cast<IConvolutionLayer*>(layer);if(conv->getNbGroups()==1)continue;
        UnitReader unit(links,conv);if(!unit.read())continue;
        auto packed=gpu::unit::pack(unit.model,to_half);const auto count=static_cast<std::int64_t>(packed.size());
        // Bypass redundant parser identities between fused units. Keep real
        // conversions, including a round trip through a narrower type.
        auto* input=conv->getInput(0);
        while(auto* producer=links.made_by(input)) {
            if(!Links::passes(producer))break;
            auto* prior=producer->getInput(0);
            if(prior->getType()!=input->getType()) {
                if(input->getType()!=DataType::kHALF || prior->getType()!=DataType::kFLOAT)break;
                auto* widening=links.made_by(prior);
                if(!widening || !Links::passes(widening) || widening->getInput(0)->getType()!=DataType::kHALF)break;
                prior=widening->getInput(0);
            }
            input=prior;
        }
        ITensor* inputs[]{input,net.addConstant(Dims{1,{count}},hold(storage,std::move(packed)))->getOutput(0)};
        const auto plugin=std::make_unique<BackboneUnit>();plugin->settings=BackboneUnit::settings_of(unit.model.unit);
        auto* fresh=net.addPluginV3(inputs,2,nullptr,0,*plugin);if(!fresh)throw std::runtime_error("Could not add an OCR backbone unit.");
        links.replace(unit.output?unit.output:unit.middle,fresh->getOutput(0));++units;mixed+=unit.output?1:0;
    }
    return {units,mixed};
}
// MatMul, bias, Softmax over the classes become one compact score tensor.
int class_head(INetworkDefinition& net,Storage& storage) {
    const Links links(net);auto* output=net.getOutput(0);
    // The parser flattens around Softmax. A reshape that keeps the class axis
    // cannot reorder the scores of a timestep.
    const auto last=[](const Dims& dims) { return dims.nbDims>0?dims.d[dims.nbDims-1]:-1; };
    const auto classes_kept=[&](ILayer* layer) {
        return keeps_order(*static_cast<IShuffleLayer*>(layer)) && last(layer->getInput(0)->getDimensions())>0 && last(layer->getInput(0)->getDimensions())==last(layer->getOutput(0)->getDimensions());
    };
    const auto back=[&](ITensor*& tensor,LayerType wanted)->ILayer* {
        for(int hop=0;hop<6;++hop) {
            auto* layer=links.made_by(tensor);if(!layer)return nullptr;
            if(layer->getType()==wanted)return layer;
            const bool reshape=layer->getType()==LayerType::kSHUFFLE && classes_kept(layer);
            if(!reshape && layer->getType()!=LayerType::kCAST && layer->getType()!=LayerType::kIDENTITY)return nullptr;
            tensor=layer->getInput(0);
        }
        return nullptr;
    };
    auto* tensor=output;auto* softmax=back(tensor,LayerType::kSOFTMAX);if(!softmax)return 0;
    const auto logits=softmax->getInput(0)->getDimensions();
    if(logits.nbDims<1 || last(logits)!=18710 ||
       static_cast<ISoftMaxLayer*>(softmax)->getAxes()!=(1U<<(logits.nbDims-1)))return 0;
    tensor=softmax->getInput(0);auto* sum=elementwise(back(tensor,LayerType::kELEMENTWISE),ElementWiseOperation::kSUM);if(!sum)return 0;
    for(int side=0;side<2;++side) {
        auto* product=sum->getInput(side);auto* layer=back(product,LayerType::kMATRIX_MULTIPLY);if(!layer)continue;
        auto* features=layer->getInput(0);const auto shape=features->getDimensions();const auto weight_shape=layer->getInput(1)->getDimensions();
        const auto* mm=static_cast<IMatrixMultiplyLayer*>(layer);
        const auto bias_shape=sum->getInput(1-side)->getDimensions();
        if(shape.nbDims!=3 || weight_shape.nbDims<2 || last(weight_shape)!=last(logits) ||
           weight_shape.d[weight_shape.nbDims-2]!=shape.d[2] || last(bias_shape)!=last(logits) ||
           mm->getOperation(0)!=MatrixOperation::kNONE || mm->getOperation(1)!=MatrixOperation::kNONE)return 0;
        for(int i=0;i<weight_shape.nbDims-2;++i)if(weight_shape.d[i]!=1)return 0;
        for(int i=0;i<bias_shape.nbDims-1;++i)if(bias_shape.d[i]!=1)return 0;
        const auto channels=shape.d[2],classes=last(logits);
        if(features->getType()!=DataType::kHALF || (gpu::class_columns(static_cast<int>(channels))!=128 && gpu::class_columns(static_cast<int>(channels))!=192))return 0;
        const auto matrix=constant(links,layer->getInput(1)),offsets=constant(links,sum->getInput(1-side));
        if(matrix.size()!=static_cast<size_t>(channels*classes) || offsets.size()!=static_cast<size_t>(classes))return 0;
        const std::int64_t columns=gpu::class_columns(static_cast<int>(channels)),rows=gpu::class_rows(static_cast<int>(classes));
        std::vector<std::uint16_t> packed(static_cast<size_t>(rows*columns));
        for(std::int64_t c=0;c<channels;++c)for(std::int64_t k=0;k<classes;++k)packed[static_cast<size_t>(k*columns+c)]=to_half(matrix[static_cast<size_t>(c*classes+k)]);
        auto* weights=net.addConstant(Dims{2,{rows,columns}},hold(storage,std::move(packed)));
        auto* bias=net.addConstant(Dims{1,{classes}},hold(storage,offsets));
        const auto plugin=std::make_unique<ClassHead>();ITensor* inputs[]{features,weights->getOutput(0),bias->getOutput(0)};
        auto* fresh=net.addPluginV3(inputs,3,nullptr,0,*plugin);if(!fresh)throw std::runtime_error("Could not add the OCR class head.");
        replace_output(net,fresh->getOutput(0));return 1;
    }
    return 0;
}
// What a recognizer has between its backbone and its class head.
class EncoderReader : HeadReader {
public:
    using HeadReader::Unexpected;
    explicit EncoderReader(const Links& links):HeadReader(links) {}
    // From the features back to the last feature map.
    ITensor* read(ITensor* features,gpu::encoder::Model& model) const {
        using namespace gpu::encoder;
        const auto size=features->getDimensions();need(size.nbDims==3 && features->getType()==DataType::kHALF);
        auto& shape=model.shape;shape=size.d[2]==small_shape.width?small_shape:medium_shape;need(size.d[2]==shape.width);
        const int width=shape.width;
        const auto [result,side]=added(made(turned(features,{0,2,1}),LayerType::kSQUEEZE)->getInput(0),LayerType::kSHUFFLE);
        auto* x=normalized(reshaped(turned(result,{0,3,1,2}),{-1,1,-1,width}),model.last,last_epsilon);
        for(int l=layers;l--;) {
            auto& block=model.blocks[static_cast<std::size_t>(l)];
            const auto [narrow,before]=shortcut(x);
            x=normalized(projected(silu(projected(narrow,block.narrow,shape.hidden,width)),block.widen,width,shape.hidden),block.second,epsilon);
            need(same(before,x));
            const auto [join,start]=shortcut(x);
            x=normalized(attention(projected(join,block.join,width,width),block,width),block.first,epsilon);
            need(same(start,x));
        }
        const auto* sum=made(reshaped(turned(x,{0,2,1}),{-1,width,-1}),ElementWiseOperation::kSUM);
        // Both summands end with SiLU. One is made of the other.
        const int other=same(convolution_input(silu(sum->getInput(0))),sum->getInput(1))?1:0;auto* row=sum->getInput(other);
        need(same(convolved(silu(sum->getInput(1-other)),model.filter,width,width,taps),row));
        auto* pooled=convolved(silu(row),model.line,shape.inputs,width,1);
        need(same(convolved(silu(side),model.side,shape.inputs,width,1),pooled));
        const auto* pool=static_cast<IPoolingLayer*>(made(pooled,LayerType::kPOOLING));auto* map=pool->getInput(0);const auto map_size=map->getDimensions();
        need(pool->getPoolingType()==PoolingType::kAVERAGE && dims_are(pool->getWindowSizeNd(),{map_rows,2}) && dims_are(pool->getStrideNd(),{map_rows,2}) &&
             pool->getPaddingMode()==PaddingMode::kEXPLICIT_ROUND_DOWN && dims_are(pool->getPrePadding(),{0,0}) && dims_are(pool->getPostPadding(),{0,0}) &&
             map->getType()==DataType::kHALF && map_size.nbDims==4 && map_size.d[1]==shape.inputs && map_size.d[2]==map_rows);
        return map;
    }
private:
    bool same(ITensor* a,ITensor* b) const { return links_.source(a)==links_.source(b); }
    // Behind a change of the order of the axes.
    ITensor* turned(ITensor* tensor,std::initializer_list<int> order) const {
        auto* shuffle=static_cast<IShuffleLayer*>(made(tensor,LayerType::kSHUFFLE));const auto axes=static_cast<int>(order.size());
        need(shuffle->getNbInputs()==1 && shuffle->getReshapeDimensions().nbDims<0 && shuffle->getInput(0)->getDimensions().nbDims==axes);
        const auto first=shuffle->getFirstTranspose(),second=shuffle->getSecondTranspose();
        for(int i=0;i<axes;++i)need(first.order[second.order[i]]==order.begin()[i]);
        return shuffle->getInput(0);
    }
    // Behind a change to this shape. -1 stands for a size that is not checked,
    // because the network leaves it open.
    ITensor* reshaped(ITensor* tensor,std::initializer_list<std::int64_t> shape) const {
        auto* shuffle=static_cast<IShuffleLayer*>(made(tensor,LayerType::kSHUFFLE));const auto size=shuffle->getOutput(0)->getDimensions();
        need(keeps_order(*shuffle) && size.nbDims==static_cast<int>(shape.size()));
        for(int i=0;i<size.nbDims;++i)need(shape.begin()[i]<0 || size.d[i]==shape.begin()[i]);
        return shuffle->getInput(0);
    }
    // x*sigmoid(x). Returns x.
    ITensor* silu(ITensor* tensor) const {
        auto* product=made(tensor,ElementWiseOperation::kPROD);
        for(int k=0;k<2;++k)
            if(auto* gate=links_.maker(product->getInput(k));gate && gate->getType()==LayerType::kACTIVATION && static_cast<IActivationLayer*>(gate)->getActivationType()==ActivationType::kSIGMOID &&
               same(gate->getInput(0),product->getInput(1-k)))return product->getInput(1-k);
        throw Unexpected{};
    }
    // The input of the convolution in front of a batch normalization.
    ITensor* convolution_input(ITensor* tensor) const {
        return made(made(tensor,LayerType::kSCALE)->getInput(0),LayerType::kCONVOLUTION)->getInput(0);
    }
    // A convolution along the line and a batch normalization, which has a
    // factor and an offset for each output. More than one tap means one filter
    // per channel.
    ITensor* convolved(ITensor* tensor,gpu::Dense& dense,std::int64_t inputs,std::int64_t outputs,std::int64_t taps) const {
        const auto* scale=static_cast<IScaleLayer*>(made(tensor,LayerType::kSCALE));auto* conv=static_cast<IConvolutionLayer*>(made(scale->getInput(0),LayerType::kCONVOLUTION));
        need(is_centred(*conv,taps>1?outputs:1) && dims_are(conv->getKernelSizeNd(),{1,taps}) && dims_are(conv->getStrideNd(),{1,1}) && conv->getNbOutputMaps()==outputs &&
             scale->getMode()==ScaleMode::kCHANNEL && scale->getChannelAxis()==1);
        const auto factor=values(scale->getScale()),offset=values(scale->getShift()),power=values_or(scale->getPower(),1.F,outputs),bias=values_or(conv->getBiasWeights(),0.F,outputs);
        const auto each=static_cast<std::size_t>(taps>1?taps:inputs),count=static_cast<std::size_t>(outputs);
        dense.weights=values(conv->getKernelWeights());dense.bias.resize(count);
        need(dense.weights.size()==each*count && factor.size()==count && offset.size()==count && bias.size()==count && std::ranges::all_of(power,[](float p) { return p==1.F; }));
        for(std::size_t o=0;o<count;++o) {
            for(std::size_t i=0;i<each;++i)dense.weights[o*each+i]*=factor[o];
            dense.bias[o]=bias[o]*factor[o]+offset[o];
        }
        return conv->getInput(0);
    }
    static std::vector<float> values_or(const Weights& weights,float otherwise,std::int64_t count) {
        return weights.count?values(weights):std::vector<float>(static_cast<std::size_t>(count),otherwise);
    }
    IMatrixMultiplyLayer* product(ITensor* tensor) const {
        auto* layer=static_cast<IMatrixMultiplyLayer*>(made(tensor,LayerType::kMATRIX_MULTIPLY));
        need(layer->getOperation(0)==MatrixOperation::kNONE && layer->getOperation(1)==MatrixOperation::kNONE);return layer;
    }
    // A dense layer: a product with one row of weights per input, and a bias.
    ITensor* projected(ITensor* tensor,gpu::Dense& dense,int inputs,int outputs) const {
        const auto [sums,offset]=added(tensor,LayerType::kMATRIX_MULTIPLY);auto* layer=product(sums);const auto size=layer->getInput(1)->getDimensions();
        const auto matrix=constant(links_,layer->getInput(1));dense.bias=constant(links_,offset);
        const auto rows=static_cast<std::size_t>(inputs),columns=static_cast<std::size_t>(outputs);
        need(matrix.size()==rows*columns && dense.bias.size()==columns && size.nbDims>=2 && size.d[size.nbDims-2]==inputs && size.d[size.nbDims-1]==outputs);
        dense.weights.resize(rows*columns);
        for(std::size_t i=0;i<rows;++i)for(std::size_t o=0;o<columns;++o)dense.weights[o*rows+i]=matrix[i*columns+o];
        return layer->getInput(0);
    }
    // The summand that a dense layer made, then the tensor that goes around it.
    std::pair<ITensor*,ITensor*> shortcut(ITensor* tensor) const {
        auto* sum=made(tensor,ElementWiseOperation::kSUM);
        for(int k=0;k<2;++k)if(auto* dense=elementwise(links_.maker(sum->getInput(k)),ElementWiseOperation::kSUM))
            for(int i=0;i<2;++i)if(const auto* layer=links_.maker(dense->getInput(i));layer && layer->getType()==LayerType::kMATRIX_MULTIPLY)return {sum->getInput(k),sum->getInput(1-k)};
        throw Unexpected{};
    }
    // A tensor and a constant.
    std::pair<ITensor*,std::vector<float>> with_constant(ITensor* tensor,ElementWiseOperation operation) const {
        auto* layer=made(tensor,operation);auto found=constant(links_,layer->getInput(1));if(!found.empty())return {layer->getInput(0),std::move(found)};
        return {layer->getInput(1),constant(links_,layer->getInput(0))};
    }
    // The mean along the last axis of [images][tokens][channels].
    ITensor* mean(ITensor* tensor) const {
        auto* layer=static_cast<IReduceLayer*>(made(tensor,LayerType::kREDUCE));
        need(layer->getOperation()==ReduceOperation::kAVG && layer->getReduceAxes()==4 && layer->getKeepDimensions() && layer->getInput(0)->getDimensions().nbDims==3);
        return layer->getInput(0);
    }
    // (x-mean)/sqrt(variance+epsilon)*factor+offset. Returns x.
    ITensor* normalized(ITensor* tensor,gpu::encoder::Norm& norm,float epsilon) const {
        const auto width=static_cast<std::size_t>(tensor->getDimensions().d[tensor->getDimensions().nbDims-1]);ITensor* scaled{};ITensor* quotient{};
        std::tie(scaled,norm.offset)=with_constant(tensor,ElementWiseOperation::kSUM);
        std::tie(quotient,norm.factor)=with_constant(scaled,ElementWiseOperation::kPROD);
        need(norm.offset.size()==width && norm.factor.size()==width);
        auto* division=made(quotient,ElementWiseOperation::kDIV);auto* root=static_cast<IUnaryLayer*>(made(division->getInput(1),LayerType::kUNARY));
        need(root->getOperation()==UnaryOperation::kSQRT);
        auto* under=made(root->getInput(0),ElementWiseOperation::kSUM);const int k=scalar(links_,under->getInput(1),epsilon)?1:0;need(scalar(links_,under->getInput(k),epsilon));
        auto* square=made(mean(under->getInput(1-k)),ElementWiseOperation::kPOW);auto* centred=made(division->getInput(0),ElementWiseOperation::kSUB);auto* x=centred->getInput(0);
        need(links_.maker(square->getInput(0))==centred && scalar(links_,square->getInput(1),2.F) && same(mean(centred->getInput(1)),x));
        return x;
    }
    // An index that the network computes from constants.
    std::optional<std::int64_t> index(ITensor* tensor) const {
        auto* layer=links_.maker(tensor);if(!layer)return {};
        if(layer->getType()==LayerType::kCONSTANT) {
            const auto weights=static_cast<IConstantLayer*>(layer)->getWeights();if(weights.count!=1)return {};
            if(weights.type==DataType::kINT64)return *static_cast<const std::int64_t*>(weights.values);
            if(weights.type==DataType::kINT32)return *static_cast<const std::int32_t*>(weights.values);
            return {};
        }
        if(layer->getType()!=LayerType::kELEMENTWISE)return {};
        const auto a=index(layer->getInput(0)),b=index(layer->getInput(1));if(!a || !b)return {};
        switch(static_cast<IElementWiseLayer*>(layer)->getOperation()) {
        case ElementWiseOperation::kSUM:return *a+*b;
        case ElementWiseOperation::kSUB:return *a-*b;
        case ElementWiseOperation::kPROD:return *a* *b;
        case ElementWiseOperation::kMIN:return std::min(*a,*b);
        case ElementWiseOperation::kMAX:return std::max(*a,*b);
        default:return {};
        }
    }
    // One of the three parts of what an attention starts with.
    ITensor* part(ITensor* tensor,std::int64_t expected) const {
        auto* slice=static_cast<ISliceLayer*>(made(made(tensor,LayerType::kSQUEEZE)->getInput(0),LayerType::kSLICE));
        const auto from=slice->getInput(0)->getDimensions(),to=slice->getOutput(0)->getDimensions();
        need(from.nbDims==5 && from.d[0]==3 && to.nbDims==5 && to.d[0]==1 && slice->getNbInputs()>1 && index(slice->getInput(1))==expected);
        return slice->getInput(0);
    }
    ITensor* attention(ITensor* tensor,gpu::encoder::Block& block,int width) const {
        using gpu::encoder::heads;const int own=width/heads;
        auto* mixed=product(turned(reshaped(tensor,{-1,-1,width}),{0,2,1,3}));
        auto* shares=static_cast<ISoftMaxLayer*>(made(reshaped(mixed->getInput(0),{-1,heads,-1,-1}),LayerType::kSOFTMAX));need(shares->getAxes()==2);
        auto* scores=product(reshaped(shares->getInput(0),{-1,-1}));
        const auto [queries,scale]=with_constant(reshaped(scores->getInput(0),{-1,heads,-1,own}),ElementWiseOperation::kPROD);need(scale.size()==1);block.scale=scale[0];
        auto* all=part(queries,0);need(part(turned(scores->getInput(1),{0,1,3,2}),1)==all && part(mixed->getInput(1),2)==all);
        return projected(reshaped(turned(all,{2,0,3,1,4}),{-1,-1,3,heads,own}),block.offer,width,3*width);
    }
};
// Works on a network that has its class head already.
int text_encoder(INetworkDefinition& net,Storage& storage) {
    const Links links(net);auto* head=links.made_by(net.getOutput(0));if(!head || head->getType()!=LayerType::kPLUGIN_V3)return 0;
    auto* features=head->getInput(0);gpu::encoder::Model model;ITensor* map{};
    try { map=EncoderReader(links).read(features,model); }
    catch(const EncoderReader::Unexpected&) { return 0; }
    auto packed=gpu::encoder::pack(model,to_half);const auto count=static_cast<std::int64_t>(packed.size());
    ITensor* inputs[]{map,net.addConstant(Dims{1,{count}},hold(storage,std::move(packed)))->getOutput(0)};
    const auto plugin=std::make_unique<TextEncoder>();auto* fresh=net.addPluginV3(inputs,2,nullptr,0,*plugin);
    if(!fresh)throw std::runtime_error("Could not add the last OCR layers.");
    links.replace(features,fresh->getOutput(0));return 1;
}
} // namespace

void register_creators(IPluginRegistry& registry) {
    static Creator<Stem> stem_creator;static Creator<BackboneUnit> unit_creator;static Creator<PyramidHead> pyramid_creator;static Creator<TinyHead> tiny_creator;
    static Creator<TextEncoder> encoder_creator;static Creator<ClassHead> head_creator;
    if(!registry.registerCreator(stem_creator,space_name) || !registry.registerCreator(unit_creator,space_name) ||
       !registry.registerCreator(pyramid_creator,space_name) || !registry.registerCreator(tiny_creator,space_name) ||
       !registry.registerCreator(encoder_creator,space_name) || !registry.registerCreator(head_creator,space_name))
        throw std::runtime_error("The OCR model operations could not be registered.");
}
Changes apply(INetworkDefinition& network,Storage& storage) {
    Changes done;
    done.merged=merge_branches(network,storage);
    done.detector_heads=detector_head<PyramidReader,PyramidHead>(network,storage)+detector_head<TinyReader,TinyHead>(network,storage);
    done.gelu=native_gelu(network);
    done.stems=image_stem(network,storage);
    std::tie(done.units,done.mixed)=backbone_units(network,storage);
    done.class_heads=class_head(network,storage);
    done.encoders=text_encoder(network,storage);
    return done;
}
} // namespace okuread::prototype::model_plugins
