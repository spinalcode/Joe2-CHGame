// A sound effect and tune player for the CHGame buzzer (Buzzer.cpp): the
// newest effect plays; one it interrupted keeps time and plays what is
// left of it afterwards. It uses the CHGame library's effect table format (chgame/Audio.h: AUDIO_STEP, AUDIO_EFFECT).
#pragma once
#include <stdint.h>
#ifdef ARDUINO
#include <CHGame.h>            // chgame/Audio.h: the table format
#else
#include <chgame/Audio.h>
#endif

namespace buzz {
void begin(const audio::Effect *effects, uint8_t count);
void sfx(uint8_t id);
template <class E> inline void sfx(E e) { sfx((uint8_t)e); }

// A tune played under the effects: one or two voices of (MIDI note, length
// in units) pairs, note 0 a rest. Two voices take 6 ms turns on the pin;
// a drum voice instead cuts into the first for the few ms of each hit.
struct Tune {
    const uint8_t *voice[2];    // [1] may be nullptr
    uint16_t notes[2];          // pairs in each voice
    uint32_t unitUs;            // one length unit, in microseconds
    uint8_t up[2];              // semitones each voice is played up
    uint8_t gapMs;              // silence at the end of each note
    bool vibrato, loop;
    uint16_t loopGapMs;         // silence before it starts again
    bool drums;                 // voice[1] is drums: 1 kick, 2 snare, 3 hi-hat
};
void music(const Tune *t);
void stopMusic();
void pauseMusic(bool paused);   // holds its place
const Tune *musicPlaying();     // nullptr: none
#ifdef CHSIM
extern uint8_t simLast;
#endif
}
