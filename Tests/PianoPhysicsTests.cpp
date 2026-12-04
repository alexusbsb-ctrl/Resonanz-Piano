#include "../Source/PianoPhysics.h"
#include "../Source/PianoSynthEngine.h"

#include <cmath>
#include <iostream>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const char* name) {
  if (!condition) {
    std::cerr << "[FAIL] " << name << "\n";
    ++failures;
  } else {
    std::cout << "[PASS] " << name << "\n";
  }
}

} // namespace

int main() {
  using namespace resonanz;

  // 1. Railsback stretch tuning
  check(std::abs(railsbackStretchCents(69, 1.0)) < 1e-9, "A4 has 0 cents Railsback offset");
  check(railsbackStretchCents(21, 1.0) < -15.0, "Bass A0 is stretched flat");
  check(railsbackStretchCents(108, 1.0) > 15.0, "Treble C8 is stretched sharp");
  check(std::abs(midiToFundamentalHz(69, 440.0, 1.0) - 440.0) < 1e-6, "A4 maps to 440 Hz");

  // 2. Euler-Bernoulli stiff-string inharmonicity
  const double bMid = inharmonicityB(60, 1.0);
  const double bTreble = inharmonicityB(96, 1.0);
  check(bMid > 0.0 && bTreble > bMid, "Treble steel strings have higher inharmonicity B than mid-range");
  const double f4 = partialFrequencyHz(261.63, 4, bMid);
  check(f4 > 261.63 * 4.0, "Stiff-string partial 4 is sharper than exact integer harmonic");

  // 3. Hammer strike-point comb filter
  check(strikePointWeight(8, 0.125) < 1e-9, "1/8 strike point cancels the 8th partial");

  // 4. Grand piano damper physics (top 20 keys MIDI >= 89 have no dampers)
  const auto c4Bank = computeVoicePartials(60, 0.8, kPresets[0].params, false);
  const auto f6Bank = computeVoicePartials(89, 0.8, kPresets[0].params, false);
  check(c4Bank.count >= 10, "C4 generates full partial bank");
  check(c4Bank.items[0].dampedDecaySec < c4Bank.items[0].decaySec, "C4 is damped on release");
  check(std::abs(f6Bank.items[0].dampedDecaySec - f6Bank.items[0].decaySec) < 1e-9,
        "MIDI 89+ treble keys have no dampers");

  // 5. Una Corda pedal attenuates amplitude & unison beating
  const auto normalBank = computeVoicePartials(60, 0.8, kPresets[0].params, false);
  const auto softBank = computeVoicePartials(60, 0.8, kPresets[0].params, true);
  check(softBank.items[0].amp < normalBank.items[0].amp, "Una Corda softens partial amplitude");
  check(softBank.items[0].beatHz < normalBank.items[0].beatHz, "Una Corda reduces unison beating");

  // 6. Full stereo DSP synthesis & stability check
  PianoSynthEngine engine;
  engine.prepare(48000.0);
  engine.updateParams(kPresets[0].params);
  engine.noteOn(48, 0.9);
  engine.noteOn(60, 0.85);
  engine.noteOn(64, 0.85);
  engine.noteOn(67, 0.85);

  std::vector<float> bufL(2048, 0.0f);
  std::vector<float> bufR(2048, 0.0f);
  engine.processBlock(bufL.data(), bufR.data(), 2048);

  double peak = 0.0;
  bool allFinite = true;
  for (size_t i = 0; i < bufL.size(); ++i) {
    if (!std::isfinite(bufL[i]) || !std::isfinite(bufR[i])) allFinite = false;
    peak = std::max(peak, static_cast<double>(std::max(std::abs(bufL[i]), std::abs(bufR[i]))));
  }
  check(allFinite, "Audio output contains only finite samples");
  check(peak > 0.02 && peak <= 1.0, "Fortissimo C major chord produces audible bounded stereo output");
  check(engine.getActiveVoiceCount() == 4, "Four active voices tracked");

  // Release notes and verify damping
  engine.noteOff(48);
  engine.noteOff(60);
  engine.noteOff(64);
  engine.noteOff(67);
  for (int b = 0; b < 30; ++b) {
    engine.processBlock(bufL.data(), bufR.data(), 2048);
  }
  double tailPeak = 0.0;
  for (float s : bufL) tailPeak = std::max(tailPeak, static_cast<double>(std::abs(s)));
  check(tailPeak < peak * 0.25, "Notes damp smoothly after release");

  // 7. Historical temperaments (A stays at reference, thirds change)
  check(std::abs(temperamentCents(69, kWerckmeister3, 0)) < 1e-9, "Temperament keeps A4 at reference pitch");
  check(std::abs(temperamentCents(64, kEqual, 0)) < 1e-9, "Equal temperament has zero offsets");
  check(std::abs(temperamentCents(64, kMeantoneQuarter, 0) - temperamentCents(60, kMeantoneQuarter, 0) + 13.69) < 0.01,
        "1/4-comma meantone major third C-E is ~13.7 cents narrower than equal");
  {
    PianoParams wp = kPresets[0].params;
    wp.temperament = kWerckmeister3;
    wp.condition = 0.0;
    check(std::abs(tunedFundamentalHz(69, wp) - 440.0) < 1e-6, "Werckmeister A4 still 440 Hz");
  }

  // 8. Velocity curve & dynamics
  check(applyVelocityCurve(0.5, 2.0) < applyVelocityCurve(0.5, 1.0), "Hard touch curve lowers mid velocity");
  check(std::abs(dynamicsGain(1.0, 42.0) - 1.0) < 1e-9, "Full velocity has unity gain");
  check(std::abs(20.0 * std::log10(dynamicsGain(0.0, 40.0)) + 40.0) < 1e-6, "Zero velocity sits at -dynamics dB");

  // 9. Condition detune is bounded and deterministic
  check(std::abs(conditionDetuneCents(60, 1.0)) <= 7.0, "Condition detune within 7 cents");
  check(conditionDetuneCents(60, 0.0) == 0.0, "New instrument has no condition detune");

  // 10. Half-pedaling: partially lifted dampers decay slower than fully damped
  {
    auto tailAfterRelease = [](double pedal) {
      PianoSynthEngine e;
      e.prepare(48000.0);
      PianoParams pp = kPresets[0].params;
      pp.reverbMix = 0.0;
      e.updateParams(pp);
      e.setSustainLevel(pedal);
      e.noteOn(60, 0.8);
      std::vector<float> l(2048), r(2048);
      e.processBlock(l.data(), r.data(), 2048);
      e.noteOff(60);
      for (int b = 0; b < 10; ++b) e.processBlock(l.data(), r.data(), 2048);
      double pk = 0.0;
      for (float s : l) pk = std::max(pk, static_cast<double>(std::abs(s)));
      return pk;
    };
    const double up = tailAfterRelease(0.0), half = tailAfterRelease(0.5), down = tailAfterRelease(1.0);
    check(up < half && half < down, "Half pedal sits between dampers on and off");
  }

  // 11. New instrument models are stable
  for (int model : {kHarpsichord, kCelesta, kVibraphone}) {
    PianoSynthEngine e;
    e.prepare(44100.0);
    PianoParams pp = kPresets[0].params;
    pp.instrument = model;
    e.updateParams(pp);
    e.noteOn(72, 0.9);
    e.setPitchBend(0.5);
    std::vector<float> l(4096), r(4096);
    e.processBlock(l.data(), r.data(), 4096);
    bool ok = true;
    double pk = 0.0;
    for (size_t i = 0; i < l.size(); ++i) {
      if (!std::isfinite(l[i]) || !std::isfinite(r[i])) ok = false;
      pk = std::max(pk, static_cast<double>(std::abs(l[i])));
    }
    check(ok && pk > 0.005 && pk <= 1.0, "Harpsichord/Celesta/Vibraphone produce bounded audio");
  }

  // 12. 64-voice polyphony
  {
    PianoSynthEngine e;
    e.prepare(48000.0);
    e.setSustain(true);
    for (int k = 21; k < 21 + 64; ++k) e.noteOn(k, 0.7);
    check(e.getActiveVoiceCount() == 64, "Engine holds 64 simultaneous voices");
  }

  // 13. Transpose shifts the played string and releases correctly
  {
    PianoSynthEngine e;
    e.prepare(48000.0);
    PianoParams pp = kPresets[0].params;
    pp.transpose = 12;
    e.updateParams(pp);
    e.noteOn(60, 0.8);
    check(e.countVoicesOnNote(72) == 1 && e.countVoicesOnNote(60) == 0, "Transpose +12 plays C5 for key C4");
    pp.transpose = 0;
    e.updateParams(pp);  // transpose changed while key held
    e.noteOff(60);
    e.noteOn(72, 0.8);   // re-strike marks the old C5 voice as fading
    check(e.countVoicesOnNote(72) == 1, "Note-off after transpose change releases the held string");
  }

  // 14. Polyphony limit
  {
    PianoSynthEngine e;
    e.prepare(48000.0);
    PianoParams pp = kPresets[0].params;
    pp.polyphony = 16;
    e.updateParams(pp);
    e.setSustain(true);
    for (int k = 21; k < 21 + 40; ++k) e.noteOn(k, 0.7);
    check(e.getActiveVoiceCount() == 16, "Polyphony 16 never exceeds 16 voices");
  }

  // 15. Output limiter keeps peaks at or below -1 dBFS
  auto loudPeak = [](int limiterOn) {
    PianoSynthEngine e;
    e.prepare(48000.0);
    PianoParams pp = kPresets[0].params;
    pp.masterVolume = 1.0;
    pp.limiter = limiterOn;
    pp.brilliance = 12.0;
    e.updateParams(pp);
    e.setSustain(true);
    for (int k = 36; k < 96; k += 2) e.noteOn(k, 1.0);
    std::vector<float> l(8192), r(8192);
    e.processBlock(l.data(), r.data(), 8192);
    double pk = 0.0;
    bool finite = true;
    for (size_t i = 0; i < l.size(); ++i) {
      if (!std::isfinite(l[i]) || !std::isfinite(r[i])) finite = false;
      pk = std::max(pk, static_cast<double>(std::max(std::abs(l[i]), std::abs(r[i]))));
    }
    return finite ? pk : 99.0;
  };
  check(loudPeak(1) <= 0.8915, "Limiter holds output at or below -1 dBFS");
  check(loudPeak(0) <= 1.0, "Without limiter output stays bounded by soft clip");

  // 16. Brilliance high-shelf boosts and cuts treble
  {
    auto trebleEnergy = [](double db) {
      PianoSynthEngine e;
      e.prepare(48000.0);
      PianoParams pp = kPresets[0].params;
      pp.brilliance = db;
      pp.reverbMix = 0.0;
      pp.masterVolume = 0.2;
      e.updateParams(pp);
      e.noteOn(96, 0.6);
      std::vector<float> l(4096), r(4096);
      e.processBlock(l.data(), r.data(), 4096);
      double sum = 0.0;
      for (float x : l) sum += static_cast<double>(x) * x;
      return sum;
    };
    const double lo = trebleEnergy(-12.0), mid = trebleEnergy(0.0), hi = trebleEnergy(12.0);
    check(lo < mid && mid < hi, "Brilliance -12/0/+12 dB orders treble energy");
  }

  return failures == 0 ? 0 : 1;
}