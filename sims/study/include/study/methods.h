// Study's methods for an agent.
#pragma once

#include <string_view>

#include "agent_control/dispatcher.h"
#include "study/study.h"

namespace sim::study {

void register_methods(agent_control::Dispatcher& dispatcher, Study& study);

// The parameter that a lone word after a method's name on the command line is, "" if it cannot be one.
std::string_view word_parameter(std::string_view method);

}  // namespace sim::study
