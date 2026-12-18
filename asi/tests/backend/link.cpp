// SPDX-License-Identifier: GPL-3.0-or-later
// Game-audio mode: the player's stream stays where it is, plays at -80 dB on the desktop, and its
// recording reaches the game at the player's own level. Runs inside isolated_audio.py.
#include "pipewire_audio.h"
#include "spotify_radio.h"
#include "mock_spotify.h"
#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <spa/param/props.h>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <thread>
#include <unistd.h>
#include <spawn.h>
#include <signal.h>
#include <sys/wait.h>
#include "graph.h"
extern char **environ;
static void check(bool v,const char *message) { if (!v) { std::fprintf(stderr,"FAIL: %s\n",message); std::exit(1); } std::fprintf(stderr,"ok: %s\n",message); }
class SoundFixture {
    pw_thread_loop *loop{};
    pw_stream *sink{}, *source{};
    uint64_t frame{};
    static void capture(void *data) {
        auto& s=*static_cast<SoundFixture*>(data);
        auto *buf=pw_stream_dequeue_buffer(s.sink); if (!buf) return;
        const auto& d=buf->buffer->datas[0];
        if (d.data && d.chunk) {
            const auto *samples=reinterpret_cast<const short*>(static_cast<const char*>(d.data)+d.chunk->offset);
            int peak=0;
            for (uint32_t i=0;i<d.chunk->size/2;++i) peak=std::max(peak,std::abs(int(samples[i])));
            auto old=s.peak.load(); while (old<peak && !s.peak.compare_exchange_weak(old,peak)) {}
        }
        pw_stream_queue_buffer(s.sink,buf);
    }
    static void play(void *data) {
        auto& s=*static_cast<SoundFixture*>(data);
        auto *buf=pw_stream_dequeue_buffer(s.source); if (!buf) return;
        auto& d=buf->buffer->datas[0];
        if (d.data && d.chunk) {
            const auto n=uint32_t(std::min<uint64_t>(buf->requested ? buf->requested : 1024,d.maxsize/4));
            auto *samples=static_cast<short*>(d.data);
            for (uint32_t i=0;i<n;++i) {
                const auto v=short(10000*std::sin(double(s.frame++)*6.28318530718*440/48000));
                samples[i*2]=samples[i*2+1]=v;
            }
            d.chunk->offset=0; d.chunk->stride=4; d.chunk->size=n*4; buf->size=n;
        }
        pw_stream_queue_buffer(s.source,buf);
    }
public:
    std::atomic<int> peak{};
    void volume(float value) {
        pw_thread_loop_lock(loop);
        float values[]={value,value};
        pw_stream_set_control(source,SPA_PROP_channelVolumes,2,values,0);
        pw_thread_loop_unlock(loop);
    }
    SoundFixture(const char* outputName,const char* sourceName,pid_t process) {
        pw_init(nullptr,nullptr); loop=pw_thread_loop_new("radio-test",nullptr);
        static const auto sinkEvents=[] { pw_stream_events e{}; e.version=PW_VERSION_STREAM_EVENTS; e.process=capture; return e; }();
        static const auto sourceEvents=[] { pw_stream_events e{}; e.version=PW_VERSION_STREAM_EVENTS; e.process=play; return e; }();
        auto *sinkProps=pw_properties_new(PW_KEY_NODE_NAME,outputName,PW_KEY_MEDIA_CLASS,"Audio/Sink",
            PW_KEY_NODE_VIRTUAL,"true","priority.session","1000",PW_KEY_NODE_AUTOCONNECT,"false",nullptr);
        sink=pw_stream_new_simple(pw_thread_loop_get_loop(loop),"test-output",sinkProps,&sinkEvents,this);
        const auto pid=std::to_string(process);
        auto *sourceProps=pw_properties_new(PW_KEY_NODE_NAME,sourceName,PW_KEY_APP_NAME,"Player",
            PW_KEY_APP_PROCESS_ID,pid.c_str(),PW_KEY_TARGET_OBJECT,outputName,PW_KEY_MEDIA_CLASS,"Stream/Output/Audio",nullptr);
        source=pw_stream_new_simple(pw_thread_loop_get_loop(loop),"test-player",sourceProps,&sourceEvents,this);
        uint8_t storage[1024]; spa_pod_builder builder=SPA_POD_BUILDER_INIT(storage,sizeof storage);
        spa_audio_info_raw format{}; format.format=SPA_AUDIO_FORMAT_S16; format.rate=48000; format.channels=2;
        format.position[0]=SPA_AUDIO_CHANNEL_FL; format.position[1]=SPA_AUDIO_CHANNEL_FR;
        const spa_pod *params[]={spa_format_audio_raw_build(&builder,SPA_PARAM_EnumFormat,&format)};
        pw_stream_connect(sink,PW_DIRECTION_INPUT,PW_ID_ANY,pw_stream_flags(PW_STREAM_FLAG_MAP_BUFFERS|PW_STREAM_FLAG_RT_PROCESS),params,1);
        pw_stream_connect(source,PW_DIRECTION_OUTPUT,PW_ID_ANY,pw_stream_flags(PW_STREAM_FLAG_MAP_BUFFERS|PW_STREAM_FLAG_RT_PROCESS|PW_STREAM_FLAG_AUTOCONNECT),params,1);
        pw_thread_loop_start(loop);
    }
    ~SoundFixture() { pw_thread_loop_stop(loop); pw_stream_destroy(source); pw_stream_destroy(sink); pw_thread_loop_destroy(loop); }
};
struct HostOutput {
    std::atomic<int> peak{};
    std::atomic<uint64_t> samples{};
    static size_t write(void *context,const float *pcm,size_t count) {
        auto& self=*static_cast<HostOutput*>(context);
        int peak=0;
        for (size_t i=0;i<count;++i) peak=std::max(peak,int(std::abs(pcm[i])*32768));
        auto old=self.peak.load(); while(old<peak && !self.peak.compare_exchange_weak(old,peak)) {}
        self.samples.fetch_add(count); return count;
    }
    static void flush(void *) {}
    sr_output output() { return {this,write,flush}; }
};
using namespace std::chrono_literals;
static void settle(std::atomic<int>& a,std::atomic<int>& b,std::chrono::milliseconds wait=600ms) {
    std::this_thread::sleep_for(150ms); a=0; b=0; std::this_thread::sleep_for(wait);
}
int main(int argc,char** argv) {
    HostOutput host; const auto output=host.output();
    if (argc==3 && std::string(argv[1])=="--crash-worker") {
        radio::AudioConfig config; config.dataDir=argv[2]; config.link=true;
        radio::PipeWireAudio audio(config,output);
        for (int n=0;n<250;++n) {
            if (audio.service(getppid()).routed) { const char ready='R'; write(STDOUT_FILENO,&ready,1); pause(); return 2; }
            std::this_thread::sleep_for(20ms);
        }
        return 3;
    }
    check(std::getenv("SR_TEST_ROOT"),"runs in isolated_audio.py");
    const auto data=std::string(std::getenv("SR_TEST_ROOT"))+"/link";
    std::filesystem::create_directories(data);
    auto sound=std::make_unique<SoundFixture>("radio-test-output","radio-test-player",getpid());
    auto browser=std::make_unique<SoundFixture>("radio-browser-output","radio-browser",getppid());
    for (int n=0;n<100 && sound->peak.load()<9000;++n) std::this_thread::sleep_for(50ms);
    check(sound->peak.load()>9000,"player tone reaches its own output");
    auto graph=std::make_unique<Graph>();
    radio::AudioConfig config; config.dataDir=data; config.link=true;
    {
        radio::PipeWireAudio audio(config,output);
        radio::AudioStats stats;
        for (int n=0;n<100 && !stats.routed;++n) { stats=audio.service(getpid()); std::this_thread::sleep_for(20ms); }
        check(stats.routed==1 && stats.status=="Player audio captured","player stream captured");
        for (int n=0;n<20;++n) { audio.service(getpid()); std::this_thread::sleep_for(20ms); }
        check(graph->outgoing("radio-test-player")==4,"player keeps its own route and gains the capture links");
        check(graph->outgoing("radio-browser")==2,"another app is left alone");
        settle(sound->peak,host.peak);
        { const auto s2=audio.service(getpid()); std::fprintf(stderr,"desktop peak %d, game peak %d captured %llu rendered %llu overruns %llu\n",sound->peak.load(),host.peak.load(),(unsigned long long)s2.captured,(unsigned long long)s2.rendered,(unsigned long long)s2.overruns); }
        check(sound->peak.load()<=3,"the player is not heard on the desktop (-80 dB)");
        check(host.peak.load()>9900 && host.peak.load()<10100,"the game gets the player at its own level");
        check(browser->peak.load()>9000,"the other app still plays");
        sound->volume(.2f);
        settle(sound->peak,host.peak);
        check(sound->peak.load()<=3 && host.peak.load()>9900 && host.peak.load()<10100,"the player's volume slider does not change the station");
        sound->volume(1.f);
    }
    settle(sound->peak,host.peak);
    check(sound->peak.load()>9000,"the player is heard on the desktop again after routing back");
    check(graph->outgoing("radio-test-player")==2,"capture links removed");
    // A crash while turned down: the next start puts the player's level back.
    {
        int ready[2]; check(pipe(ready)==0,"pipe");
        posix_spawn_file_actions_t actions; posix_spawn_file_actions_init(&actions);
        posix_spawn_file_actions_adddup2(&actions,ready[1],STDOUT_FILENO);
        posix_spawn_file_actions_addclose(&actions,ready[0]);
        char *args[]={argv[0],const_cast<char*>("--crash-worker"),const_cast<char*>(data.c_str()),nullptr};
        pid_t child{}; check(posix_spawn(&child,argv[0],&actions,nullptr,args,environ)==0,"spawn crash worker");
        posix_spawn_file_actions_destroy(&actions); close(ready[1]);
        char byte{}; check(read(ready[0],&byte,1)==1 && byte=='R',"crash worker captured the player");
        close(ready[0]);
        settle(sound->peak,host.peak,300ms);
        check(sound->peak.load()<=3,"turned down while the worker runs");
        kill(child,SIGKILL); int status{}; waitpid(child,&status,0);
        settle(sound->peak,host.peak,300ms);
        check(sound->peak.load()<=3,"a crash leaves the player turned down");
        radio::AudioConfig other; other.dataDir=data; other.link=true;
        radio::PipeWireAudio audio(other,output);
        audio.service(getppid()); // recovery only; follows no player
        settle(sound->peak,host.peak);
        check(sound->peak.load()>9000,"the next start puts the player's level back");
    }
    // The runtime: MPRIS player, transport commands and routing on request.
    {
        MockSpotify player;
        player.playing=false;
        auto *runtime=spotify_radio_create_link(data.c_str(),&output,nullptr,0);
        check(runtime,"link runtime created");
        sr_info info{}; info.size=sizeof info; info.abi=SR_ABI;
        auto read=[&] { for (int n=0;n<50;++n) { if (spotify_radio_info(runtime,&info)==0) return; std::this_thread::sleep_for(5ms); } };
        std::this_thread::sleep_for(700ms); read();
        check(!info.running,"no player taken before the station plays");
        settle(sound->peak,host.peak);
        check(sound->peak.load()>9000,"nothing turned down before the station plays");
        check(spotify_radio_command(runtime,SR_ROUTE_GAME)==0,"route to game");
        check(spotify_radio_command(runtime,SR_PLAY)==0,"play");
        for (int n=0;n<150 && !(info.capturing && info.running);++n) { std::this_thread::sleep_for(20ms); read(); }
        check(info.running && info.capturing,"player followed and captured");
        check(player.playCount.load()==1,"play reached the player");
        check(std::string(info.title)=="Test track" && std::string(info.artists)=="Test artist","song details");
        settle(sound->peak,host.peak);
        check(sound->peak.load()<=3 && host.peak.load()>9900,"through the game only");
        spotify_radio_command(runtime,SR_NEXT);
        for (int n=0;n<50 && player.nextCount.load()==0;++n) std::this_thread::sleep_for(20ms);
        check(player.nextCount.load()==1,"next reached the player");
        spotify_radio_command(runtime,SR_ROUTE_DESKTOP);
        spotify_radio_command(runtime,SR_PAUSE);
        for (int n=0;n<50 && player.pauseCount.load()==0;++n) std::this_thread::sleep_for(20ms);
        check(player.pauseCount.load()==1,"pause reached the player");
        settle(sound->peak,host.peak);
        check(sound->peak.load()>9000,"routed back to the desktop on request");
        read();
        check(info.running && !info.capturing,"player still followed after routing back");
        spotify_radio_command(runtime,SR_ROUTE_GAME);
        spotify_radio_command(runtime,SR_PLAY);
        for (int n=0;n<100 && !player.playing.load();++n) std::this_thread::sleep_for(20ms);
        std::this_thread::sleep_for(600ms);
        const auto pauses=player.pauseCount.load();
        spotify_radio_destroy(runtime);
        check(player.pauseCount.load()==pauses+1 && !player.playing.load(),"the game quitting pauses the player");
    }
    graph.reset(); browser.reset(); sound.reset();
    std::fprintf(stderr,"link: all passed\n");
    return 0;
}
