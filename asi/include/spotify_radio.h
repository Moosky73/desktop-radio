/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef SPOTIFY_RADIO_H
#define SPOTIFY_RADIO_H
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
#define SR_ABI 4u
/* The title adapter supplies snapshots; no game addresses cross this API.
 * Single game-thread producer for publish/command, one metadata reader.
 * destroy must run after both stop; it joins workers before returning.
 * All timestamps use CLOCK_MONOTONIC nanoseconds. */
enum sr_flags {
    SR_VALID=1, SR_SELECTED=2, SR_POWERED=4, SR_PAUSED=8,
    SR_INTERIOR=16, SR_HEADPHONES=32, SR_PORTABLE=64,
    SR_DIALOGUE=128, SR_CINEMATIC=256, SR_FOCUSED=512, SR_WHEEL=1024
};
enum sr_command { SR_NEXT=1, SR_PREVIOUS=2, SR_TOGGLE=3, SR_CYCLE_PLAYER=4,
    /* game-audio mode only (spotify_radio_create_link) */
    SR_PLAY=5, SR_PAUSE=6, SR_ROUTE_GAME=7, SR_ROUTE_DESKTOP=8 };
typedef struct sr_vec3 { float x,y,z; } sr_vec3;
typedef struct sr_state {
    uint32_t size, abi, flags, reserved;
    uint64_t timestamp_ns;
    sr_vec3 source, listener, camera, camera_right;
    float receiver_volume; /* 0..1, portable Low/Medium/Loud mapped by adapter */
    float radio_volume; /* 0..1, title's combined radio and master volume */
} sr_state;
typedef struct sr_info {
    uint32_t size, abi;
    char title[512], artist[512], status[256];
    uint64_t captured_frames, rendered_frames, underruns, overruns;
    uint32_t routed_streams, playing;
    uint64_t artwork_revision;
    char player[128];      /* display name of the followed player, or "" */
    char notice[192];      /* message for the player-choice toast */
    uint32_t notice_revision, reserved;
    char album[256];
    char artists[512];     /* one artist per line */
    uint32_t running;      /* a player is being followed */
    uint32_t capturing;    /* game-audio mode: the player's audio is being recorded */
} sr_info;
/* Host-owned 48 kHz stereo f32 output. Callbacks must be thread-safe and remain
 * valid until destroy returns. write returns the number of accepted samples. */
typedef struct sr_output {
    void *context;
    size_t (*write)(void *, const float *, size_t);
    void (*flush)(void *);
} sr_output;
typedef struct sr_runtime sr_runtime;
typedef struct sr_personal_input {
    uint64_t now_ms, label_at, prompt_at;
    uint32_t flags, shortcut, station, prompt, volume, style_off;
} sr_personal_input;
uint64_t spotify_radio_now(void);
/* Returns NULL and writes an error on failure. No callbacks into the host. */
sr_runtime *spotify_radio_create(const char *data_dir, const sr_output *output, char *error, uint32_t error_size);
/* Game-audio mode: no state publishing and no processing. The runtime follows the chosen player,
 * obeys SR_PLAY/SR_PAUSE/SR_NEXT/SR_PREVIOUS/SR_CYCLE_PLAYER, and between SR_ROUTE_GAME and
 * SR_ROUTE_DESKTOP turns the player's own streams down to -80 dB (not heard on the desktop) and writes
 * their audio, raised back to its own level, to output as 48 kHz stereo f32. */
sr_runtime *spotify_radio_create_link(const char *data_dir, const sr_output *output, char *error, uint32_t error_size);
int32_t spotify_radio_publish(sr_runtime *, const sr_state *);
int32_t spotify_radio_command(sr_runtime *, uint32_t command);
int32_t spotify_radio_info(sr_runtime *, sr_info *);
size_t spotify_radio_artwork(sr_runtime *, uint64_t revision, unsigned char *, size_t capacity);
void spotify_radio_destroy(sr_runtime *);
#ifdef __cplusplus
}
#endif
#endif
