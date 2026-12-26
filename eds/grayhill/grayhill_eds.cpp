// SPDX-License-Identifier: GPL-3.0-or-later
#include "grayhill_eds.h"

#include "canopen/eds_parser.h"
#include "grayhill_eds_constexpr.h"

namespace grayhill_eds
{

// What makes this file fail to compile if the EDS is bad.
static_assert(kDevice.deviceInfo.vendorNumber == 0x0307);

canopen::ObjectDictionary dictionary()
{
    return std::move(canopen::parse_eds({ kFile, sizeof kFile }).od);
}

} // namespace grayhill_eds
