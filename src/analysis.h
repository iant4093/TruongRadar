#pragma once

#include "side.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <DirectXPackedVector.h>

namespace radar::audio {

// Mixing and sample conversion are independent of COM and the display clock.
enum class Encoding { U8, S16, S24, S32, F32, F64 };

inline float readSample(const unsigned char* bytes, Encoding type) noexcept {
    switch (type) {
    case Encoding::U8: return (bytes[0] - 128) / 128.0f;
    case Encoding::S16: {
        int16_t value;
        std::memcpy(&value, bytes, sizeof value);
        return value / 32768.0f;
    }
    case Encoding::S24: {
        const int value = bytes[0] | (bytes[1] << 8) | (bytes[2] << 16);
        return ((value ^ 0x800000) - 0x800000) / 8388608.0f;
    }
    case Encoding::S32: {
        int32_t value;
        std::memcpy(&value, bytes, sizeof value);
        return static_cast<float>(value) / 2147483648.0f;
    }
    case Encoding::F32: {
        float value;
        std::memcpy(&value, bytes, sizeof value);
        return std::isfinite(value) ? std::clamp(value, -1.f, 1.f) : 0.f;
    }
    case Encoding::F64: {
        double value;
        std::memcpy(&value, bytes, sizeof value);
        return std::isfinite(value) ? static_cast<float>(std::clamp(value, -1., 1.)) : 0.f;
    }
    }
    return 0.f;
}

struct Cues {
    std::array<float, 9> level{}, accent{};
    SideCue side{};
    bool events{}, hasAudio{};

    bool active() const noexcept {
        return std::any_of(level.begin(), level.end(), [](float x) { return x > 0; });
    }

    void include(const Cues& other) noexcept {
        events |= other.events;
        hasAudio |= other.hasAudio;
        // Keep the most recent clear direction for this draw, even if the
        // next hop is already quiet. A reversal replaces the whole cue.
        if (other.side.index>0 || side.index<0) side=other.side;
        for (size_t i = 0; i < level.size(); ++i) {
            level[i] = std::max(level[i], other.level[i]);
            accent[i] = std::max(accent[i], other.accent[i]);
        }
    }
};

// One worker-owned buffer and one shared with the UI. A failed try_lock
// leaves the worker's peaks intact, including their original arrival times.
struct CueBuffer {
    static constexpr uint64_t lifetime = 80;
    Cues current{};
    uint64_t updated{}, audible{}, discontinuities{}, revision{};

private:
    // One entry per distinct millisecond covers the full freshness window
    // even when several queued packets arrive together after a UI stall.
    struct Reading { Cues peaks; uint64_t time; };
    std::array<Reading, lifetime + 1> history{};
    size_t head{}, size{};
    Reading& at(size_t i) noexcept { return history[(head + i) % history.size()]; }

    void remember(const Cues& highs, uint64_t time) noexcept {
        if (size && at(size - 1).time == time) {
            at(size - 1).peaks.include(highs);
            return;
        }
        if (size == history.size()) {
            head = (head + 1) % history.size();
            --size;
        }
        at(size++) = {highs, time};
    }

public:
    void discontinuity(uint64_t count = 1) noexcept {
        size = 0;
        updated = audible = 0;
        current = {};
        discontinuities += count;
    }

    void append(const Cues& latest, const Cues& highs, uint64_t now) noexcept {
        remember(highs, now);
        current = latest;
        updated = now;
        if (highs.hasAudio || highs.active()) audible = now;
    }

    bool waiting() const noexcept { return size || discontinuities; }

    void tryPublish(auto& mutex, CueBuffer& shared) {
        if (!waiting()) return;
        std::unique_lock guard(mutex, std::try_to_lock);
        if (!guard) return;
        // A response change can race the final packet or its delayed tail.
        if (revision != shared.revision) {
            size = 0;
            audible = discontinuities = 0;
            return;
        }
        if (discontinuities) shared.discontinuity(discontinuities);
        if (size) {
            for (size_t i = 0; i < size; ++i) shared.remember(at(i).peaks, at(i).time);
            shared.current = current;
            shared.updated = updated;
            if (audible) shared.audible = audible;
        }
        size = 0;
        audible = discontinuities = 0;
    }

