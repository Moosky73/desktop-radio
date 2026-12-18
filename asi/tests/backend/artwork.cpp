// SPDX-License-Identifier: GPL-3.0-or-later
#include "artwork.h"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <cstdio>
#include <cstdlib>
#include <unistd.h>
static void check(bool value,const char *what) { if(!value){std::fprintf(stderr,"FAIL: %s\n",what);std::exit(1);} }
int main(int argc,char **argv) {
    check(argc==2,"artwork fixture path");
    radio::Artwork artwork;
    std::string url="file://";
    for (unsigned char c : std::filesystem::absolute(argv[1]).string()) {
        if (c=='/' || std::isalnum(c) || c=='-' || c=='_' || c=='.' || c=='~') url+=c;
        else { char escaped[4]; std::snprintf(escaped,sizeof escaped,"%%%02X",c); url+=escaped; }
    }
    artwork.request("first",url);
    const auto pending=artwork.revision();
    auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
    while (artwork.revision()==pending && std::chrono::steady_clock::now()<deadline) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const auto ready=artwork.revision();
    check(ready!=pending,"local cover loaded asynchronously");
    const auto count=artwork.copy(ready,nullptr,0);
    check(count>24 && count<=radio::Artwork::maxBytes,"bounded image available");
    std::vector<unsigned char> bytes(count); check(artwork.copy(ready,bytes.data(),bytes.size())==count,"consistent artwork snapshot");
    artwork.request("second","");
    check(artwork.copy(ready,nullptr,0)==0,"old track cover invalidated immediately");
    check(artwork.copy(artwork.revision(),nullptr,0)==0,"missing art uses fallback");
    for(const char *invalid:{"http://127.0.0.1/private","https://example.com/cover","https://i.scdn.co.evil.test/image","file:///does-not-exist"}) {
        artwork.request(invalid,invalid);
        check(artwork.copy(artwork.revision(),nullptr,0)==0,"failed or untrusted artwork remains empty");
    }
    // A superseded in-flight image must never repaint the new track.
    artwork.request("old",url); artwork.request("new","");
    check(artwork.copy(artwork.revision(),nullptr,0)==0,"cancelled request cannot publish stale art");
}
