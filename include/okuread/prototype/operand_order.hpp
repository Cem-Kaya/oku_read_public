#pragma once
// Where the outputs of tensor core products go. A tile is eight outputs; lane
// pair t of a warp holds outputs 2t and 2t+1 of each of its tiles.

namespace okuread::prototype::gpu {
// The channel that output 2*pair of tile `tile` is stored as. Tiles come in
// groups of 4, 2 and 1, so that the four lanes of a pixel store whole memory
// sectors.
constexpr int output_at(int tiles,int tile,int pair) noexcept {
    int start=0;
    while(true) {
        const int size=tiles-start>=4?4:tiles-start>=2?2:1;
        if(tile<start+size)return start*8+pair*size*2+(tile-start)*2;
        start+=size;
    }
}
}
