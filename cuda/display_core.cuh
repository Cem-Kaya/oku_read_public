#pragma once

namespace okuread::prototype::gpu {

// One block per fitted display word. Four bit planes reuse the retired row
// histogram (at most 32768 bits per plane). Each warp writes whole words.
template<class Sample, class Retained>
__device__ bool grow_display_core(int width, int height, const Colors& colors,
                                  Sample sample, Retained retained, unsigned* scratch,
                                  unsigned char* cells, int stride, OrientedFit& fit)
{
    const int size = width * height, words = (size + 31) / 32;
    auto* allowed = scratch;
    auto* active = allowed + words;
    auto* next = active + words;
    auto* seeds_plane = next + words;
    const int t = threadIdx.x, lane = t & 31;
    __shared__ int stats[10];
    if (t < 10) stats[t] = 0;
    __syncthreads();

    int prior = 0, seeds = 0, rgb[3]{};
    for (int base = 0; base < words * 32; base += blockDim.x) {
        const int k = base + t;
        bool seed = false, is_near = false;
        if (k < size) {
            const int x = k % width, y = k / width;
            const bool anchored = retained(x,y);
            prior += anchored;
            const auto px = sample(x,y);
            if (px) {
                int df = 0, db = 0, dr = 0;
                for (int ch = 0; ch < 3; ++ch) {
                    const int v = px[2-ch];
                    df = max(df, abs(v - colors.foreground[ch]));
                    db = max(db, abs(v - colors.background[ch]));
                    dr = max(dr, abs(v - colors.outline[ch]));
                }
                // Compare to the original seed palette on every pass, so a
                // sequence of small colour steps cannot walk into a gradient.
                is_near = df <= 76 && df + 8 < db && (!colors.has_outline || df + 8 < dr);
                seed = anchored && is_near && df <= 22;
                if (seed) {
                    ++seeds;
                    for (int ch = 0; ch < 3; ++ch) rgb[ch] += px[2-ch];
                }
            }
        }
        const unsigned strong = __ballot_sync(0xffffffffu, seed);
        const unsigned weak = __ballot_sync(0xffffffffu, is_near);
        if (!lane && k < size) { seeds_plane[k/32] = active[k/32] = strong; allowed[k/32] = weak; }
    }
    const auto sum = [&](int value, int slot) {
        for (int d = 16; d; d >>= 1) value += __shfl_down_sync(0xffffffffu,value,d);
        if (!lane) atomicAdd(stats + slot,value);
    };
    sum(prior,0);
    sum(seeds,1);
    for (int ch=0; ch<3; ++ch) sum(rgb[ch],2+ch);
    __syncthreads();
    if (stats[1] < 8 || stats[1] * 5 < stats[0]) return false;

    const auto bit = [](const unsigned* plane, int k) { return (plane[k/32] >> (k%32)) & 1u; };
    // Four cardinal steps, bounded by both the fitted rectangle and palette.
    for (int pass = 0; pass < 4; ++pass) {
        for (int base = 0; base < words * 32; base += blockDim.x) {
            const int k = base + t;
            bool on = false;
            if (k < size && bit(allowed,k)) {
                const int x = k % width;
                on = bit(active,k) || (x && bit(active,k-1)) ||
                     (x+1 < width && bit(active,k+1)) || (k >= width && bit(active,k-width)) ||
                     (k+width < size && bit(active,k+width));
            }
            const auto reached = __ballot_sync(0xffffffffu,on);
            if (!lane && k < size) next[k/32] = reached;
        }
        __syncthreads();
        auto* tmp = active; active = next; next = tmp;
    }
    int area = 0;
    for (int w=t; w<words; w+=blockDim.x) area += __popc(active[w]);
    sum(area,5);
    __syncthreads();
    if (stats[5]*3 < stats[0] || stats[5]*2 > 3*stats[0] || stats[5]*4 > size*3)
        return false;

    int rim = 0, rim_rgb[3]{};
    for (int k=t; k<size; k+=blockDim.x) {
        const int x=k%width, y=k/width;
        const bool core=bit(active,k);
        cells[y*stride+x]=unsigned(core) | (bit(seeds_plane,k)<<1);
        if (core || !colors.has_outline) continue;
        const bool border=(x && bit(active,k-1)) || (x+1<width && bit(active,k+1)) ||
                          (y && bit(active,k-width)) || (y+1<height && bit(active,k+width));
        if (!border) continue;
        const auto px=sample(x,y);
        int distance=0;
        if (!px) continue;
        for (int ch=0; ch<3; ++ch) distance=max(distance,abs(int(px[2-ch])-colors.outline[ch]));
        if (distance>40) continue;
        ++rim;
        for (int ch=0; ch<3; ++ch) rim_rgb[ch]+=px[2-ch];
    }
    sum(rim,6);
    for (int ch=0; ch<3; ++ch) sum(rim_rgb[ch],7+ch);
    __syncthreads();
    if (!t) {
        const auto packed = [&](int n,int first) {
            unsigned rgb24=0;
            for (int ch=0; ch<3; ++ch) rgb24=(rgb24<<8) | unsigned((stats[first+ch]+n/2)/n);
            return 0x1000000u | rgb24;
        };
        fit.coreRgb=packed(stats[1],2);
        if (stats[6]>=8) fit.rimRgb=packed(stats[6],7);
    }
    return true;
}
}
