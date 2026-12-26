// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Grayhill 3K's EDS as a constant expression. Costly to include, see
// canopen/embedded_eds.h; grayhill_eds.h has it for a program that only needs
// it at run time.
#pragma once

#include "canopen/embedded_eds.h"

namespace grayhill_eds
{

// #embed in C++ is an extension before C++26; clang says so, GCC does not.
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc23-extensions"
#endif
inline constexpr char kFile[] = {
#embed "DS401_3K_C.eds"
};
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

inline constexpr const auto& kDevice = canopen::embedded_eds<kFile>;

} // namespace grayhill_eds
