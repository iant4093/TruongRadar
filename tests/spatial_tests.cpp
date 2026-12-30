// Drive two independent spatial mixers from emitter coordinates. All PCM is
// generated and consumed in memory. No audio endpoint, game, or mic is used.
#include "analysis.h"
#include "signal.h"
#include <x3daudio.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <numbers>
#include <vector>
#pragma comment(lib, "xaudio2.lib")

#ifdef TRUONGRADAR_OPENAL
#define AL_ALEXT_PROTOTYPES
#include <AL/al.h>
#include <AL/alc.h>
#include <AL/alext.h>
#endif

namespace {
using namespace radar;
void check(bool ok, const char* why) {
    if (!ok) { std::fprintf(stderr, "Spatial test failed: %s\n",why); std::exit(1); }
}
constexpr unsigned rate=48000, frames=rate/5;
using Samples=std::vector<float>;
Samples hit(unsigned phase) {
    Samples samples(frames);
    unsigned state=phase+7;
    const unsigned start=rate/20+phase;
    for (unsigned i=start;i<start+rate/20;++i) {
        state=1664525u*state+1013904223u;
        samples[i]=.35f*(static_cast<float>(state>>8)/8388608.f-1.f)*std::exp(-.0014f*(i-start));
    }
    return samples;
}

struct DirectXMix {
    X3DAUDIO_HANDLE instance{};
    explicit DirectXMix(unsigned mask) {
        check(SUCCEEDED(X3DAudioInitialize(mask,X3DAUDIO_SPEED_OF_SOUND,instance)),"X3DAudio init");
    }
    Samples render(const Samples& mono,unsigned n,float x,float z) const {
        X3DAUDIO_LISTENER listener{};
        listener.OrientFront={0,0,1};
        listener.OrientTop={0,1,0};
        X3DAUDIO_EMITTER source{};
        source.OrientFront={0,0,1};
        source.OrientTop={0,1,0};
        source.Position={x,0,z};
        source.ChannelCount=1;
        source.CurveDistanceScaler=1;
        source.DopplerScaler=1;
        float gains[8]{};
        X3DAUDIO_DSP_SETTINGS settings{};
        settings.SrcChannelCount=1;
        settings.DstChannelCount=n;
        settings.pMatrixCoefficients=gains;
        X3DAudioCalculate(instance,&listener,&source,X3DAUDIO_CALCULATE_MATRIX,&settings);
        Samples mix(frames*n);
        for (unsigned i=0;i<frames;++i)
            for (unsigned j=0;j<n;++j) mix[i*n+j]=mono[i]*gains[j];
        return mix;
    }
};

#ifdef TRUONGRADAR_OPENAL
struct OpenALMix {
    ALCdevice* device=alcLoopbackOpenDeviceSOFT(nullptr);
    ALCcontext* context{};
    explicit OpenALMix(unsigned mask) {
        check(device!=nullptr,"OpenAL loopback");
        const ALCint options[]{ALC_FORMAT_CHANNELS_SOFT,mask==3?ALC_STEREO_SOFT:
            mask==0x3f?ALC_5POINT1_SOFT:ALC_7POINT1_SOFT,
            ALC_FORMAT_TYPE_SOFT,ALC_FLOAT_SOFT,ALC_FREQUENCY,rate,ALC_HRTF_SOFT,ALC_FALSE,0};
        context=alcCreateContext(device,options);
        check(context && alcMakeContextCurrent(context),"OpenAL mix format");
    }
    ~OpenALMix() {
        alcMakeContextCurrent(nullptr);
        alcDestroyContext(context);
        alcCloseDevice(device);
    }
    Samples render(const Samples& mono,unsigned n,float x,float z) const {
        ALuint buffer{}, source{};
        alGenBuffers(1,&buffer);
        alBufferData(buffer,AL_FORMAT_MONO_FLOAT32,mono.data(),frames*sizeof(float),rate);
        alGenSources(1,&source);
        alSourcei(source,AL_BUFFER,static_cast<ALint>(buffer));
        alSource3f(source,AL_POSITION,x,0,-z); // OpenAL's forward direction is -Z.
        alSourcePlay(source);
        Samples mix(frames*n);
        alcRenderSamplesSOFT(device,mix.data(),frames);
        alDeleteSources(1,&source);
        alDeleteBuffers(1,&buffer);
        check(alGetError()==AL_NO_ERROR && alcGetError(device)==ALC_NO_ERROR,"OpenAL render");
        return mix;
    }
};
#endif

// Use off-grid packet boundaries, independent of analysis and refresh clocks.
unsigned read(const Samples& pcm,unsigned n,unsigned mask,unsigned hz,bool trace=false) {
    audio::Analyzer detector(rate,n,mask);
    audio::CueBuffer queue;
    Envelope envelope;
    Profile p;
    p.mode=4; p.coverage=n==2?0:1; p.application=false;
    Frame f;
    f.channels=n; f.mask=mask; f.running=true;
    unsigned seen=0, pos=0;
    for (unsigned end=rate/hz;end<=frames;end+=rate/hz) {
        while (pos<end) {
            const auto count=std::min(end-pos,241u);
            audio::Cues current,peaks;
            const auto* bytes=reinterpret_cast<const unsigned char*>(pcm.data()+pos*n);
            pos+=count;
            if (detector.consume(bytes,count,audio::Encoding::F32,sizeof(float),4,current,peaks)) {
                if (trace && peaks.active()) {
                    std::printf("  Draw at sample %u, sector onset levels in dB:",pos);
                    for (const float value : peaks.level) std::printf(" %.1f",72.f*(value-1));
                    std::puts("");
                }
                queue.append(current,peaks,1000+pos*1000/rate);
            }
        }
        const auto now=1000+end*1000/rate;
        const auto cues=queue.take(now);
        f.level=cues.level; f.accent=cues.accent; f.side=cues.side;
        const auto visible=envelope.update(f,p,now);
        for (unsigned i=0;i<9;++i)
            if (visible.level[i]>.004f) seen|=1u<<i;
    }
    return seen;
}

template<class Mixer>
void exercise(const char* name) {
    unsigned passed=0, total=0;
    for (const unsigned n : {2u,8u}) {
        const unsigned mask=n==2?3u:0x63fu;
        Mixer mixer(mask);
        for (const int degrees : {-135,-90,-45,0,45,90,135,180}) {
            // Stereo cannot separate front from rear. A source directly
            // behind lies between two rear speakers on the 7.1 ring.
            const unsigned expected=n==2 ? (degrees==0 || degrees==180 ? 0 : 1u<<(degrees<0?7:3)) :
                degrees==180 ? (1u<<4)|(1u<<6) : 1u<<((degrees/45+9)%8);
            const float angle=degrees*std::numbers::pi_v<float>/180;
            for (unsigned phase : {0u,97u,203u,377u}) {
                const auto pcm=mixer.render(hit(phase),n,std::sin(angle),std::cos(angle));
                check(std::any_of(pcm.begin(),pcm.end(),[](float x){return std::abs(x)>.01f;}),"audible mix");
                std::array<double,8> power{};
                for (size_t k=0;k<pcm.size();++k) power[k%n]+=pcm[k]*pcm[k];
                if (n==8 && !phase) {
                    std::printf("%s %d degrees channel rms",name,degrees);
                    for (double value : power) std::printf(" %.4f",std::sqrt(value/frames));
                    std::puts("");
                }
                for (unsigned hz : {30u,60u}) {
                    const auto seen=read(pcm,n,mask,hz);
                    ++total;
                    // Some mixers leave the center speaker unused. Require
                    // both front channels for a phantom center in that case.
                    const unsigned target=n==8 && !degrees && power[2]<1.e-9 ? 5u : expected;
                    const unsigned neighbors=((target<<1)|(target>>7)|(target>>1)|(target<<7))&255;
                    if (n==2 ? seen==target : (seen&target)==target && !(seen&~(target|neighbors))) ++passed;
                    else std::printf("%s %uch %d degrees phase %u %uHz expected %x saw %x\n",
                                     name,n,degrees,phase,hz,target,seen);
                }
            }
        }
    }
    std::printf("Spatial mixer %s: %u/%u positions and frame phases passed\n",name,passed,total);
    std::fflush(stdout);
    check(passed==total,"spatial matrix to visible sectors");
}

// Bearings between speakers are mixed into multiple channels. A direction
// must include the strongest measured speaker and stay near the emitter.
// Weak stereo pans may go dark, but must never point the other way.
template<class Mixer>
void offAxis(const char* name) {
    constexpr unsigned sectors[]{0,2,1,8,6,4,7,3};
    unsigned trials=0, errors=0, quiet=0;
    for (unsigned n : {2u,6u,8u}) {
        const unsigned mask=n==2?3u:n==6?0x3fu:0x63fu;
        Mixer mixer(mask);
        for (int degrees=-175;degrees<180;degrees+=5) {
            if (degrees%45==0) continue;
            const float angle=degrees*std::numbers::pi_v<float>/180;
            const auto pcm=mixer.render(hit((degrees+180)*11%384),n,std::sin(angle),std::cos(angle));
            std::array<double,8> power{};
            for (size_t k=0;k<pcm.size();++k) power[k%n]+=pcm[k]*pcm[k];
            power[3]=0; // LFE cannot vote for a direction
            const auto loud=std::max_element(power.begin(),power.end());
            check(*loud>.001,"off-axis mix has a signal");
            const unsigned principal=sectors[loud-power.begin()];
            for (unsigned hz : {30u,60u}) {
                ++trials;
                const unsigned seen=read(pcm,n,mask,hz);
                bool ok=true;
                if (n==2) {
                    const unsigned correct=degrees<0?128u:8u;
                    const auto low=std::min(power[0],power[1]);
                    if (!seen) ++quiet;
                    ok=seen==correct || (!seen && *loud<4*low);
                } else {
                    ok=(seen&(1u<<principal)) && std::popcount(seen)<=2;
                    for (int s=0;s<8;++s) if (seen&(1u<<s)) {
                        const double delta=std::remainder((s-1)*45.-degrees,360.);
                        if (std::abs(delta)>(n==6?90:60)) ok=false;
                    }
                }
                if (!ok && ++errors<=32) {
                    std::printf("%s off-axis %uch %d deg %u Hz, strongest %u observed %x (relative dB)",
                                name,n,degrees,hz,principal,seen);
                    for (unsigned k=0;k<n;++k) std::printf(" %.1f",10*std::log10(power[k]/ *loud+1.e-9));
                    std::puts("");
                    if (hz==60) read(pcm,n,mask,hz,true);
                }
            }
        }
    }
    std::printf("Off-axis %s: %u/%u checks passed, %u weak stereo pans left dark\n",
                name,trials-errors,trials,quiet);
    std::fflush(stdout);
    check(!errors,"directions between speaker positions");
}
}

int wmain() {
    exercise<DirectXMix>("X3DAudio");
    offAxis<DirectXMix>("X3DAudio");
#ifdef TRUONGRADAR_OPENAL
    exercise<OpenALMix>("OpenAL Soft");
    offAxis<OpenALMix>("OpenAL Soft");
#endif
    return 0;
}
