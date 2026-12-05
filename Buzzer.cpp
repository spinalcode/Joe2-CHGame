// Sound effects and a tune on the CHGame's one-pin buzzer.
//
// The newest effect always plays. One it interrupts keeps its own time,
// silently, and whatever is left of it plays when the newest finishes (two
// effects are kept: a third drops the oldest). The tune plays under
// them, keeping time while an effect has the pin.
//
// Adapted from the CHGame library's chgame/Audio.cpp (Apache License 2.0):
// the timer and pin setup and tone() are its code; the effect tables are its
// format (AUDIO_STEP, AUDIO_EFFECT). Joe 2 doesn't call the library's audio::
// functions, so its sequencer isn't linked and this one owns the core's
// 1 kHz SysTick hook (osSystickHandler). The status LED patterns
// (audio::update()) go with it.
#include <Arduino.h>
#include "Buzzer.h"

#ifdef CHSIM
namespace buzz {
uint8_t simLast = 0xFF;
void begin(const audio::Effect *, uint8_t) {}
void sfx(uint8_t id) { simLast = id; }
static const Tune *simTune = nullptr;
void music(const Tune *t) { simTune = t; }
void stopMusic() { simTune = nullptr; }
void pauseMusic(bool) {}
const Tune *musicPlaying() { return simTune; }
}  // namespace buzz
#else

