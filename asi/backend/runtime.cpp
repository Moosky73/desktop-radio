// SPDX-License-Identifier: GPL-3.0-or-later
#include "spotify_radio.h"
#include "artwork.h"
#include "controller.h"
#include "pipewire_audio.h"
#include "queue.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <thread>

namespace {
std::atomic<bool> claimed{};
void text(char *out, size_t size, const std::string& source) {
    if (!out || !size) return;
    size_t n=std::min(size-1,source.size());
    // Do not split a multibyte UTF-8 sequence at the fixed ABI buffer boundary.
    if (n<source.size()) while (n && (static_cast<unsigned char>(source[n])&0xc0)==0x80) --n;
    std::memcpy(out,source.data(),n); out[n]=0;
}
}
struct sr_runtime {
    radio::AudioConfig config;
    sr_output output;
    radio::Artwork artwork;
    radio::Queue<sr_state,128> states;
    struct Command { uint32_t value; uint64_t at; };
    radio::Queue<Command,32> commands;
    std::mutex mutex, waitMutex;
    std::condition_variable wake;
    sr_info info{};
    std::atomic<bool> stop{};
    std::atomic<bool> emergencyMute{true};
    std::atomic<bool> hostPaused{};
    std::thread worker;
    radio::PlayerChoice choice;
    static std::vector<radio::Candidate> candidates(const std::vector<radio::Player>& players) {
        std::vector<radio::Candidate> list;
        for (const auto& p:players) list.push_back({p.name,p.key,p.identity,{}});
        return list;
    }
    // player.txt in the data folder: "player = auto" or a player id, and the last player followed.
    void loadChoice() {
        std::ifstream f(config.dataDir/"player.txt"); std::string line;
        const auto trim=[](std::string v) {
            const auto a=v.find_first_not_of(" \t\r"), b=v.find_last_not_of(" \t\r");
            return a==v.npos ? std::string{} : v.substr(a,b-a+1);
        };
        while (std::getline(f,line)) {
            if (line.starts_with("#")) continue;
            const auto eq=line.find('=');
            if (eq==line.npos) continue;
            auto key=trim(line.substr(0,eq)), value=trim(line.substr(eq+1));
            for (auto& c:value) c=char(std::tolower(static_cast<unsigned char>(c)));
            if (value.size()>96) continue;
            if (key=="player") choice.choice=value=="auto" ? std::string{} : value;
            else if (key=="last") choice.remembered=value;
        }
    }
    void saveChoice() noexcept {
        try {
            const auto path=config.dataDir/"player.txt", temp=config.dataDir/".player.txt.new";
            {
                std::ofstream f(temp,std::ios::trunc);
                f << "# Desktop Radio: which music player the station follows.\n"
                     "# player = auto  follows whichever player is playing when you tune in.\n"
                     "# player = <id>  always uses that player (ids: spotify, strawberry, vlc, chromium, ...).\n"
                     "# Ctrl+Alt+M in game switches between them and updates this file.\n"
                  << "player = " << (choice.choice.empty() ? "auto" : choice.choice) << "\n"
                  << "last = " << choice.remembered << "\n";
                if (!f) return;
            }
            std::filesystem::rename(temp,path);
        } catch (...) {}
    }
    explicit sr_runtime(radio::AudioConfig c, sr_output out) : config(std::move(c)), output(out) {
        info.size=sizeof info; info.abi=SR_ABI;
        loadChoice();
        worker=std::thread([this] { if (config.link) runLink(); else run(); });
    }
    ~sr_runtime() { stop.store(true); wake.notify_all(); if (worker.joinable()) worker.join(); }
    std::string notice; uint32_t noticeRevision{};
    void publishInfo(const radio::Track& track, const radio::AudioStats& audio, const std::string& status,
                     const std::string& player) {
        std::lock_guard lock(mutex);
        text(info.player,sizeof info.player,player); text(info.notice,sizeof info.notice,notice);
        info.notice_revision=noticeRevision;
        text(info.title,sizeof info.title,track.title); text(info.artist,sizeof info.artist,track.artist);
        text(info.status,sizeof info.status,status);
        artwork.request(track.id + "\n" + track.title + "\n" + track.artist,
            track.title.empty() && track.artist.empty() ? "" : track.artwork);
        info.artwork_revision=artwork.revision();
        info.playing=track.status=="Playing"; info.routed_streams=audio.routed;
        text(info.album,sizeof info.album,track.album); text(info.artists,sizeof info.artists,track.artists);
        info.running=!track.status.empty(); info.capturing=audio.routed>0;
        info.captured_frames=audio.captured; info.rendered_frames=audio.rendered;
        info.underruns=audio.underruns; info.overruns=audio.overruns;
    }
    // Game-audio mode: the game's mod decides; this follows the player and records it on request.
    void runLink() noexcept {
        using namespace radio;
        std::unique_ptr<Mpris> media;
        std::unique_ptr<PipeWireAudio> audio;
        Track track;
        AudioStats audioStats;
        std::string player, playerName, owner, warned, status="Waiting for a music player";
        uint32_t pid{};
        uint64_t nextRead{}, retryAt{};
        bool routeGame=false;
        // The player the station leaves (another chosen, or the game quits) is paused, so it never
        // goes on playing on the desktop. Waits briefly for it, while it's still turned down.
        const auto release=[&] {
            if (!media || owner.empty() || track.status!="Playing") return;
            try {
                media->command(owner,"Pause");
                for (int n=0;n<25 && media->read(owner).status=="Playing";++n) std::this_thread::sleep_for(std::chrono::milliseconds(20));
                std::this_thread::sleep_for(std::chrono::milliseconds(100)); // its last buffer, still at -80 dB
            } catch (const std::exception&) {}
        };
        std::vector<Command> waiting; // transport asked for before a player was found: kept for 1 s
        try {
            while (!stop.load()) {
                const auto now=monotonicNs();
                // Routing is the game's decision, also while D-Bus or PipeWire is retrying.
                std::vector<uint32_t> transport;
                for (Command c; commands.pop(c);) {
                    if (c.value==SR_ROUTE_GAME) routeGame=true;
                    else if (c.value==SR_ROUTE_DESKTOP) routeGame=false;
                    else if (c.value==SR_CYCLE_PLAYER) transport.push_back(c.value);
                    else waiting.push_back(c);
                }
                std::erase_if(waiting,[&](const Command& c){ return now-c.at>1000000000ull; });
                if (!routeGame && audio) { audio.reset(); audioStats={}; }
                try {
                    if (now>=retryAt) {
                        if (!media) media=std::make_unique<Mpris>();
                        for (const auto command:transport) if (command==SR_CYCLE_PLAYER) {
                            notice=choice.cycle(candidates(media->players()));
                            ++noticeRevision; saveChoice(); nextRead=0;
                        }
                        if (media->changed() || now>=nextRead) {
                            nextRead=now+500000000ull;
                            auto list=candidates(media->players());
                            for (auto& c:list) {
                                if (c.name==player) c.status=track.status;
                                else if (choice.wantsStatus(routeGame,track.status))
                                    try { c.status=media->read(c.name).status; } catch (const std::exception&) {}
                            }
                            const auto before=choice.remembered;
                            // A player is taken on when the station first plays, then followed until
                            // another is chosen or it closes.
                            const auto selected=choice.choose(list,routeGame);
                            if (choice.remembered!=before) saveChoice();
                            if (selected.empty()) {
                                release();
                                audio.reset(); audioStats={}; track={}; owner.clear(); player.clear(); playerName.clear();
                                status=list.empty() ? "Waiting for a music player" :
                                    !choice.choice.empty() && std::none_of(list.begin(),list.end(),[&](const auto& c){return c.key==choice.choice;}) ?
                                        "Waiting for "+choice.choice : "Tune in to start";
                            } else {
                                auto newOwner=media->owner(selected);
                                if (newOwner!=owner || selected!=player) {
                                    if (selected!=player) release();
                                    audio.reset(); audioStats={};
                                    owner=std::move(newOwner); player=selected; pid=media->pid(owner);
                                    for (const auto& c:list) if (c.name==selected) playerName=c.identity;
                                }
                                track=media->read(owner);
                                status=track.status.empty() ? "Player found" : track.status;
                            }
                        }
                        if (!owner.empty()) {
                            for (const auto& [command,at]:waiting) {
                                (void)at;
                                const char *method=command==SR_PLAY ? "Play" : command==SR_PAUSE ? "Pause" :
                                    command==SR_NEXT ? "Next" : command==SR_PREVIOUS ? "Previous" :
                                    command==SR_TOGGLE ? (track.status=="Playing" ? "Pause" : "Play") : nullptr;
                                if (method && media->command(owner,method)) { track=media->read(owner); nextRead=now+100000000ull; }
                            }
                            waiting.clear();
                            if (routeGame) {
                                if (!audio) audio=std::make_unique<PipeWireAudio>(config,output,nullptr,nullptr);
                                audioStats=audio->service(pid);
                                status=audioStats.status;
                            }
                        }
                    }
                } catch (const std::exception& error) {
                    // Destruction puts the player's volume back. Keep choice.current: the retry takes
                    // the same player back.
                    audio.reset(); media.reset(); audioStats={}; track={}; owner.clear(); player.clear(); playerName.clear();
                    status=error.what(); retryAt=now+2000000000ull; nextRead=0;
                }
                publishInfo(track,audioStats,status,playerName);
                std::unique_lock lock(waitMutex);
                wake.wait_for(lock,std::chrono::milliseconds(20),[this]{return stop.load();});
            }
            release(); // the game quits: the player stops with it
        } catch (...) {}
        audio.reset();
    }
    void run() noexcept {
        using namespace radio;
        std::unique_ptr<Mpris> media;
        std::unique_ptr<PipeWireAudio> audio;
        sr_state state{};
        Track track;
        AudioStats audioStats;
        PlaybackPolicy policy;
        std::string player, playerName, owner, warnedFor, status="Waiting for validated game state";
        uint32_t pid{};
        uint64_t nextRead{}, retryAt{};
        try {
            while (!stop.load()) {
                sr_state next;
                while (states.pop(next)) state=next;
                auto effective=state;
                if (hostPaused.load()) effective.flags|=SR_PAUSED;
                const auto now=monotonicNs();
                try {
                    if (now>=retryAt && fresh(state,now)) {
                        if (!media) media=std::make_unique<Mpris>();
                        Command queued{};
                        bool haveCommand=commands.pop(queued);
                        if (haveCommand && queued.value==SR_CYCLE_PLAYER) {
                            haveCommand=false;
                            if (now>=queued.at && now-queued.at<=250000000ull) {
                                notice=choice.cycle(candidates(media->players()));
                                ++noticeRevision; saveChoice(); nextRead=0;
                            }
                        }
                        if (media->changed() || now>=nextRead || policy.pending()) {
                            nextRead=now+1000000000ull;
                            const auto f=effective.flags;
                            // The station counts as tuned in while it's the selected station, also on
                            // foot after leaving the car, so a player that reconnects is taken back.
                            const bool tunedIn=(f&SR_SELECTED)!=0;
                            auto list=candidates(media->players());
                            for (auto& c:list) {
                                if (c.name==player) c.status=track.status;
                                else if (choice.wantsStatus(tunedIn,track.status))
                                    try { c.status=media->read(c.name).status; } catch (const std::exception&) {}
                            }
                            const auto before=choice.remembered;
                            const auto selected=choice.choose(list,tunedIn);
                            if (choice.remembered!=before) saveChoice();
                            if (selected.empty()) {
                                audio.reset(); audioStats={}; track={}; owner.clear(); player.clear(); playerName.clear(); policy.reset();
                                status=list.empty() ? "Waiting for a music player" :
                                    !choice.choice.empty() && std::none_of(list.begin(),list.end(),[&](const auto& c){return c.key==choice.choice;}) ?
                                        "Waiting for "+choice.choice : "Tune in to start";
                            } else {
                                auto newOwner=media->owner(selected);
                                if (newOwner!=owner || selected!=player) {
                                    audio.reset(); audioStats={}; policy.reset();
                                    owner=std::move(newOwner); player=selected; pid=media->pid(owner);
                                    for (const auto& c:list) if (c.name==selected) playerName=c.identity;
                                }
                                track=media->read(owner);
                            }
                        }
                        if (!owner.empty()) {
                            if (!audio) audio=std::make_unique<PipeWireAudio>(config,output,&emergencyMute,&hostPaused);
                            audio->update(mixState(effective,now));
                            audioStats=audio->service(pid);
                            status=audioStats.status;
                            if (status.starts_with("EasyEffects") && warnedFor!=player) {
                                warnedFor=player;
                                notice="EasyEffects keeps "+playerName+"'s audio. In EasyEffects' Output tab, exclude "+playerName+" to hear it in game";
                                ++noticeRevision;
                            }
                            // One bounded transport transaction per cycle; never hold shutdown
                            // behind an entire queue of synchronous D-Bus calls.
                            if (haveCommand) {
                                const auto command=queued.value;
                                const auto f=effective.flags;
                                if (!(f&SR_FOCUSED) || !(f&SR_SELECTED) || !(f&SR_POWERED) || (f&SR_PAUSED) || now<queued.at || now-queued.at>250000000ull) continue;
                                std::string method;
                                if (command==SR_NEXT && (f&SR_WHEEL)) method="Next";
                                if (command==SR_PREVIOUS && (f&SR_WHEEL)) method="Previous";
                                if (command==SR_TOGGLE) method=track.status=="Playing" ? "Pause" : "Play";
                                if (!method.empty()) {
                                    policy.userAction(); media->command(owner,method); track=media->read(owner);
                                }
                            }
                            policy.observe(track,now);
                            const auto method=policy.update(effective,now,owner,track,true);
                            if (!method.empty() && media->command(owner,method)) {
                                policy.sent(method,now,track);
                                track=media->read(owner);
                                policy.observe(track,monotonicNs());
                                nextRead=0;
                            }
                        } else commands.discard();
                    } else {
                        commands.discard();
                        if (audio) audio->update(mixState(effective,now));
                        if (!fresh(state,now)) status="Waiting for fresh game state; radio muted";
                    }
                } catch (const std::exception& error) {
                    // Destruction restores routes; retry without owning a previous
                    // session's pause or sending commands to a replacement player.
                    // Keep choice.current: the retry takes the same player back.
                    audio.reset(); media.reset(); audioStats={}; track={}; policy.reset(); owner.clear(); player.clear(); playerName.clear();
                    status=error.what(); retryAt=now+2000000000ull; nextRead=0;
                }
                publishInfo(track,audioStats,status,playerName);
                std::unique_lock lock(waitMutex);
                wake.wait_for(lock,std::chrono::milliseconds(20),[this]{return stop.load();});
            }
        } catch (...) {
            // Allocation failure must not escape a thread entry or a C ABI.
        }
        audio.reset();
    }
};
#define SR_EXPORT extern "C" __attribute__((visibility("default")))
SR_EXPORT sr_runtime *spotify_radio_create(const char *data,const sr_output *output,char *error,uint32_t size) {
    if (error && size) error[0]=0;
    if (!data || !*data) { text(error,size,"Data directory is required"); return nullptr; }
    if (!output || !output->write || !output->flush) { text(error,size,"Game audio output is required"); return nullptr; }
    bool expected=false;
    if (!claimed.compare_exchange_strong(expected,true)) { text(error,size,"Desktop Radio is already active in this process"); return nullptr; }
    try {
        radio::AudioConfig config; config.dataDir=data;
        std::filesystem::create_directories(config.dataDir);
        // Optional loudness_db.txt: one number, dB added to the station's level (-20 to +20).
        if (std::ifstream f(config.dataDir/"loudness_db.txt"); f) {
            float db{};
            if (f >> db && std::isfinite(db)) config.spatial.targetRms*=std::pow(10.f,std::clamp(db,-20.f,20.f)/20.f);
        }
        return new sr_runtime(std::move(config),*output);
    } catch (const std::exception& e) { text(error,size,e.what()); }
      catch (...) { text(error,size,"Cannot create Desktop Radio runtime"); }
    claimed.store(false); return nullptr;
}
SR_EXPORT sr_runtime *spotify_radio_create_link(const char *data,const sr_output *output,char *error,uint32_t size) {
    if (error && size) error[0]=0;
    if (!data || !*data) { text(error,size,"Data directory is required"); return nullptr; }
    if (!output || !output->write || !output->flush) { text(error,size,"Game audio output is required"); return nullptr; }
    bool expected=false;
    if (!claimed.compare_exchange_strong(expected,true)) { text(error,size,"Desktop Radio is already active in this process"); return nullptr; }
    try {
        radio::AudioConfig config; config.dataDir=data; config.link=true;
        std::filesystem::create_directories(config.dataDir);
        return new sr_runtime(std::move(config),*output);
    } catch (const std::exception& e) { text(error,size,e.what()); }
      catch (...) { text(error,size,"Cannot create Desktop Radio runtime"); }
    claimed.store(false); return nullptr;
}
SR_EXPORT uint64_t spotify_radio_now() { return radio::monotonicNs(); }
SR_EXPORT void spotify_radio_set_pause(sr_runtime *runtime,int32_t paused) {
    if (runtime && runtime->hostPaused.exchange(paused!=0)!=(paused!=0) && paused)
        runtime->output.flush(runtime->output.context);
}
SR_EXPORT int32_t spotify_radio_publish(sr_runtime *runtime,const sr_state *state) {
    if (!runtime || !state || state->size<sizeof(sr_state) || state->abi!=SR_ABI) return -1;
    auto finite=[](sr_vec3 p) { return std::isfinite(p.x)&&std::isfinite(p.y)&&std::isfinite(p.z); };
    if (!finite(state->source)||!finite(state->listener)||!finite(state->camera)||!finite(state->camera_right)||
        !std::isfinite(state->receiver_volume)||state->receiver_volume<0||state->receiver_volume>1 || !std::isfinite(state->radio_volume)||state->radio_volume<0||state->radio_volume>1) return -1;
    const bool mute=!(state->flags&SR_VALID) || !(state->flags&SR_POWERED) || (state->flags&SR_PAUSED) || state->radio_volume==0;
    if (mute && !runtime->emergencyMute.exchange(true)) runtime->output.flush(runtime->output.context);
    if (!runtime->states.push(*state)) return -2;
    if (!mute) runtime->emergencyMute.store(false);
    return 0;
}
SR_EXPORT int32_t spotify_radio_command(sr_runtime *runtime,uint32_t command) {
    if (!runtime || command<SR_NEXT || command>(runtime->config.link ? uint32_t(SR_ROUTE_DESKTOP) : uint32_t(SR_CYCLE_PLAYER))) return -1;
    return runtime->commands.push({command,radio::monotonicNs()}) ? 0 : -2;
}
SR_EXPORT int32_t spotify_radio_info(sr_runtime *runtime,sr_info *info) {
    if (!runtime || !info || info->size<sizeof(sr_info) || info->abi!=SR_ABI) return -1;
    try {
        std::unique_lock lock(runtime->mutex,std::try_to_lock);
        if (!lock.owns_lock()) return -2;
        *info=runtime->info; return 0;
    } catch (...) { return -1; }
}
SR_EXPORT size_t spotify_radio_artwork(sr_runtime *runtime,uint64_t revision,unsigned char *bytes,size_t capacity) {
    if (!runtime) return 0;
    try { return runtime->artwork.copy(revision,bytes,capacity); } catch (...) { return 0; }
}
SR_EXPORT void spotify_radio_destroy(sr_runtime *runtime) {
    if (runtime) { delete runtime; claimed.store(false); }
}
