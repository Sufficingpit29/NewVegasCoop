// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.
// TestWindow=1 keeps a test copy of the game out of the way.

#pragma once

namespace dev
{
    // The game's window opens small in a screen corner, behind other windows, never takes focus, and doesn't grab
    // or move the mouse; the game keeps running while it isn't the active window. For automated tests only.
    // place: 0 small in the corner behind everything; 1 / 2 the left / right half of the screen, in front (visible)
    void InstallTestWindow(int place = 0);
    // Every frame: other mods (OneTweak, NVTF) resize the window with their own calls; put it back small in the
    // corner, behind everything, without activating it.
    void KeepTestWindowAside();
}