    Cues take(uint64_t now) noexcept {
        // An onset belongs to one draw. Replaying a held current value
        // would restart its on-screen lifetime without any new audio.
        Cues result = !current.events && now - updated <= lifetime ? current : Cues{};
        // Repeating a stale winner would restart the short fade every tick.
        result.side={};
        for (size_t i = 0; i < size; ++i) {
            const auto& entry=at(i);
            if (now - entry.time <= (entry.peaks.events ? 50 : lifetime)) result.include(entry.peaks);
        }
        size = 0;
        return result;
    }
};

// Only use discrete horizontal speakers. Windows interleaves channels from the
// lowest set bit upwards. Side 5.1 and rear 5.1 do not share a channel order.
inline int sector(unsigned channels, uint32_t mask, unsigned channel) noexcept {
    if (channels <= 1 || channel >= channels) return 8;
    if (channels == 2) {
        if (mask == 0 || mask == 3 || mask == 0x600) return channel == 0 ? 7 : 3;
        return 8;
    }
    // An unsupported position invalidates the layout as a whole. Keep the
    // analyzer consistent with the display and the channel check.
    if ((mask & ~0x73fu) || std::popcount(mask) != static_cast<int>(channels)) return 8;
    for (unsigned i = 0; i < channel; ++i) mask &= mask - 1;
    switch (mask & (0u - mask)) {
    case 0x001: return 0; // front left
    case 0x002: return 2; // front right
    case 0x004: return 1; // front center
    case 0x010: return 6; // rear left
    case 0x020: return 4; // rear right
    case 0x100: return 5; // rear center
    case 0x200: return 7; // side left
    case 0x400: return 3; // side right
    default: return 8;    // bass effects, height or unrecognized position
    }
}

class Analyzer {
    struct Channel {
        float low{}, belowHigh{};
        std::array<float, 4> sums{}, previous{}, reported{};
        std::array<float, 3> background{};
    };
    struct BandReference {
        float power{}, quietPeak{};
        unsigned quietHops{};

        void follow(float measured) noexcept {
            // A loud event can end while quieter ambience continues. After
            // three successive windows at least 12 dB below the reference,
            // use the loudest of those readings as the new background. A
            // single dip must not turn an ordinary rebound into a new hit.
            if (measured*16.f < power) {
                quietPeak=std::max(quietPeak,measured);
                if (++quietHops==3) {
                    power=quietPeak;
                    quietHops=0;
                    quietPeak=0;
                    return;
                }
            } else {
                quietHops=0;
                quietPeak=0;
            }
            const float difference=measured-power;
            power+=difference*(difference>0 ? .18f : .10f);
            if (power<1.e-14f) power=0;
        }
    };
    // After a loud one-sided effect, the long reference on that side can
    // mask the next attack. Keep the low point of an 8–24 ms dip for the
    // next three comparisons, without rearming a steady tone on a rebound.
    struct StereoDip {
        float low{}, before{}, fallThreshold{};
        unsigned remaining{}, falling{};
        bool follow(float previous, float current, float reference) noexcept {
            if (16.f*previous<reference) {
                low=remaining ? std::min(low,previous) : previous;
                before=remaining ? std::max(before,reference) : reference;
                remaining=3;
            } else if (remaining) --remaining;
            // A cut straight from a loud sound to a quieter hit may leave
            // no low hop at all. Count only the current 8 ms contribution
            // to the 16 ms window. Doubling a partial attack can delay
            // real reversals near the end of a hop.
            // Even a ~1 dB cut can hide one half of a centered attack.
            // Freeze the threshold across the overlapping windows because
            // the reference starts decaying on the first comparison.
            const float threshold=.8f*reference;
            if (previous>=threshold && current<threshold) {
                falling=3;
                fallThreshold=threshold;
            } else if (falling) --falling;
            return falling && current<fallThreshold;
        }
    };
    std::array<StereoDip,2> stereoDip{};
    std::array<Channel, 32> history{};
    std::array<std::array<BandReference,4>,32> backgroundPower{};
    std::array<float,8> rejectedSpeaker{};
    std::array<int, 32> positions{};
    uint32_t speakerMask;
    unsigned channels, hop, sampleRate, count = 0;
    uint64_t expectedStart = 0;
    SideHistory sideHistory;
    float eventFloor=detectionFloor(1);
    unsigned reportedFrames = 0;
    float lowRate, highRate;

