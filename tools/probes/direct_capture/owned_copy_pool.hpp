#pragma once
#include <d3d11.h>

// Research fixture, not the accepted production capture/sampler ABI. No HWND,
// WGC session, input, captured pixel readback or persistent image is involved.
bool owned_copy_pool_probe(ID3D11Device* device);
