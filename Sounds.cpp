// The effects (chgame/Audio.h: start Hz, Hz to sweep to (0: hold), ms).
// A piezo is loudest from 1 to 4 kHz, so everything sits up there.
#include "Sounds.h"

// a quick upward sweep
AUDIO_STEPS(S_JUMP)     = { AUDIO_STEP(780, 1720, 130) };
// two bright notes, the second ringing on
AUDIO_STEPS(S_GEM)      = { AUDIO_STEP(1980, 0, 50), AUDIO_STEP(2640, 0, 220) };
// the same, a fifth higher, with a sparkle
AUDIO_STEPS(S_BONUS)    = { AUDIO_STEP(2640, 0, 40), AUDIO_STEP(3520, 0, 60), AUDIO_REST(20), AUDIO_STEP(3520, 4200, 120) };
// a rising arpeggio
AUDIO_STEPS(S_LETTER)   = { AUDIO_STEP(1320, 0, 50), AUDIO_STEP(1660, 0, 50), AUDIO_STEP(1980, 0, 50),
                            AUDIO_STEP(2640, 0, 50), AUDIO_STEP(3320, 0, 50), AUDIO_STEP(3960, 0, 160) };
// stepping down, then a slide
AUDIO_STEPS(S_HIT)      = { AUDIO_STEP(1760, 0, 60), AUDIO_REST(20), AUDIO_STEP(1320, 0, 60), AUDIO_REST(20),
                            AUDIO_STEP(990, 0, 60), AUDIO_REST(20), AUDIO_STEP(1320, 500, 220) };
// one long fall
AUDIO_STEPS(S_SPIKES)   = { AUDIO_STEP(2200, 320, 380) };
// three low pulses, like going down a pipe
AUDIO_STEPS(S_DOOR)     = { AUDIO_STEP(560, 0, 50), AUDIO_REST(50), AUDIO_STEP(560, 0, 50), AUDIO_REST(50),
                            AUDIO_STEP(560, 0, 50) };
// a short two-tone chime
AUDIO_STEPS(S_PAUSE)    = { AUDIO_STEP(2640, 0, 50), AUDIO_STEP(2100, 0, 50), AUDIO_STEP(2640, 0, 50),
                            AUDIO_STEP(2100, 0, 80) };
// a climbing fanfare and a held top note
AUDIO_STEPS(S_COMPLETE) = { AUDIO_STEP(1050, 0, 70), AUDIO_STEP(1320, 0, 70), AUDIO_STEP(1570, 0, 70),
                            AUDIO_STEP(2100, 0, 70), AUDIO_STEP(2640, 0, 70), AUDIO_STEP(3140, 0, 120),
                            AUDIO_REST(40), AUDIO_STEP(3140, 0, 70), AUDIO_STEP(4200, 0, 400) };

// the last gem: a rising run, a second higher run, then a trill to a held top note
AUDIO_STEPS(S_ALLGEMS)  = { AUDIO_STEP(1570, 0, 70), AUDIO_STEP(2090, 0, 70), AUDIO_STEP(2640, 0, 70),
                            AUDIO_STEP(3140, 0, 140), AUDIO_REST(30), AUDIO_STEP(2640, 0, 70),
                            AUDIO_STEP(3140, 0, 70), AUDIO_STEP(3520, 0, 70), AUDIO_STEP(4180, 0, 60),
                            AUDIO_STEP(3520, 0, 60), AUDIO_STEP(4180, 0, 60), AUDIO_STEP(3520, 0, 60),
                            AUDIO_STEP(4180, 0, 320) };

// an extra life: two quick bouncing climbs
AUDIO_STEPS(S_ONEUP)    = { AUDIO_STEP(1760, 0, 70), AUDIO_STEP(2350, 0, 70), AUDIO_STEP(2960, 0, 70),
                            AUDIO_REST(30), AUDIO_STEP(2350, 0, 70), AUDIO_STEP(2960, 0, 70),
                            AUDIO_STEP(3520, 0, 70), AUDIO_STEP(4700, 0, 200) };

// a typewriter tick for the opening scene's text
AUDIO_STEPS(S_BLIP)     = { AUDIO_STEP(2400, 0, 12) };

const audio::Effect SOUNDS[] = {
    AUDIO_EFFECT(S_JUMP, 14 | audio::GLIDE), AUDIO_EFFECT(S_GEM, 6), AUDIO_EFFECT(S_BONUS, 7 | audio::GLIDE),
    AUDIO_EFFECT(S_LETTER, 8), AUDIO_EFFECT(S_HIT, 12 | audio::GLIDE), AUDIO_EFFECT(S_SPIKES, 12 | audio::GLIDE),
    AUDIO_EFFECT(S_DOOR, 9), AUDIO_EFFECT(S_PAUSE, 10), AUDIO_EFFECT(S_COMPLETE, 15), AUDIO_EFFECT(S_ALLGEMS, 15),
    AUDIO_EFFECT(S_ONEUP, 15),
    AUDIO_EFFECT(S_BLIP, 15),
};