    void add(Channel& c, float sample) noexcept {
        c.low += (sample - c.low) * lowRate;
        c.belowHigh += (sample - c.belowHigh) * highRate;
        if (std::abs(c.low) < 1e-15f) c.low = 0.f;
        if (std::abs(c.belowHigh) < 1e-15f) c.belowHigh = 0.f;
        const float middle = c.belowHigh - c.low;
        const float high = sample - c.belowHigh;
        c.sums[0] += c.low * c.low;
        c.sums[1] += middle * middle;
        c.sums[2] += high * high;
        c.sums[3] += sample * sample;
    }

    // Windows SDK DirectXMath uses SSE2 on x64 and NEON on ARM64. Load only
    // the actual channels, even at an unaligned packet's final stereo frame.
    template<Encoding Type, unsigned Width>
    static DirectX::XMVECTOR load(const unsigned char* bytes) noexcept {
        using namespace DirectX;
        using namespace DirectX::PackedVector;
        if constexpr (Type == Encoding::F32) {
            XMVECTOR x;
            if constexpr (Width == 4) {
                std::memcpy(&x, bytes, sizeof x);
            } else {
                XMFLOAT2 pair;
                std::memcpy(&pair, bytes, sizeof pair);
                x = XMLoadFloat2(&pair);
            }
            // As in readSample, replace nonfinite values before clipping.
            const auto finite = XMVectorLess(XMVectorAndInt(x, g_XMAbsMask), g_XMInfinity);
            return XMVectorClamp(XMVectorAndInt(x, finite), g_XMNegativeOne, g_XMOne);
        } else {
            XMVECTOR x;
            if constexpr (Width == 4) {
                XMSHORT4 quad;
                std::memcpy(&quad, bytes, sizeof quad);
                x = XMLoadShort4(&quad);
            } else {
                XMSHORT2 pair;
                std::memcpy(&pair, bytes, sizeof pair);
                x = XMLoadShort2(&pair);
            }
            return XMVectorMultiply(x, XMVectorReplicate(1.f / 32768.f));
        }
    }

    // Parallelize across speakers, never across time. Keep each filter and
    // energy sum in its original sample order until the next 8 ms boundary.
    template<Encoding Type, unsigned Width>
    void accumulate(const unsigned char* data, unsigned frames, unsigned start) noexcept {
        using namespace DirectX;
        constexpr unsigned bytes = Type == Encoding::F32 ? 4 : 2;
        Channel* c = history.data() + start;
        if (!data) {
            // Once the filters settle, zero input cannot affect the sums.
            // The caller still advances every hop and updates the background.
            bool settled = true;
            for (unsigned i = 0; i < Width; ++i)
                if (c[i].low != 0 || c[i].belowHigh != 0) settled = false;
            if (settled) return;
        }
        // start is a multiple of four in the fixed 32-channel state array.
        // The final stereo pair writes back only its two active lanes.
        auto low = XMVectorSet(c[0].low, c[1].low, c[2].low, c[3].low);
        auto below = XMVectorSet(c[0].belowHigh, c[1].belowHigh, c[2].belowHigh, c[3].belowHigh);
        XMVECTOR sums[4];
        for (unsigned b = 0; b < 4; ++b)
            sums[b] = XMVectorSet(c[0].sums[b], c[1].sums[b], c[2].sums[b], c[3].sums[b]);
        const auto lowK = XMVectorReplicate(lowRate);
        const auto highK = XMVectorReplicate(highRate);
        const auto floor = XMVectorReplicate(1e-15f);
        for (unsigned i = 0; i < frames; ++i) {
            const auto x = data ? load<Type, Width>(data + (i * channels + start) * bytes) : XMVectorZero();
            low = XMVectorAdd(low, XMVectorMultiply(XMVectorSubtract(x, low), lowK));
            below = XMVectorAdd(below, XMVectorMultiply(XMVectorSubtract(x, below), highK));
            low = XMVectorAndInt(low, XMVectorGreaterOrEqual(XMVectorAndInt(low, g_XMAbsMask), floor));
            below = XMVectorAndInt(below, XMVectorGreaterOrEqual(XMVectorAndInt(below, g_XMAbsMask), floor));
            const auto mid = XMVectorSubtract(below, low);
            const auto high = XMVectorSubtract(x, below);
            sums[0] = XMVectorAdd(sums[0], XMVectorMultiply(low, low));
            sums[1] = XMVectorAdd(sums[1], XMVectorMultiply(mid, mid));
            sums[2] = XMVectorAdd(sums[2], XMVectorMultiply(high, high));
            sums[3] = XMVectorAdd(sums[3], XMVectorMultiply(x, x));
        }
        for (unsigned k = 0; k < Width; ++k) {
            c[k].low = XMVectorGetByIndex(low, k);
            c[k].belowHigh = XMVectorGetByIndex(below, k);
            for (unsigned b = 0; b < 4; ++b) c[k].sums[b] = XMVectorGetByIndex(sums[b], k);
        }
    }

