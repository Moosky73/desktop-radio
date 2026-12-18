// SPDX-License-Identifier: GPL-3.0-or-later
#include "artwork.h"
#include "artwork_cache.h"
#include <curl/curl.h>
#include <cstring>
#include <memory>

namespace radio {
namespace {
struct Transfer {
    std::vector<unsigned char> bytes;
    const std::atomic<bool>& stop;
    const std::atomic<uint64_t>& generation;
    uint64_t expected;
};
size_t receive(char *data,size_t size,size_t count,void *context) noexcept {
    auto& t=*static_cast<Transfer*>(context);
    if (size && count>Artwork::maxBytes/size) return 0;
    const auto n=size*count;
    if (n>Artwork::maxBytes-t.bytes.size()) return 0;
    try { t.bytes.insert(t.bytes.end(),data,data+n); return n; } catch (...) { return 0; }
}
int progress(void *context,curl_off_t,curl_off_t,curl_off_t,curl_off_t) noexcept {
    const auto& t=*static_cast<Transfer*>(context);
    return t.stop.load() || t.generation.load()!=t.expected;
}
bool allowed(const std::string& url) {
    const auto u=std::unique_ptr<CURLU,decltype(&curl_url_cleanup)>(curl_url(),curl_url_cleanup);
    if (!u || curl_url_set(u.get(),CURLUPART_URL,url.c_str(),0)!=CURLUE_OK) return false;
    auto part=[&](CURLUPart p) {
        char *value=nullptr; std::string out;
        if (curl_url_get(u.get(),p,&value,0)==CURLUE_OK) { out=value; curl_free(value); }
        return out;
    };
    if (!part(CURLUPART_USER).empty() || !part(CURLUPART_PASSWORD).empty()) return false;
    const auto scheme=part(CURLUPART_SCHEME), host=part(CURLUPART_HOST);
    if (scheme=="file") return host.empty() || host=="localhost";
    // Any player's https cover. Under PengVIn the title has no network, so only covers a
    // player already cached (Spotify, QBZ) or saved as a local file (most players) show up.
    return scheme=="https" && !host.empty() && (part(CURLUPART_PORT).empty() || part(CURLUPART_PORT)=="443");
}
bool image(const std::vector<unsigned char>& b) {
    const bool png=b.size()>=24 && !std::memcmp(b.data(),"\x89PNG\r\n\x1a\n",8);
    const bool jpeg=b.size()>=3 && b[0]==0xff && b[1]==0xd8 && b[2]==0xff;
    const bool webp=b.size()>=12 && !std::memcmp(b.data(),"RIFF",4) && !std::memcmp(b.data()+8,"WEBP",4);
    // The host validates dimensions and decodes the bounded image.
    return png || jpeg || webp;
}
std::vector<unsigned char> fetch(const std::string& url,Transfer& t) {
    if (!allowed(url)) return {};
    auto curl=std::unique_ptr<CURL,decltype(&curl_easy_cleanup)>(curl_easy_init(),curl_easy_cleanup);
    if (!curl) return {};
    curl_easy_setopt(curl.get(),CURLOPT_URL,url.c_str());
    curl_easy_setopt(curl.get(),CURLOPT_PROTOCOLS_STR,"https,file");
    curl_easy_setopt(curl.get(),CURLOPT_FOLLOWLOCATION,0L);
    curl_easy_setopt(curl.get(),CURLOPT_NOSIGNAL,1L);
    curl_easy_setopt(curl.get(),CURLOPT_TIMEOUT_MS,1500L);
    curl_easy_setopt(curl.get(),CURLOPT_CONNECTTIMEOUT_MS,750L);
    curl_easy_setopt(curl.get(),CURLOPT_MAXFILESIZE_LARGE,curl_off_t(Artwork::maxBytes));
    curl_easy_setopt(curl.get(),CURLOPT_WRITEFUNCTION,receive);
    curl_easy_setopt(curl.get(),CURLOPT_WRITEDATA,&t);
    curl_easy_setopt(curl.get(),CURLOPT_XFERINFOFUNCTION,progress);
    curl_easy_setopt(curl.get(),CURLOPT_XFERINFODATA,&t);
    curl_easy_setopt(curl.get(),CURLOPT_NOPROGRESS,0L);
    if (curl_easy_perform(curl.get())!=CURLE_OK) return {};
    long status=0; curl_easy_getinfo(curl.get(),CURLINFO_RESPONSE_CODE,&status);
    if (status!=0 && status!=200) return {};
    return image(t.bytes) ? std::move(t.bytes) : std::vector<unsigned char>{};
}
}
Artwork::Artwork() {
    static std::once_flag initialized;
    std::call_once(initialized,[]{curl_global_init(CURL_GLOBAL_DEFAULT);});
    worker_=std::thread([this]{run();});
}
Artwork::~Artwork() { stop_.store(true); wake_.notify_all(); if(worker_.joinable())worker_.join(); }
void Artwork::request(const std::string& key,const std::string& url) {
    {
        std::lock_guard lock(mutex_);
        if (key_==key && url_==url) return;
    }
    // A cover QBZ already cached is ready at once, in the same
    // update as the new title: no worker hand-off, no frame with the logo in between.
    auto ready=qbzArtwork(url);
    std::lock_guard lock(mutex_);
    if (key_==key && url_==url) return;
    key_=key; url_=url; bytes_.clear(); ++revision_; ++generation_;
    if (image(ready)) { bytes_=std::move(ready); pending_=false; return; }
    pending_=!url.empty(); wake_.notify_all();
}
uint64_t Artwork::revision() { std::lock_guard lock(mutex_); return revision_; }
size_t Artwork::copy(uint64_t revision,unsigned char *out,size_t capacity) {
    std::lock_guard lock(mutex_);
    if (revision!=revision_) return 0;
    if (out && capacity>=bytes_.size()) std::memcpy(out,bytes_.data(),bytes_.size());
    return bytes_.size();
}
void Artwork::run() noexcept {
    try {
        const auto roots=spotifyCacheRoots();
        while (!stop_.load()) {
            std::unique_lock lock(mutex_);
            wake_.wait(lock,[&]{return stop_.load() || pending_;});
            if (stop_.load()) return;
            const auto generation=generation_.load(); const auto url=url_; pending_=false;
            lock.unlock();
            Transfer transfer{{},stop_,generation_,generation};
            auto bytes=cachedArtwork(url,roots);
            // Qobuz covers only ever come from QBZ's cache; other links may be fetched where the
            // runner allows a network.
            if (!image(bytes) && !url.starts_with("https://static.qobuz.com/")) bytes=fetch(url,transfer);
            lock.lock();
            // Spotify and QBZ may cache the cover just after publishing the new track.
            // Poll the local cache briefly; changing tracks or shutdown cancels the wait.
            for (int attempt=0; !image(bytes) && attempt<200 && generation==generation_.load() && !stop_.load(); ++attempt) {
                if (wake_.wait_for(lock,std::chrono::milliseconds(50),[&]{return stop_.load() || generation!=generation_.load();})) break;
                lock.unlock();
                bytes=cachedArtwork(url,roots);
                lock.lock();
            }
            if (generation==generation_.load() && !stop_.load() && image(bytes)) { bytes_=std::move(bytes); ++revision_; }
        }
    } catch (...) { /* Failed artwork leaves the station logo; audio continues. */ }
}
}
