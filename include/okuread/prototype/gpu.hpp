#pragma once
// Experimental one-shot sampler ABI. This is not the accepted production S11
// interface; qualification and limitations are recorded in decision 0003.
#include "letter_bands.hpp"
#include <cuda_runtime_api.h>
#include <cstddef>
#include <type_traits>
#include <okuread/prototype/ribbon.hpp>

namespace okuread::prototype::gpu {
inline constexpr int abi_version=2, detection_capacity=128, recognition_batch=8;
inline constexpr int strict_foreground_fit=8; // InkFits search metadata only; ABI unchanged.
inline constexpr int foreground_band_fit=16; // Explicit retry of complete UnanchoredInk fits only.
inline constexpr int peripheral_scene_fit=32; // Final bounded retry; requires both flags above.
inline constexpr int no_detached_ink_fit=64; // Literal ASCII glyphs with no detached marks.
inline constexpr int test_skip_outline_palette=128; // Private failure-path fixture only.
inline constexpr int tracked_letter_fit=1<<22; // Measure individual capitals on a recovered label.
// Polarity retry only (requires both band flags): the ink is the white fill
// inside a dark letter outline, so picture patches of other colours touching
// the letters never veto the fit. Bounds still come from fill-coloured cells.
inline constexpr int outline_fill_fit=1<<28;
struct Region { int x{},y{},width{},height{}; };
// Exact scaled detector coordinates from tile_screen, including odd origins.
// Privacy rectangles remain in original source pixels.
struct DetectorRegion { Region scaled;int scale{1}; };
struct Image {
    cudaSurfaceObject_t surface{};
    int width{},height{},fp16{};
    float white_nits{80};
    const Region* privacy{};
    int privacy_count{};
};
struct Quad {
    float xy[8]{};
    float score{};
    // Detector-stage bit 4 preserves straight eligibility across ribbon scoring;
    // the host consumes/clears it before internal recognition-window bits 1/2.
    int validWidth{},internalEdges{},componentRoot{-1};
    // The low byte retains the original edge flags. Only synthetic
    // recognition alternatives encode a count of upright glyphs above it.
    static constexpr int stack_cell_unit=256;
    ribbon::Geometry ribbon;
};
struct Colors { int foreground[3]{},background[3]{255,255,255};int valid{};int outline[3]{};int has_outline{};int outline_width{}; };
struct OrientedInk { double ox{},oy{},ux{},uy{},vx{},vy{},width{},height{},detectedWidth{};int detached{};double warpX{},warpY{}; };
inline constexpr int kOrientedInkMaxPropagationPasses=256;
enum class OrientedFitReason:int { InvalidInput,Incomplete,UnanchoredInk,TooFewSamples,AmbiguousBands,ShrinkGuard,Fitted };
// Device-only two-bit geometry evidence. Offsets address a bounded per-read
// arena, and survive speculative/retry selection without moving any pixels.
struct SavedInkTile { OrientedInk frame;int left,top,width,height,columns,step,flags,display; };
inline constexpr std::size_t fit_mask_pool_bytes=4u*1024*1024;
struct OrientedFit { double u0{},u1{},v0{},v1{};int fitted{},propagationPasses{},propagationComplete{};OrientedFitReason reason{OrientedFitReason::InvalidInput};int inkArea{},inkEdges{},sampleStep{};LetterBands letters{};unsigned coreRgb{},rimRgb{};int maskOffset{-1}; };
struct Token { int id{},first{},last{};float confidence{}; };
struct DetectionStatus { int eligible{},invalid_probability{},above_threshold{};float maximum{}; };
struct Component {
    int n{};
    float score{};
    long long x{},y{},xx{},yy{},xy{};
    float c{},s{},u0{},u1{},v0{},v1{};
    int reserved{};
};
static_assert(std::is_standard_layout_v<Quad> && sizeof(ribbon::Geometry)==144 && sizeof(Quad)==192 && offsetof(Quad,ribbon)==48 && offsetof(Quad,componentRoot)==44);
static_assert(sizeof(Token)==16 && sizeof(Component)==80);
inline constexpr int slot_border_capacity=1024;
struct SlotBorderRequest { Region slot;int edges{}; };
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
struct AtlasSlotRequest { Region source,atlas;int scale{},first_block{}; };
void AtlasSlots(Image image,const AtlasSlotRequest* slots,int count,int blocks,float* output,int width,int height,cudaStream_t stream);
void TextGate(Image image,int contrast,int density,int* count,int* cells,int capacity,cudaStream_t stream);
void ClockLoad(float* data,int count,int mode,cudaStream_t stream);
void Normalize(Image image,DetectorRegion region,float* output,int out_width,int out_height,cudaStream_t stream,int divisor=1);
// Several page windows in one detector tensor: each slot holds `columns` x
// `rows` detector pixels read from (source_x, source_y) at 1/divisor of the
// source, as Normalize reads one region; every other pixel is white. Slots
// must not overlap.
struct WindowSlot { int source_x{},source_y{},x{},y{},columns{},rows{},divisor{1}; };
inline constexpr int window_slot_capacity=8;
struct WindowSheet { int count{};WindowSlot slot[window_slot_capacity]{}; };
void NormalizeWindows(Image image,const WindowSheet& sheet,float* output,int out_width,int out_height,cudaStream_t stream);
void Detect(const float* map,int width,int height,int source_width,int source_height,int* labels,
    Component* components,Quad* quads,DetectionStatus* status,cudaStream_t stream,int* ribbon_offsets=nullptr,cudaEvent_t* checkpoints=nullptr);
void RectifyBatch(Image image,const Quad* quads,int first,int samples,float* output,int width,cudaStream_t stream,bool normalize_labels=false);
// Enable recover_spaces only when the last class is a literal space.
void DecodeBatch(const float* probabilities,int samples,int steps,int classes,const Quad* quads,int first,
    int crop_width,int* ids,float* scores,Token* tokens,int* counts,cudaStream_t stream,bool recover_spaces=false);
// Several rectified crops share one W1024 recognizer row. Each slot keeps its
// crop's unchanged rectified columns at an 8-pixel-aligned offset; every other
// column is the same normalized grey padding as RectifyBatch. Slots are sorted
// by row, then offset; rowFirst[r]..rowFirst[r+1] indexes row r's slots.
struct PackSlot { int crop{},row{},offset{},width{}; };
inline constexpr int pack_capacity=128,pack_width=1024;
struct PackLayout { int rows{},slots{};int rowFirst[recognition_batch+1]{};PackSlot slot[pack_capacity]{}; };
static_assert(sizeof(PackLayout)<=4096,"Packed layouts travel as kernel parameters.");
void RectifyPacked(Image image,const Quad* quads,const PackLayout& layout,float* output,cudaStream_t stream,bool normalize_labels=false);
// Per-slot CTC over the slot's own timestep span; tokens of row r slot k are
// written at tokens[r*steps+span start], positions relative to that start.
// counts[k] is the slot's token count (-1 for a non-finite row) and
// counts[slots+k] the non-blank timesteps between slot k and the next slot.
void DecodePacked(const float* probabilities,int steps,int classes,const PackLayout& layout,
    int* ids,float* scores,Token* tokens,int* counts,cudaStream_t stream,bool recover_spaces=false);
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
// Round 8, decision 0026 amended: the seeded ink mask of one word (x, y, width,
// height in image pixels: round 9, the drawn box padded by a few pixels).
// colors indexes the word's measured palette. state: one scratch byte per
// rectangle pixel from state; output: the InkCover record (ink_cover.hpp:
// 20-byte header, mask bits, background grid of cell-sized squares) from
// output. Round 9: inner* is the drawn box inside the rectangle (width 0: the
// whole rectangle); flatLimit, when not -1, means the paper ring ran first on
// this stream and its spread at most this is flat paper. Header byte 6 is 1
// when the paper is not flat and the cover wants a per-pixel fill (InkFills).
// The host bounds every offset and size.
// maskOffset (flood-fill Astra): the selected fit's saved tile in the fit mask
// pool, -1 when none; its core plane is projected into this rectangle.
struct InkMaskRequest { int x{},y{},width{},height{},cell{},state{},output{},colors{},maskOffset{-1},
                        innerX{},innerY{},innerWidth{},innerHeight{},flatLimit{-1}; };
static_assert(sizeof(InkMaskRequest)==56);
inline constexpr int ink_mask_max_cells=1024,ink_mask_header=20,ink_mask_max_side=8192;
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
