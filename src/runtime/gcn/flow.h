// The blocks of a program as nested ifs and loops: Metal has no goto.
#pragma once
#include "program.h"

#include <functional>
#include <string>

namespace gcn {

// `code`: the text of a block without its jump. `condition`: that its jump is taken; "" never, "true" always.
// `apart`: each loop has a limit of its own, not one for all of them.
std::string Structure(const Program &program, const std::function<std::string(uint32_t block)> &code,
                      const std::function<std::string(uint32_t block)> &condition, bool apart);

} // namespace gcn
