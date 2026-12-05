#pragma once

#include <cstdint>

namespace sogou_e1 {

// Checks Linux /dev/input/event* via EVIOCGKEY to determine whether the physical MARK
// escape key is held continuously for `hold_ms` (default 3000 ms) at boot.
// Returns true if escape hatch is triggered, false otherwise (and always false on non-Linux).
bool CheckPhysicalEscapeKeyHeld(uint32_t hold_ms = 3000);

}  // namespace sogou_e1
