// SPDX-License-Identifier: GPL-3.0-or-later
#include "SpatialProcessor.h"
#include "pipewire_audio.h"
#include <dlfcn.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>
static void check(bool value, const char *what) { if (!value) { std::fprintf(stderr, "%s\n", what); std::exit(1); } }
int main(int argc,char** argv) {
    check(argc==2,"module path required");
    void* module=dlopen(argv[1],RTLD_NOW|RTLD_LOCAL);
    if(!module) {std::fprintf(stderr,"%s\n",dlerror());return 1;}
    using Entry=bool(*)(const void*,const char*,void*,void*);
    const auto entry=reinterpret_cast<Entry>(dlsym(module,"pengvin_mod_v2"));
    check(entry && !entry(nullptr,nullptr,nullptr,nullptr),"loadable v2 entry rejects null tables");
    check(!dlsym(module,"pengvin_plugin_init"),"retired custom loader entry removed");
    dlclose(module);
    using namespace spotify_radio;
    check(spatialGain({}, {36,0,0}, {}, {1,0,0}, false, true).left == 0, "range cutoff");
    check(spatialGain({}, {}, {}, {}, true, false).left == 0, "receiver off");
    {
        radio::AudioConfig config;
        SpatialProcessor dsp(config.spatial,48000);
        std::vector<short> in(960),out(960);
        for (unsigned i=0;i<480;++i) in[i*2]=in[i*2+1]=short(16384*std::sin(i*6.28318530718/48));
        auto rms=[&] { double energy=0; for (auto sample:out) energy+=std::pow(sample/32768.,2); return std::sqrt(energy/out.size()); };
        for (int n=0;n<200;++n) dsp.render(in.data(),out.data(),480,{1,1},1);
        check(std::abs(rms()-.126)<.006,"full-level music normalizes to the station level");
        dsp.setRadioVolume(.25f);
        for (int n=0;n<200;++n) dsp.render(in.data(),out.data(),480,{1,1},1);
        check(std::abs(rms()-.0315)<.0015,"station normalization precedes the shared slider");
    }
    {   // A player's own slider at -30 dB (YouTube turned low) is brought back to station level.
        radio::AudioConfig config;
        SpatialProcessor dsp(config.spatial,48000);
        std::vector<short> in(960),out(960);
        for (unsigned i=0;i<480;++i) in[i*2]=in[i*2+1]=short(518*std::sin(i*6.28318530718/48));
        auto rms=[&] { double energy=0; for (auto sample:out) energy+=std::pow(sample/32768.,2); return std::sqrt(energy/out.size()); };
        for (int n=0;n<2000;++n) dsp.render(in.data(),out.data(),480,{1,1},1);
        check(std::abs(rms()-.126)<.01,"quiet player output normalizes to the station level");
    }
    for (float rate : {44100.f, 48000.f, 96000.f}) {
        SpatialParameters settings; settings.interior = 1; settings.targetRms = 0;
        SpatialProcessor dsp(settings, rate);
        unsigned frames = unsigned(rate / 100);
        std::vector<short> in(frames * 2, 32767), out(frames * 2);
        for (int block = 0; block < 100; ++block) {
            dsp.render(in.data(), out.data(), frames, {1,1}, 1);
            for (auto v : out) check(std::abs(int(v)) <= 32112, "bounded peak");
        }
        check(out.back() > 29000, "audible settled interior");
        for (int block = 0; block < 200; ++block) dsp.render(in.data(), out.data(), frames, {}, 1);
        check(!dsp.render(in.data(), out.data(), frames, {}, 1), "settles to silence");
    }
}
