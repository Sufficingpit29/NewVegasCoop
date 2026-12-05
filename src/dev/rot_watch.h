// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>
#include <string>

namespace dev
{
    // count who writes the 4 bytes at addr (hardware write breakpoint on every thread)
    std::string RotWatchStart(uintptr_t addr);
    std::string RotWatchStop();   // and report: "eip<-caller xN ..."
}
