#pragma once
// CUDA-free OCR geometry, stage encoding, packing, and fit data structures
// shared across Windows CUDA/TensorRT, Linux Vulkan/ncnn, and portable CPU
// policy tests. Must remain C++20-compatible for nvcc compilation.
#include "letter_bands.hpp"
#include <cstddef>
#include <type_traits>
#include <okuread/prototype/ribbon.hpp>

namespace okuread::prototype::gpu {
inline constexpr int detection_capacity=128, recognition_batch=8;
// A batch of one or two rows takes about a third of a full one's time.
inline constexpr int short_batch=2,half_batch=4;
// Small reads sixteen rows in about half again the time of eight.
inline constexpr int small_batch=16;
// Tiles of one proposer call: at most this many, and at most as many pixels as
// proposal_tiles full tiles. More no longer fit the GPU's cache and run slower.
inline constexpr int proposal_batch=8,proposal_tiles=4;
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
// One source pixel is scale/divisor detector pixels.
struct DetectorRegion {
    Region scaled;int scale{1};int divisor{1};
    // Detector pixels along a source axis of n pixels.
    [[nodiscard]] int extent(int n) const noexcept { return (n*scale+divisor-1)/divisor; }
};
// Only one stage owns a quad at a time. A scoped representation prevents
// accidental integer tests, shifts and assignments without changing the ABI.
enum class QuadEncoding : int {};
struct Quad {
    float xy[8]{};
    float score{};
    int validWidth{};
    QuadEncoding encoding{};
    int componentRoot{-1};
    ribbon::Geometry ribbon;
};
static_assert(offsetof(Quad,encoding)==40 && std::is_trivially_copyable_v<Quad>);
#if defined(__CUDACC__)
#define OKUREAD_QUAD_HD __host__ __device__
#else
#define OKUREAD_QUAD_HD
#endif
// For cache identity and bitwise comparisons only. Stage logic uses the
// detector, recognition or search accessors below.
OKUREAD_QUAD_HD inline int EncodingBits(const Quad& q) { return static_cast<int>(q.encoding); }
inline constexpr int detector_straight_eligible=4;
inline constexpr int stack_cell_unit=1<<8;
inline constexpr int window_cut_left=1,window_cut_right=2,window_cut_edges=window_cut_left|window_cut_right;
// A simple letter run (letter_bands.hpp, at most LetterBands::capacity glyphs):
// its glyph count, the 1-based position of one apostrophe (0: none) and a
// final exclamation mark.
inline constexpr int search_letter_count_shift=8,search_letter_count_mask=255;
inline constexpr int search_raised_mark_shift=16,search_raised_mark_mask=31;
inline constexpr int search_final_bang_fit=1<<21;
static_assert(int(LetterBands::capacity)<=search_letter_count_mask && int(LetterBands::capacity)<=search_raised_mark_mask);
// Detector stage.
OKUREAD_QUAD_HD inline void SetDetectorEligibility(Quad& q,bool straight) { q.encoding=QuadEncoding{straight?detector_straight_eligible:0}; }
OKUREAD_QUAD_HD inline bool StraightEligible(const Quad& q) { return (EncodingBits(q)&detector_straight_eligible)!=0; }
// Ends whichever encoding the quad carries before it enters another stage.
OKUREAD_QUAD_HD inline void ClearStageEncoding(Quad& q) { q.encoding=QuadEncoding{0}; }
// Recognition windows: whole means neither cut nor stacked.
OKUREAD_QUAD_HD inline bool WholeWindow(const Quad& q) { return q.encoding==QuadEncoding{}; }
OKUREAD_QUAD_HD inline int CutEdges(const Quad& q) { return EncodingBits(q)&window_cut_edges; }
OKUREAD_QUAD_HD inline void SetCutEdges(Quad& q,bool left,bool right) {
    q.encoding=QuadEncoding{(left?window_cut_left:0)|(right?window_cut_right:0)};
}
OKUREAD_QUAD_HD inline int StackCells(const Quad& q) { return EncodingBits(q)/stack_cell_unit; }
OKUREAD_QUAD_HD inline void SetStackCells(Quad& q,int cells) { q.encoding=QuadEncoding{cells*stack_cell_unit}; }
// Contrast normalization is independent of left/right cuts. A split line
// keeps its original geometry, but still benefits from neutral-background
// sampling. Curves and synthetic upright-letter stacks keep their RGB.
OKUREAD_QUAD_HD inline bool CanNormalizeLabel(const Quad& q) {
    constexpr float maximum_height=22.F;
    if(q.ribbon.valid || q.ribbon.unsupported || StackCells(q))return false;
    const float dx=q.xy[6]-q.xy[0],dy=q.xy[7]-q.xy[1];
    return dx*dx+dy*dy<=maximum_height*maximum_height;
}
// Ink-fit search.
OKUREAD_QUAD_HD inline int SearchFlags(const Quad& q) { return EncodingBits(q); }
OKUREAD_QUAD_HD inline void SetSearchFlags(Quad& q,int flags) { q.encoding=QuadEncoding{flags}; }
OKUREAD_QUAD_HD inline void AddSearchFlags(Quad& q,int flags) { SetSearchFlags(q,SearchFlags(q)|flags); }
OKUREAD_QUAD_HD constexpr bool HasSearchFlag(int flags,int flag) { return (flags&flag)!=0; }
OKUREAD_QUAD_HD inline bool HasSearchFlag(const Quad& q,int flag) { return HasSearchFlag(EncodingBits(q),flag); }
OKUREAD_QUAD_HD constexpr int LetterRunFlags(int letters,int raised_mark,bool final_bang) {
    return (letters<<search_letter_count_shift)|(raised_mark<<search_raised_mark_shift)|(final_bang?search_final_bang_fit:0);
}
OKUREAD_QUAD_HD constexpr int SearchLetterCount(int flags) { return (flags>>search_letter_count_shift)&search_letter_count_mask; }
OKUREAD_QUAD_HD constexpr unsigned SearchRaisedMark(int flags) {
    return (static_cast<unsigned>(flags)>>search_raised_mark_shift)&unsigned(search_raised_mark_mask);
}
OKUREAD_QUAD_HD constexpr bool SearchFinalBang(int flags) { return HasSearchFlag(flags,search_final_bang_fit); }
// Every stage's fields stay disjoint from the others it can meet.
static_assert((detector_straight_eligible&window_cut_edges)==0 && window_cut_edges<stack_cell_unit);
static_assert(((strict_foreground_fit|foreground_band_fit|peripheral_scene_fit|no_detached_ink_fit|test_skip_outline_palette)&
               (search_letter_count_mask<<search_letter_count_shift))==0);
static_assert(((tracked_letter_fit|outline_fill_fit|search_final_bang_fit)&
               ((search_letter_count_mask<<search_letter_count_shift)|(search_raised_mark_mask<<search_raised_mark_shift)))==0 &&
              (search_final_bang_fit&(tracked_letter_fit|outline_fill_fit))==0);
static_assert(LetterRunFlags(16,16,true)==(16<<8|16<<16|1<<21) && SearchLetterCount(LetterRunFlags(16,16,true)|outline_fill_fit)==16 &&
              SearchRaisedMark(LetterRunFlags(5,3,false)|tracked_letter_fit)==3 && SearchFinalBang(LetterRunFlags(2,0,true)) &&
              !SearchFinalBang(LetterRunFlags(16,16,false)|tracked_letter_fit|outline_fill_fit));
#undef OKUREAD_QUAD_HD
struct Colors { int foreground[3]{},background[3]{255,255,255};int valid{};int outline[3]{};int has_outline{};int outline_width{}; };
struct OrientedInk { double ox{},oy{},ux{},uy{},vx{},vy{},width{},height{},detectedWidth{};int detached{};double warpX{},warpY{}; };
inline constexpr int kOrientedInkMaxPropagationPasses=256;
enum class OrientedFitReason:int { InvalidInput,Incomplete,UnanchoredInk,TooFewSamples,AmbiguousBands,ShrinkGuard,Fitted };
inline constexpr std::size_t oriented_fit_reason_count=static_cast<std::size_t>(OrientedFitReason::Fitted)+1;
static_assert(oriented_fit_reason_count==7);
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
static_assert(sizeof(Token)==16 && sizeof(Component)==80 && sizeof(DetectionStatus)==16);
static_assert(sizeof(Region)==16 && sizeof(DetectorRegion)==24 && sizeof(Colors)==48);
static_assert(sizeof(OrientedInk)==96 && sizeof(SavedInkTile)==128 && sizeof(OrientedFit)==144);
inline constexpr int slot_border_capacity=1024;
struct SlotBorderRequest { Region slot;int edges{}; };
struct AtlasSlotRequest { Region source,atlas;int scale{},first_block{}; };
static_assert(sizeof(SlotBorderRequest)==20 && sizeof(AtlasSlotRequest)==40);
// Several page windows in one detector tensor: each slot holds `columns` x
// `rows` detector pixels read from (source_x, source_y) at 1/divisor of the
// source, as Normalize reads one region; every other pixel is white. Slots
// must not overlap.
struct WindowSlot { int source_x{},source_y{},x{},y{},columns{},rows{},divisor{1}; };
inline constexpr int window_slot_capacity=8;
struct WindowSheet { int count{};WindowSlot slot[window_slot_capacity]{}; };
static_assert(sizeof(WindowSlot)==28 && sizeof(WindowSheet)==228);
// Several rectified crops share one W1024 recognizer row. Each slot keeps its
// crop's unchanged rectified columns at an 8-pixel-aligned offset; every other
// column is the same normalized grey padding as RectifyBatch. Slots are sorted
// by row, then offset; rowFirst[r]..rowFirst[r+1] indexes row r's slots.
struct PackSlot { int crop{},row{},offset{},width{}; };
inline constexpr int pack_capacity=128,pack_width=1024;
// Packed batches that can be on their way at once. Each has its own host buffers.
inline constexpr int queued_batches=8;
struct PackLayout { int rows{},slots{};int rowFirst[recognition_batch+1]{};PackSlot slot[pack_capacity]{}; };
static_assert(sizeof(PackSlot)==16 && sizeof(PackLayout)<=4096,"Packed layouts travel as kernel parameters.");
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
}
