#pragma once

// Process-wide video decode preference (Settings -> Video decode).
//
// The preference only selects which decoders win negotiation; the sources
// apply it when they build the next pipeline (open / reconnect), so a
// change never touches a running stream. Qt-free on purpose: both the
// framework and the demo read it.

#include <atomic>
#include <cstring>

namespace evision::video {

enum class DecodeMode { Hardware = 0, Software = 1 };

inline std::atomic<DecodeMode>& decodeModeStorage()
{
    static std::atomic<DecodeMode> mode{DecodeMode::Hardware};
    return mode;
}

inline DecodeMode decodeMode()
{
    return decodeModeStorage().load(std::memory_order_relaxed);
}

inline void setDecodeMode(DecodeMode mode)
{
    decodeModeStorage().store(mode, std::memory_order_relaxed);
}

// QSettings value of the `video/decode` key.
inline const char* decodeModeKey(DecodeMode mode)
{
    return mode == DecodeMode::Software ? "software" : "hardware";
}

inline DecodeMode decodeModeFromKey(const char* key)
{
    return key != nullptr && std::strcmp(key, "software") == 0
               ? DecodeMode::Software
               : DecodeMode::Hardware;
}

} // namespace evision::video
