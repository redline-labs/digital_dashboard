// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "canopen/eds_ast.h"

namespace grayhill_eds
{

// The object dictionary from DS401_3K_C.eds, which is built in: there is no
// file to find, and one that did not read clean would not have compiled.
canopen::ObjectDictionary dictionary();

} // namespace grayhill_eds
