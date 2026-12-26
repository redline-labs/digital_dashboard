// SPDX-License-Identifier: GPL-3.0-or-later
//
// The run-time instantiation of the reader, so that callers do not each compile it.
#include "canopen/eds_parser.h"

namespace canopen
{

ParseResult parse_eds(std::string_view text)
{
    return eds::read<OwnedStorage>(text);
}

std::vector<Diagnostic> validate(const ObjectDictionary& od)
{
    return eds::validate(od);
}

} // namespace canopen
