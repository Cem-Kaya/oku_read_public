#pragma once
#include <vector>

namespace okuread::prototype::gpu {
// A layer in the order of the model file: [outputs][inputs][height][width].
struct Dense { std::vector<float> weights,bias; };
}
