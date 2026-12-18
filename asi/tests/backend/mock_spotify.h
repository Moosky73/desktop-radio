// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <dbus/dbus.h>
#include <atomic>
#include <cstring>
#include <cstdio>
#include <stdexcept>
#include <thread>
#include <string>
class MockSpotify {
    DBusConnection *bus{};
    std::atomic<bool> stop{};
    std::thread worker;
    const std::string artwork;
    static void property(DBusMessageIter& array,const char *key,const char *signature,int type,const void *value) {
        DBusMessageIter entry,variant;
        dbus_message_iter_open_container(&array,DBUS_TYPE_DICT_ENTRY,nullptr,&entry);
        dbus_message_iter_append_basic(&entry,DBUS_TYPE_STRING,&key);
        dbus_message_iter_open_container(&entry,DBUS_TYPE_VARIANT,signature,&variant);
        dbus_message_iter_append_basic(&variant,type,value);
        dbus_message_iter_close_container(&entry,&variant); dbus_message_iter_close_container(&array,&entry);
    }
    void serve() {
        while (!stop.load()) {
            dbus_connection_read_write(bus,10);
            auto *message=dbus_connection_pop_message(bus);
            if (!message) continue;
            if (dbus_message_get_type(message)!=DBUS_MESSAGE_TYPE_METHOD_CALL) { dbus_message_unref(message); continue; }
            auto *reply=dbus_message_new_method_return(message);
            if (dbus_message_is_method_call(message,DBUS_INTERFACE_PROPERTIES,"GetAll")) {
                DBusMessageIter root,array;
                dbus_message_iter_init_append(reply,&root);
                dbus_message_iter_open_container(&root,DBUS_TYPE_ARRAY,"{sv}",&array);
                const char *status=playing.load() ? "Playing" : "Paused";
                property(array,"PlaybackStatus","s",DBUS_TYPE_STRING,&status);
                dbus_bool_t yes=true, allowed=control.load();
                property(array,"CanControl","b",DBUS_TYPE_BOOLEAN,&allowed);
                for (const char *key:{"CanPlay","CanPause","CanGoNext","CanGoPrevious"}) property(array,key,"b",DBUS_TYPE_BOOLEAN,&yes);
                DBusMessageIter entry,variant,metadata;
                dbus_message_iter_open_container(&array,DBUS_TYPE_DICT_ENTRY,nullptr,&entry);
                const char *key="Metadata"; dbus_message_iter_append_basic(&entry,DBUS_TYPE_STRING,&key);
                dbus_message_iter_open_container(&entry,DBUS_TYPE_VARIANT,"a{sv}",&variant);
                dbus_message_iter_open_container(&variant,DBUS_TYPE_ARRAY,"{sv}",&metadata);
                const char *title=nextCount.load() ? "Second track" : "Test track";
                if (missing.load()) title="";
                property(metadata,"xesam:title","s",DBUS_TYPE_STRING,&title);
                const char *cover=artwork.c_str(); property(metadata,"mpris:artUrl","s",DBUS_TYPE_STRING,&cover);
                const char *artist="Test artist";
                DBusMessageIter artistsEntry,artistsVariant,artists;
                const char *artistKey="xesam:artist";
                dbus_message_iter_open_container(&metadata,DBUS_TYPE_DICT_ENTRY,nullptr,&artistsEntry);
                dbus_message_iter_append_basic(&artistsEntry,DBUS_TYPE_STRING,&artistKey);
                dbus_message_iter_open_container(&artistsEntry,DBUS_TYPE_VARIANT,"as",&artistsVariant);
                dbus_message_iter_open_container(&artistsVariant,DBUS_TYPE_ARRAY,"s",&artists);
                if (!missing.load()) dbus_message_iter_append_basic(&artists,DBUS_TYPE_STRING,&artist);
                dbus_message_iter_close_container(&artistsVariant,&artists);
                dbus_message_iter_close_container(&artistsEntry,&artistsVariant);
                dbus_message_iter_close_container(&metadata,&artistsEntry);
                const char *id=nextCount.load() ? "/track/second" : "/track/first";
                property(metadata,"mpris:trackid","o",DBUS_TYPE_OBJECT_PATH,&id);
                dbus_message_iter_close_container(&variant,&metadata);
                dbus_message_iter_close_container(&entry,&variant); dbus_message_iter_close_container(&array,&entry);
                dbus_message_iter_close_container(&root,&array);
            } else {
                const auto *member=dbus_message_get_member(message);
                if (member && !std::strcmp(member,"Pause")) { playing=false; ++pauseCount; }
                else if (member && !std::strcmp(member,"Play")) { playing=true; ++playCount; }
                else if (member && !std::strcmp(member,"Next")) ++nextCount;
            }
            dbus_connection_send(bus,reply,nullptr); dbus_connection_flush(bus);
            dbus_message_unref(reply); dbus_message_unref(message);
        }
    }
public:
    std::atomic<bool> playing{true},control{true},missing{};
    std::atomic<unsigned> pauseCount{},playCount{},nextCount{};
    explicit MockSpotify(std::string art = {}) : artwork(std::move(art)) {
        dbus_threads_init_default(); DBusError error; dbus_error_init(&error);
        bus=dbus_bus_get_private(DBUS_BUS_SESSION,&error);
        if (!bus) { dbus_error_free(&error); throw std::runtime_error("mock bus connection failed"); }
        dbus_connection_set_exit_on_disconnect(bus,false);
        const auto result=dbus_bus_request_name(bus,"org.mpris.MediaPlayer2.mockplayer.instance7",DBUS_NAME_FLAG_DO_NOT_QUEUE,&error);
        if (result!=DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER) throw std::runtime_error("mock Spotify name unavailable");
        worker=std::thread([this]{serve();});
    }
    ~MockSpotify() {
        stop=true; worker.join(); dbus_connection_close(bus); dbus_connection_unref(bus);
    }
};
