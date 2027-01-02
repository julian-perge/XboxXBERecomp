#pragma once
#include <cstdint>

namespace dsound {

bool StreamPlaying(uint32_t stream);
void StopStream(uint32_t stream);

}