    template<Encoding Type>
    void accumulateChannels(const unsigned char* data, unsigned frames, unsigned stride) noexcept {
        unsigned i = 0;
        if constexpr (Type == Encoding::F32 || Type == Encoding::S16) {
            for (; i + 4 <= channels; i += 4) accumulate<Type, 4>(data, frames, i);
            if (i + 2 <= channels) {
                accumulate<Type, 2>(data, frames, i);
                i += 2;
            }
        }
        // Mono, odd final speaker or a less common format.
        for (; i < channels; ++i) {
            Channel c = history[i];
            if (!data && c.low == 0 && c.belowHigh == 0) continue;
            for (unsigned f = 0; f < frames; ++f)
                add(c, data ? readSample(data + (f * channels + i) * stride, Type) : 0.f);
            history[i] = c;
        }
    }

    // Compare increases in *power* before display gain, smoothing or peak
    // aggregation. Subtracting dB levels instead would favor a quiet channel
    // when the same centered sound is added to two unequal backgrounds.
    void measureEvents(Cues& result, float scale, const Channel* beforeTail) noexcept {
        result.events = true;
        std::array<float,9> change{};
        std::array<std::array<float,3>,9> bands{};
        const bool stereo=channels==2 && positions[0]==7 && positions[1]==3;
        std::array<float,2> powerLR{}, residualLR{};
        unsigned fading=0, rising=0, steady=0;
        std::array<unsigned,8> freshBands{};
        float incoming=0;
        constexpr float minimum = 1.e-6f; // -60 dBFS, before the profile's floor
        const auto level = [](float power) {
            return power > 6.31e-8f ? std::clamp(1.f + std::log10(power)*(10.f/72.f),0.f,1.f) : 0.f;
        };
        for (unsigned i=0; i<channels; ++i) {
            auto& c=history[i];
            auto& base=backgroundPower[i];
            const int index=positions[i];
            const float total=(c.sums[3]+c.previous[3])*scale;
            result.hasAudio |= total>6.31e-8f;
            // A full silent window ends this channel's background. Otherwise
            // a loud sound before a gap can make the next centered hit appear
            // stronger on the other side.
            if (total<=6.31e-8f) {
                base={};
                if (index<8) rejectedSpeaker[index]=0;
            }
            if (stereo) {
                powerLR[i]=total;
                // A partial tail excludes old samples from its measurement,
                // but the previous full hop still tells us about a drop.
                // Compare average power so a short packet alone cannot
                // make continuing audio appear to have faded.
                const auto& prior=beforeTail ? beforeTail[i] : c;
                const float current=beforeTail ? c.sums[3]/static_cast<float>(count) : 2.f*scale*c.sums[3];
                if (total<=6.31e-8f) stereoDip[i]={};
                else if (stereoDip[i].follow(2.f*scale*prior.previous[3],current,base[3].power))
                    residualLR[i]=scale*c.sums[3];
            }
            float increase=0, onset=0;
            // Three frequency bands plus full range. The full-range cap
            // prevents a filter's residual ringing becoming a new sound.
            for (size_t b=0; b<base.size(); ++b) {
                const float power=(c.sums[b]+c.previous[b])*scale;
                const float difference=power-base[b].power;
                increase=std::max(increase,difference);
                if (power >= 4.f*base[b].power) {
                    onset=std::max(onset,difference);
                    if (b<3) bands[index][b]=std::min(total,difference);
                }
                base[b].follow(power);
            }
            // Keep the other side's increase in the comparison even when it
            // falls below the relative gate on a loud bed of background sound.
            const float rise=std::min(total,increase);
            const float measured=level(rise);
            change[index]=std::max(change[index],measured);
            onset=std::min(onset,total);
            const float strength=onset<minimum ? 0.f : onset==rise ? measured : level(onset);
            // Discard sub-threshold events before merging successive hops,
            // so a quieter, later change cannot erase an earlier winner.
            if (strength>=eventFloor) {
                result.level[index]=std::max(result.level[index],strength);
                result.accent[index]=1.f;
                if (index<8) {
                    // A short impact remains in two overlapping windows.
                    // Only reconsider it when another speaker has a new
                    // onset and their powers moved opposite ways by 12 dB.
                    if (c.sums[3]>=16.f*c.previous[3]) {
                        incoming=std::max(incoming,std::min(onset,scale*c.sums[3]));
                        rising|=1u<<index;
                    } else if (c.sums[3]>=.5f*c.previous[3] && c.previous[3]>=.5f*c.sums[3])
                        steady|=1u<<index;
                    if (c.previous[3]>=16.f*c.sums[3] && onset>2.f*scale*c.sums[3]) {
                        fading|=1u<<i;
                        // A full-band drop can coexist with a new sound on
                        // this speaker. Preserve only bands rising by 6 dB
                        // in this hop, before overwriting the old samples.
                        if (channels>2) for (unsigned b=0;b<3;++b)
                            if (bands[index][b]>0 && c.sums[b]>=4.f*c.previous[b])
                                freshBands[index]|=1u<<b;
                    }
                }
            }
            c.previous=c.sums;
            c.sums={};
            c.reported={};
        }
        if (fading && incoming>0) for (unsigned i=0;i<channels;++i) {
            if (!(fading&(1u<<i))) continue;
            const int index=positions[i];
            const float current=scale*history[i].previous[3];
            if (current>2.f*incoming) continue;
            // The earlier hit has already had a chance to draw. Only its
            // remaining power may compete with the new direction. Discard
            // the previous spectrum, retaining distinct new attacks for
            // the normal spatial spill comparison below.
            change[index]=level(current);
            float fresh=0;
            for (unsigned b=0;b<3;++b) {
                auto& band=bands[index][b];
                band=(freshBands[index]&(1u<<b)) ?
                    std::min({band,current,scale*history[i].previous[b]}) : 0.f;
                fresh=std::max(fresh,band);
            }
            if (fresh>=minimum && 4.f*fresh>=current && level(fresh)>=eventFloor)
                result.level[index]=level(fresh);
            else if (current*4.f<incoming || change[index]<eventFloor)
                result.level[index]=result.accent[index]=0;
            else result.level[index]=change[index];
        }
        if (stereo) {
            // A swell in the lower frequencies can bury a short sound in
            // another band. Where *both* channels detect a rise in the same
            // band, allow that band's measured balance to support the lead.
            // Never reverse the stronger onset or override an opposing hit.
            const bool left=result.level[7]>result.level[3];
            const int winner=left?7:3, other=left?3:7;
            if (result.level[winner]>0 && change[other]>result.level[other]) {
                for (size_t b=0; b<3; ++b) {
                    const float a=bands[winner][b], c=bands[other][b];
                    if (a<minimum || c<minimum || a<=c) continue;
                    const float strength=level(a);
                    if (strength<eventFloor || strength<result.level[winner]-6.f/72.f) continue;
                    change[other]=std::min(change[other],result.level[winner]-strength+level(c));
                }
            }
            // If one side is still masked by its previous loud sound, a
            // centered hit can look like an attack on the opposite side.
            // Count the rise since the dip against that apparent lead.
            // Only recover a same-side cue if the other channel also rose,
            // the attack is clearly below the old sound, and the increase
            // alone beats the other channel's entire power by at least 6 dB.
            const bool rose[]{change[7]>=eventFloor,change[3]>=eventFloor};
            // A centered or near-centered hit can straddle two hops.
            // If neither the full window nor the latest hop has the
            // 3 dB lead needed even to hold a side, don't treat the
            // quieter last fragment as its entire competing sound.
            const auto balanced=[](float a,float b) {
                constexpr float within3dB=.50118723f;
                return std::min(a,b)>=within3dB*std::max(a,b);
            };
            const bool sharedTail=balanced(powerLR[0],powerLR[1]) &&
                balanced(history[0].previous[3],history[1].previous[3]);
            for (unsigned i=0;i<2;++i) {
                auto& dip=stereoDip[i];
                const int sectorIndex=positions[i];
                // A fall alone has no direction. Only compare its residual
                // when the other side rose on that exact hop. Otherwise a
                // later, genuinely new opposite attack must remain visible.
                if (dip.falling==3 && !rose[1-i]) dip.falling=0;
                // If both speakers have dropped back to silence or faint
                // ambience, the overlapping window mainly contains the
                // preceding hit. Compare the same interval on both sides
                // so a centered tail cannot point sideways on release.
                if (dip.falling && (sharedTail ||
                        (16.f*scale*history[0].previous[3]<=powerLR[0] &&
                         16.f*scale*history[1].previous[3]<=powerLR[1])))
                    change[sectorIndex]=std::max(change[sectorIndex],level(powerLR[i]));
                else if (dip.falling && residualLR[i]>0) {
                    // A fading engine hum must not hide a distinct attack
                    // on the other speaker. Require a 6 dB lead in a band
                    // within 6 dB of the attack. Compare only this hop's
                    // samples (the unreported portion on a tail probe).
                    const int opposite=positions[1-i];
                    bool distinct=false;
                    if (result.level[opposite]>0) for (size_t b=0;b<3;++b) {
                        const float attack=std::min(bands[opposite][b],scale*history[1-i].previous[b]);
                        if (attack>=minimum && attack>=4.f*scale*history[i].previous[b] &&
                            level(attack)>=std::max(eventFloor,result.level[opposite]-6.f/72.f)) {
                            distinct=true;
                            break;
                        }
                    }
                    if (!distinct) change[sectorIndex]=std::max(change[sectorIndex],level(residualLR[i]));
                }
                if (!dip.remaining || powerLR[i]<=dip.low) continue;
                const auto rise=powerLR[i]-dip.low;
                const float strength=level(rise);
                change[sectorIndex]=std::max(change[sectorIndex],strength);
                if (rose[1-i] && powerLR[i]>=4.f*dip.low && 4.f*powerLR[i]<dip.before &&
                    rise>=4.f*powerLR[1-i] && strength>=eventFloor) {
                    result.level[sectorIndex]=std::max(result.level[sectorIndex],strength);
                    result.accent[sectorIndex]=1.f;
                }
            }
        } else if (channels>2) {
            // Spatial mixers can spread a single attack over many speakers.
            // Compare only concurrent onsets, before aggregating peaks. Keep
            // independent hits that stand out in a different frequency band.
            // Do not let the LFE/unknown slot vote for or suppress a bearing.
            unsigned active=0;
            float highest=0;
            std::array<float,3> strongest{}, runnerUp{};
            // A quieter band of a rejected copy can peak one hop later,
            // once the other speakers have already settled. Reject only
            // that speaker's much weaker follow-up for this single 8 ms
            // step. A fresh strong hit still appears on its first reading.
            for (size_t i=0;i<8;++i) {
                if (result.level[i]+12.f/72.f<rejectedSpeaker[i])
                    result.level[i]=result.accent[i]=0;
            }
            rejectedSpeaker={};
            for (size_t i=0;i<8;++i) if (result.level[i]>0) {
                active|=1u<<i;
                highest=std::max(highest,result.level[i]);
                for (size_t b=0;b<3;++b) {
                    const float power=bands[i][b];
                    runnerUp[b]=std::max(runnerUp[b],std::min(power,strongest[b]));
                    strongest[b]=std::max(strongest[b],power);
                }
            }
            // A source between two adjacent speakers can give a much
            // quieter copy to the neighbor. Left and right can also create
            // a phantom center on either end of the room. Preserve isolated
            // pairs across the room, even when their spectra are similar.
            // In rear 5.1 there is no side speaker between front and back.
            // A same-side pan spans two display sectors but just one pair
            // of neighboring speakers. In 7.1 these are independent pairs.
            const bool neighbors=(active&((active<<1)|(active>>7))) || active==0x50 || active==0x05 ||
                (active==0x14 && !(speakerMask&0x400)) || (active==0x41 && !(speakerMask&0x200));
            // Keep closely matched speakers (within 3 dB for a pair or
            // 2 dB for wider spreads). A quieter source can also qualify
            // by leading by at least 3 dB in a meaningful band. A marginal
            // spectral lead is common when the mixer filters a center copy.
            const bool spread=std::popcount(active)>=3;
            const float margin=spread ? 2.f/72.f : 3.f/72.f;
            if (neighbors || spread) for (size_t i=0;i<8;++i) {
                if (!result.level[i] || result.level[i]>=highest-margin) continue;
                // A new hit across the room may share the older sound's
                // frequency band. Require a 12 dB rise on this speaker,
                // and every other active speaker to be steady within 3 dB
                // and at least three sectors (135 degrees) away. This
                // excludes adjacent and simultaneous panning copies.
                if (spread && (rising & (1u<<i))) {
                    const unsigned others=active & ~(1u<<i);
                    const unsigned opposite=std::rotl(uint8_t{0x38},int(i));
                    if (!(others & ~(steady & opposite))) continue;
                }
                bool distinct=false;
                for (size_t b=0;b<3;++b) {
                    const auto power=bands[i][b];
                    if (power>=minimum && power==strongest[b] && power>=2.f*runnerUp[b] &&
                        level(power)>=result.level[i]-6.f/72.f) distinct=true;
                }
                if (!distinct) {
                    rejectedSpeaker[i]=result.level[i];
                    result.level[i]=result.accent[i]=0;
                }
            }
        }
        result.side=clearSide(result.level,result.accent,&sideHistory,eventFloor,&change);
    }

