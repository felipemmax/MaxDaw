# VST2 host shim over FST

MaxDaw hosts VST2 plugins through JUCE's `VSTPluginFormat`, which needs the VST2
interface headers `pluginterfaces/vst2.x/aeffect.h` and `aeffectx.h`. Steinberg no
longer distributes them, so by default (`-DMAXDAW_VST2=ON`, the default on Windows) the
build fetches [FST](https://git.iem.at/zmoelnig/FST) (Free Studio Technologies, a
clean-room reimplementation of that interface; mirror: https://github.com/IOhannes/FST)
at a pinned tag into `.deps/fst-src` and puts this folder and FST's root on the include
path of JUCE's plugin-hosting code.

The two headers here only map JUCE's include names onto `fst/aeffect.h` and give two
structures the fixed size JUCE relies on (see the comment in `aeffect.h`). A folder
with Steinberg's own headers, passed as `-DMAXDAW_VST2_SDK_DIR=<dir>`, replaces both
this shim and FST.

Licences: the files in this folder are part of MaxDaw (AGPL-3.0, see `LICENSE` at
the repository root). FST is GPL-3.0-or-later; AGPL-3.0 section 13 allows the two to be
combined, and a MaxDaw binary built with FST is distributed under both. See
`THIRD_PARTY_NOTICES.md`. VST is a trademark of Steinberg Media Technologies GmbH;
neither this shim nor FST is endorsed by Steinberg.
