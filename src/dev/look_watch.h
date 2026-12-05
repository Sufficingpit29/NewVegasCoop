#pragma once
#include <cstdint>
#include <string>

namespace dev
{
    std::string LookWatchStart(uintptr_t addr);   // hardware write watch on every thread
    std::string LookWatchStop();                  // stops it; lists each writing instruction and how often
}
