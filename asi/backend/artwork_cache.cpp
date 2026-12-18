// SPDX-License-Identifier: GPL-3.0-or-later
#include "artwork_cache.h"
#include "artwork.h"
#include <dlfcn.h>
#include <algorithm>
#include <array>
#include <cstdlib>
#include <cerrno>
#include <fcntl.h>
#include <memory>
#include <span>
#include <sys/stat.h>
#include <unistd.h>

namespace radio {
namespace {
// OpenSSL's digests, loaded when first needed from whichever libcrypto the system has (3 or 4), so the
// mod runs on any distribution. Without one, covers come from the players' web addresses only.
constexpr size_t EVP_MAX_MD_SIZE=64;
struct Crypto {
    using Md=const void*(*)();
    int (*digest)(const void*,size_t,unsigned char*,unsigned*,const void*,void*){};
    Md sha1{}, sha256{}, md5{};
    Crypto() {
        for (const char *name:{"libcrypto.so.4","libcrypto.so.3","libcrypto.so"}) {
            void *lib=dlopen(name,RTLD_NOW|RTLD_LOCAL);
            if (!lib) continue;
            digest=reinterpret_cast<decltype(digest)>(dlsym(lib,"EVP_Digest"));
            sha1=reinterpret_cast<Md>(dlsym(lib,"EVP_sha1"));
            sha256=reinterpret_cast<Md>(dlsym(lib,"EVP_sha256"));
            md5=reinterpret_cast<Md>(dlsym(lib,"EVP_md5"));
            if (digest && sha1 && sha256 && md5) return;
            digest=nullptr;
        }
    }
};
int EVP_Digest(const void *data,size_t size,unsigned char *out,unsigned *length,const void *md,void *) {
    static const Crypto crypto;
    return crypto.digest && md ? crypto.digest(data,size,out,length,md,nullptr) : 0;
}
const void *EVP_sha1() { static const Crypto c; return c.sha1 ? c.sha1() : nullptr; }
const void *EVP_sha256() { static const Crypto c; return c.sha256 ? c.sha256() : nullptr; }
const void *EVP_md5() { static const Crypto c; return c.md5 ? c.md5() : nullptr; }
// Chromium net/disk_cache/simple: v5 header, key, body, EOF, HTTP metadata,
// optional SHA256(key), EOF. Fields are little endian; EOF records are 24 bytes.
uint64_t number(std::span<const unsigned char> b, size_t offset, size_t size) {
    uint64_t value=0;
    for (size_t i=0;i<size;++i) value|=uint64_t(b[offset+i])<<(8*i);
    return value;
}
std::vector<unsigned char> readEntry(const std::filesystem::path& root, const std::string& key) {
    std::array<unsigned char,EVP_MAX_MD_SIZE> digest{}; unsigned length{};
    if (!EVP_Digest(key.data(),key.size(),digest.data(),&length,EVP_sha1(),nullptr) || length<8) return {};
    std::string name;
    constexpr char hex[]="0123456789abcdef";
    for (int i=7;i>=0;--i) { name+=hex[digest[i]>>4]; name+=hex[digest[i]&15]; }
    const int fd=open((root/(name+"_0")).c_str(),O_RDONLY|O_CLOEXEC|O_NONBLOCK);
    if (fd<0) return {};
    const auto closeFd=[](const int* p){close(*p);};
    const std::unique_ptr<const int,decltype(closeFd)> handle(&fd,closeFd);
    struct stat stat{};
    if (fstat(fd,&stat) || !S_ISREG(stat.st_mode) || stat.st_size<72 ||
        uint64_t(stat.st_size)>Artwork::maxBytes+65536) return {};
    std::vector<unsigned char> b(static_cast<size_t>(stat.st_size));
    size_t read=0;
    while (read<b.size()) {
        const auto n=::read(fd,b.data()+read,b.size()-read);
        if (n<0 && errno==EINTR) continue;
        if (n<=0) return {};
        read+=size_t(n);
    }
    constexpr uint64_t header=0xfcfb6d1ba7725c30ull, eof=0xf4fa6f45970d41d8ull;
    if (number(b,0,8)!=header || number(b,8,4)!=5 || number(b,12,4)!=key.size() ||
        key.size()>b.size()-72 || !std::equal(key.begin(),key.end(),b.begin()+24)) return {};
    const size_t end=b.size()-24;
    if (number(b,end,8)!=eof) return {};
    const auto flags=number(b,end+8,4), metadata=number(b,end+16,4);
    if (flags&~3ull) return {};
    const size_t hashSize=flags&2 ? 32 : 0;
    const size_t begin=24+key.size();
    if (metadata+hashSize+24>end-begin) return {};
    const size_t bodyEnd=end-metadata-hashSize-24;
    if (bodyEnd-begin>Artwork::maxBytes || number(b,bodyEnd,8)!=eof ||
        number(b,bodyEnd+8,4)>1 || number(b,bodyEnd+16,4)!=0) return {};
    if (hashSize) {
        if (!EVP_Digest(key.data(),key.size(),digest.data(),&length,EVP_sha256(),nullptr) ||
            length!=32 || !std::equal(digest.begin(),digest.begin()+32,b.begin()+end-32)) return {};
    }
    return {b.begin()+begin,b.begin()+bodyEnd};
}
}
std::vector<std::filesystem::path> spotifyCacheRoots() {
    std::vector<std::filesystem::path> bases, roots;
    const char *home=std::getenv("HOME"), *xdg=std::getenv("XDG_CACHE_HOME");
    if (xdg && std::filesystem::path(xdg).is_absolute()) bases.emplace_back(std::filesystem::path(xdg)/"spotify");
    else if (home) bases.emplace_back(std::filesystem::path(home)/".cache/spotify");
    if (home) bases.emplace_back(std::filesystem::path(home)/".var/app/com.spotify.Client/cache/spotify");
    for (const auto& base:bases)
        for (const auto* profile:{"Browser", "Default"}) roots.push_back(base/profile/"Cache/Cache_Data");
    return roots;
}
// QBZ keeps each cover it shows as <cache>/qbz/images/<md5 of the cover link>.img. The title runs
// without a network, so the station reads the copy QBZ already downloaded.
std::vector<unsigned char> qbzArtwork(const std::string& url) {
    if (!url.starts_with("https://static.qobuz.com/") || url.size()>2048) return {};
    std::array<unsigned char,EVP_MAX_MD_SIZE> digest{}; unsigned length{};
    if (!EVP_Digest(url.data(),url.size(),digest.data(),&length,EVP_md5(),nullptr) || length!=16) return {};
    std::string name;
    constexpr char hex[]="0123456789abcdef";
    for (unsigned i=0;i<16;++i) { name+=hex[digest[i]>>4]; name+=hex[digest[i]&15]; }
    const char *home=std::getenv("HOME"), *xdg=std::getenv("XDG_CACHE_HOME");
    std::filesystem::path base;
    if (xdg && std::filesystem::path(xdg).is_absolute()) base=xdg;
    else if (home) base=std::filesystem::path(home)/".cache";
    else return {};
    const int fd=open((base/"qbz/images"/(name+".img")).c_str(),O_RDONLY|O_CLOEXEC|O_NONBLOCK);
    if (fd<0) return {};
    const auto closeFd=[](const int* p){close(*p);};
    const std::unique_ptr<const int,decltype(closeFd)> handle(&fd,closeFd);
    struct stat stat{};
    if (fstat(fd,&stat) || !S_ISREG(stat.st_mode) || stat.st_size<24 || uint64_t(stat.st_size)>Artwork::maxBytes) return {};
    std::vector<unsigned char> b(static_cast<size_t>(stat.st_size));
    size_t read=0;
    while (read<b.size()) {
        const auto n=::read(fd,b.data()+read,b.size()-read);
        if (n<0 && errno==EINTR) continue;
        if (n<=0) return {};
        read+=size_t(n);
    }
    return b;
}
std::vector<unsigned char> cachedArtwork(const std::string& url, const std::vector<std::filesystem::path>& roots) {
    if (auto bytes=qbzArtwork(url); !bytes.empty()) return bytes;
    constexpr std::string_view prefix="https://i.scdn.co/image/";
    if (!url.starts_with(prefix)) return {};
    const auto id=url.substr(prefix.size());
    if (id.size()!=40 || !std::all_of(id.begin(),id.end(),[](char c){return (c>='0' && c<='9') || (c>='a' && c<='f');})) return {};
    std::vector<std::string> urls{url};
    // Spotify's album image IDs share their content suffix across these sizes.
    // The desktop may cache only the small now-playing thumbnail.
    if (id.starts_with("ab67616d")) {
        for (const auto* size:{"0000b273", "00001e02", "00004851", "000011eb"}) {
            auto candidate=std::string(prefix)+"ab67616d"+size+id.substr(16);
            if (candidate!=url) urls.push_back(std::move(candidate));
        }
    }
    for (const auto& candidate:urls) {
        for (const auto& root:roots) {
            auto bytes=readEntry(root,"1/0/_dk_https://spotify.com https://spotify.com "+candidate);
            if (!bytes.empty()) return bytes;
        }
    }
    return {};
}
}
