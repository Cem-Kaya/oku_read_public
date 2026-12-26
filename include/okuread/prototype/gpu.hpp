#pragma once
// Experimental one-shot sampler ABI. This is not the accepted production S11
// interface; qualification and limitations are recorded in decision 0003.
#include <okuread/prototype/ocr_types.hpp>
#include <cuda_runtime_api.h>

namespace okuread::prototype::gpu {
inline constexpr int abi_version=2;
struct Image {
    cudaSurfaceObject_t surface{};
    int width{},height{},fp16{};
    float white_nits{80};
    const Region* privacy{};
    int privacy_count{};
};
void SlotBorder(const float* map,int w,int h,int sw,int sh,Region slot,int edges,int* touched,cudaStream_t stream);
void SlotBorders(const float* map,int w,int h,int sw,int sh,const SlotBorderRequest* slots,int count,int* touched,cudaStream_t stream);
void TallComponents(const float* map,int w,int h,int sw,int sh,DetectorRegion region,float threshold,int height,int* labels,Region* bounds,int* count,Region* regions,int capacity,cudaStream_t stream);
// Reads TallComponents' labels/bounds for the same tile (stream ordered) and
// writes each whole component's source height into heights[row*columns+col]
// for every covered 32-px source cell by atomic minimum. Components shorter
// than `floor` source px are not height evidence (0 keeps every component).
void ProposalHeights(const int* labels,const Region* bounds,int w,int h,int sw,int sh,DetectorRegion region,int image_height,int columns,int rows,int floor,int* heights,cudaStream_t stream);
void CropBorder(const float* map,int w,int h,int edges,int* touched,cudaStream_t stream);
void ProposalUnion(const Region* regions,int count,int columns,int rows,int dilation,int* cells,cudaStream_t stream);
void ProbabilityGate(const float* map,int w,int h,int sw,int sh,DetectorRegion region,float threshold,int* count,Region* regions,int capacity,cudaStream_t stream);
// Samples source into the slot at detector scale 1 or 2 (slot extent = scale x source).
void AtlasSlot(Image image,Region source,Region slot,float* output,int width,int height,cudaStream_t stream,int scale=2);
// One launch for count<=slot_border_capacity non-overlapping slots; first_block is the
// running sum of ceil(atlas area/256) and blocks the total.
void AtlasSlots(Image image,const AtlasSlotRequest* slots,int count,int blocks,float* output,int width,int height,cudaStream_t stream);
void TextGate(Image image,int contrast,int density,int* count,int* cells,int capacity,cudaStream_t stream);
void ClockLoad(float* data,int count,int mode,cudaStream_t stream);
void Normalize(Image image,DetectorRegion region,float* output,int out_width,int out_height,cudaStream_t stream,int divisor=1);
void NormalizeWindows(Image image,const WindowSheet& sheet,float* output,int out_width,int out_height,cudaStream_t stream);
void Detect(const float* map,int width,int height,int source_width,int source_height,int* labels,
    Component* components,Quad* quads,DetectionStatus* status,cudaStream_t stream,int* ribbon_offsets=nullptr,cudaEvent_t* checkpoints=nullptr);
void RectifyBatch(Image image,const Quad* quads,int first,int samples,float* output,int width,cudaStream_t stream,bool normalize_labels=false);
// Enable recover_spaces only when the last class is a literal space. compact:
// probabilities holds class_scores values per timestep (model_ops.hpp).
void DecodeBatch(const float* probabilities,int samples,int steps,int classes,const Quad* quads,int first,
    int crop_width,int* ids,float* scores,Token* tokens,int* counts,cudaStream_t stream,bool recover_spaces=false,bool compact=false);
void RectifyPacked(Image image,const Quad* quads,const PackLayout& layout,float* output,cudaStream_t stream,bool normalize_labels=false);
// Per-slot CTC over the slot's own timestep span; tokens of row r slot k are
// written at tokens[r*steps+span start], positions relative to that start.
// counts[k] is the slot's token count (-1 for a non-finite row) and
// counts[slots+k] the non-blank timesteps between slot k and the next slot.
void DecodePacked(const float* probabilities,int steps,int classes,const PackLayout& layout,
    int* ids,float* scores,Token* tokens,int* counts,cudaStream_t stream,bool recover_spaces=false,bool compact=false);
void LineColors(Image image,const Quad* words,int count,Colors* colors,cudaStream_t stream);
void InkFits(Image image,const Quad* search,const Quad* detected,int count,const Colors* colors,OrientedFit* fits,cudaStream_t stream,unsigned* pool=nullptr);
void FinishInkFits(Image image,const Quad* boxes,int count,Colors* colors,OrientedFit* fits,unsigned* pool,cudaStream_t stream);
// Outlined display text. colors[i] is the word's palette with the light fill
// as foreground. On entry io[i] is the least height (source pixels) of a fill;
// on return it is how many light regions at least that tall the dark ink of
// frames[i] encloses, sampled on at most 6,400 cells (0 when not measurable).
void OutlineFills(Image image,const Quad* frames,const Colors* colors,int count,int* io,cudaStream_t stream);
// Paper flatness around a word (decision 0026). boxes[i].xy[0..3] is the drawn box
// (left, top, right, bottom; whole pixels). On return io[i].valid is the paper spread
// (0..254) against io[i].background, or 255 when it could not be measured.
void PaperRings(Image image,const Quad* boxes,int count,Colors* io,cudaStream_t stream);
void InkMasks(Image image,const InkMaskRequest* requests,int count,const Colors* colors,unsigned char* state,unsigned char* output,cudaStream_t stream,const unsigned* pool=nullptr);
// Round 9: the per-pixel fill, after InkMasks on the same stream and before the
// one wait: for the requests whose record asks for it (header byte 6), one
// colour per masked pixel, 3 bytes RGB in raster order of the masked pixels.
// colors: the palettes InkMasks read (round 10: a sample beyond the drawn box
// that looks like the word's ink or outline is not taken as paper).
// offsets[i] gets where request i's fill starts in packed (request order, -1
// when none or past capacity bytes). bands: the tallest request's height / 4,
// rounded up. At most 4,096 requests.
void InkFills(Image image,const InkMaskRequest* requests,int count,int bands,const Colors* colors,const unsigned char* output,int* offsets,unsigned char* packed,int capacity,cudaStream_t stream);
}
