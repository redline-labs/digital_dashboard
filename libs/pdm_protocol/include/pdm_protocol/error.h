// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef PDM_PROTOCOL_ERROR_H
#define PDM_PROTOCOL_ERROR_H

#include <stdexcept>

namespace pdm_protocol
{

// The unit refused, misbehaved, or cannot be reached.
class ProtocolError : public std::runtime_error
{
public:
    using std::runtime_error::runtime_error;
};

// Nothing came in time, or a frame was lost on the way. The only error after
// which asking again makes sense.
class NoAnswer : public ProtocolError
{
public:
    using ProtocolError::ProtocolError;
};

// The unit wants a password.
class Locked : public ProtocolError
{
public:
    using ProtocolError::ProtocolError;
};

} // namespace pdm_protocol

#endif // PDM_PROTOCOL_ERROR_H
