#include <catch2/catch_approx.hpp>

#include "TestSupport.h"
#include "core/model/TempoMap.h"

using namespace maxdaw;
using Catch::Approx;

TEST_CASE("beats <-> seconds with a constant tempo", "[tempo]") {
  Project project;  // 120 bpm
  CHECK(beatsToSeconds(project, 0) == 0);
  CHECK(beatsToSeconds(project, 4) == Approx(2.0));
  CHECK(secondsToBeats(project, 2.0) == Approx(4.0));
  // Before the start: extrapolate with the first tempo.
  CHECK(beatsToSeconds(project, -2) == Approx(-1.0));
  CHECK(secondsToBeats(project, -1.0) == Approx(-2.0));
  CHECK(bpmAt(project, 100) == 120);
}

TEST_CASE("beats <-> seconds across tempo changes", "[tempo]") {
  Project project;
  project.tempo = {{0, 120}, {8, 60}, {12, 240}};
  // 8 beats @120 = 4 s, 4 beats @60 = 4 s, then 0.25 s per beat.
  CHECK(beatsToSeconds(project, 8) == Approx(4.0));
  CHECK(beatsToSeconds(project, 10) == Approx(6.0));
  CHECK(beatsToSeconds(project, 12) == Approx(8.0));
  CHECK(beatsToSeconds(project, 16) == Approx(9.0));

  CHECK(bpmAt(project, 7.99) == 120);
  CHECK(bpmAt(project, 8) == 60);
  CHECK(bpmAt(project, 50) == 240);

  for (const double beat : {0.0, 3.5, 8.0, 9.25, 12.0, 13.75, 40.0})
    CHECK(secondsToBeats(project, beatsToSeconds(project, beat)) == Approx(beat));
}

TEST_CASE("bar math in 4/4", "[tempo][bars]") {
  Project project;
  CHECK(barToBeat(project, 1) == 0);
  CHECK(barToBeat(project, 2) == 4);
  CHECK(barToBeat(project, 5) == 16);

  auto position = beatToBarPosition(project, 0);
  CHECK(position.bar == 1);
  CHECK(position.beat == Approx(1));
  position = beatToBarPosition(project, 6.5);
  CHECK(position.bar == 2);
  CHECK(position.beat == Approx(3.5));

  CHECK(barPositionToBeat(project, {3, 2}) == Approx(9));
  CHECK(nextBarLine(project, 0) == 0);
  CHECK(nextBarLine(project, 0.1) == 4);
  CHECK(nextBarLine(project, 4) == 4);
  CHECK(barCount(project, 0) == 0);
  CHECK(barCount(project, 16) == 4);
  CHECK(barCount(project, 16.5) == 5);
}

TEST_CASE("bar math honours time-signature changes", "[tempo][bars]") {
  Project project;
  // bars 1-2 in 4/4 (beats 0..8), bars 3-4 in 3/4 (8..14), then 6/8 from beat 14
  // (3 quarter-beats per bar): bar 5 = 14, bar 6 = 17.
  project.timeSig = {{0, 4, 4}, {8, 3, 4}, {14, 6, 8}};

  CHECK(barToBeat(project, 2) == 4);
  CHECK(barToBeat(project, 3) == 8);
  CHECK(barToBeat(project, 4) == 11);
  CHECK(barToBeat(project, 5) == 14);
  CHECK(barToBeat(project, 6) == 17);

  CHECK(timeSigAt(project, 7.9).num == 4);
  CHECK(timeSigAt(project, 8).num == 3);
  CHECK(timeSigAt(project, 20).den == 8);
  CHECK(timeSigAt(project, 20).barLength() == Approx(3));
  CHECK(timeSigAt(project, 20).beatUnit() == Approx(0.5));

  auto position = beatToBarPosition(project, 12);  // second beat of bar 4
  CHECK(position.bar == 4);
  CHECK(position.beat == Approx(2));

  position = beatToBarPosition(project, 15);  // 6/8: one quarter in = third eighth
  CHECK(position.bar == 5);
  CHECK(position.beat == Approx(3));
  CHECK(barPositionToBeat(project, {5, 3}) == Approx(15));
  CHECK(barPositionToBeat(project, {6, 1}) == Approx(17));

  CHECK(nextBarLine(project, 8.5) == 11);
  CHECK(nextBarLine(project, 14.5) == 17);
  CHECK(barCount(project, 17) == 5);
  CHECK(barCount(project, 17.25) == 6);

  for (int bar = 1; bar <= 9; ++bar) CHECK(beatToBarPosition(project, barToBeat(project, bar)).bar == bar);
}

TEST_CASE("a signature change in the middle of a bar cuts that bar short", "[tempo][bars]") {
  Project project;
  project.timeSig = {{0, 4, 4}, {6, 3, 4}};  // bar 2 would run 4..8 but ends at 6
  CHECK(barToBeat(project, 2) == 4);
  CHECK(barToBeat(project, 3) == 6);
  CHECK(barToBeat(project, 4) == 9);
  CHECK(beatToBarPosition(project, 5.5).bar == 2);
  CHECK(beatToBarPosition(project, 6).bar == 3);
  CHECK(nextBarLine(project, 4.5) == 6);
}
