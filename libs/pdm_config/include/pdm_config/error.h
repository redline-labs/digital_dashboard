// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef PDM_CONFIG_ERROR_H
#define PDM_CONFIG_ERROR_H

#include <stdexcept>

namespace pdm_config
{

// The configuration cannot be read, or cannot be compiled. The text is for the
// person who wrote it.
class ConfigError : public std::runtime_error
{
public:
    using std::runtime_error::runtime_error;
};

} // namespace pdm_config

#endif // PDM_CONFIG_ERROR_H
