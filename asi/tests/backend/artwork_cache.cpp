// SPDX-License-Identifier: GPL-3.0-or-later
#include "artwork_cache.h"
#include "artwork.h"
#include <openssl/evp.h>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <thread>
#include <sys/stat.h>
#include <unistd.h>

static void check(bool ok,const char* what) { if (!ok) {std::fprintf(stderr,"FAIL: %s\n",what);std::exit(1);} }
using Bytes=std::vector<unsigned char>;
static void append(Bytes& bytes,uint64_t value,size_t size) {
    for(size_t i=0;i<size;++i) bytes.push_back(value>>(8*i));
}
static void footer(Bytes& bytes,uint32_t flags,uint32_t size) {
    append(bytes,0xf4fa6f45970d41d8ull,8); append(bytes,flags,4);
    append(bytes,0,4); append(bytes,size,4); append(bytes,0,4);
}
static void write(const std::filesystem::path& path,const Bytes& bytes) {
    std::ofstream f(path,std::ios::binary); f.write(reinterpret_cast<const char*>(bytes.data()),bytes.size());
}
int main(int argc,char** argv) {
    check(argc==2,"image fixture");
    char temp[]="/tmp/spotify-cache-test-XXXXXX";
    check(mkdtemp(temp),"temporary fixture root");
    const auto root=std::filesystem::path(temp)/"spotify/Browser/Cache/Cache_Data";
    std::filesystem::create_directories(root);
    setenv("XDG_CACHE_HOME",temp,1); setenv("HOME",temp,1);
    const std::string large="https://i.scdn.co/image/ab67616d0000b273e2cd15ae596cf345436a87a2";
    const std::string small="https://i.scdn.co/image/ab67616d000011ebe2cd15ae596cf345436a87a2";
    const std::string key="1/0/_dk_https://spotify.com https://spotify.com "+small;
    // Filename independently captured from Chromium's SHA1(key) naming scheme.
    const auto path=root/"2d5f5101d65f31ff_0";
    std::ifstream input(argv[1],std::ios::binary);
    const Bytes cover{std::istreambuf_iterator<char>(input),{}};
    check(!cover.empty(),"fixture read");
    Bytes entry;
    append(entry,0xfcfb6d1ba7725c30ull,8); append(entry,5,4); append(entry,key.size(),4);
    append(entry,0,8); entry.insert(entry.end(),key.begin(),key.end());
    entry.insert(entry.end(),cover.begin(),cover.end()); footer(entry,0,0);
    const std::string metadata="HTTP/1.1 200 OK";
    entry.insert(entry.end(),metadata.begin(),metadata.end());
    std::array<unsigned char,EVP_MAX_MD_SIZE> digest{}; unsigned length{};
    check(EVP_Digest(key.data(),key.size(),digest.data(),&length,EVP_sha256(),nullptr),"key digest");
    entry.insert(entry.end(),digest.begin(),digest.begin()+length); footer(entry,2,metadata.size());
    write(path,entry);
    check(radio::cachedArtwork(large,{root})==cover,"large MPRIS URL finds same album's cached thumbnail");
    check(radio::cachedArtwork(small,{root})==cover,"exact cache URL matches");
    check(radio::cachedArtwork(large,radio::spotifyCacheRoots())==cover,"XDG native cache discovery");
    for(const auto* url:{"https://evil.test/image/ab67616d000011ebe2cd15ae596cf345436a87a2",
        "https://i.scdn.co/image/../../private", "https://i.scdn.co/image/ab67616d000011eb000000000000000000000000"})
        check(radio::cachedArtwork(url,{root}).empty(),"unrelated or unsafe key rejected");
    for(size_t offset:{size_t(0),size_t(8),size_t(12),size_t(24),entry.size()-25,entry.size()-24,entry.size()-16,entry.size()-8}) {
        auto broken=entry; broken[offset]^=255; write(path,broken);
        check(radio::cachedArtwork(large,{root}).empty(),"invalid version, key, hash, footer or size rejected");
    }
    for(size_t size:{size_t(0),size_t(24),entry.size()-1}) {
        write(path,Bytes(entry.begin(),entry.begin()+size));
        check(radio::cachedArtwork(large,{root}).empty(),"incomplete cache entry rejected");
    }
    std::filesystem::resize_file(path,radio::Artwork::maxBytes+65537);
    check(radio::cachedArtwork(large,{root}).empty(),"oversized cache entry rejected before allocation");
    std::filesystem::remove(path);
    check(mkfifo(path.c_str(),0600)==0,"FIFO fixture");
    check(radio::cachedArtwork(large,{root}).empty(),"non-regular cache entry never blocks the worker");
    std::filesystem::remove(path);
    write(path,entry);
    {
        radio::Artwork art; art.request("track",large);
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        while(!art.copy(art.revision(),nullptr,0) && std::chrono::steady_clock::now()<deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        const auto revision=art.revision(); Bytes actual(art.copy(revision,nullptr,0));
        check(art.copy(revision,actual.data(),actual.size())==cover.size() && actual==cover,"worker publishes cached artwork before attempting network");
        art.request("next","");
        check(art.copy(revision,nullptr,0)==0,"track switch invalidates cached artwork");
    }
    // Flatpak uses the same profile layout under its app cache.
    const auto flat=std::filesystem::path(temp)/".var/app/com.spotify.Client/cache/spotify/Browser/Cache/Cache_Data";
    std::filesystem::create_directories(flat); std::filesystem::rename(path,flat/path.filename());
    check(radio::cachedArtwork(large,radio::spotifyCacheRoots())==cover,"Flatpak cache discovery");
    // QBZ: <XDG_CACHE_HOME>/qbz/images/<md5 of the cover link>.img
    {
        const std::string qobuz="https://static.qobuz.com/images/covers/36/x3/dr5u5hvo0x336_600.jpg";
        const auto images=std::filesystem::path(temp)/"xdg/qbz/images";
        std::filesystem::create_directories(images);
        setenv("XDG_CACHE_HOME",(std::filesystem::path(temp)/"xdg").c_str(),1);
        check(radio::cachedArtwork(qobuz,{}).empty(),"no QBZ cover before QBZ caches it");
        write(images/"bef39c66d03d40b0c75f2fe187171433.img",cover);
        check(radio::cachedArtwork(qobuz,{})==cover,"QBZ cover read from its image cache");
        check(radio::cachedArtwork("https://example.com/images/covers/36/x3/dr5u5hvo0x336_600.jpg",{}).empty(),"only Qobuz links map to QBZ's cache");
        {
            radio::Artwork art;
            art.request("qbz track",qobuz);
            check(art.copy(art.revision(),nullptr,0)==cover.size(),"cached QBZ cover is ready in the same update as the track");
        }
        unsetenv("XDG_CACHE_HOME");
    }
    std::filesystem::remove_all(temp);
}
