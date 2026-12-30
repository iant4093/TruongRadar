#pragma once

#include "blend.h"
#include <cstring>

namespace radar {
// Most pixels along a solid stroke share a background color. Check eight
// at once, even for unaligned rows. A grid line, guide or earlier cue can
// interrupt a span anywhere, so composite exceptions in their original order.
template<class Composite>
inline void paintFlatSpan(DWORD* row, int length, DWORD base, DWORD value, const Composite& over) {
    using namespace DirectX;
    const auto before = XMVectorReplicateInt(base);
    const auto after = XMVectorReplicateInt(value);
    int i = 0;
    for (; i <= length - 8; i += 8) {
        XMVECTOR a, b;
        std::memcpy(&a, row + i, sizeof a);
        std::memcpy(&b, row + i + 4, sizeof b);
        const auto diff = XMVectorOrInt(XMVectorXorInt(a, before), XMVectorXorInt(b, before));
        if (XMVector4EqualInt(diff, XMVectorZero())) {
            std::memcpy(row + i, &after, sizeof after);
            std::memcpy(row + i + 4, &after, sizeof after);
        } else {
            for (int j = i; j < i + 8; ++j)
                row[j] = row[j] == base ? value : over(row[j]);
        }
    }
    for (; i < length; ++i) row[i] = row[i] == base ? value : over(row[i]);
}
} // namespace radar
