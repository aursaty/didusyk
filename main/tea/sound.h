#ifndef READER_TEA_SOUND_H_
#define READER_TEA_SOUND_H_

#include <cstdint>

// Small synth on its own task, ported from the TeaDB Cardputer timer: notes are
// rendered to PCM (bell / plucked-string timbres), mixed and streamed to the
// ES8311 codec, so sounds never wait for the e-paper or Wi-Fi.
namespace sound {

enum class Sfx : uint8_t {
    // Melodies: a new one replaces the one still being scheduled (ringing notes fade out on their own).
    kStartup,      // opening of Mo Li Hua (Jasmine Flower), plucked
    kDone,         // steep finished: the three-note bell chime, rung three times
    kSessionDone,  // pentatonic run down, then a bell
    kNextSteep,
    kPrevSteep,
    // One-shots on their own channel, never interrupt a melody.
    kTick,  // last seconds of a steep: Tick/Tock alternate like a clock
    kTock,
};

// Powers the codec and starts the sound task. Safe to call again; returns
// false (and stays silent) if the codec can't be brought up.
bool Init();
void Play(Sfx sfx);           // non-blocking, any task
void SetVolume(int percent);  // 0..100

}  // namespace sound

#endif  // READER_TEA_SOUND_H_
