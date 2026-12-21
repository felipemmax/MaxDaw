# Third-party notices

MaxDaw is licensed under the GNU Affero General Public License v3.0 (`LICENSE`). The
build fetches the components below into `.deps/` (see `cmake/MaxDawDependencies.cmake`
for the exact versions); none of their source is stored in this repository.

| Component | Version | Licence | Used for |
|---|---|---|---|
| [JUCE](https://github.com/juce-framework/JUCE) | 8.0.15 | AGPL-3.0 (JUCE's open-source option) | audio engine, plugin hosting, GUI |
| [nlohmann/json](https://github.com/nlohmann/json) | v3.12.0 | MIT | JSON everywhere |
| [Catch2](https://github.com/catchorg/Catch2) | v3.16.1 | BSL-1.0 | tests only, not in the shipped programs |
| [FST](https://git.iem.at/zmoelnig/FST) | v0.177.0 (commit `30f49e6fe97cb822eaadcc6e1ae9941d004bff54`) | GPL-3.0-or-later | VST2 hosting (`MAXDAW_VST2`, on by default on Windows) |

## FST

FST ("Free Studio Technologies") by IOhannes m zmölnig is a clean-room
reimplementation of the VST2 plugin interface. MaxDaw uses only its interface
headers (`fst/aeffect.h`, `fst/aeffectx.h`, `fst/fst.h`), through the shim in
`third_party/vst2-fst-shim`. Source: https://git.iem.at/zmoelnig/FST (mirror:
https://github.com/IOhannes/FST).

FST is licensed under the GNU General Public License, version 3 or (at your option)
any later version. Section 13 of both the GPL-3.0 and the AGPL-3.0 allows a work under
one to be combined with a work under the other: a MaxDaw binary built with FST is
covered by the AGPL-3.0 as a whole, and the FST part keeps its GPL-3.0 terms. Building
with `-DMAXDAW_VST2=OFF`, or with `-DMAXDAW_VST2_SDK_DIR` pointing at Steinberg's own
headers (which come under Steinberg's licence terms instead), leaves FST out.

## Trademarks

VST is a registered trademark of Steinberg Media Technologies GmbH. MaxDaw and FST are
not affiliated with or endorsed by Steinberg.