namespace buzz {

using audio::Step;
using audio::Effect;

static const Effect *table = nullptr;
static uint8_t tableN = 0;
static bool started = false, running = false;
static uint16_t lastHz = 0;

// one effect being played
struct Channel {
    const Step *steps;        // nullptr: free
    uint8_t n, i, prio, id;
    bool glide;
    uint16_t t;               // ms into step i
};
static volatile Channel ch[2];
static volatile uint8_t top = 0;             // the channel with the newest effect
static uint8_t lastCh = 0xFF;                // what had the pin last ms (2: the tune)

// the tune under the effects: one or two voices of (MIDI note, length in
// units) pairs, each voice keeping its own place
struct VoiceState { uint16_t i; uint32_t us; };   // pair index, time into it
static const Tune *volatile tune = nullptr;
static VoiceState vs[2];
static uint16_t tuneGap = 0;
static uint8_t tuneTurn = 0, tuneTurnT = 0;
static bool tunePaused = false;

#if defined(ARDUINO_CHGAME_REV1)
// Rev1: TIM2 channel 2 on PA1, a magnetic buzzer switched by a MOSFET.
// PA1 must never rest high (DC through the coil): silence is the channel
// forced low.
static const uint16_t CH2_PWM1 = 0x6800;
static const uint16_t CH2_LOW  = 0x4800;

static void hwInit() {
    RCC->APB2PCENR |= RCC_APB2Periph_AFIO | RCC_APB2Periph_GPIOA;
    RCC->APB1PCENR |= RCC_APB1Periph_TIM2;
    GPIOA->BCR = 1u << 1;
    AFIO->PCFR1 = AFIO->PCFR1 & ~(7u << 18);                  // TIM2 CH2 on PA1
    TIM2->CTLR1 = 0; TIM2->CTLR2 = 0; TIM2->SMCFGR = 0; TIM2->DMAINTENR = 0;
    TIM2->CCER = 0;
    TIM2->CHCTLR1 = CH2_LOW;
    TIM2->CHCTLR2 = 0;
    TIM2->PSC = 47;                                           // 1 MHz
    TIM2->RPTCR = 0;
    TIM2->ATRLR = 999;
    TIM2->CH2CVR = 0;
    TIM2->CNT = 0;
    TIM2->BDTR = 0x8000;                                      // MOE
    TIM2->CCER = 0x10;                                        // CC2E
    TIM2->SWEVGR = 1;
    TIM2->INTFR = 0;
    GPIOA->CFGLR = (GPIOA->CFGLR & ~(15u << 4)) | (11u << 4); // PA1: AF push-pull
    running = false; lastHz = 0;
}

static void tone(uint16_t hz, bool smooth) {
    if (hz < 16) hz = 0;
    if (hz == lastHz) return;
    lastHz = hz;
    if (!hz) {
        TIM2->CHCTLR1 = CH2_LOW;
        TIM2->CH2CVR = 0; TIM2->SWEVGR = 1; TIM2->CTLR1 = 0; TIM2->INTFR = 0;
        running = false;
        return;
    }
    uint32_t period = (1000000u + hz / 2u) / hz;
    if (period < 2) period = 2;
    uint32_t duty = period / 2;
    if (smooth && running) {                 // change at the end of this cycle
        TIM2->ATRLR = period - 1;
        TIM2->CH2CVR = duty;
        return;
    }
    running = true;
    TIM2->CTLR1 = 0;
    TIM2->ATRLR = period - 1;
    TIM2->CH2CVR = duty;
    TIM2->SWEVGR = 1;
    TIM2->INTFR = 0;
    TIM2->CHCTLR1 = CH2_PWM1;
    TIM2->CTLR1 = 0x81;
}
#else
// Rev0: TIM1 channel 2 on PB10, a piezo.
extern "C" volatile uint32_t CFGHR_tmpB;        // GPIOB CFGHR is write-only: go through the shadow

static void pb10(uint32_t nibble) {
    uint32_t v = (CFGHR_tmpB & ~(15u << 8)) | (nibble << 8);
    CFGHR_tmpB = v;
    GPIOB->CFGHR = v;
}

static void hwInit() {
    RCC->APB2PCENR |= RCC_APB2Periph_AFIO | RCC_APB2Periph_GPIOB | RCC_APB2Periph_TIM1;
    AFIO->PCFR1 = (AFIO->PCFR1 & ~(7u << 15)) | (1u << 15);   // TIM1 CH2 on PB10
    GPIOB->BCR = 1u << 10;
    pb10(11u);
    TIM1->CTLR1 = 0; TIM1->CTLR2 = 0; TIM1->SMCFGR = 0; TIM1->DMAINTENR = 0;
    TIM1->CCER = 0;
    TIM1->CHCTLR1 = 0x6800;
    TIM1->CHCTLR2 = 0;
    TIM1->PSC = 47;
    TIM1->RPTCR = 0;
    TIM1->ATRLR = 999;
    TIM1->CH2CVR = 0;
    TIM1->CNT = 0;
    TIM1->BDTR = 0x8000;
    TIM1->CCER = 0x10;
    TIM1->SWEVGR = 1;
    TIM1->INTFR = 0;
    running = false; lastHz = 0;
}

static void tone(uint16_t hz, bool smooth) {
    if (hz == lastHz) return;
    lastHz = hz;
    if (!hz) {
        TIM1->CH2CVR = 0; TIM1->SWEVGR = 1; TIM1->CTLR1 = 0; TIM1->INTFR = 0;
        running = false;
        return;
    }
    uint32_t period = (1000000u + hz / 2u) / hz;
    if (period < 2) period = 2;
    uint32_t duty = period / 2;
    if (smooth && running) {
        TIM1->ATRLR = period - 1;
        TIM1->CH2CVR = duty;
        return;
    }
    running = true;
    TIM1->CTLR1 = 0;
    TIM1->ATRLR = period - 1;
    TIM1->CH2CVR = duty;
    TIM1->SWEVGR = 1;
    TIM1->INTFR = 0;
    TIM1->CTLR1 = 0x81;
}
#endif

// MIDI note -> Hz: the top octave (C8..B8), shifted down (the library's table)
static uint16_t noteHz(uint8_t n) {
    static const uint16_t TOP[12] = {4186, 4435, 4699, 4978, 5274, 5588, 5920, 6272, 6645, 7040, 7459, 7902};
    int sh = 9 - n / 12;
    return sh >= 0 ? (uint16_t)(TOP[n % 12] >> sh) : 0;
}

// a drum hit, ms into it: a kick is a quick pitch drop, a snare 30 ms and a
// hi-hat 8 ms of noise (a new random pitch every millisecond)
static uint16_t lfsr = 0xACE1;
static uint16_t drumHz(uint8_t n, uint32_t ms) {
    lfsr = (uint16_t)((lfsr >> 1) ^ (-(lfsr & 1) & 0xB400u));
    if (n == 1 && ms < 24) return (uint16_t)(1000 - ms * 35);
    if (n == 2 && ms < 30) return (uint16_t)(1500 + (lfsr & 2047) * 3 / 2);
    if (n == 3 && ms < 8)  return (uint16_t)(3000 + (lfsr & 2047));
    return 0;
}

// this millisecond's pitch of one voice, then its clock moves on. A note's
// last gapMs are silent, so repeated notes sound separately; with vibrato,
// held notes get a gentle flute-like wobble (about 1% at 5.5 Hz) after 150 ms.
static uint16_t voiceStep(const Tune &t, int v, bool &wrapped) {
    VoiceState &st = vs[v];
    const uint8_t *d = t.voice[v];
    uint8_t n = d[st.i * 2];
    uint32_t len = (uint32_t)d[st.i * 2 + 1] * t.unitUs;
    uint32_t ms = st.us / 1000;
    uint16_t hz;
    if (v == 1 && t.drums) hz = drumHz(n, ms);
    else {
        hz = n ? noteHz((uint8_t)(n + t.up[v])) : 0;
        if (hz && st.us + (uint32_t)t.gapMs * 1000 >= len) hz = 0;
    }
    if (hz && t.vibrato && v == 0 && ms > 150) {
        int32_t ph = ms % 182;                                     // 5.5 Hz
        int32_t tri = (ph < 91 ? ph : 182 - ph) - 45;              // -45..46
        int32_t ramp = ms > 350 ? 256 : (int32_t)(ms - 150) * 256 / 200;
        hz = (uint16_t)(hz + (int32_t)hz * tri * ramp / (45 * 256 * 83));
    }
    st.us += 1000;
    wrapped = false;
    while (st.us >= len) {
        st.us -= len;
        if (++st.i >= t.notes[v]) { st.i = 0; wrapped = true; }
        len = (uint32_t)d[st.i * 2 + 1] * t.unitUs;
        if (!len) break;
    }
    return hz;
}

// this millisecond's pitch of the tune. Two voices sounding take 6 ms turns
// (the one-channel chiptune trick); one sounding has the pin to itself.
static uint16_t tuneStep() {
    const Tune *t = tune;
    if (!t || tunePaused) return 0;
    if (tuneGap) { tuneGap--; return 0; }
    bool w0 = false, w1 = false;
    uint16_t h0 = voiceStep(*t, 0, w0);
    uint16_t h1 = t->voice[1] ? voiceStep(*t, 1, w1) : 0;
    if (w0) {                                   // the lead's end is the song's end
        vs[0] = vs[1] = VoiceState{0, 0};
        if (t->loop) tuneGap = t->loopGapMs; else tune = nullptr;
    }
    if (t->drums) return h1 ? h1 : h0;        // a hit cuts into the lead for its few ms
    if (h0 && h1) {
        if (++tuneTurnT >= 6) { tuneTurnT = 0; tuneTurn ^= 1; }
        return tuneTurn ? h1 : h0;
    }
    return h0 ? h0 : h1;
}

// this millisecond's pitch of a channel, then its clock moves on
static uint16_t stepChannel(volatile Channel &c, bool &sweep) {
    const Step &st = c.steps[c.i];
    uint16_t hz = (uint16_t)(st.hz * 20), ms = (uint16_t)(st.ms * 2);
    sweep = hz && st.endHz;
    if (sweep) hz = (uint16_t)(hz + ((int32_t)st.endHz * 20 - hz) * c.t / ms);
    sweep = sweep && c.glide && c.t;
    if (++c.t >= ms) {
        c.t = 0;
        if (++c.i >= c.n) c.steps = nullptr;
    }
    return hz;
}

}  // namespace buzz