    // A shared -72 to 0 dBFS range keeps a quiet side quiet even during a loud
    // event on the other side. Background tracking affects only the accent.
    void measure(int mode, Cues& result, const Channel* beforeTail=nullptr) noexcept {
        result = {};
        const float scale = 0.5f / static_cast<float>(hop);
        if (mode==4) {
            measureEvents(result,scale,beforeTail);
            return;
        }
        for (unsigned i = 0; i < channels; ++i) {
            Channel& c = history[i];
            const float energy = (c.sums[3] + c.previous[3]) * scale;
            const float strength = energy > 6.31e-8f
                ? std::clamp(1.f + std::log10(energy) * (10.f / 72.f), 0.f, 1.f)
                : 0.f;
            float rise = 0;
            for (size_t b = 0; b < 3; ++b) {
                const float rms = std::sqrt((c.sums[b] + c.previous[b]) * scale);
                float& base = c.background[b];
                const float change = (rms - base * 1.35f) / (rms + 0.0008f);
                rise = std::max(rise, change);
                base += (rms - base) * (rms > base ? 0.045f : 0.04f);
                if (base < 1e-12f) base = 0.f;
            }
            c.previous = c.sums;
            c.sums = {};
            c.reported = {};
            const int index = positions[i];
            const float weight = mode == 1 ? 0.12f + 0.88f * rise : 1.f;
            result.level[index] = std::max(result.level[index], strength * weight);
            if (mode != 2) {
                result.accent[index] = std::max(result.accent[index], rise * std::min(1.f, 3.f * strength));
            }
        }
        if (mode==3) result.side=clearSide(result.level,result.accent,&sideHistory);
        else sideHistory={};
    }

public:
    Analyzer(unsigned rate, unsigned channelCount, uint32_t mask) noexcept
        : speakerMask(mask), channels(std::min(channelCount, 32u)), hop(std::max(1u, (rate + 62) / 125)),
          sampleRate(std::max(1u, rate)) {
        const float radians = 6.2831853f / static_cast<float>(sampleRate);
        lowRate = 1.f - std::exp(-180.f * radians);
        highRate = 1.f - std::exp(-2400.f * radians);
        for (unsigned i = 0; i < channels; ++i)
            positions[i] = sector(channels, mask, i);
    }

