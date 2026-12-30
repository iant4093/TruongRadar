// Silent, deterministic PCM fixtures. The source channel of each new sound
// is known independently of the analyzer. No playback or device is involved.
#include "analysis.h"
#include "signal.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <numbers>
#include <vector>

using namespace radar;

namespace {
constexpr unsigned rate = 48000, hop = rate / 125;
constexpr unsigned left = 1u << 7, right = 1u << 3;

void check(bool ok, const char* why) {
    if (!ok) {
        std::fprintf(stderr, "New sounds check failed: %s\n", why);
        std::exit(1);
    }
}

float tone(unsigned sample, unsigned frequency) {
    // Integer periods keep the two test frequencies orthogonal over a hop.
    const unsigned period = rate / frequency;
    return static_cast<float>(std::sin(2 * std::numbers::pi * (sample % period) / period));
}

unsigned directions(const Frame& frame) {
    unsigned bits = 0;
    for (unsigned i = 0; i < 8; ++i)
        if (frame.level[i] > .004f) bits |= 1u << i;
    return bits; // neutral activity occupies slot 8
}

struct Scene {
    audio::Analyzer analyzer;
    unsigned sampleRate;
    audio::CueBuffer worker, shared;
    // Exercise a busy UI handoff without a scheduling race.
    struct Gate {
        bool busy = false;
        bool try_lock() const { return !busy; }
        void unlock() const {}
    } gate;
    Frame source;
    Profile profile;
    Envelope envelope;
    unsigned elapsed = 0;

    explicit Scene(unsigned channels = 2, DWORD mask = 3, int coverage = 0, unsigned hz = rate)
        : analyzer(hz, channels, mask), sampleRate(hz) {
        source.channels = static_cast<int>(channels);
        source.mask = mask;
        source.running = true;
        profile.mode = 4;
        profile.coverage = coverage;
        profile.application = false;
    }

    uint64_t clockMs() const { return 1000ull + elapsed * 1000ull / sampleRate; }

    void packet(unsigned frames, auto generate) {
        analyzer.setDetection(profile.detection);
        std::vector<float> pcm(frames * source.channels);
        for (unsigned i = 0; i < frames; ++i)
            generate(elapsed + i, pcm.data() + i * source.channels);
        elapsed += frames;
        audio::Cues current, peaks;
        if (analyzer.consume(reinterpret_cast<const unsigned char*>(pcm.data()), frames,
                             audio::Encoding::F32, sizeof(float), profile.mode, current, peaks))
            worker.append(current, peaks, clockMs());
        worker.tryPublish(gate, shared);
    }

    Frame take(uint64_t now) {
        const auto reading = shared.take(now);
        source.level = reading.level;
        source.accent = reading.accent;
        source.side = reading.side;
        source.discontinuities = shared.discontinuities;
        return envelope.update(source, profile, now);
    }

