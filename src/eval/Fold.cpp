#include "eval/Fold.h"

#include <algorithm>
#include <cmath>

namespace faustlens {

int32_t ToInt(double x) {
    if (std::isnan(x)) return 0;
    return int32_t(std::min(2147483647.0, std::max(x, -2147483648.0)));
}

} // namespace faustlens