    void setDetection(int value) noexcept {
        const auto next=detectionFloor(value);
        if (next!=eventFloor) {sideHistory={};rejectedSpeaker={};stereoDip={};}
        eventFloor=next;
    }

    void reset() noexcept {
        history = {};
        backgroundPower = {};
        rejectedSpeaker = {};
        stereoDip = {};
        count = reportedFrames = 0;
        expectedStart = 0;
        sideHistory = {};
    }

    bool hasTail() const noexcept { return count > reportedFrames; }

    // A render endpoint may go idle mid-hop. Measure only the unreported
    // samples at the usual reference level. Do not advance the actual filters,
    // background or hop boundary in case the next packet is merely late.
    bool takeTail(int mode, Cues& tail) noexcept {
        tail = {};
        if (!hasTail()) return false;
        Analyzer copy = *this;
        // Normalize the dip test over exactly the samples remaining after
        // subtraction. The live count and sums still cover the whole hop.
        copy.count -= reportedFrames;
        reportedFrames = count;
        for (unsigned i = 0; i < channels; ++i) {
            auto& c = history[i];
            auto& residual = copy.history[i];
            residual.previous = {};
            // A second very short packet can still belong to the same hop.
            // Only additions since its previous idle probe are new samples.
            for (size_t b = 0; b < c.sums.size(); ++b) residual.sums[b] -= c.reported[b];
            c.reported = c.sums;
        }
        copy.measure(mode, tail, history.data());
        return tail.active();
    }