    Frame draw(unsigned frames, auto generate) {
        packet(frames, generate);
        return take(clockMs());
    }
};

void mixedAudio() {
    for (unsigned bed : {0u, 1u}) {
        for (bool centered : {false, true}) {
            Scene scene;
            auto sound = [=](unsigned t, float* pair) {
                pair[bed] = .25f * tone(t, 250);
                if (t >= rate && t < rate + 4 * hop) {
                    const float hit = (centered ? .4f : .045f) * tone(t, 2000);
                    pair[1 - bed] += hit;
                    if (centered) pair[bed] += hit;
                }
            };
            for (unsigned i = 0; i < rate / hop; ++i) {
                const auto out = scene.draw(hop, sound);
                check(out.events, "event rendering is enabled for stereo");
                if (i >= 100) check(!directions(out), "steady sound settles and stays quiet");
            }
            unsigned seen = 0;
            for (unsigned i = 0; i < 4; ++i) seen |= directions(scene.draw(hop, sound));
            if (centered)
                check(!seen, "equal new sound over a one-sided background stays undirected");
            else
                check(seen == (bed == 0 ? right : left), "quiet new cue wins over a louder steady sound");
        }
    }
}

void afterSilence() {
    for (unsigned side : {0u, 1u}) {
        for (bool centered : {false, true}) {
            Scene scene;
            scene.profile.trail = 0;
            // A loud tone settles on one side. Leave 40 ms of silence, then
            // repeat the same frequency at a much lower level on one or both.
            const auto input = [=](unsigned t, float* pair) {
                if (t < 25 * hop) pair[side] = .4f * tone(t, 2000);
                if (t >= 30 * hop) {
                    pair[side] = .08f * tone(t, 2000);
                    if (centered) pair[1 - side] = pair[side];
                }
            };
            for (int i = 0; i < 30; ++i) scene.draw(hop, input);
            unsigned seen = 0;
            for (int i = 0; i < 3; ++i) seen |= directions(scene.draw(hop, input));
            if (centered)
                check(!seen, "old one-sided tone cannot bias a centered hit after silence");
            else
                check(seen == (side ? right : left), "quieter repeat survives a louder previous tone");
        }
    }
}

// A loud one-sided sound stops, but neither channel actually falls silent.
// The quieter second hit can repeat the first direction, switch or be centered.
// Use tones rather than the noise bursts in backgroundSweep so repeated energy
// falls in the same frequency bands as the loud first event.
void repeatedHits(const char* label, std::initializer_list<unsigned> gaps,
                  std::initializer_list<float> amplitudes, bool nearCenter) {
    unsigned correct=0, directed=0, centered=0, falseSide=0;
    unsigned fades=0, reversals=0, worst=0;
    for (unsigned prior : {0u,1u})
    for (unsigned gap : gaps)
    for (unsigned offset : {0u,41u,192u,344u})
    for (unsigned frequency : {500u,1000u,2000u,4000u})
    for (float amplitude : amplitudes)
    for (unsigned next=0;next<(nearCenter?5u:3u);++next) {
        Scene scene;
        // Score the next onset, not the previous cue's display trail.
        if (gap<4) scene.profile.trail=0;
        const unsigned start=(25+gap)*hop+offset;
        const auto input=[=](unsigned t,float* pair) {
            const double seconds=double(t)/rate;
            const float bed=static_cast<float>(.012*(1.+.3*std::sin(12.*seconds)));
            pair[0]=bed*static_cast<float>(std::sin(2.*std::numbers::pi*223*seconds));
            pair[1]=.6f*bed*static_cast<float>(std::sin(2.*std::numbers::pi*331*seconds));
            if (t<25*hop) pair[prior]+=.4f*tone(t,frequency);
            if (t>=start && t<start+6*hop) {
                const float hit=amplitude*tone(t,frequency);
                // 0 / 1 = clearly left / right, 2 = centered. Cases 3 and
                // 4 have only a 1.94 dB lead and should also stay dark.
                pair[0]+=next==1 ? .3f*hit : next==4 ? .8f*hit : hit;
                pair[1]+=next==0 ? .3f*hit : next==3 ? .8f*hit : hit;
            }
        };
        unsigned seen=0, first=0;
        while (scene.elapsed<start+9*hop) {
            const auto out=scene.draw(hop,input);
            if (scene.elapsed>start) {
                seen|=directions(out);
                if (seen && !first) first=scene.elapsed-start;
            }
        }
        const auto expected=next==0?left:next==1?right:0u;
        bool mismatch=seen!=expected;
        if (!gap && next==prior) {
            // An uninterrupted drop on the same speaker can simply be
            // a fade. It need not produce a cue, but it must not reverse.
            ++fades;
            mismatch=(seen&~expected)!=0;
            if (mismatch) ++reversals;
        } else if (next>=2) {
            ++centered;
            if (mismatch) ++falseSide;
        } else {
            ++directed;
            if (!mismatch) ++correct;
            if (!gap) {
                worst=std::max(worst,first);
                if (!offset) check(first==hop,"clear jump to the opposite side must appear in one hop");
            }
        }
        if (mismatch && directed-correct+falseSide+reversals<=8)
            std::printf("%s mismatch: prior %u, gap %u, offset %u, %u Hz, %.3f, next %u, saw %x\n",
                        label,prior,gap,offset,frequency,amplitude,next,seen);
    }
    std::printf("%s over continuous ambience: %u/%u correct, %u/%u %s false sides.\n",
                label,correct,directed,falseSide,centered,nearCenter?"centered or near-center":"centered");
    if (fades) std::printf("Same-side fades: %u/%u false reversals. Worst direct reversal %.2f ms.\n",
                           reversals,fades,1000.*worst/rate);
    std::fflush(stdout);
    check(correct==directed && !falseSide && !reversals,"a louder previous event cannot bias a quiet repeat");
    check(worst<=2*hop,"a clear reversal must arrive within one analysis window");
}

void partialTransitions() {
    unsigned count=0;
    for (unsigned prior : {0u,1u})
    for (unsigned length : {hop/8,hop/2,7*hop/8})
    // .35 cuts the previous .4 tone by only 1.16 dB. A decaying
    // background can cross the threshold on the very next hop.
    for (float hit : {.04f,.16f,.20f,.25f,.28f,.30f,.32f,.34f,.35f})
    for (float ratio : {1.f,.8f,.3f,0.f}) {
        Scene scene;
        scene.profile.trail=0;
        // The last case keeps the original tone at full strength. A
        // shortened packet must not look like a drop in a steady sound.
        const auto input=[=](unsigned t,float* pair) {
            const float wave=tone(t,2000);
            pair[prior]=(t<rate || ratio==0.f ? .4f : ratio*hit)*wave;
            if (t>=rate) pair[1-prior]=hit*wave;
        };
        scene.draw(rate,input); // let the original tone fully settle
        scene.packet(length,input);
        audio::Cues tail;
        check(scene.analyzer.takeTail(4,tail),"new sound present in partial packet");
        const int expected=ratio<.5f ? (prior?7:3) : 0;
        check(tail.side.index==expected,"a partial final hop must preserve stereo direction");
        check(!scene.analyzer.takeTail(4,tail),"the same tail cannot trigger twice");
        const auto out=scene.draw(hop-length,input);
        check(directions(out)==(expected ? 1u<<expected : 0u),"tail read leaves the full hop unchanged");
        for (unsigned i=0;i<2;++i)
            check(!(directions(scene.draw(hop,input))&~(expected ? 1u<<expected : 0u)),
                  "a centered cut must not become directional as the reference decays");
        ++count;
    }
    std::printf("Partial stereo transitions: %u passed, including resumed packets.\n",count);
}

void repeatedIdleProbes() {
    // Two 0.5 ms packets arrive separately within an 8 ms hop. The first
    // still contains the old .4 tone. Averaging it into the second probe
    // conceals the drop to .34 and makes a centered cut appear one-sided.
    constexpr unsigned packet=hop/16;
    for (unsigned prior : {0u,1u})
    for (float remaining : {.34f,.102f,.4f}) {
        Scene scene;
        scene.profile.trail=0;
        const auto input=[=](unsigned t,float* pair) {
            const float wave=tone(t,2000);
            const bool cut=t>=rate+packet;
            pair[prior]=(cut ? remaining : .4f)*wave;
            if (cut) pair[1-prior]=.34f*wave;
        };
        scene.draw(rate,input);
        Scene uninterrupted=scene;
        audio::Cues tail;
        scene.packet(packet,input);
        check(scene.analyzer.hasTail() && !scene.analyzer.takeTail(4,tail),
              "unchanged background in the first short packet stays quiet");
        scene.packet(packet,input);
        const int expected=remaining==.34f ? 0 : (prior ? 7 : 3);
        check(scene.analyzer.takeTail(4,tail) && tail.side.index==expected,
              "the next idle probe measures only the new samples on each side");
        check(!scene.analyzer.takeTail(4,tail),"a second probe cannot replay the same samples");
        const auto out=scene.draw(hop-2*packet,input);
        uninterrupted.draw(hop,input);
        check(directions(out)==(expected ? 1u<<expected : 0u) &&
              scene.source.level==uninterrupted.source.level &&
              scene.source.accent==uninterrupted.source.accent &&
              scene.source.side==uninterrupted.source.side,
              "two probes leave the resumed full hop identical to uninterrupted input");
        scene.packet(packet,input);
        check(scene.analyzer.hasTail(),"the next hop starts with no previously reported frames");
    }
}

void distinctAttackDuringFade() {
    enum class Mix { OneSide, Centered, NearCenter, WeakBand };
    for (unsigned bed : {0u,1u})
    for (unsigned frequency : {125u,8000u})
    for (auto mix : {Mix::OneSide,Mix::Centered,Mix::NearCenter,Mix::WeakBand}) {
        Scene scene;
        scene.profile.trail=0;
        const auto input=[=](unsigned t,float* pair) {
            const float drone=(t<rate ? .4f : .34f)*tone(t,frequency);
            pair[bed]=drone;
            if (t<rate || t>=rate+hop) return;
            // The opposite attack lasts only one hop. Its strongest band
            // is far from the sustained tone that just dropped by 1.4 dB.
            const float hit=.09f*tone(t,frequency==125 ? 8000 : 125);
            pair[1-bed]=hit;
            if (mix==Mix::Centered) pair[bed]+=hit;
            if (mix==Mix::NearCenter) pair[bed]+=.8f*hit;
            // A faint extra band must not turn a predominantly centered
            // attack into a direction just because that band is one-sided.
            if (mix==Mix::WeakBand) pair[1-bed]+=drone;
        };
        scene.draw(rate,input);
        const int expected=mix==Mix::OneSide ? (bed ? 7 : 3) : 0;
        const unsigned mask=expected ? 1u<<expected : 0u;
        scene.packet(hop/2,input);
        audio::Cues tail;
        check(scene.analyzer.takeTail(4,tail) && tail.side.index==expected,
              "a short opposite attack during a fade must preserve its band balance");
        check(directions(scene.draw(hop/2,input))==mask,
              "a distinct attack during a fade reaches the correct edge in one hop");
        for (int i=0;i<2;++i)
            check(!(directions(scene.draw(hop,input))&~mask),
                  "a fading bed cannot reverse or uncenter an attack");
    }
}

// Adjacent attacks share one 16 ms analysis window but have opposite
// beginnings and ends. A much louder first hit must not win a second time.
void consecutiveAttacks() {
    unsigned reversed=0, centered=0, surround=0;
    for (unsigned first : {0u,1u})
    for (unsigned frequency : {500u,2000u,8000u})
    for (float ambience : {0.f,.0035f})
    for (float gain : {.025f,.05f,.07f})
    for (float remaining : {0.f,.3f,.8f,1.f,1.25f}) {
        Scene scene;
        scene.profile.trail=0;
        const auto input=[=](unsigned t,float* data) {
            data[0]=data[1]=ambience*tone(t,1000);
            if (t<hop) data[first]+=.4f*tone(t,frequency);
            else if (t<2*hop) {
                const float hit=gain*tone(t,frequency);
                data[1-first]+=hit;
                data[first]+=remaining*hit;
            }
        };
        const unsigned previous=first?right:left;
        const unsigned next=remaining<.5f ? (first?left:right) : 0u;
        check(directions(scene.draw(hop,input))==previous,"first short attack is immediate");
        check(directions(scene.draw(hop,input))==next,"a second attack owns the next hop");
        check(!(directions(scene.draw(hop,input))&~next),"no false direction after the second hit stops");
        if (next) {
            Scene batch;
            check(directions(batch.draw(2*hop,input))==next,"latest clear direction wins a batched pair");
            ++reversed;
        } else ++centered;
    }
    for (unsigned count : {6u,8u})
    for (unsigned first : {0u,1u,4u,5u})
    for (float gain : {.025f,.05f,.07f}) {
        // Front and rear pairs can each form a phantom center. A single
        // panned hit and two successive hits must be distinguished.
        const unsigned second=first^1u;
        constexpr unsigned sector[]{0,2,1,8,6,4};
        const unsigned a=1u<<sector[first], b=1u<<sector[second];
        for (bool together : {true,false}) {
            Scene scene(count,count==6?0x3f:0x63f,1);
            scene.profile.trail=0;
            const auto input=[=](unsigned t,float* data) {
                if (t<hop) data[first]=.4f*tone(t,2000);
                if ((t<hop)==together) data[second]=gain*tone(t,2000);
            };
            check(directions(scene.draw(hop,input))==a,"first speaker suppresses only simultaneous spill");
            const unsigned seen=directions(scene.draw(hop,input));
            check(together ? !(seen&b) : seen==b,"a quieter second speaker appears without waiting");
            ++surround;
        }
    }
    std::printf("Consecutive attacks: %u immediate reversals, %u centered controls, %u surround checks.\n",
                reversed,centered,surround);
}

// Preserve the delay in seconds and the waveform frequency as the sample
// rate changes. At 44.1 kHz a cycle need not span an integer sample count.
float staggeredTone(unsigned t, unsigned frequency, unsigned hz) {
    if (hz==rate) return tone(t,frequency);
    return static_cast<float>(std::sin(2*std::numbers::pi*t*frequency/hz));
}

void staggeredAttacks(unsigned hz, float polarity) {
    const unsigned step=(hz+62)/125;
    unsigned checked=0;
    for (unsigned first : {0u,1u})
    for (unsigned frequency : {500u,2000u,8000u})
    for (unsigned offset : {1u,41u,128u,192u,280u,320u})
    // Close pans (up to 2.86 dB either way) must stay ambiguous after
    // the attack as well as at onset. Keep clear pans as positive controls.
    for (float ratio : {0.f,.3f,.72f,.8f,1.f,1.25f,1.38f})
    for (float gain : {.025f,.07f}) {
        Scene scene(2,3,0,hz);
        const unsigned delay=std::max(1u,offset*hz/rate);
        scene.profile.trail=0;
        const auto input=[=](unsigned t,float* data) {
            if (t<step) data[first]=.4f*staggeredTone(t,frequency,hz);
            if (t>=step+delay && t<2*step+delay) {
                data[1-first]=gain*staggeredTone(t,frequency,hz);
                data[first]=polarity*ratio*data[1-first];
            }
        };
        const unsigned next=ratio<.5f?(first?left:right):0u;
        // Split the second hop at a packet boundary unrelated to either
        // sound. The analyzer may need the next hop for a late onset.
        check(directions(scene.draw(step,input))==(first?right:left),"first staggered hit");
        scene.packet(77,input);
        const unsigned a=directions(scene.draw(step-77,input));
        const unsigned b=directions(scene.draw(step,input));
        const unsigned c=directions(scene.draw(step,input));
        if ((a|b)!=next || (c&~next))
            std::fprintf(stderr,"Staggered at %u Hz first %u tone %u delay %u ratio %g gain %g saw %u %u %u\n",
                         hz,first,frequency,delay,polarity*ratio,gain,a,b,c);
        check((a|b)==next && !(c&~next),"delayed onset and release respect direction");
        ++checked;
    }
    std::printf("Staggered stereo attacks: %u center and reversal checks at %u Hz, polarity %+.0f.\n",
                checked,hz,polarity);
}

void overlappingSurroundBands() {
    unsigned checked=0;
    // Each pair includes a 7.1 side speaker or a front/rear diagonal.
    // Test both neighboring and opposed speakers in both directions.
    constexpr unsigned sector[]{0,2,1,8,6,4,7,3};
    constexpr unsigned pairs[][2]{{0,5},{1,4},{6,7},{7,6},{6,0},{7,1}};
    for (const auto& pair : pairs)
    for (unsigned offset : {0u,41u,192u})
    for (bool fresh : {false,true}) {
        Scene scene(8,0x63f,1);
        scene.profile.trail=0;
        const unsigned first=pair[0],second=pair[1];
        const auto input=[=](unsigned t,float* data) {
            if (t<hop) data[first]=.4f*tone(t,8000);
            if (t>=hop+offset) {
                // Same-band residue must yield to the next speaker. A
                // separate bass attack at the same level must survive.
                data[first]=.08f*tone(t, fresh?125:8000);
                data[second]=.20f*tone(t,8000);
            }
        };
        const unsigned a=1u<<sector[first], b=1u<<sector[second];
        check(directions(scene.draw(hop,input))==a,"surround lead before a spectral change");
        check(directions(scene.draw(hop,input))==(fresh?(a|b):b),
              "preserve a simultaneous new band without replaying a fading speaker");
        ++checked;
    }
    std::printf("Overlapping 7.1 attacks: %u adjacent, diagonal and side checks.\n",checked);
}

void staggeredSurroundAttacks(unsigned hz) {
    const unsigned step=(hz+62)/125;
    // A loud impact is panned across two speakers. A quieter hit starts
    // elsewhere during its second hop and shares its frequency content.
    // The older pan must still reject its own weak copies.
    constexpr unsigned sector[]{0,2,1,8,6,4,7,3};
    struct Mix { unsigned lead,pan,opposite,nearby; };
    constexpr Mix mixes[]{{0,2,5,4},{1,2,4,5},{4,6,1,5},{5,7,0,4},{6,0,7,4},{7,1,6,5}};
    unsigned hits=0, controls=0;
    for (unsigned n : {6u,8u})
    for (const auto mix : mixes) {
        if (n==6 && (mix.lead>=6 || mix.pan>=6)) continue;
        for (unsigned offset : {0u,41u,192u,320u})
        for (unsigned frequency : {500u,2000u,8000u})
        for (bool concurrent : {false,true})
        for (bool across : {false,true}) {
            Scene scene(n,n==6 ? 0x3f : 0x63f,1,hz);
            const unsigned delay=offset*hz/rate;
            scene.profile.trail=0;
            const unsigned second=across ? mix.opposite : mix.nearby;
            const auto input=[=](unsigned t,float* data) {
                const auto wave=staggeredTone(t,frequency,hz);
                data[mix.lead]=.4f*wave;
                data[mix.pan]=.18f*wave;
                if (concurrent || t>=step+delay) data[second]=.055f*wave;
            };
            const auto lead=1u<<sector[mix.lead];
            check(directions(scene.draw(step,input))==lead,"first surround pan has a single bearing");
            scene.packet(123,input);
            const auto seen=directions(scene.draw(step-123,input));
            const bool distinct=across && !concurrent;
            const auto expected=lead|(distinct ? 1u<<sector[second] : 0u);
            if (seen!=expected)
                std::fprintf(stderr,"Surround at %u Hz %u channels lead %u second %u delay %u tone %u expected %x saw %x\n",
                             hz,n,mix.lead,second,delay,frequency,expected,seen);
            check(seen==expected,"isolated late speaker survives the existing pan in its first hop");
            if (distinct) ++hits;
            else ++controls;
        }
    }
    std::printf("Staggered surround attacks: %u separate hits and %u pan controls at %u Hz.\n",hits,controls,hz);
}

void briefDipAndPacketGap() {
    // A 24 ms dip produces just two complete low-power windows. It must
    // not re-arm detection when the previous tone returns.
    Scene scene;
    scene.profile.trail = 0;
    auto input = [](unsigned t, float* pair) {
        pair[0] = (t >= 25 * hop && t < 28 * hop ? .012f : .4f) * tone(t, 2000);
    };
    for (unsigned i = 0; i < 35; ++i) {
        const auto out = scene.draw(hop, input);
        if (i >= 25) check(!directions(out), "brief dip cannot retrigger a steady tone");
    }

    // A timestamp gap of a whole analysis window is different from
    // continuous, quieter samples. Only the gap clears the old reference.
    for (bool gap : {false, true}) {
        Scene source;
        source.profile.trail = 0;
        audio::Cues tail;
        constexpr uint64_t stamp = 10000000, hopTicks = 80000;
        source.analyzer.beginPacket(stamp, 25 * hop, 4, tail);
        source.draw(25 * hop, input);
        const auto next = stamp + (gap ? 27 : 25) * hopTicks;
        check(!source.analyzer.beginPacket(next, hop, 4, tail), "aligned packet has no tail");
        const auto out = source.draw(hop, [](unsigned t, float* pair) {
            pair[0] = .06f * tone(t, 2000);
        });
        check(directions(out) == (gap ? left : 0u), "event history respects the sample clock gap");
    }
}

void detectionBeforeAggregation() {
    for (int detection : {0, 1, 2}) {
        for (float peak : {.003f, .009f}) {
            // Two opposite onsets within a single 30 Hz draw. The second
            // clears only Sensitive at .003 and Standard or Sensitive at .009.
            const auto input = [=](unsigned t, float* pair) {
                if (t < hop) pair[0] = .3f * tone(t, 2000);
                if (t >= 2 * hop) pair[1] = peak * tone(t, 2000);
            };
            const unsigned expected = detection >= (peak < .005f ? 2 : 1) ? right : left;
            Scene batch;
            batch.profile.detection = detection;
            check(directions(batch.draw(4 * hop, input)) == expected,
                  "a subthreshold hit cannot erase a valid cue within one packet");

            Scene delayed;
            delayed.profile.detection = detection;
            delayed.gate.busy = true;
            delayed.packet(2 * hop, input);
            check(delayed.worker.waiting() && !delayed.shared.waiting(), "first event deferred by busy UI");
            delayed.gate.busy = false;
            check(directions(delayed.draw(2 * hop, input)) == expected,
                  "the same cue wins across a delayed handoff");
        }
    }
}

void oneShot() {
    // In speaker map coverage the raw current level could restart a marker
    // even if the lateral winner was correctly cleared between UI draws.
    Scene scene(8, 0x63f, 1);
    scene.profile.trail = 60;
    auto pulse = [](unsigned t, float* data) { data[6] = .3f * tone(t, 2000); };
    check(directions(scene.draw(hop, pulse)) == left, "isolated marker is visible");
    const auto start = scene.clockMs();
    check(directions(scene.take(start + 16)) == left, "marker survives a draw without new audio");
    check(!directions(scene.take(start + 60)), "cached reading cannot restart a spent marker");

    Scene late;
    late.gate.busy = true;
    late.packet(hop, [](unsigned t, float* data) { data[0] = .3f * tone(t, 2000); });
    late.gate.busy = false;
    late.worker.tryPublish(late.gate, late.shared);
    check(!directions(late.take(late.clockMs() + 70)), "delayed handoff cannot revive an expired onset");
}

void transitions() {
    Scene scene;
    scene.profile.trail = 700;
    auto hit = [](float l, float r) {
        return [=](unsigned t, float* pair) {
            pair[0] = l * tone(t, 2000);
            pair[1] = r * tone(t, 2000);
        };
    };
    check(directions(scene.draw(hop, hit(.1f, 0))) == left, "strong isolated onset appears in one hop");
    check(directions(scene.draw(2 * hop, hit(0, .5f))) == right, "clear reversal replaces the prior marker");
    scene.analyzer.reset();
    scene.worker.discontinuity();
    check(!directions(scene.draw(hop, hit(0, 0))), "a discontinuity clears every previous marker");
    check(!directions(scene.draw(2 * hop, hit(.2f, .18f))), "near-equal stereo cannot choose a side");

    // A replacement stream can share the exact format and discontinuity
    // counter. No cue from the old stream may outlive that change.
    Scene replaced;
    replaced.profile.trail = 700;
    check(directions(replaced.draw(hop, hit(.4f, 0))) == left, "marker before stream replacement");
    ++replaced.source.streamId;
    replaced.analyzer.reset();
    check(!directions(replaced.draw(hop, hit(0, 0))), "a new stream clears an older marker immediately");
}

void routing() {
    auto pulse = [](unsigned channel) {
        return [=](unsigned t, float* data) { data[channel] = .3f * tone(t, 1000); };
    };
    for (int coverage : {0, 1}) {
        Scene mono(1, 4, coverage), unknown(6, 0, coverage), bass(8, 0x63f, coverage);
        check(!directions(mono.draw(2 * hop, pulse(0))), "mono cannot invent a direction");
        check(!directions(unknown.draw(2 * hop, pulse(0))), "unmapped channels cannot invent a direction");
        check(!directions(bass.draw(2 * hop, pulse(3))), "LFE cannot invent a direction");
    }
    Scene activity(2, 3, 2);
    check(!directions(activity.draw(2 * hop, pulse(1))), "activity-only remains undirected");
    // The Windows 7.1 layout is FL, FR, FC, LFE, BL, BR, SL, SR.
    constexpr int positions[]{0, 2, 1, 8, 6, 4, 7, 3};
    for (unsigned channel = 0; channel < 8; ++channel) {
        if (channel == 3) continue;
        Scene map(8, 0x63f, 1);
        check(directions(map.draw(2 * hop, pulse(channel))) == (1u << positions[channel]),
              "a discrete onset reaches its actual 7.1 sector");
    }
    // A low-frequency impact is spread across several speakers. A quieter,
    // high-frequency hit originates behind the listener at the same time.
    Scene overlap(8,0x63f,1);
    const auto changes=overlap.draw(hop,[](unsigned t,float* data) {
        const float low=.45f*tone(t,125);
        data[0]=low;
        data[1]=low*.12f;
        data[2]=low*.08f;
        data[3]=low*2;
        data[5]=.05f*tone(t,8000);
        data[7]=low*.15f;
    });
    check(directions(changes)==((1u<<0)|(1u<<4)), "a distinct quiet hit survives weaker surround copies");
    check(changes.level[8]>0, "bass activity remains undirected");
    Scene pair(8,0x63f,1);
    auto both=pair.draw(hop,[](unsigned t,float* data) {
        data[0]=.4f*tone(t,1000);
        data[5]=.04f*tone(t,1000);
    });
    check(directions(both)==((1u<<0)|(1u<<4)), "two independent speakers retain their own levels");
    Scene behind(8,0x63f,1);
    auto rear=behind.draw(hop,[](unsigned t,float* data) {
        data[4]=.4f*tone(t,1000);
        data[5]=.04f*tone(t,1000);
    });
    check(directions(rear)==1u<<6, "a weak rear pan copy does not create a second bearing");
    for (unsigned side : {0u,1u}) {
        const auto pan=[=](unsigned t,float* data) {
            data[side]=.04f*tone(t,1000);
            data[4+side]=.3f*tone(t,1000);
        };
        const unsigned back=1u<<positions[4+side], front=1u<<positions[side];
        Scene six(6,0x3f,1), eight(8,0x63f,1);
        check(directions(six.draw(hop,pan))==back, "rear 5.1 has no intervening side speaker");
        check(directions(eight.draw(hop,pan))==(front|back), "7.1 preserves separated same-side events");
    }
    for (float followUp : {.02f,.3f}) {
        Scene center(6,0x3f,1);
        center.profile.trail=0;
        const auto render=[=](unsigned t,float* data) {
            if (t<2*hop) {
                data[0]=data[1]=.4f*tone(t,4000);
                data[2]=.18f*tone(t,4000);
            } else data[2]=followUp*tone(t,125);
        };
        check(directions(center.draw(2*hop,render))==5u, "two front speakers reject the quieter center copy");
        check(directions(center.draw(hop,render))==(followUp>.1f ? 2u : 0u),
              "a delayed center tail stays dark but a strong new center hit survives");
    }
}

void cadence(unsigned hz) {
    const unsigned step = rate / hz;
    unsigned correct = 0, wrong = 0, missed = 0, worst = 0;
    for (unsigned side : {0u, 1u}) {
        const unsigned expected = side == 0 ? left : right;
        // Sweep onset phase relative to both the UI and audio hop clocks.
        for (unsigned phase = 0; phase < 48; ++phase) {
            Scene scene;
            const unsigned start = 2 * step + phase * step / 48;
            unsigned first = 0, seen = 0;
            while (scene.elapsed < start + 4 * step) {
                auto out = scene.draw(step, [=](unsigned t, float* pair) {
                    if (t >= start && t < start + 3 * hop)
                        pair[side] = .3f * tone(t - start, 2000);
                });
                const auto visible = directions(out);
                if (scene.elapsed <= start) check(!visible, "marker appeared before onset");
                seen |= visible;
                if (visible && !first) first = scene.elapsed - start;
            }
            if (!seen) ++missed;
            else if (seen != expected) ++wrong;
            else ++correct;
            worst = std::max(first, worst);
        }
    }
    std::printf("Synthetic stereo at %u Hz: %u correct, %u wrong, %u missed. "
                "Worst onset to first scheduled frame %.2f ms (no device or display).\n",
                hz, correct, wrong, missed, 1000. * worst / rate);
    check(correct == 96 && !wrong && !missed, "all isolated onsets reach the expected side");
    check(worst <= step + 2 * hop, "strong onset visible within one analysis window and a draw");
}

// Vary the phase of a short, panned noise burst independently of the
// capture and draw clocks. The background differs between the channels
// and continues changing during every hit, including centered controls.
void backgroundSweep(unsigned hz) {
    const unsigned step=rate/hz;
    unsigned correct=0, wrong=0, missed=0, falseSide=0, ambiguous=0, stray=0;
    constexpr unsigned seeds=480, trials=2*seeds;
    // Keep each background and phase fixed while varying the burst level.
    // Replay each panned case with just a 1.94 dB lead as a second control.
    for (const float amplitude : {.075f, .17f})
    for (const bool close : {false, true})
    for (unsigned trial=0; trial<seeds; ++trial) {
        Scene scene;
        const unsigned direction=trial%3;
        if (close && direction==2) continue;
        const unsigned start=rate/2+(trial*307)%step;
        const float opposite=close ? .8f : .3f;
        unsigned random=0x936fa91u+trial;
        unsigned seen=0;
        const auto generate=[&](unsigned t, float* pair) {
            const double time=double(t)/rate;
            const float bed=static_cast<float>(.032+.009*std::sin(14.*time));
            pair[trial%2]=bed*static_cast<float>(std::sin(2.*std::numbers::pi*223*time));
            pair[1-trial%2]=.45f*bed*static_cast<float>(std::sin(2.*std::numbers::pi*331*time));
            if (t<start || t>=start+6*hop) return;
            random=1664525u*random+1013904223u;
            const float burst=(float(random>>8)/8388608.f-1.f)*amplitude*(1.f-(t-start)/(6.f*hop));
            pair[0]+=direction==1 ? burst*opposite : burst;
            pair[1]+=direction==0 ? burst*opposite : burst;
        };
        while (scene.elapsed<start+6*hop+2*step) {
            const auto mask=directions(scene.draw(step,generate));
            if (scene.elapsed<=start) {
                if (scene.elapsed>=rate/3 && mask) ++stray;
            } else seen|=mask;
        }
        if (close) {
            if (seen) ++ambiguous;
        } else if (direction==2) {
            if (seen) ++falseSide;
        } else if (!seen) ++missed;
        else if (seen==(direction==0?left:right)) ++correct;
        else ++wrong;
    }
    std::printf("Variable background at %u Hz: %u/%u correct, %u missed, %u wrong, "
                "%u/%u centered false sides, %u/%u near-center false sides, %u stray frames.\n",
                hz,correct,trials*2/3,missed,wrong,falseSide,trials/3,ambiguous,trials*2/3,stray);
    std::fflush(stdout);
    check(!wrong && !falseSide && !ambiguous && !stray && correct==trials*2/3, "known bursts over varying stereo levels");
}
} // namespace

int wmain() {
    mixedAudio();
    afterSilence();
    repeatedHits("Repeated synthetic hits",{5,9},{.04f,.07f},false);
    repeatedHits("Short-gap hits",{1,2,3},{.04f,.07f,.12f},true);
    repeatedHits("Direct transitions",{0},{.04f,.07f,.12f,.16f,.20f,.25f,.26f,.27f,
                 .28f,.29f,.30f,.31f,.32f,.33f,.34f,.35f},true);
    partialTransitions();
    repeatedIdleProbes();
    distinctAttackDuringFade();
    consecutiveAttacks();
    for (unsigned hz : {44100u,48000u,88200u,96000u,192000u}) {
        staggeredAttacks(hz,1.f);
        staggeredAttacks(hz,-1.f);
        staggeredSurroundAttacks(hz);
    }
    overlappingSurroundBands();
    briefDipAndPacketGap();
    detectionBeforeAggregation();
    oneShot();
    transitions();
    routing();
    cadence(30);
    cadence(60);
    backgroundSweep(30);
    backgroundSweep(60);
    return 0;
}