extern "C" void osSystickHandler(void) {
    using namespace buzz;
    if (!started) return;
    uint16_t mhz = tuneStep();                 // the tune keeps time under the effects
    bool a0 = ch[0].steps != nullptr, a1 = ch[1].steps != nullptr;
    if (!a0 && !a1) {
        tone(mhz, lastCh == 2);                // its notes change at a cycle's end
        lastCh = mhz ? 2 : 0xFF;
        return;
    }
    // the newest effect has the pin. The one it interrupted keeps its own
    // time, silently, and is heard again for whatever is left of it when the
    // newest one finishes (or not at all, if it ran out meanwhile).
    if (!ch[top].steps) top ^= 1;
    bool sweep, dummy;
    uint8_t other = top ^ 1;
    if (ch[other].steps) stepChannel(ch[other], dummy);
    uint16_t hz = stepChannel(ch[top], sweep);
    // the other effect taking over is a new sound: restart the tone. An
    // effect's own sweep restarts it too, unless the effect GLIDEs.
    bool smooth = top == lastCh && sweep;
    lastCh = top;
    tone(hz, smooth);
}

namespace buzz {

void begin(const Effect *effects, uint8_t count) {
    table = effects; tableN = count;
    hwInit();
    started = true;
}

void music(const Tune *t) {
    noInterrupts();
    tune = nullptr;
    vs[0] = vs[1] = VoiceState{0, 0};
    tuneGap = 0; tunePaused = false;
    tune = t;
    interrupts();
}

void stopMusic() { tune = nullptr; }
void pauseMusic(bool p) { tunePaused = p; }
const Tune *musicPlaying() { return tune; }

void sfx(uint8_t id) {
    if (!started || id >= tableN) return;
    const Effect &e = table[id];
    uint8_t prio = e.flags & 15;              // kept, but no longer decides anything
    // the newest effect always plays. The same effect again restarts; with
    // two others already waiting, the older of them is dropped.
    int c = -1;
    for (int k = 0; k < 2; k++) if (ch[k].steps && ch[k].id == id) c = k;
    if (c < 0) for (int k = 0; k < 2; k++) if (!ch[k].steps) { c = k; break; }
    if (c < 0) c = top ^ 1;
    noInterrupts();
    ch[c].n = e.n; ch[c].i = 0; ch[c].t = 0; ch[c].prio = prio; ch[c].id = id;
    ch[c].glide = (e.flags & audio::GLIDE) != 0;
    ch[c].steps = e.steps;
    top = (uint8_t)c;
    interrupts();
}

}  // namespace buzz
#endif
