// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.
// See test_mute.cpp.

#pragma once

namespace dev
{
    void SetTestMute(bool on);   // TestMute=1
    void KeepTestMuted();        // every frame (cheap: looks every 3 s)
}
