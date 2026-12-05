// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>
#include <map>
#include <utility>

namespace coop
{
    // which of our scripts' writes the host needs to hear. A script that sets the same value every frame is sent now
    // and then; the same value set again after a pause is a new event (the host's scripts may have reset it since)
    class WriteRepeats
    {
    public:
        static constexpr uint32_t kSameEventMs = 500;
        static constexpr uint32_t kSendAgainMs = 5000;

        bool Send(uint32_t form, uint16_t var, float value, uint32_t now)
        {
            auto [it, fresh] = m_last.try_emplace({form, var}, Last{value, now, now});
            Last& last = it->second;
            bool send = fresh || last.value != value || now - last.written >= kSameEventMs ||
                now - last.sent >= kSendAgainMs;
            last.value = value;
            last.written = now;
            if (send)
                last.sent = now;
            return send;
        }
        void Clear() { m_last.clear(); }

    private:
        struct Last
        {
            float value;
            uint32_t written, sent;
        };
        std::map<std::pair<uint32_t, uint16_t>, Last> m_last;
    };
}
