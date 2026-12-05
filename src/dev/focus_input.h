// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.
// See focus_input.cpp.

#pragma once

#include <cstdint>

namespace dev
{
    void SetFocusInput(bool on);   // FocusInput=1: keyboard / mouse only while this game's window is in front
    // every frame, with FocusInput: F6 switches to the other game; a pause menu that opened because the window lost
    // (or got back) focus, not because of Esc, closes again. pauseOpen: is it open now; returns true: close it
    bool FocusInputFrame(bool pauseOpen);
    // tests: a key (DIK scan code) held down as if pressed, in front or not; forMs > 0: let go after that long
    void HoldKey(uint8_t scan, bool down, uint32_t forMs = 0);
}
