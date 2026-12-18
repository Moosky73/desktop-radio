// SPDX-License-Identifier: GPL-3.0-or-later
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
#include <fstream>
#include <iterator>
#include <thread>
#include <unistd.h>
#include <spawn.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include "graph.h"
extern char **environ;
static void check(bool v,const char *message) { if (!v) { std::fprintf(stderr,"FAIL: %s\n",message); std::exit(1); } }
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
            s.frames.fetch_add(d.chunk->size/4);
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
    std::atomic<uint64_t> frames{};
    void volume(float value) {
        pw_thread_loop_lock(loop);
        float values[]={value,value};
        check(pw_stream_set_control(source,SPA_PROP_channelVolumes,2,values,0)>=0,"source volume control");
        pw_thread_loop_unlock(loop);
    }
    float volume() {
        pw_thread_loop_lock(loop);
        const auto *control=pw_stream_get_control(source,SPA_PROP_channelVolumes);
        const auto result=control && control->n_values ? control->values[0] : -1.f;
        pw_thread_loop_unlock(loop); return result;
    }
    SoundFixture(const char* outputName="radio-test-output",const char* sourceName="radio-test-qbz",const char* app="QBZ",bool nodePid=true,pid_t process=getpid()) {
        pw_init(nullptr,nullptr); loop=pw_thread_loop_new("radio-test",nullptr);
        check(loop,"fixture loop");
        static const auto sinkEvents=[] { pw_stream_events e{}; e.version=PW_VERSION_STREAM_EVENTS; e.process=capture; return e; }();
        static const auto sourceEvents=[] { pw_stream_events e{}; e.version=PW_VERSION_STREAM_EVENTS; e.process=play; return e; }();
        auto *sinkProps=pw_properties_new(PW_KEY_NODE_NAME,outputName,PW_KEY_MEDIA_CLASS,"Audio/Sink",
            PW_KEY_NODE_VIRTUAL,"true","priority.session","1000",PW_KEY_NODE_AUTOCONNECT,"false",nullptr);
        sink=pw_stream_new_simple(pw_thread_loop_get_loop(loop),"test-output",sinkProps,&sinkEvents,this);
        const auto pid=std::to_string(process);
        auto *sourceProps=pw_properties_new(PW_KEY_NODE_NAME,sourceName,PW_KEY_APP_NAME,app,
            PW_KEY_APP_PROCESS_ID,pid.c_str(),PW_KEY_TARGET_OBJECT,outputName,PW_KEY_MEDIA_CLASS,"Stream/Output/Audio",nullptr);
        if (!nodePid) pw_properties_set(sourceProps,PW_KEY_APP_PROCESS_ID,nullptr);
        source=pw_stream_new_simple(pw_thread_loop_get_loop(loop),"test-spotify",sourceProps,&sourceEvents,this);
        check(sink && source,"fixture streams");
        uint8_t storage[1024]; spa_pod_builder builder=SPA_POD_BUILDER_INIT(storage,sizeof storage);
        spa_audio_info_raw format{}; format.format=SPA_AUDIO_FORMAT_S16; format.rate=48000; format.channels=2;
        format.position[0]=SPA_AUDIO_CHANNEL_FL; format.position[1]=SPA_AUDIO_CHANNEL_FR;
        const spa_pod *params[]={spa_format_audio_raw_build(&builder,SPA_PARAM_EnumFormat,&format)};
        check(pw_stream_connect(sink,PW_DIRECTION_INPUT,PW_ID_ANY,pw_stream_flags(PW_STREAM_FLAG_MAP_BUFFERS|PW_STREAM_FLAG_RT_PROCESS),params,1)>=0,"fixture sink connect");
        check(pw_stream_connect(source,PW_DIRECTION_OUTPUT,PW_ID_ANY,pw_stream_flags(PW_STREAM_FLAG_MAP_BUFFERS|PW_STREAM_FLAG_RT_PROCESS|PW_STREAM_FLAG_AUTOCONNECT),params,1)>=0,"fixture source connect");
        check(pw_thread_loop_start(loop)>=0,"fixture loop start");
    }
    ~SoundFixture() { pw_thread_loop_stop(loop); pw_stream_destroy(source); pw_stream_destroy(sink); pw_thread_loop_destroy(loop); }
};
// A host PCM consumer: the production adapter supplies PengVIn's Streams API.
// Keeping it separate from the desktop sink proves there is no direct leakage.
struct HostOutput {
    std::atomic<int> peak{};
    std::atomic<uint64_t> samples{}, flushes{};
    static size_t write(void *context,const float *pcm,size_t count) {
        auto& self=*static_cast<HostOutput*>(context);
        int peak=0;
        for (size_t i=0;i<count;++i) { check(std::isfinite(pcm[i]) && std::abs(pcm[i])<=1,"bounded host PCM"); peak=std::max(peak,int(std::abs(pcm[i])*32768)); }
        auto old=self.peak.load(); while(old<peak && !self.peak.compare_exchange_weak(old,peak)) {}
        self.samples.fetch_add(count); return count;
    }
    static void flush(void *context) { static_cast<HostOutput*>(context)->flushes.fetch_add(1); }
    sr_output output() { return {this,write,flush}; }
};
int main(int argc,char** argv) {
    HostOutput host; const auto output=host.output();
    if (argc==3 && std::string(argv[1])=="--crash-worker") {
        radio::AudioConfig config;config.dataDir=argv[2];
        radio::PipeWireAudio audio(config,output);
        for(int n=0;n<250;++n) {
            const auto stats=audio.service(getppid());
            if(stats.status=="Player audio routed") {const char ready='R';write(STDOUT_FILENO,&ready,1);pause();return 2;}
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        return 3;
    }
    using namespace std::chrono_literals;
    check(std::getenv("SR_TEST_ROOT"),"must run in isolated_audio.py");
    // Spotify's native PipeWire stream has no PID on its node. Its server-
    // authenticated client identity must still allow exclusive game capture.
    {
        SoundFixture native("radio-native-output","radio-native-qbz","QBZ",false);
        radio::AudioConfig nativeConfig; nativeConfig.spatial.targetRms=0;
        radio::PipeWireAudio audio(nativeConfig,output);
        radio::MixState state; state.hardMute=false; state.mode=1; state.gain={1,1}; state.lifetime=400000000;
        radio::AudioStats stats;
        for (int n=0;n<40;++n) { stats=audio.service(0); std::this_thread::sleep_for(20ms); }
        check(stats.routed==0 && native.peak.load()>9000,"client PID cannot route without an MPRIS owner");
        for (int n=0;n<100;++n) {
            state.time=radio::monotonicNs(); audio.update(state); stats=audio.service(getpid());
            std::this_thread::sleep_for(20ms);
        }
        check(stats.routed==1 && stats.captured>10000,"native client PID routes Spotify without a node PID");
        native.peak=0; host.peak=0;
        for (int n=0;n<25;++n) { state.time=radio::monotonicNs(); audio.update(state); audio.service(getpid()); std::this_thread::sleep_for(20ms); }
        check(native.peak.load()==0 && host.peak.load()>9900 && host.peak.load()<10050,
            "native Spotify reaches only the game output at unity gain");
    }
    auto sound=std::make_unique<SoundFixture>();
    for (int n=0;n<100 && sound->peak.load()<9000;++n) std::this_thread::sleep_for(50ms);
    check(sound->peak.load()>9000,"direct Spotify tone reaches original sink");
    radio::AudioConfig config;  config.spatial.targetRms=0;
    // Another app: a process that is not the followed player.
    auto browser=std::make_unique<SoundFixture>("radio-browser-output","radio-browser","Browser",true,getppid());
    auto graph=std::make_unique<Graph>();
    const auto data=std::string(std::getenv("SR_TEST_ROOT"))+"/recovery";
    std::filesystem::create_directories(data);config.dataDir=data;
    {
        radio::PipeWireAudio audio(config,output);
        radio::MixState state; state.hardMute=false; state.mode=1; state.gain={1,1}; state.lifetime=400000000;
        radio::AudioStats stats;
        for (int n=0;n<150;++n) {
            state.time=radio::monotonicNs(); audio.update(state); stats=audio.service(getpid());
            std::this_thread::sleep_for(20ms);
        }
        check(graph->outgoing("radio-browser")==2,"unrelated browser retains its stereo route");
        check(graph->outgoing("radio-test-qbz")==2,"Spotify has one stereo route, not duplicate playback");
        check(stats.routed==1 && stats.captured>10000 && stats.rendered>10000,"Spotify routed and PCM flows");
        sound->peak=0; host.peak=0;
        for (int n=0;n<30;++n) { state.time=radio::monotonicNs(); audio.update(state); audio.service(getpid()); std::this_thread::sleep_for(20ms); }
        check(host.peak.load()>9900 && host.peak.load()<10050,
            "full radio volume preserves source level without a private attenuation");
        check(sound->peak.load()==0,"Spotify desktop output is silent during game playback");
        for (float slider:{.2f,0.f,1.f,.2f}) {
            sound->volume(slider);
            for (int n=0;n<15;++n) { state.time=radio::monotonicNs(); audio.update(state); audio.service(getpid()); std::this_thread::sleep_for(20ms); }
            host.peak=0;
            for (int n=0;n<15;++n) { state.time=radio::monotonicNs(); audio.update(state); audio.service(getpid()); std::this_thread::sleep_for(20ms); }
            check(host.peak.load()>9900 && host.peak.load()<10050,"Spotify slider, including zero, does not change game PCM");
            check(std::abs(sound->volume()-slider)<.001f,"Spotify slider's stored value is preserved");
        }
        state.hardMute=true;
        for (int n=0;n<15;++n) { state.time=radio::monotonicNs(); audio.update(state); std::this_thread::sleep_for(20ms); }
        sound->peak=0; host.peak=0; std::this_thread::sleep_for(150ms);
        check(sound->peak.load()==0 && host.peak.load()==0,"confirmed pause produces silence without direct leakage");
    }
    sound->peak=0;
    for (int n=0;n<100 && sound->peak.load()<1900;++n) std::this_thread::sleep_for(20ms);
    check(sound->peak.load()>1900 && sound->peak.load()<2100,"shutdown restores desktop route and the latest Spotify slider value");
    sound->volume(1.f);
    // Explicit manual moves are respected both while active and at shutdown.
    {
        radio::PipeWireAudio audio(config,output);
        for(int n=0;n<50;++n) {audio.service(getpid());std::this_thread::sleep_for(20ms);}
        graph->route("radio-test-qbz","radio-browser-output");
        for(int n=0;n<20;++n) {audio.service(getpid());std::this_thread::sleep_for(20ms);}
        check(graph->targetsNode("radio-test-qbz","radio-browser-output"),"manual route not reclaimed");
    }
    check(graph->targetsNode("radio-test-qbz","radio-browser-output"),"shutdown preserves manual route");
    graph->route("radio-test-qbz","radio-test-output");
    {
        radio::PipeWireAudio audio(config,output);
        for(int n=0;n<50;++n) {audio.service(getpid());std::this_thread::sleep_for(20ms);}
        graph->route("radio-test-qbz","radio-browser-output","target.node");
        for(int n=0;n<25;++n) {audio.service(getpid());std::this_thread::sleep_for(20ms);}
        check(graph->linksTo("radio-test-qbz","radio-browser-output")==2,"legacy manual route wins over owned target.object");
    }
    check(graph->linksTo("radio-test-qbz","radio-browser-output")==2,"shutdown preserves legacy manual move");
    graph->route("radio-test-qbz","radio-test-output","target.node");
    graph->route("radio-test-qbz","radio-test-output");
    // A killed plugin process cannot run a destructor. Non-lingering streams must
    // disappear; the following instance must restore journal ownership before takeover.
    sound->volume(.2f);
    int ready[2];check(pipe(ready)==0,"crash worker pipe");
    posix_spawn_file_actions_t actions;posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions,ready[1],STDOUT_FILENO);
    posix_spawn_file_actions_addclose(&actions,ready[0]);
    char* args[]={argv[0],const_cast<char*>("--crash-worker"),const_cast<char*>(data.c_str()),nullptr};
    pid_t child{};check(posix_spawn(&child,argv[0],&actions,nullptr,args,environ)==0,"spawn crash worker");
    posix_spawn_file_actions_destroy(&actions);close(ready[1]);
    pollfd fd{ready[0],POLLIN,0};const auto signaled=poll(&fd,1,6000);
    char marker{};if(signaled>0)read(ready[0],&marker,1);close(ready[0]);
    kill(child,SIGKILL);waitpid(child,nullptr,0);
    check(marker=='R',"crash worker took exclusive route before SIGKILL");
    {
        radio::PipeWireAudio recovered(config,output);
        for(int n=0;n<75;++n) {recovered.service(getpid());std::this_thread::sleep_for(20ms);}
    }
    check(graph->targetsNode("radio-test-qbz","radio-test-output"),"restart restores original route after crash");
    sound->peak=0; std::this_thread::sleep_for(250ms);
    check(sound->peak.load()>1900 && sound->peak.load()<2100,"crash recovery restores Spotify volume limits as well as its route");
    sound->volume(1.f);
    auto mock=std::make_unique<MockSpotify>();
    mock->playing=true;
    const auto file=std::string(std::getenv("SR_TEST_ROOT"))+"/SpotifyRadio.ini";
    { std::ofstream ini(file); ini << "invalid legacy INI must be ignored\n"; }
    { std::ofstream saved(std::filesystem::path(data)/"volume"); saved << "0\n"; }
    char error[256]; auto *runtime=spotify_radio_create(data.c_str(),&output,error,sizeof error);
    check(runtime,error);
    check(!spotify_radio_create(data.c_str(),nullptr,error,sizeof error),"missing game output rejected");
    check(!spotify_radio_create(data.c_str(),&output,error,sizeof error),"duplicate runtime rejected");
    sr_state state{}; state.size=sizeof state; state.abi=SR_ABI; state.receiver_volume=1; state.radio_volume=1;
    state.flags=SR_VALID|SR_FOCUSED;
    auto pump=[&](int loops) {
        for (int n=0;n<loops;++n) { state.timestamp_ns=radio::monotonicNs(); check(spotify_radio_publish(runtime,&state)==0,"state publish"); std::this_thread::sleep_for(20ms); }
    };
    pump(75);
    check(mock->playing && mock->pauseCount.load()==0 && mock->playCount.load()==0,
        "a player is left alone until the station is first tuned in");
    {
        sr_info idle{}; idle.size=sizeof idle; idle.abi=SR_ABI;
        check(spotify_radio_info(runtime,&idle)==0 && idle.routed_streams==0 && !idle.player[0],"no audio taken before tuning in");
    }
    state.flags |= SR_SELECTED|SR_POWERED|SR_INTERIOR|SR_WHEEL;
    pump(150);
    check(mock->playing && mock->playCount.load()==0,"tuning in takes over the playing player without restarting it");
    check(host.samples.load()>10000,"autoplay delivers PCM through the game output callback");
    mock->playing=true; pump(60);
    const auto fullVolumePeak=host.peak.load();
    check(fullVolumePeak>100,"legacy saved zero volume does not silence playback");
    state.radio_volume=.25f; pump(40); host.peak=0; pump(15); // Let the gain fade settle.
    check(std::abs(float(host.peak.load())/fullVolumePeak-.25f)<.03f,
        "game radio volume applies its gain exactly once");
    state.radio_volume=0; pump(10); host.peak=0; pump(10);
    check(host.peak.load()==0,"game radio volume zero silences captured PCM");
    state.radio_volume=1; pump(20);
    state.flags &= ~SR_WHEEL;
    check(spotify_radio_command(runtime,SR_NEXT)==0,"closed-wheel command queued for eligibility check"); pump(15);
    check(mock->nextCount.load()==0,"next track ignored outside the switcher");
    state.flags |= SR_WHEEL;
    const auto detunePauses=mock->pauseCount.load(), detunePlays=mock->playCount.load();
    state.flags &= ~(SR_SELECTED|SR_POWERED); pump(30);
    check(!mock->playing && mock->pauseCount.load()==detunePauses+1,"switching to stock radio pauses Spotify exactly once through MPRIS");
    sound->peak=0; host.peak=0; pump(10);
    check(sound->peak.load()==0 && host.peak.load()==0,"stock radio receives no captured or direct Spotify audio");
    state.flags |= SR_SELECTED|SR_POWERED; pump(30);
    check(mock->playing && mock->playCount.load()==detunePlays+1,"returning to Spotify resumes its station-switch pause");
    const auto pauseBaseline=mock->pauseCount.load();
    const auto playBaseline=mock->playCount.load();
    sr_info info{}; info.size=sizeof info; info.abi=SR_ABI;
    check(spotify_radio_info(runtime,&info)==0,"metadata snapshot");
    check(std::string(info.title)=="Test track" && info.routed_streams==1,"runtime MPRIS and audio integrated");
    check(spotify_radio_command(runtime,SR_NEXT)==0,"next command queued"); pump(30);
    check(mock->nextCount.load()==1,"wheel next reaches selected MPRIS owner once");
    check(spotify_radio_info(runtime,&info)==0 && std::string(info.title)=="Second track","changed track metadata published");
    // Vehicle exit remains a selected but powered-off receiver until a new
    // receiver is activated. Silence must not depend on MPRIS acknowledgement.
    state.flags &= ~(SR_INTERIOR|SR_POWERED); pump(30);
    check(mock->playing && mock->pauseCount.load()==pauseBaseline,"vehicle exit keeps the music going");
    sound->peak=0; host.peak=0; pump(10);
    check(sound->peak.load()==0 && host.peak.load()==0,"vehicle exit immediately mutes captured audio");
    check(spotify_radio_info(runtime,&info)==0 && info.routed_streams==1,"vehicle exit retains capture to prevent direct playback leakage");
    // Explicit personal devices must still work after leaving a vehicle.
    state.flags |= SR_HEADPHONES|SR_POWERED; pump(30);
    check(mock->playing && mock->playCount.load()==playBaseline,"headphones on: still playing, nothing to resume");
    state.flags &= ~(SR_HEADPHONES|SR_POWERED); pump(30);
    check(mock->playing && mock->pauseCount.load()==pauseBaseline,"headphones off on foot keeps the music going");
    state.flags |= SR_INTERIOR|SR_POWERED; pump(30);
    check(mock->playing && mock->playCount.load()==playBaseline,"vehicle reentry finds it still playing");
    state.flags &= ~SR_POWERED; pump(30); check(mock->pauseCount.load()==pauseBaseline+1,"radio off in the vehicle pauses once");
    state.flags |= SR_POWERED; pump(30); check(mock->playCount.load()==playBaseline+1,"radio on resumes that pause");
    state.flags |= SR_PAUSED; pump(30); check(mock->pauseCount.load()==pauseBaseline+2,"game pause controls Spotify once");
    state.flags &= ~SR_PAUSED; pump(30); check(mock->playCount.load()==playBaseline+2,"owned pause resumes");
    check(spotify_radio_command(runtime,SR_TOGGLE)==0,"manual pause queued"); pump(30);
    state.flags |= SR_PAUSED; pump(10); state.flags &= ~SR_PAUSED; pump(30);
    check(mock->playCount.load()==playBaseline+2,"manually paused source not resumed");
    // Ctrl+Alt+M: Automatic -> the one open player -> Automatic, saved in player.txt.
    check(spotify_radio_command(runtime,SR_CYCLE_PLAYER)==0,"switch queued"); pump(15);
    check(spotify_radio_info(runtime,&info)==0 && std::string(info.notice)=="mockplayer" && info.notice_revision==1,"switch pins the open player");
    { std::ifstream saved(std::filesystem::path(data)/"player.txt"); std::string all((std::istreambuf_iterator<char>(saved)),{});
      check(all.find("player = mockplayer\n")!=all.npos,"pinned player saved"); }
    check(spotify_radio_command(runtime,SR_CYCLE_PLAYER)==0,"switch queued"); pump(15);
    check(spotify_radio_info(runtime,&info)==0 && std::string(info.notice).starts_with("Automatic") && info.notice_revision==2,"switch returns to Automatic");
    pump(60);
    check(spotify_radio_info(runtime,&info)==0 && std::string(info.player)=="mockplayer" && info.routed_streams==1,"Automatic re-follows the player while tuned in");
    mock.reset();pump(10);mock=std::make_unique<MockSpotify>();pump(150);
    check(spotify_radio_info(runtime,&info)==0 && info.routed_streams==1 && std::string(info.title)=="Test track","Spotify owner restart reconnects metadata and audio");
    check(mock->playCount.load()==0,"replacement Spotify session never inherits pause ownership");
    {   // A routed player stream closing (a browser between videos) must not reset the station.
        auto extra=std::make_unique<SoundFixture>("radio-extra-output","radio-extra-stream","Extra");
        pump(80);
        check(spotify_radio_info(runtime,&info)==0 && info.routed_streams==2,"second player stream routed");
        extra.reset(); pump(80);
        check(spotify_radio_info(runtime,&info)==0 && info.routed_streams==1 && std::string(info.status)=="Player audio routed",
            "a closing player stream leaves the station running");
        std::fprintf(stderr,"after close: %s\n",info.status);
    }
    {   // On foot (left the car, station still selected) a reconnecting player is taken back.
        const auto saved=state.flags;
        state.flags=(state.flags&~(SR_POWERED|SR_INTERIOR|SR_HEADPHONES))|SR_SELECTED; pump(20);
        mock.reset();pump(10);mock=std::make_unique<MockSpotify>();pump(150);
        check(spotify_radio_info(runtime,&info)==0 && info.routed_streams==1 && std::string(info.player)=="mockplayer",
            "a player that reconnects on foot is taken back");
        check(mock->playing && mock->pauseCount.load()==0,"and keeps playing while on foot");
        state.flags=saved; pump(20);
    }
    // Keep the runtime alive across a server restart, including a new server cookie.
    graph.reset();browser.reset();sound.reset();
    const char* controlText=std::getenv("SR_TEST_CONTROL_FD");check(controlText,"private server controller available");
    const int control=std::atoi(controlText);
    check(write(control,"restart\n",8)==8,"request private server restart");
    pollfd controlPoll{control,POLLIN,0};check(poll(&controlPoll,1,10000)>0,"server restart acknowledged");
    char response[6];check(read(control,response,sizeof response)==6 && std::string(response,6)=="ready\n","new PipeWire ready");
    sound=std::make_unique<SoundFixture>();pump(200);
    check(spotify_radio_info(runtime,&info)==0 && info.routed_streams==1 && info.captured_frames>10000,"runtime reconnects after PipeWire/WirePlumber restart");
    const auto before=std::chrono::steady_clock::now();
    spotify_radio_destroy(runtime);
    check(std::chrono::steady_clock::now()-before<3s,"shutdown joins bounded worker and restores routes");
    std::puts("Isolated PipeWire routing, DSP, restoration and MPRIS runtime passed");
}
