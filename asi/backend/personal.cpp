// SPDX-License-Identifier: GPL-3.0-or-later
#include "spotify_radio.h"
#include "PersonalRadio.h"
#include <new>
struct Personal { spotify_radio::PersonalRadio radio; sr_vec3 anchor{}; };
extern "C" void* sr_personal_create() { return new(std::nothrow) Personal; }
extern "C" void sr_personal_destroy(void* p) { delete static_cast<Personal*>(p); }
extern "C" void sr_personal_step(void* p, const sr_personal_input* in, sr_state* state) {
    using namespace spotify_radio;
    auto& self=*static_cast<Personal*>(p);
    PersonalRadioInput i;
    i.now=in->now_ms; i.eligible=in->flags&1; i.nativeOnFoot=in->flags&2; i.tunerIdle=in->flags&4;
    i.selected=in->flags&8; i.retuning=in->flags&16; i.paused=in->flags&32; i.powerButton=in->flags&64;
    i.otherStation=in->flags&128; i.headgearReceiverOff=in->flags&256;
    i.shortcut=static_cast<FootMode>(in->shortcut);
    i.hints={static_cast<PortableStation>(in->station),static_cast<PowerPrompt>(in->prompt),in->volume,
        in->style_off!=0,in->label_at,in->prompt_at};
    if (self.radio.step(i)) { self.anchor=state->listener; self.radio.place({self.anchor.x,self.anchor.y,self.anchor.z}); }
    if (self.radio.headgearMuted(i)) state->flags &= ~SR_SELECTED;
    else if (self.radio.current()!=FootMode::Off) {
        state->flags &= ~SR_INTERIOR;
        state->flags |= SR_SELECTED|SR_POWERED|(self.radio.current()==FootMode::Headgear ? SR_HEADPHONES : SR_PORTABLE);
        state->source=self.anchor; state->receiver_volume=self.radio.portableVolume()/100.f;
    }
    if (self.radio.poweredOff()) { state->flags|=SR_SELECTED; state->flags &= ~SR_POWERED; }
}
extern "C" uint32_t sr_portable_prompt(const char* text) {
    const auto p=spotify_radio::portablePrompt(text);
    return static_cast<uint32_t>(p.power) | (p.volume<<8);
}