    // A pause shorter than the idle reset can still span the entire 16 ms
    // analysis window. Never mix those old samples into the resumed packet.
    // Use sample timestamps (100 ns), not delivery times: late contiguous
    // packets must still join up. Zero means the timestamp was unavailable.
    bool beginPacket(uint64_t start, unsigned frames, int previousMode, Cues& tail) noexcept {
        bool emit = false;
        if (expectedStart && start > expectedStart && start - expectedStart >= 160000) {
            emit = takeTail(previousMode, tail);
            reset();
        }
        expectedStart = start ? start + (10000000ull * frames + sampleRate / 2) / sampleRate : 0;
        return emit;
    }

    // Two 8 ms blocks form a sliding 16 ms window. Each input frame is consumed
    // once, so arbitrary WASAPI packet boundaries produce the same result.
    bool push(const float* samples, int mode, Cues& result) noexcept {
        for (unsigned i = 0; i < channels; ++i) add(history[i], samples[i]);
        if (++count < hop) return false;
        count = reportedFrames = 0;
        measure(mode, result);
        return true;
    }

    // Consume an interleaved packet, with null denoting a WASAPI silent packet.
    // stride is bytes per channel sample, validated by the capture format parser.
    bool consume(const unsigned char* data, unsigned frames, Encoding type, unsigned stride,
                 int mode, Cues& current, Cues& peaks) noexcept {
        bool measured = false;
        while (frames) {
            const unsigned n = std::min(hop - count, frames);
            switch (type) {
            case Encoding::F32: accumulateChannels<Encoding::F32>(data, n, stride); break;
            case Encoding::S16: accumulateChannels<Encoding::S16>(data, n, stride); break;
            case Encoding::U8:  accumulateChannels<Encoding::U8>(data, n, stride); break;
            case Encoding::S24: accumulateChannels<Encoding::S24>(data, n, stride); break;
            case Encoding::S32: accumulateChannels<Encoding::S32>(data, n, stride); break;
            case Encoding::F64: accumulateChannels<Encoding::F64>(data, n, stride); break;
            }
            if (data) data += n * channels * stride;
            frames -= n;
            count += n;
            if (count == hop) {
                count = reportedFrames = 0;
                measure(mode, current);
                peaks.include(current);
                measured = true;
            }
        }
        return measured;
    }
};

} // namespace radar::audio
