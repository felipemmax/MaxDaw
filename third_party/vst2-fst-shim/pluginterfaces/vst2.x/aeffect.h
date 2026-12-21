// Part of MaxDaw's VST2 host shim (see ../../README.md).
//
// JUCE includes the VST2 interface as <pluginterfaces/vst2.x/aeffect.h> and
// <pluginterfaces/vst2.x/aeffectx.h>. This build takes it from FST, whose source
// root is on the include path next to this folder. JUCE includes these headers
// inside `namespace Vst2`, so nothing here may include a system header.
#pragma once

// FST declares these two with a trailing array of unknown size. JUCE needs them
// sized: it value-initialises a MidiKeyName on the stack and lets the plugin write a
// name of up to kVstMaxNameLen bytes into it, and it allocates a speaker arrangement
// as sizeof (VstSpeakerArrangement) plus room for the channels beyond the 8 it
// expects inline. FST's own declarations are renamed out of the way; the member
// layout is FST's.
#define MidiKeyName MaxDawFstUnsizedMidiKeyName
#define VstSpeakerArrangement MaxDawFstUnsizedSpeakerArrangement
#include <fst/aeffect.h>
#undef MidiKeyName
#undef VstSpeakerArrangement

struct MidiKeyName {
  VstInt32 thisProgramIndex;
  VstInt32 thisKeyNumber;
  char keyName[kVstMaxNameLen];
};

struct VstSpeakerArrangement {
  int type;
  int numChannels;
  VstSpeakerProperties speakers[8];
};
