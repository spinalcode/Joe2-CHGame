// Joe 2's sound effects for the CHGame buzzer: short square-wave blips in
// the spirit of the early 8-bit platformers (made up here, not copied).
#pragma once
#include <stdint.h>
#ifdef ARDUINO
#include <CHGame.h>            // the game
#else
#include <chgame/Audio.h>      // tools/audio/preview.py, which builds only the audio code
#endif

enum class Sfx : uint8_t { Jump, Gem, Bonus, Letter, Hit, Spikes, Door, Pause, Complete, AllGems, OneUp, Blip, COUNT };

extern const audio::Effect SOUNDS[];   // in Sfx order
