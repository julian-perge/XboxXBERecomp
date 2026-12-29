#pragma once
#include <cstdint>
#include <vector>

#include "app/app.h"

namespace app {

bool DecodeTitleImage(const std::vector<uint8_t>& xbe, Picture& out);

}  // namespace app
