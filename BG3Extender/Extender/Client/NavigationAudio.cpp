#include "NavigationAudio.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <array>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <string>
#pragma comment(lib, "winmm.lib")

namespace bg3se::navigation::audio {
namespace {
int64_t Now() { return std::chrono::duration_cast<std::chrono::milliseconds>(
    std::chrono::steady_clock::now().time_since_epoch()).count(); }
class Engine {
public:
    bool Add(std::shared_ptr<Clip> clip,float gain,float pan,float pitch) {
        if(!clip || !Valid(gain,pan,pitch) || deadline_.load()<Now()) return false;
        std::lock_guard lock(mutex_); Start();
        if(oneshots_.size()>=24) oneshots_.erase(oneshots_.begin());
        Voice voice; voice.Sound=std::move(clip); voice.Gain=gain; voice.Pan=pan; voice.Pitch=pitch;
        oneshots_.push_back(std::move(voice)); return true;
    }
    bool SetTone(int slot,float hz,float gain,float pan) {
        if(slot<0 || slot>=8 || !Valid(gain,pan,hz) || deadline_.load()<Now()) return false;
        std::lock_guard lock(mutex_); if(gain>0) Start();
        auto& voice=tones_[slot]; voice.Sound.reset(); voice.Frequency=hz; voice.Gain=gain; voice.Pan=pan;
        return true;
    }
    bool SetLoop(int slot,std::shared_ptr<Clip> clip,float gain,float pan,float pitch) {
        if(slot<0 || slot>=8 || !clip || !Valid(gain,pan,pitch) || deadline_.load()<Now()) return false;
        std::lock_guard lock(mutex_); if(gain>0) Start();
        auto& voice=tones_[slot];
        if(voice.Sound!=clip) voice.Position=0;
        voice.Sound=std::move(clip); voice.Loop=true; voice.Gain=gain; voice.Pan=pan; voice.Pitch=pitch;
        return true;
    }
    void Renew(bool active) { deadline_.store(active?Now()+500:0); }
    void Stop() {
        deadline_.store(0); std::lock_guard lock(mutex_); oneshots_.clear();
        for(auto& voice:tones_) voice.Gain=0;
    }
    void Close() {
        Stop(); if(worker_.joinable()) { worker_.request_stop(); worker_.join(); }
    }
    ~Engine() { Close(); }
    bool Running() const { return running_.load(); }
    unsigned Error() const { return error_.load(); }
private:
    static bool Valid(float a,float b,float c) { return std::isfinite(a)&&std::isfinite(b)&&std::isfinite(c); }
    void Start() {
        if(finished_.load() && Now()>=retryAt_.load() && worker_.joinable()) worker_.join();
        if(!worker_.joinable()) { finished_.store(false); worker_=std::jthread([this](std::stop_token stop){ Run(stop); }); }
    }
    void Run(std::stop_token stop) {
        WAVEFORMATEX format{}; format.wFormatTag=WAVE_FORMAT_PCM; format.nChannels=2;
        format.nSamplesPerSec=Rate; format.wBitsPerSample=16; format.nBlockAlign=4;
        format.nAvgBytesPerSec=Rate*4;
        HWAVEOUT output{};
        auto opened=waveOutOpen(&output,WAVE_MAPPER,&format,0,0,CALLBACK_NULL);
        error_.store(opened);
        if(opened!=MMSYSERR_NOERROR) { retryAt_.store(Now()+5000); finished_.store(true); return; }
        running_.store(true);
        constexpr size_t Frames=480;
        struct Buffer { std::array<int16_t,Frames*2> Samples{}; WAVEHDR Header{}; bool Pending{}; };
        std::array<Buffer,3> buffers{};
        for(auto& buffer:buffers) {
            buffer.Header.lpData=reinterpret_cast<LPSTR>(buffer.Samples.data());
            buffer.Header.dwBufferLength=sizeof(buffer.Samples);
            waveOutPrepareHeader(output,&buffer.Header,sizeof(WAVEHDR));
        }
        bool wasActive=false;
        while(!stop.stop_requested()) {
            bool active=deadline_.load()>Now();
            if(!active) {
                if(wasActive) {
                    waveOutReset(output);
                    std::lock_guard lock(mutex_); oneshots_.clear();
                    for(auto& voice:tones_) voice.Gain=0;
                    for(auto& buffer:buffers) buffer.Pending=false;
                }
                wasActive=false; std::this_thread::sleep_for(std::chrono::milliseconds(5)); continue;
            }
            wasActive=true;
            for(auto& buffer:buffers) {
                if(buffer.Pending && !(buffer.Header.dwFlags&WHDR_DONE)) continue;
                std::array<float,Frames*2> mix{};
                {
                    std::lock_guard lock(mutex_);
                    for(auto& voice:tones_) if(voice.Gain>0) Mix(voice,mix.data(),Frames);
                    for(auto it=oneshots_.begin();it!=oneshots_.end();)
                        if(!Mix(*it,mix.data(),Frames)) it=oneshots_.erase(it); else ++it;
                }
                for(size_t i=0;i<mix.size();++i)
                    buffer.Samples[i]=int16_t(std::clamp(mix[i],-0.95f,0.95f)*32767.f);
                buffer.Header.dwFlags&=~WHDR_DONE;
                buffer.Pending=waveOutWrite(output,&buffer.Header,sizeof(WAVEHDR))==MMSYSERR_NOERROR;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        waveOutReset(output);
        for(auto& buffer:buffers) waveOutUnprepareHeader(output,&buffer.Header,sizeof(WAVEHDR));
        waveOutClose(output);
        running_.store(false); finished_.store(true);
    }
    std::mutex mutex_;
    std::vector<Voice> oneshots_;
    std::array<Voice,8> tones_{};
    std::atomic<int64_t> deadline_{};
    std::atomic<int64_t> retryAt_{};
    std::atomic<unsigned> error_{};
    std::atomic<bool> running_{},finished_{};
    std::jthread worker_;
};
Engine& GetEngine() { static Engine engine; return engine; }
std::shared_ptr<Clip> Cached(std::string_view bytes) {
    // Lua calls on the update thread; the mixer retains shared clips, not this cache.
    static std::unordered_map<std::string,std::shared_ptr<Clip>> cache;
    auto key=std::string(bytes);
    auto it=cache.find(key); if(it!=cache.end()) return it->second;
    auto clip=Decode(bytes); if(!clip) return {};
    if(cache.size()>=64) cache.clear();
    cache.emplace(std::move(key),clip); return clip;
}
}
bool Play(std::string_view bytes,float gain,float pan,float pitch) { return GetEngine().Add(Cached(bytes),gain,pan,pitch); }
bool Tone(int slot,float frequency,float gain,float pan) { return GetEngine().SetTone(slot,frequency,gain,pan); }
bool Loop(int slot,std::string_view bytes,float gain,float pan,float pitch) { return GetEngine().SetLoop(slot,Cached(bytes),gain,pan,pitch); }
void Renew(bool active) { GetEngine().Renew(active); }
void Stop() { GetEngine().Stop(); }
void Shutdown() { GetEngine().Close(); }
bool Running() { return GetEngine().Running(); }
unsigned Error() { return GetEngine().Error(); }
}
