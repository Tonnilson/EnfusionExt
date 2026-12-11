// Ported from https://github.com/intercept/interceptAR (src/common/Types/EnfusionContainers.ixx, commit b28a1e4).
// Licensed under the Arma Public License Share Alike, see LICENSE.md next to this file.
// Changes: C++ module turned into a header.
#pragma once

#include <cstdint>
#include <span>

//#include "interceptTypes.hpp"
//#include <span>

template <typename Type>
class ENF_Array {
public:
    Type* data;
    uint32_t bufferSize;
    uint32_t size;


    auto AsSpan() const {
        return std::span(data, size);
    }
};
