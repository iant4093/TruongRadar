#pragma once
#include <windows.h>
#include <string>
#include "analysis.h"

namespace radar {
// Modal, opt-in check of a Windows playback endpoint. No changes to settings.
void checkDirections(HWND owner, const std::wstring& deviceId);

// These two pure operations are also used by the silent test suite. Neither opens
// an audio stream. Channel -1 is a centered stereo control, -2 is a stereo pair.
namespace channelCheck {
inline void makePulse(float* samples, unsigned rate, unsigned channels, DWORD mask, int channel) {
    const unsigned length = rate / 5;
    const float fade = .015f * static_cast<float>(rate);
    for (unsigned i = 0; i < length; ++i) {
        const auto edge = static_cast<float>(std::min(i, length - 1 - i));
        const float amplitude = .0158f * std::min(1.f, edge / fade);
        const float phase = 6.2831853f * static_cast<float>(i) / static_cast<float>(rate);
        for (unsigned c = 0; c < channels; ++c) {
            const int position = audio::sector(channels, mask, c);
            const float frequency = position == 8 ? 65.f : (channel == -2 && c == 1 ? 710.f : 520.f);
            *samples++ = (channel < 0 || static_cast<unsigned>(channel) == c)
                ? amplitude * std::sin(phase * frequency) : 0.f;
        }
    }
}

enum class Verdict { Passed, Weak, OtherChannels, SurroundFromStereo };
inline constexpr float quietThreshold = .1f;

inline Verdict score(std::array<float, 9> levels, int sector, bool control, bool both) {
    // The unfiltered scale spans 72 dB. Require a clear signal and about 14 dB
    // separation from any other sector, with a separate stereo upmix check.
    const float expected = both ? std::min(levels[0], levels[2]) : levels[sector];
    if (both) levels[0] = levels[2] = 0;
    else levels[sector] = 0;
    // Even a quieter rear cue can mislead the player. Use the same threshold
    // as the pre-test silence check, independent of front-channel strength.
    if (control && *std::max_element(levels.begin() + 3, levels.begin() + 8) > quietThreshold)
        return Verdict::SurroundFromStereo;
    if (expected < .22f) return Verdict::Weak;
    if (expected - *std::max_element(levels.begin(), levels.end()) < .2f)
        return Verdict::OtherChannels;
    return Verdict::Passed;
}
} // namespace channelCheck
}
