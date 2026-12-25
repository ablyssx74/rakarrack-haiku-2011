// V\OS MIDI: an ALSA sequencer client (vos_midi.cpp). Plain types only, because the rest of the program is compiled
// against the port's stand-in <alsa/asoundlib.h>.
#ifndef VOS_MIDI_H
#define VOS_MIDI_H

#include <stddef.h>

// called on the MIDI thread with one complete message
typedef void (*VosMidiHandler)(void* cookie, const unsigned char* data, size_t length);

// opens the client "Rakarrack" with its ports, connects every hardware MIDI input to it (also ones plugged in later)
// and starts reading; does nothing if already started
bool VosMidiStart(VosMidiHandler handler, void* cookie);
void VosMidiSend(const unsigned char* data, size_t length);
void VosMidiStop();

#endif
