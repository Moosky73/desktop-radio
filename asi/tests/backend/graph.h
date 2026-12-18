// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <pipewire/extensions/metadata.h>
#include <map>
#include <string>
#include <cstring>
#include <stdexcept>
class Graph {
    pw_thread_loop* loop{}; pw_context* context{}; pw_core* core{}; pw_registry* registry{}; pw_metadata* metadata{};
    spa_hook coreHook{},registryHook{},metadataHook{};
    struct Node { std::string name,serial; };
    std::map<uint32_t,Node> nodes;
    std::map<uint32_t,std::string> targets;
    std::map<uint32_t,std::pair<uint32_t,uint32_t>> links;
    int sequence{}; bool done{};
    static void synced(void* p,uint32_t,int seq) {auto& g=*static_cast<Graph*>(p);if(seq==g.sequence){g.done=true;pw_thread_loop_signal(g.loop,false);}}
    static int property(void* p,uint32_t id,const char* key,const char*,const char* value) {
        if (!key || !std::strcmp(key,"target.object")) static_cast<Graph*>(p)->targets[id]=value?value:"";return 0;
    }
    static void global(void* p,uint32_t id,uint32_t,const char* type,uint32_t version,const spa_dict* props) {
        auto& g=*static_cast<Graph*>(p);
        if (!props) return;
        auto value=[&](const char* key){const char* v=spa_dict_lookup(props,key);return v?v:"";};
        if (!std::strcmp(type,PW_TYPE_INTERFACE_Node)) g.nodes[id]={value(PW_KEY_NODE_NAME),value(PW_KEY_OBJECT_SERIAL)};
        else if (!std::strcmp(type,PW_TYPE_INTERFACE_Link)) g.links[id]={uint32_t(std::stoul(value(PW_KEY_LINK_OUTPUT_NODE))),uint32_t(std::stoul(value(PW_KEY_LINK_INPUT_NODE)))};
        else if (!std::strcmp(type,PW_TYPE_INTERFACE_Metadata) && !std::strcmp(value(PW_KEY_METADATA_NAME),"default")) {
            g.metadata=static_cast<pw_metadata*>(pw_registry_bind(g.registry,id,type,std::min(version,uint32_t(PW_VERSION_METADATA)),0));
            static const pw_metadata_events events{PW_VERSION_METADATA_EVENTS,property};
            pw_metadata_add_listener(g.metadata,&g.metadataHook,&events,&g);
        }
    }
    static void removed(void* p,uint32_t id) {auto& g=*static_cast<Graph*>(p);g.nodes.erase(id);g.targets.erase(id);g.links.erase(id);}
    uint32_t id(const std::string& name) const {for (const auto& [id,node]:nodes) if(node.name==name)return id;throw std::runtime_error("missing fixture node: "+name);}
    void sync() {
        done=false;sequence=pw_core_sync(core,PW_ID_CORE,0);
        timespec deadline{};pw_thread_loop_get_time(loop,&deadline,2000000000);
        while(!done)if(pw_thread_loop_timed_wait_full(loop,&deadline)<0)throw std::runtime_error("graph sync timeout");
    }
public:
    Graph() {
        loop=pw_thread_loop_new("test-graph",nullptr);context=pw_context_new(pw_thread_loop_get_loop(loop),nullptr,0);core=pw_context_connect(context,nullptr,0);
        static const auto events=[] {pw_core_events e{};e.version=PW_VERSION_CORE_EVENTS;e.done=synced;return e;}();
        pw_core_add_listener(core,&coreHook,&events,this);registry=pw_core_get_registry(core,PW_VERSION_REGISTRY,0);
        static const pw_registry_events registryEvents{PW_VERSION_REGISTRY_EVENTS,global,removed};
        pw_registry_add_listener(registry,&registryHook,&registryEvents,this);pw_thread_loop_start(loop);
        pw_thread_loop_lock(loop);sync();sync();pw_thread_loop_unlock(loop);
    }
    ~Graph(){pw_thread_loop_stop(loop);if(metadata)pw_proxy_destroy(reinterpret_cast<pw_proxy*>(metadata));pw_proxy_destroy(reinterpret_cast<pw_proxy*>(registry));pw_core_disconnect(core);pw_context_destroy(context);pw_thread_loop_destroy(loop);}
    void route(const std::string& stream,const std::string& target,const char* key="target.object") {
        pw_thread_loop_lock(loop);
        const auto value=std::string(key)=="target.node" ? std::to_string(id(target)) : nodes.at(id(target)).serial;
        if (!metadata) {pw_thread_loop_unlock(loop);throw std::runtime_error("fixture metadata missing");}
        pw_metadata_set_property(metadata,id(stream),key,"Spa:Id",value.c_str());sync();pw_thread_loop_unlock(loop);
    }
    bool targetsNode(const std::string& stream,const std::string& target) {
        pw_thread_loop_lock(loop);sync();const bool result=targets[id(stream)]==nodes.at(id(target)).serial; if (!result) std::fprintf(stderr,"route: actual=%s expected=%s\n",targets[id(stream)].c_str(),nodes.at(id(target)).serial.c_str());pw_thread_loop_unlock(loop);return result;
    }
    unsigned linksTo(const std::string& stream,const std::string& sink) {
        pw_thread_loop_lock(loop);sync();const auto source=id(stream),target=id(sink);unsigned count=0;
        for(const auto& [id,link]:links){(void)id;if(link.first==source && link.second==target)++count;}
        pw_thread_loop_unlock(loop);return count;
    }
    unsigned outgoing(const std::string& stream) {
        pw_thread_loop_lock(loop);sync();const auto node=id(stream);unsigned n=0;for(const auto& [id,link]:links){(void)id;if(link.first==node)++n;}pw_thread_loop_unlock(loop);return n;
    }
};
