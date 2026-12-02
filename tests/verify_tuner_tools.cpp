#include "tuner_tools.h"
#include "metronome.h"
#include <cstdio>
#include <cstdlib>
#include <vector>
using namespace NAMRig::Tuning;
static int checks;
#define CHECK(x) do { ++checks; if (!(x)) { std::fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x);std::exit(1); } } while(0)
static void settle(Model& m,double pitch,double start=0,double confidence=.99,double db=-18) {
  for (int i=0;i<12;++i)m.update(start+i*.05,pitch+(i%2?.002:-.002),confidence,db);
}
int main() {
  CHECK(std::abs(frequency(69)-440)<1e-9);
  CHECK(parseNote("C#4")==61 && parseNote("Db4")==61 && parseNote("b1")==35);
  CHECK(parseNote("B0")==23 && parseNote("F6")==89);
  for(const char* bad:{"A0","F#6","E","#E2","E2x","C#","H2","E-1"})CHECK(parseNote(bad)==-1);
  CHECK(factoryTunings()[6].notes.size()==7 && factoryTunings()[8].notes.size()==8);
  for(const auto& p:factoryTunings())for(int n:p.notes)CHECK(frequency(n)>=30 && frequency(n)<=1400);
  Model model;settle(model,40);CHECK(model.status==Status::Stable);
  model.update(.65,40,.7,-18);CHECK(model.status==Status::Weak);
  settle(model,40,1,.99,-48);CHECK(model.status==Status::Fading);
  model.update(2,-1,0,-120);CHECK(model.status==Status::Listening);
  model.clearHistory();for(int i=0;i<20;++i)model.update(3+i*.05,40+(i%2?.06:-.06),.99,-18);
  CHECK(model.status==Status::Settling);
  model.strings={69};model.locked=0;model.setReference(442);settle(model,69,5);
  CHECK(std::abs(model.cents-100*(69-referenceOffset(442)-69))<.21);
  CHECK(model.status==Status::Stable);
  model.setReference(440);CHECK(model.history.empty() && !model.hasBaseline);
  model.locked=-1;settle(model,40.02,6);CHECK(model.captureBaseline());
  CHECK(model.status!=Status::Stable); // Cannot re-use the open-string sample as a fret measurement.
  settle(model,52.09,7);CHECK(model.captureFretted());CHECK(std::abs(model.intonationCents()-7)<.41);
  model.resetIntonation();model.harmonicBaseline=true;settle(model,52.01,8);CHECK(model.captureBaseline());
  settle(model,51.98,9);CHECK(model.captureFretted());CHECK(std::abs(model.intonationCents()+3)<.41);
  model.resetIntonation();model.harmonicBaseline=false;settle(model,40,10);CHECK(model.captureBaseline());
  settle(model,54,11);CHECK(!model.captureFretted());
  model.setReference(440);CHECK(!model.hasBaseline && !model.hasComparison);
  for(int i=0;i<500;++i)model.update(20+i*.05,40,.99,-18);
  CHECK(model.history.size()<=201);
  model.update(46,41,.99,-18);CHECK(model.history.size()==1 && model.status==Status::Settling);
  model.update(47,std::numeric_limits<double>::quiet_NaN(),1,-18);CHECK(model.pitch<0);

  // Metronome engine & tap-tempo checks
  {
    NAMRig::Metronome::Engine met;
    met.reset(48000.0);
    met.setBpm(120.0);
    met.setBeatsPerBar(4);
    met.setSubdivision(1);
    met.setAccent(true);
    met.setTargetGain(0.25f);
    met.setEnabled(true);

    std::vector<float> L(64, 0.0f), R(64, 0.0f);
    std::vector<int> beatFrames;
    std::vector<int> beatIndices;
    std::vector<float> beatPeaks;
    int curBeatIdx = -1;
    float curPeak = 0.0f;
    // Run 2.1 seconds (100800 samples) at 120 BPM -> 5 beats (at 0, 24000, 48000, 72000, 96000)
    for (int pos = 0; pos < 100800; pos += 64) {
      std::fill(L.begin(), L.end(), 0.0f);
      std::fill(R.begin(), R.end(), 0.0f);
      int b = -1;
      if (met.processAdd(L.data(), R.data(), 64, &b) && b >= 0) {
        if (curBeatIdx >= 0) beatPeaks.push_back(curPeak);
        curBeatIdx = b;
        curPeak = 0.0f;
        beatFrames.push_back(pos);
        beatIndices.push_back(b);
      }
      for (int i = 0; i < 64; ++i) {
        CHECK(std::abs(L[i] - R[i]) < 1e-7f);
        float a = std::abs(L[i]);
        if (a > curPeak) curPeak = a;
      }
    }
    if (curBeatIdx >= 0) beatPeaks.push_back(curPeak);
    CHECK(beatFrames.size() == 5);
    CHECK(beatIndices[0] == 0 && beatIndices[1] == 1 && beatIndices[2] == 2 && beatIndices[3] == 3 && beatIndices[4] == 0);
    CHECK(std::abs(beatFrames[1] - 24000) <= 64);
    CHECK(std::abs(beatFrames[4] - 96000) <= 64);
    CHECK(beatPeaks.size() == 5 && beatPeaks[0] > beatPeaks[1] * 1.15f);

    // Disable -> emits -1 once and decays to silence.
    met.setEnabled(false);
    int stopBeat = 99;
    bool gotStop = false;
    for (int k = 0; k < 200; ++k) {
      std::fill(L.begin(), L.end(), 0.0f);
      std::fill(R.begin(), R.end(), 0.0f);
      int b = 99;
      if (met.processAdd(L.data(), R.data(), 64, &b) && b == -1) { gotStop = true; stopBeat = b; }
    }
    CHECK(gotStop && stopBeat == -1);
    float tail = 0.0f;
    for (float s : L) tail = std::max(tail, std::abs(s));
    CHECK(tail < 1e-6f);

    // Subdivision (eighth notes) produces audible ticks between main beats.
    met.reset(48000.0);
    met.setBpm(120.0);
    met.setSubdivision(2);
    met.setTargetGain(0.25f);
    met.setEnabled(true);
    std::vector<float> fullL(24000, 0.0f), fullR(24000, 0.0f);
    met.processAdd(fullL.data(), fullR.data(), 24000);
    float subPeak = 0.0f;
    for (int i = 11900; i < 12600; ++i) subPeak = std::max(subPeak, std::abs(fullL[i]));
    CHECK(subPeak > 0.03f);

    // Tap tempo calculation & timeout reset.
    NAMRig::Metronome::TapTempo tap;
    CHECK(tap.tap(1.0) == 0.0);
    CHECK(std::abs(tap.tap(1.5) - 120.0) < 0.01);
    CHECK(std::abs(tap.tap(2.0) - 120.0) < 0.01);
    // Gap > 2.0s resets sequence.
    CHECK(tap.tap(5.0) == 0.0);
    CHECK(std::abs(tap.tap(5.4) - 150.0) < 0.01);
  }
  std::printf("PASS: tuner tools (%d checks): targets, calibration, stability, intonation, history and metronome\n",checks);
}
