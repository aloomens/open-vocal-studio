// Open Vocal Studio behaviour tests and THE_LAB-style measurements.
//   VocalTest.exe            run all tests (exit code = number of failures)
//   VocalTest.exe --lab F    also write the measurement report (Markdown) to file F
#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include "../Source/PluginProcessor.h"
#include "../Source/PluginEditor.h"
#include "../Source/OfflineRender.h"
#include "TestSignals.h"
#include <cstdio>
#include <chrono>
#include <thread>
#include <functional>
#include <map>
#include <string>

using namespace testsig;

// Counts every C++ allocation made while the audio callback runs (checked by testAudioThread)
static std::atomic<bool> gInAudio { false };
static std::atomic<int> gAudioAllocs { 0 };
void* operator new (size_t n) { if (gInAudio.load (std::memory_order_relaxed)) gAudioAllocs.fetch_add (1); if (void* p = std::malloc (n ? n : 1)) return p; throw std::bad_alloc(); }
void* operator new[] (size_t n) { if (gInAudio.load (std::memory_order_relaxed)) gAudioAllocs.fetch_add (1); if (void* p = std::malloc (n ? n : 1)) return p; throw std::bad_alloc(); }
void operator delete (void* p) noexcept { std::free (p); }
void operator delete[] (void* p) noexcept { std::free (p); }
void operator delete (void* p, size_t) noexcept { std::free (p); }
void operator delete[] (void* p, size_t) noexcept { std::free (p); }

namespace
{
int failures = 0;
juce::String report;

void check (bool ok, const juce::String& what)
{
    std::printf ("%s  %s\n", ok ? "PASS" : "FAIL", what.toRawUTF8());
    if (! ok) ++failures;
}
void note (const juce::String& s) { std::printf ("      %s\n", s.toRawUTF8()); }

void set (VocalStudioAudioProcessor& p, const juce::String& id, float v)
{
    if (auto* prm = p.apvts.getParameter (id)) prm->setValueNotifyingHost (prm->convertTo0to1 (v));
}

// Everything that changes the sound off; the chain is then a delayed copy (plus the 20 Hz rumble filter).
void neutral (VocalStudioAudioProcessor& p)
{
    for (auto [id, v] : std::initializer_list<std::pair<const char*, double>> {
             { IDs::denoise, 0 }, { IDs::deroom, 0 }, { IDs::deplosive, 0 }, { IDs::pitchOn, 0 }, { IDs::resonance, 0 },
             { IDs::smooth, 0 }, { IDs::deess, 0 }, { IDs::breath, 0 }, { IDs::air, 0 }, { IDs::rider, 0 }, { IDs::comp, 0 },
             { IDs::revType, 0 }, { IDs::dlyOn, 0 }, { IDs::doubler, 0 }, { IDs::rumble, 20 }, { IDs::inGain, 0 }, { IDs::outGain, 0 } })
        set (p, id, (float) v);
    for (int b = 0; b < vs::VocalEq::kBands; ++b) set (p, IDs::eq (b), 0);
}

struct Rig
{
    std::unique_ptr<VocalStudioAudioProcessor> p = std::make_unique<VocalStudioAudioProcessor>();
    double fs;
    Rig (double rate, bool track = false, std::function<void (VocalStudioAudioProcessor&)> setup = {}) : fs (rate)
    {
        juce::AudioProcessor::BusesLayout l;
        l.inputBuses.add (juce::AudioChannelSet::mono());
        l.outputBuses.add (juce::AudioChannelSet::stereo());
        p->setBusesLayout (l);
        set (*p, IDs::mode, track ? 1.0f : 0.0f);
        if (setup) setup (*p);
        p->setNonRealtime (true);
        p->setRateAndBufferSizeDetails (fs, 512);
        p->prepareToPlay (fs, 512);
    }
    // mono in, stereo out (returns L), fixed block size; 'extra' samples of silence appended
    std::vector<float> run (const std::vector<float>& in, int block = 512, int extra = 0, std::vector<float>* right = nullptr,
                            std::function<void (int64_t)> beforeBlock = {})
    {
        const size_t total = in.size() + (size_t) extra;
        std::vector<float> out (total), outR (total);
        juce::AudioBuffer<float> b (2, block);
        juce::MidiBuffer midi;
        for (size_t s = 0; s < total; s += (size_t) block)
        {
            const int n = (int) std::min<size_t> ((size_t) block, total - s);
            if (beforeBlock) beforeBlock ((int64_t) s);
            b.setSize (2, n, false, false, true);
            for (int i = 0; i < n; ++i) b.setSample (0, i, s + (size_t) i < in.size() ? in[s + (size_t) i] : 0.0f);
            b.clear (1, 0, n);
            p->processBlock (b, midi);
            for (int i = 0; i < n; ++i) { out[s + (size_t) i] = b.getSample (0, i); outR[s + (size_t) i] = b.getSample (1, i); }
        }
        if (right) *right = outR;
        return out;
    }
};

int bestLag (const std::vector<float>& x, const std::vector<float>& y, int from, int to, size_t a, size_t b)
{
    int best = from; double bv = -1e30;
    for (int lag = from; lag <= to; ++lag)
    {
        double c = 0;
        for (size_t i = a; i < b && i + (size_t) lag < y.size(); ++i) c += (double) x[i] * y[i + (size_t) lag];
        if (c > bv) { bv = c; best = lag; }
    }
    return best;
}

std::vector<float> loadSpeech (double fs)
{
    auto f = juce::File::getCurrentWorkingDirectory().getChildFile ("test-output/speech48.wav");
    if (! f.existsAsFile() || std::abs (fs - 48000.0) > 1) return {};
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatReader> rd (wav.createReaderFor (f.createInputStream().release(), true));
    if (rd == nullptr) return {};
    juce::AudioBuffer<float> b (1, (int) rd->lengthInSamples);
    rd->read (&b, 0, b.getNumSamples(), 0, true, false);
    std::vector<float> v (b.getReadPointer (0), b.getReadPointer (0) + b.getNumSamples());
    for (auto& s : v) s *= 0.5f;
    return v;
}

// the chain always includes the rumble filter: compare against a reference that went through it too
std::vector<float> rumbled (std::vector<float> x, double fs, float hz = 20.0f)
{
    vs::RumbleFilter r; r.prepare (fs); r.setCutoff (hz);
    r.process (x.data(), (int) x.size());
    return x;
}

double truePeakDb (const std::vector<float>& x)
{
    // 8x oversampled peak (windowed sinc, 64 taps per phase)
    double pk = 0;
    for (float v : x) pk = std::max (pk, (double) std::abs (v));
    for (int ph = 1; ph < 8; ++ph)
    {
        const double frac = ph / 8.0;
        for (size_t i = 32; i + 32 < x.size(); ++i)
        {
            double acc = 0;
            for (int t = -31; t <= 32; ++t)
            {
                const double d = t - frac;
                const double w = 0.5 + 0.5 * std::cos (kPi * d / 33.0);
                acc += x[i + (size_t) t] * std::sin (kPi * d) / (kPi * d) * w;
            }
            pk = std::max (pk, std::abs (acc));
        }
    }
    return db (pk);
}

//==============================================================================
void testLatencyAndNull()
{
    std::printf ("\n-- latency (reported vs measured) and neutral null --\n");
    report << "## Latency\n\n| Mode | Rate | Reported | Measured | Null (neutral) |\n|---|---|---|---|---|\n";
    for (bool track : { false, true })
        for (double fs : { 44100.0, 48000.0, 96000.0 })
        {
            Rig r (fs, track, neutral);
            const int L = r.p->getLatencySamples();
            auto v = voice (fs, { { 0.1, 1.5, 60 }, { 1.7, 1.0, 64 } }, 3.0, 25, 2.0);
            auto nz = noise (fs, 3.0, 0.01, 3);
            for (size_t i = 0; i < v.size(); ++i) v[i] += nz[i];
            auto y = r.run (v, 512, L + 64);
            const int lag = bestLag (v, y, std::max (0, L - 400), L + 400, (size_t) (0.3 * fs), (size_t) (2.5 * fs));
            // null in the voice band (both filtered alike: 200 Hz - 15 kHz)
            std::vector<float> a = rumbled (v, fs), b2 (y.begin() + L, y.begin() + L + (long) v.size());
            for (auto* vec : { &a, &b2 })
            {
                vs::Biquad h1, h2, l1, l2;
                h1.setHighPass (fs, 200, 0.5412); h2.setHighPass (fs, 200, 1.3066); l1.setLowPass (fs, 12000, 0.5412); l2.setLowPass (fs, 12000, 1.3066);
                vs::Biquad l3 = l1, l4 = l2;   // 8th-order low-pass: the 96 kHz Mix path is band-limited to 20 kHz by design
                for (auto& s : *vec) s = l4.process (l3.process (l2.process (l1.process (h2.process (h1.process (s, 0), 0), 0), 0), 0), 0);
            }
            double e = 0, s = 0;
            for (size_t i = (size_t) (0.3 * fs); i < v.size(); ++i) { e += (b2[i] - a[i]) * (b2[i] - a[i]); s += (double) a[i] * a[i]; }
            const double nullDb = 10 * std::log10 (e / s + 1e-30);
            const juce::String m = track ? "Track" : "Mix";
            note (m + " @" + juce::String (fs, 0) + ": reported " + juce::String (L) + " (" + juce::String (1000.0 * L / fs, 1) + " ms), measured " + juce::String (lag) + ", null " + juce::String (nullDb, 1) + " dB");
            report << "| " << m << " | " << juce::String (fs / 1000.0, 1) << " kHz | " << L << " (" << juce::String (1000.0 * L / fs, 1) << " ms) | " << lag << " | " << juce::String (nullDb, 1) << " dB |\n";
            check (lag == L, "latency exact (" + m + " @" + juce::String (fs, 0) + ")");
            check (nullDb < -40.0, "neutral settings pass the voice unchanged (" + m + " @" + juce::String (fs, 0) + ")");
            if (track) check (1000.0 * L / fs < 15.0, "Track mode under 15 ms with pitch correction off");
            if (fs == 48000.0 && ! track)
            {
                double pk = 0; for (float s2 : v) pk = std::max (pk, (double) std::abs (s2));
                note ("(test voice peaks at " + juce::String (db (pk), 1) + " dBFS)");
            }
        }
    report << "\nNulls are measured from 200 Hz to 12 kHz against the input sent through the same 20 Hz rumble filter. "
              "In Mix mode at 44.1 and 96 kHz the neural path runs at 48 kHz, so the audio is resampled (passband to 20 kHz, "
              "about -100 dB stopband); that, not the processing, sets those two nulls.\n\n";
}

void testBlockSizeIndependence()
{
    std::printf ("\n-- block-size independence (default settings, Mix mode) --\n");
    const double fs = 48000.0;
    auto v = voice (fs, { { 0.1, 1.2, 57.3 }, { 1.4, 1.0, 62.6 } }, 2.6, 25, 2.0);
    auto nz = noise (fs, 2.6, 0.01, 8);
    for (size_t i = 0; i < v.size(); ++i) v[i] += nz[i];
    std::vector<std::vector<float>> outs;
    for (int bs : { 512, 64, 1001 })
    {
        Rig r (fs);
        outs.push_back (r.run (v, bs, 48000));
    }
    double worst = 0;
    for (size_t k = 1; k < outs.size(); ++k)
        for (size_t i = 0; i < outs[0].size(); ++i) worst = std::max (worst, (double) std::abs (outs[k][i] - outs[0][i]));
    note ("largest difference between block sizes 512 / 64 / 1001: " + juce::String (db (worst), 1) + " dBFS");
    check (worst < 1e-5, "same output for any host block size");

    // the same with Consonant and De-plosive busy (K bursts and low thumps): their filters glide
    // while they work, and must do so at the same moments whatever the buffer size
    {
        auto w = v;
        Rng rng (9); vs::Biquad hp, lp; hp.setHighPass (fs, 1500.0, 0.7071); lp.setLowPass (fs, 7000.0, 0.7071);
        for (double t0 : { 0.7, 1.9 })
            for (int i = 0; i < (int) (0.02 * fs); ++i) w[(size_t) (t0 * fs) + (size_t) i] += 0.4f * lp.process (hp.process (rng.gauss(), 0), 0) * (float) std::exp (-i / (0.008 * fs));
        for (int i = 0; i < (int) (0.03 * fs); ++i) w[(size_t) (1.3 * fs) + (size_t) i] += 0.8f * (float) std::sin (kPi * i / (0.03 * fs));
        std::vector<std::vector<float>> o2;
        for (int track = 0; track < 2; ++track)
        {
            o2.clear();
            for (int bs : { 512, 64, 1001 })
            {
                Rig r (fs, track == 1, [] (VocalStudioAudioProcessor& p) { set (p, IDs::consonant, 100); set (p, IDs::deplosive, 100); });
                o2.push_back (r.run (w, bs, 48000));
            }
            double worst2 = 0;
            for (size_t k = 1; k < o2.size(); ++k)
                for (size_t i = 0; i < o2[0].size(); ++i) worst2 = std::max (worst2, (double) std::abs (o2[k][i] - o2[0][i]));
            const juce::String mode = track ? "Track" : "Mix";
            note ("with Consonant and De-plosive at work (" + mode + "): largest difference " + juce::String (db (worst2), 1) + " dBFS");
            check (worst2 < 1e-7, "same output for any host block size with Consonant and De-plosive at work (" + mode + " mode)");
        }
    }
}

void testSilenceAndExtremes()
{
    std::printf ("\n-- silence, extremes, true peak --\n");
    const double fs = 48000.0;
    {
        Rig r (fs);
        std::vector<float> z ((size_t) (fs * 3), 0.0f);
        auto y = r.run (z);
        double pk = 0; for (float s : y) pk = std::max (pk, (double) std::abs (s));
        note ("silence in -> peak out " + juce::String (db (pk), 1) + " dBFS");
        check (db (pk) < -120.0, "silence in, silence out");
        report << "## Noise floor\n\nSilence in, default settings: output peak " << juce::String (db (pk), 1) << " dBFS.\n\n";
    }
    {
        // hot input (+12 dB over full scale peaks), everything at maximum
        Rig r (fs, false, [] (VocalStudioAudioProcessor& p)
        {
            for (auto* prm : p.getParameters())
                if (auto* rp = dynamic_cast<juce::RangedAudioParameter*> (prm))
                    if (rp->getParameterID() != IDs::mode && rp->getParameterID() != IDs::compare && rp->getParameterID() != IDs::outGain)
                        rp->setValueNotifyingHost (1.0f);
            set (p, IDs::outGain, 12.0f);
        });
        auto v = voice (fs, { { 0.1, 2.0, 55 }, { 2.2, 1.5, 67 } }, 4.0, 30, 30.0);
        auto y = r.run (v, 512, 48000);
        bool finite = true; for (float s : y) finite &= std::isfinite (s);
        const double tp = truePeakDb (std::vector<float> (y.begin() + (long) (fs * 0.5), y.end()));
        note ("extreme settings, hot input: true peak " + juce::String (tp, 2) + " dBTP");
        check (finite, "no NaN/Inf with every control at maximum and a hot input");
        check (tp < -0.5, "true-peak limiter holds the output below -0.5 dBTP (ceiling -1)");
        report << "## True peak\n\nEvery control at maximum, input peaks far over 0 dBFS, Output +12 dB: true peak " << juce::String (tp, 2) << " dBTP (ceiling -1.0).\n\n";
    }
}

void testClickScan()
{
    std::printf ("\n-- click scan: every continuous parameter jumped min -> max -> min --\n");
    const double fs = 48000.0;
    auto v = voice (fs, { { 0.0, 3.0, 60 } }, 3.0, 20, 2.0);
    int clicks = 0;
    juce::String worstName; double worstRatio = 0;
    VocalStudioAudioProcessor probe;
    for (auto* prm : probe.getParameters())
    {
        auto* rp = dynamic_cast<juce::AudioParameterFloat*> (prm);
        if (rp == nullptr) continue;
        const juce::String id = rp->getParameterID();
        if (id == IDs::denoise) continue;   // checked separately (spectral blend)
        Rig r (fs, true);   // Track mode: fast to run, same controls
        auto spikes = [&] (const std::vector<float>& y)
        {
            // largest 3rd difference relative to the typical 3rd difference around it (+-10 ms):
            // a click stands out from its surroundings (a control that only changes the level,
            // like Input, must not count as one because half the run is louder)
            const size_t W = (size_t) (0.01 * fs);
            std::vector<double> d3 (y.size(), 0.0), pre (y.size() + 1, 0.0);
            for (size_t i = 0; i + 3 < y.size(); ++i) d3[i] = std::abs (y[i + 3] - 3.0 * y[i + 2] + 3.0 * y[i + 1] - y[i]);
            for (size_t i = 0; i < y.size(); ++i) pre[i + 1] = pre[i] + d3[i];
            double worst = 0;
            for (size_t i = (size_t) (0.5 * fs); i + 3 < y.size() - 4800; ++i)
            {
                const double local = (pre[i + W] - pre[i - W]) / (double) (2 * W);
                worst = std::max (worst, d3[i] / (local + 1e-9));
            }
            return worst;
        };
        auto base = r.run (v);
        const double b0 = spikes (base);
        if (worstName.isEmpty())
        {
            // the detector itself: what an unsmoothed control does - an instant 6 dB gain step - must show
            auto planted = base;
            size_t at = (size_t) (1.5 * fs);
            while (at < planted.size() && std::abs (planted[at]) < 0.5f * rms (base, (size_t) (1.4 * fs), (size_t) (1.6 * fs))) ++at;  // not at a zero crossing
            for (size_t i = at; i < planted.size(); ++i) planted[i] *= 0.5f;
            const double pr = spikes (planted) / std::max (b0, 1e-9);
            note ("planted unsmoothed -6 dB gain step: x" + juce::String (pr, 1));
            check (pr > 3.0, "the click detector finds a planted click");
            worstName = "-";
        }
        Rig r2 (fs, true);
        set (*r2.p, id, rp->range.start);
        auto y = r2.run (v, 512, 0, nullptr, [&] (int64_t s)
        {
            if (s == (int64_t) (1.0 * fs) / 512 * 512) set (*r2.p, id, rp->range.end);
            if (s == (int64_t) (2.0 * fs) / 512 * 512) set (*r2.p, id, rp->range.start);
        });
        const double b1 = spikes (y);
        const double ratio = b1 / std::max (b0, 1e-9);
        if (ratio > worstRatio) { worstRatio = ratio; worstName = id; }
        if (ratio > 3.0) { ++clicks; note ("possible click: " + id + " (x" + juce::String (ratio, 1) + ")"); }
    }
    note ("worst: " + worstName + " x" + juce::String (worstRatio, 2) + " of its baseline");
    check (clicks == 0, "no clicks when any control jumps from one end to the other");
    report << "## Click scan\n\nEvery continuous control jumped from minimum to maximum and back on a sung note: worst spike " << juce::String (worstRatio, 2) << "x the note's own baseline (" << worstName << ").\n\n";
}

void testPitch()
{
    std::printf ("\n-- pitch correction through the whole plugin --\n");
    const double fs = 48000.0;
    auto v = voice (fs, { { 0.2, 1.6, 57.35 }, { 2.0, 1.6, 61.7 } }, 4.0, 25, 2.0);
    Rig r (fs, false, [] (VocalStudioAudioProcessor& p)
    {
        neutral (p);
        set (p, IDs::pitchOn, 1); set (p, IDs::pitchStrength, 100); set (p, IDs::pitchSpeed, 50); set (p, IDs::pitchTolerance, 0);
    });
    const int L = r.p->getLatencySamples();
    auto y = r.run (v, 512, L);
    std::vector<float> out (y.begin() + L, y.begin() + L + (long) v.size());
    std::vector<double> tIn, tOut;
    const auto pin = yinTrack (v, fs, 0.01, tIn), pout = yinTrack (out, fs, 0.01, tOut);
    auto centsAt = [&] (const std::vector<float>& x, double t0, double t1, double target)
    { return &x == &v ? meanCents (pin, tIn, t0, t1, target) : meanCents (pout, tOut, t0, t1, target); };
    const double in1 = centsAt (v, 1.0, 1.6, 57), out1 = centsAt (out, 1.0, 1.6, 57);
    const double in2 = centsAt (v, 2.8, 3.4, 62), out2 = centsAt (out, 2.8, 3.4, 62);
    note ("A3 sung " + juce::String (juce::roundToInt (in1)) + " c -> " + juce::String (juce::roundToInt (out1)) + " c;  D4 sung " + juce::String (juce::roundToInt (in2)) + " c -> " + juce::String (juce::roundToInt (out2)) + " c");
    check (std::abs (out1) < 6 && std::abs (out2) < 6, "off-pitch notes corrected to within 6 cents");
    report << "## Pitch correction\n\nSynthetic sung vowels with vibrato, 35 cents sharp and 30 cents flat, Strength 100 %: "
           << juce::String (juce::roundToInt (in1)) << " c -> " << juce::String (juce::roundToInt (out1)) << " c and " << juce::String (juce::roundToInt (in2)) << " c -> " << juce::String (juce::roundToInt (out2))
           << " c (mean over the note, measured with YIN). With Strength 0 the corrector is bit-transparent (PitchCheck).\n\n";
}

// Consonant: a "K" - vowel, a short closure, a 20 ms burst in 1.5-7 kHz, vowel again
void testConsonant()
{
    std::printf ("\n-- consonant: the click of a K is softened, the vowels are not --\n");
    const double fs = 48000.0;
    auto a = voice (fs, { { 0.0, 0.6, 60 } }, 0.6, 20, 2.0);
    auto b = voice (fs, { { 0.0, 0.62, 60 } }, 0.62, 20, 2.0);
    float vpk = 0; for (float s : a) vpk = std::max (vpk, std::abs (s));
    std::vector<float> x (a);
    x.resize ((size_t) (0.66 * fs), 0.0f);                          // closure
    {
        Rng rng (5); vs::Biquad hp, lp; hp.setHighPass (fs, 1500.0, 0.7071); lp.setLowPass (fs, 7000.0, 0.7071);
        const int n = (int) (0.02 * fs);
        std::vector<float> burst ((size_t) n);
        float bpk = 0;
        for (int i = 0; i < n; ++i) { burst[(size_t) i] = lp.process (hp.process (rng.gauss(), 0), 0) * (float) std::exp (-i / (0.008 * fs)); bpk = std::max (bpk, std::abs (burst[(size_t) i])); }
        for (auto& s : burst) x.push_back (s * vpk / bpk);           // as loud as the vowel's peaks
    }
    x.insert (x.end(), b.begin(), b.end());
    for (int la : { 0, (int) std::lround (0.003 * fs) })             // Track and Mix mode
    {
        auto render = [&] (float cons)
        {
            vs::Deplosive d; d.prepare (fs, la); d.setAmount (0.5f); d.setConsonant (cons);
            std::vector<float> y (x);
            for (size_t s = 0; s < y.size(); s += 512) d.process (&y[s], (int) std::min<size_t> (512, y.size() - s));
            return y;
        };
        auto off = render (0.0f), on = render (1.0f);
        auto win = [&] (const std::vector<float>& y, double t0, double t1) { return db (rms (y, (size_t) (t0 * fs) + (size_t) la, (size_t) (t1 * fs) + (size_t) la)); };
        const double burstCut = win (on, 0.66, 0.68) - win (off, 0.66, 0.68);
        const double vowel1 = win (on, 0.1, 0.55) - win (off, 0.1, 0.55), vowel2 = win (on, 0.75, 1.25) - win (off, 0.75, 1.25);
        const juce::String mode = la > 0 ? "Mix" : "Track";
        note (mode + ": K burst " + juce::String (burstCut, 1) + " dB, vowels " + juce::String (vowel1, 2) + " / " + juce::String (vowel2, 2) + " dB (Consonant 100 % vs 0)");
        check (burstCut < -4.0, "Consonant softens the burst of a K by more than 4 dB (" + mode + " mode)");
        check (std::abs (vowel1) < 0.3 && std::abs (vowel2) < 0.3, "Consonant leaves the vowels within 0.3 dB (" + mode + " mode)");
        if (la == 0) report << "## Consonant\n\nA synthetic K (a 20 ms burst in 1.5-7 kHz after a short closure, between two vowels), Consonant at 100 % against 0 %:\n\n";
        report << "- " << mode << " mode: the burst " << juce::String (burstCut, 1) << " dB, the vowels " << juce::String (vowel1, 2) << " / " << juce::String (vowel2, 2) << " dB.\n";
        if (la > 0) report << "\n";
    }
}

void testDeessAndPlosive()
{
    std::printf ("\n-- de-esser and de-plosive --\n");
    const double fs = 48000.0;
    auto v = voice (fs, { { 0.0, 4.0, 57 } }, 4.0, 20, 2.0);
    // loud sibilant bursts (5-10 kHz noise, 120 ms) and low thumps (60 Hz, 40 ms)
    Rng rng (77);
    vs::Biquad bp1, bp2; bp1.setHighPass (fs, 5000, 0.7); bp2.setLowPass (fs, 10000, 0.7);
    std::vector<float> sib (v.size(), 0.0f), thump (v.size(), 0.0f);
    for (double t : { 1.0, 2.0, 3.0 })
        for (int i = 0; i < (int) (0.12 * fs); ++i)
            sib[(size_t) (t * fs) + (size_t) i] = 1.2f * bp2.process (bp1.process (rng.gauss(), 0), 0) * (float) std::sin (kPi * i / (0.12 * fs));
    for (double t : { 1.5, 2.5 })
        for (int i = 0; i < (int) (0.04 * fs); ++i)
            thump[(size_t) (t * fs) + (size_t) i] = 0.5f * (float) (std::sin (2 * kPi * 60 * i / fs) * std::sin (kPi * i / (0.04 * fs)));
    std::vector<float> in (v.size());
    for (size_t i = 0; i < v.size(); ++i) in[i] = v[i] + sib[i] + thump[i];
    auto runWith = [&] (float de, float dp)
    {
        Rig r (fs, false, [&] (VocalStudioAudioProcessor& p) { neutral (p); set (p, IDs::deess, de); set (p, IDs::deplosive, dp); set (p, IDs::rumble, 20); });
        const int L = r.p->getLatencySamples();
        auto y = r.run (in, 512, L);
        return std::vector<float> (y.begin() + L, y.begin() + L + (long) in.size());
    };
    auto off = runWith (0, 0), on = runWith (70, 80);
    auto bandRms = [&] (const std::vector<float>& x, double t0, double t1, double lo, double hi)
    {
        vs::Biquad a, b; a.setHighPass (fs, lo, 0.7); b.setLowPass (fs, hi, 0.7);
        double e = 0; size_t n = 0;
        for (size_t i = 0; i < x.size(); ++i) { const float s = b.process (a.process (x[i], 0), 0); if (i > t0 * fs && i < t1 * fs) { e += s * s; ++n; } }
        return db (std::sqrt (e / (double) n));
    };
    const double sOff = bandRms (off, 2.02, 2.1, 5000, 10000), sOn = bandRms (on, 2.02, 2.1, 5000, 10000);
    const double vOff = bandRms (off, 0.4, 0.9, 150, 3000), vOn = bandRms (on, 0.4, 0.9, 150, 3000);
    const double pOff = bandRms (off, 1.5, 1.54, 30, 120), pOn = bandRms (on, 1.5, 1.54, 30, 120);
    note ("sibilance " + juce::String (sOff - sOn, 1) + " dB down; voice between esses changed " + juce::String (vOn - vOff, 2) + " dB; thump " + juce::String (pOff - pOn, 1) + " dB down");
    check (sOff - sOn > 6.0, "de-esser takes at least 6 dB off loud sibilance");
    check (std::abs (vOn - vOff) < 1.0, "de-esser leaves the voice between esses alone (< 1 dB)");
    check (pOff - pOn > 6.0, "de-plosive takes at least 6 dB off a low thump");
    report << "## De-esser and de-plosive\n\nDe-ess 70 %: loud 5-10 kHz bursts reduced " << juce::String (sOff - sOn, 1) << " dB, the vowel between them changed "
           << juce::String (vOn - vOff, 2) << " dB. De-plosive 80 %: a 60 Hz thump reduced " << juce::String (pOff - pOn, 1) << " dB.\n\n";
}

// Sung phrases with breaths between them: a quiet, formant-shaped noise (most of it 0.8-4 kHz, like an
// inhale), 350 ms, 18 dB below the singing, over a faint room-noise floor. Plus one quiet sung note.
struct BreathScene { std::vector<float> x; std::vector<std::pair<double, double>> breaths, phrases; std::pair<double, double> quietNote; };
BreathScene breathScene (double fs)
{
    BreathScene s;
    const double total = 9.0;
    s.phrases = { { 0.3, 2.0 }, { 2.75, 2.0 }, { 5.2, 1.6 } };
    std::vector<Note> notes;
    for (auto [t0, d] : s.phrases) { notes.push_back ({ t0, d * 0.5, 57 }); notes.push_back ({ t0 + d * 0.5, d * 0.5, 60 }); }
    s.x = voice (fs, notes, total, 20, 0.25);
    const double vRms = rms (s.x, (size_t) (0.6 * fs), (size_t) (2.0 * fs));
    s.quietNote = { 7.3, 1.2 };
    auto q = voice (fs, { { s.quietNote.first, s.quietNote.second, 62 } }, total, 20, 0.25 * std::pow (10.0, -16.0 / 20.0), 11);
    for (size_t i = 0; i < s.x.size(); ++i) s.x[i] += q[i];
    s.breaths = { { 2.35, 0.35 }, { 4.8, 0.35 } };
    Rng rng (5);
    Reson r1, r2, r3; r1.set (1100, 500, fs); r2.set (2300, 700, fs); r3.set (3600, 900, fs);
    vs::Biquad hp; hp.setHighPass (fs, 400, 0.7);
    std::vector<float> b (s.x.size(), 0.0f);
    for (auto [t0, d] : s.breaths)
        for (int i = 0; i < (int) (d * fs); ++i)
        {
            const double w = rng.gauss();
            const double y = r1.proc (w) + 0.7 * r2.proc (w) + 0.35 * r3.proc (w);
            b[(size_t) (t0 * fs) + (size_t) i] = hp.process ((float) y, 0) * (float) std::sin (kPi * i / (d * fs));
        }
    const double bRms = rms (b, (size_t) (s.breaths[0].first * fs), (size_t) ((s.breaths[0].first + s.breaths[0].second) * fs));
    const float bg = (float) (vRms * std::pow (10.0, -18.0 / 20.0) / bRms);
    auto room = noise (fs, total, vRms * std::pow (10.0, -62.0 / 20.0), 3);
    for (size_t i = 0; i < s.x.size(); ++i) s.x[i] += bg * b[i] + room[i];
    return s;
}

void testBreath()
{
    std::printf ("\n-- breath --\n");
    const double fs = 48000.0;
    const auto sc = breathScene (fs);
    auto runWith = [&] (float amount, bool track, int block = 512)
    {
        Rig r (fs, track, [&] (VocalStudioAudioProcessor& p) { neutral (p); set (p, IDs::breath, amount); });
        const int L = r.p->getLatencySamples();
        auto y = r.run (sc.x, block, L);
        return std::vector<float> (y.begin() + L, y.begin() + L + (long) sc.x.size());
    };
    auto seg = [&] (const std::vector<float>& x, double t0, double t1) { return db (rms (x, (size_t) (t0 * fs), (size_t) (t1 * fs))); };
    juce::String rep = "## Breath\n\nSung phrases with 350 ms breaths between them (formant-shaped noise, 18 dB below the singing) "
                       "and a quiet sung note 16 dB down. Reduction = level with Breath on vs off.\n\n"
                       "| Mode | Breath | Breaths down | Breath end (last 150 ms) down | Phrase onsets (first 150 ms) | Phrases | Quiet note |\n|---|---|---|---|---|---|---|\n";
    for (bool track : { false, true })
    {
        const auto off = runWith (0, track);
        for (float amount : { 50.0f, 100.0f })
        {
            const auto on = runWith (amount, track);
            double bDown = 1e9, tailDown = 1e9, onset = 0, body = 0;
            for (auto [t0, d] : sc.breaths)
            {
                bDown = std::min (bDown, seg (off, t0, t0 + d) - seg (on, t0, t0 + d));
                tailDown = std::min (tailDown, seg (off, t0 + d - 0.15, t0 + d) - seg (on, t0 + d - 0.15, t0 + d));
            }
            for (auto [t0, d] : sc.phrases)
            {
                onset = std::max (onset, std::abs (seg (on, t0, t0 + 0.15) - seg (off, t0, t0 + 0.15)));
                body = std::max (body, std::abs (seg (on, t0 + 0.15, t0 + d) - seg (off, t0 + 0.15, t0 + d)));
            }
            const double quiet = std::abs (seg (on, sc.quietNote.first, sc.quietNote.first + sc.quietNote.second)
                                         - seg (off, sc.quietNote.first, sc.quietNote.first + sc.quietNote.second));
            const juce::String mode = track ? "Track" : "Mix";
            note (mode + " " + juce::String ((int) amount) + " %: breaths " + juce::String (bDown, 1) + " dB down (end " + juce::String (tailDown, 1)
                  + "), phrase onsets " + juce::String (onset, 2) + " dB, phrases " + juce::String (body, 2) + " dB, quiet note " + juce::String (quiet, 2) + " dB");
            const double want = amount * 0.01 * vs::BreathControl::kMaxDb;
            if (! track) check (bDown > want * 0.75, mode + " mode, Breath " + juce::String ((int) amount) + " %: the whole breath is turned down (at least 75 % of " + juce::String (want, 0) + " dB)");
            check (tailDown > want * 0.75, mode + " mode, Breath " + juce::String ((int) amount) + " %: the end of the breath is turned down");
            check (onset < 0.5 && body < 0.1, mode + " mode, Breath " + juce::String ((int) amount) + " %: the singing is left alone (onsets < 0.5 dB, phrases < 0.1 dB)");
            check (quiet < 0.1, mode + " mode, Breath " + juce::String ((int) amount) + " %: a quiet sung note is not taken for a breath");
            rep << "| " << mode << " | " << (int) amount << " % | " << juce::String (bDown, 1) << " dB | " << juce::String (tailDown, 1) << " dB | "
                << juce::String (onset, 2) << " dB | " << juce::String (body, 2) << " dB | " << juce::String (quiet, 2) << " dB |\n";
        }
    }
    // the same at every buffer size
    {
        const auto a = runWith (100, false, 512), b = runWith (100, false, 61);
        double md = 0; for (size_t i = 0; i < a.size(); ++i) md = std::max (md, (double) std::abs (a[i] - b[i]));
        check (md == 0.0, "Breath 100 %: bit-identical at buffer sizes 512 and 61");
    }
    // real speech (pauses, breaths, unvoiced consonants): how much of the time it acts
    const auto sp = loadSpeech (fs);
    if (! sp.empty())
    {
        Rig r (fs, false, [&] (VocalStudioAudioProcessor& p) { neutral (p); set (p, IDs::breath, 100); });
        const int L = r.p->getLatencySamples();
        size_t acting = 0, blocks = 0;
        r.run (sp, 480, L, nullptr, [&] (int64_t) { if (r.p->meters.breath.load() < -3.0f) ++acting; ++blocks; });
        note ("real speech, Breath 100 %: turned down more than 3 dB " + juce::String (juce::roundToInt (100.0 * (double) acting / (double) std::max<size_t> (1, blocks))) + " % of the time");
    }
    report << rep << "\nThe detector hears the input before the stages that delay it, so in Mix mode it knows a breath is one before it "
                     "starts and turns all of it down; in Track mode it acts once it has heard about 100 ms of it.\n\n";
}

// --diag-breathfile F [--amount N] [--track]: a real recording with only Breath on. Lists every stretch it turned
// down (time, length, depth, the input level there relative to the singing, and how much of it YIN hears a pitch in)
// and writes test-output/breath-<file>.wav.
void diagnoseBreathFile (const juce::StringArray& args)
{
    juce::String path; float amount = 100; bool track = false; double at = -1, grAt = -1;
    for (int i = 0; i < args.size(); ++i)
    {
        if (args[i] == "--amount" && i + 1 < args.size()) amount = args[++i].getFloatValue();
        else if (args[i] == "--at" && i + 1 < args.size()) at = args[++i].getDoubleValue();
        else if (args[i] == "--gr" && i + 1 < args.size()) grAt = args[++i].getDoubleValue();
        else if (args[i] == "--track") track = true;
        else if (! args[i].startsWith ("--")) path = args[i];
    }
    VocalStudioAudioProcessor loader;
    const auto err = loader.loadFileTake (juce::File (path));
    const auto* t = loader.player.getTake();
    if (err.isNotEmpty() || t == nullptr) { std::printf ("%s: %s\n", path.toRawUTF8(), err.toRawUTF8()); return; }
    const double fs = t->rate;
    std::vector<float> x ((size_t) t->audio.getNumSamples());
    for (size_t i = 0; i < x.size(); ++i)
    {
        float s = 0; for (int c = 0; c < t->audio.getNumChannels(); ++c) s += t->audio.getSample (c, (int) i);
        x[i] = s / (float) t->audio.getNumChannels();
    }
    if (at >= 0)    // --at T: the detector's frames from T - 0.5 s to T + 1 s (the time is the frame's center)
    {
        vs::BreathControl bc; bc.prepare (fs, 0); bc.setAmount (amount * 0.01f);
        std::vector<float> dummy (1);
        const int W = fs < 64000.0 ? 4096 : 8192, hop = W / 8;
        for (size_t i = 0; i < x.size() && (double) i / fs < at + 1.0 + (double) W / fs; ++i)
        {
            dummy[0] = 0.0f; bc.process (&x[i], dummy.data(), 1);
            if ((i + 1) % (size_t) hop == 0)
            {
                const double tc = ((double) i + 1 - W / 2) / fs;
                if (tc >= at - 0.5)
                {
                    const auto& f = bc.lastFrame;
                    std::printf ("%7.3f  lvl %6.1f  ref %6.1f  bg %6.1f  per %4.2f  lo-hi %+5.1f  sib %4.2f  %s\n", tc, f.levelDb, f.voiceRefDb, f.floorDb,
                                 f.periodicity, f.lowVsHighDb, f.sibRatio, f.kind == 0 ? "VOICE" : f.kind == 1 ? "breath" : "-");
                }
            }
        }
        return;
    }
    Rig off (fs, track, [&] (VocalStudioAudioProcessor& p) { neutral (p); });
    Rig on (fs, track, [&] (VocalStudioAudioProcessor& p) { neutral (p); set (p, IDs::breath, amount); });
    const int L = on.p->getLatencySamples();
    auto yo = off.run (x, 512, L), yn = on.run (x, 512, L);
    std::vector<float> a (yo.begin() + L, yo.begin() + L + (long) x.size()), b (yn.begin() + L, yn.begin() + L + (long) x.size());
    // gain reduction every 5 ms
    const size_t h = (size_t) (0.005 * fs);
    std::vector<double> gr;
    for (size_t i = 0; i + h <= a.size(); i += h)
    {
        const double ea = rms (a, i, i + h), eb = rms (b, i, i + h);
        gr.push_back (ea > 1e-7 ? db (ea) - db (std::max (eb, 1e-12)) : 0.0);
    }
    if (grAt >= 0)      // --gr T: the reduction every 20 ms from T - 0.5 s to T + 1 s, with the input level there
    {
        for (double tt = grAt - 0.5; tt < grAt + 1.0; tt += 0.02)
        {
            const size_t i0 = (size_t) (tt * fs), i1 = (size_t) ((tt + 0.02) * fs);
            std::printf ("%7.3f  in %6.1f  off %6.1f  on %6.1f\n", tt, db (rms (x, i0, i1)), db (rms (a, i0, i1)), db (rms (b, i0, i1)));
        }
        return;
    }
    std::vector<double> tm; const auto f0 = yinTrack (x, fs, 0.005, tm);
    // the singing's level: median of 50 ms RMS where YIN hears a pitch
    std::vector<double> vl;
    const size_t half = (size_t) (0.025 * fs);
    for (size_t k = 0; k < f0.size(); ++k)
        if (f0[k] > 0) { const size_t c = (size_t) (tm[k] * fs); if (c > half) vl.push_back (db (rms (x, c - half, c + half))); }
    std::sort (vl.begin(), vl.end());
    const double vMed = vl.empty() ? -20.0 : vl[vl.size() / 2];
    std::printf ("%s (%.1f s, %.0f Hz), Breath %.0f %%, %s mode. Singing (median, 50 ms) %.1f dBFS\n", t->name.toRawUTF8(), x.size() / fs, fs, amount, track ? "Track" : "Mix", vMed);
    int events = 0; double totalSec = 0, pitchedSec = 0;
    for (size_t k = 0; k < gr.size();)
    {
        if (gr[k] < 2.0) { ++k; continue; }
        size_t e = k; double mx = 0;
        while (e < gr.size() && gr[e] >= 1.0) { mx = std::max (mx, gr[e]); ++e; }
        const double t0 = (double) (k * h) / fs, t1 = (double) (e * h) / fs;
        int pitched = 0, n = 0;
        for (size_t j = 0; j < tm.size(); ++j) if (tm[j] >= t0 && tm[j] < t1) { ++n; if (f0[j] > 0) ++pitched; }
        const double lv = db (rms (x, (size_t) (t0 * fs), (size_t) (t1 * fs))) - vMed;
        std::printf ("  %3d:%05.2f  %4.0f ms  -%4.1f dB  input %+5.1f dB  pitched %3.0f %%\n", (int) (t0 / 60), std::fmod (t0, 60.0), (t1 - t0) * 1000, mx, lv, n ? 100.0 * pitched / n : 0.0);
        ++events; totalSec += t1 - t0; pitchedSec += (t1 - t0) * (n ? (double) pitched / n : 0.0);
        k = e;
    }
    std::printf ("  %d stretches, %.1f s in all; %.2f s of it where YIN hears a pitch\n", events, totalSec, pitchedSec);
    const auto dir = juce::File::getCurrentWorkingDirectory().getChildFile ("test-output");
    const auto wavFile = dir.getChildFile ("breath-" + juce::File::createLegalFileName (juce::File (path).getFileNameWithoutExtension()) + (track ? "-Track" : "") + ".wav");
    wavFile.deleteFile();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::OutputStream> os (wavFile.createOutputStream());
    std::unique_ptr<juce::AudioFormatWriter> w (os != nullptr ? wav.createWriterFor (os.get(), fs, 1, 24, {}, 0) : nullptr);
    if (w != nullptr) { os.release(); const float* ch[] { b.data() }; w->writeFromFloatArrays (ch, 1, (int) b.size()); }
    std::printf ("  written: %s\n", wavFile.getFullPathName().toRawUTF8());
}

// --diag-controls F [--from S] [--len S] [--track]: how much each cleanup / tone / dynamics control actually does
// to a real recording. Everything else neutral; each control alone at its default and at its maximum. Per 20 ms
// and per octave band (63 Hz - 16 kHz): the change against the neutral run. Reports how much of the time it
// changes some band by more than 1 dB and 3 dB, how far it goes (95th percentile), and in which band.
void diagnoseControls (const juce::StringArray& args)
{
    juce::String path, only; double from = 20.0, len = 120.0; bool track = false;
    for (int i = 0; i < args.size(); ++i)
    {
        if (args[i] == "--from" && i + 1 < args.size()) from = args[++i].getDoubleValue();
        else if (args[i] == "--len" && i + 1 < args.size()) len = args[++i].getDoubleValue();
        else if (args[i] == "--track") track = true;
        else if (args[i] == "--only" && i + 1 < args.size()) only = args[++i];
        else if (! args[i].startsWith ("--")) path = args[i];
    }
    VocalStudioAudioProcessor loader;
    const auto err = loader.loadFileTake (juce::File (path));
    const auto* t = loader.player.getTake();
    if (err.isNotEmpty() || t == nullptr) { std::printf ("%s: %s\n", path.toRawUTF8(), err.toRawUTF8()); return; }
    const double fs = t->rate;
    const int s0 = (int) std::min ((double) t->audio.getNumSamples(), from * fs);
    const int n = (int) std::min ((double) t->audio.getNumSamples() - s0, len * fs);
    std::vector<float> x ((size_t) n);
    for (int i = 0; i < n; ++i)
    {
        float s = 0; for (int c = 0; c < t->audio.getNumChannels(); ++c) s += t->audio.getSample (c, s0 + i);
        x[(size_t) i] = s / (float) t->audio.getNumChannels();
    }
    std::printf ("%s, %.0f-%.0f s, %s mode\n", t->name.toRawUTF8(), from, from + n / fs, track ? "Track" : "Mix");

    const double bands[] { 63, 125, 250, 500, 1000, 2000, 4000, 8000, 16000 };
    constexpr int nb = 9;
    const int hop = (int) (0.02 * fs), frames = n / hop;
    // band levels (dB) per 20 ms frame
    auto analyze = [&] (const std::vector<float>& y)
    {
        std::vector<std::array<float, 9>> lv ((size_t) frames);
        for (int b = 0; b < nb; ++b)
        {
            vs::Biquad hp, lp;
            const double lo = bands[b] / std::sqrt (2.0), hi = std::min (bands[b] * std::sqrt (2.0), fs * 0.45);
            hp.setHighPass (fs, lo, 0.7); lp.setLowPass (fs, hi, 0.7);
            vs::Biquad hp2 = hp, lp2 = lp;
            double e = 0; int k = 0, f = 0;
            for (int i = 0; i < frames * hop; ++i)
            {
                const float s = lp2.process (lp.process (hp2.process (hp.process (y[(size_t) i], 0), 0), 0), 0);
                e += (double) s * s;
                if (++k == hop) { lv[(size_t) f++][(size_t) b] = (float) (10.0 * std::log10 (e / hop + 1e-20)); e = 0; k = 0; }
            }
        }
        return lv;
    };
    auto render = [&] (std::function<void (VocalStudioAudioProcessor&)> setup)
    {
        Rig r (fs, track, [&] (VocalStudioAudioProcessor& p) { neutral (p); if (setup) setup (p); });
        const int L = r.p->getLatencySamples();
        auto y = r.run (x, 512, L);
        return std::vector<float> (y.begin() + L, y.begin() + L + (long) n);
    };
    const auto ref = analyze (render ({}));
    // frames with sound in them: some band within 50 dB of the loudest frame's loudest band
    float top = -200; for (auto& f : ref) for (float v : f) top = std::max (top, v);

    struct Ctl { const char* id; const char* name; float def, max; const char* unit; };
    const Ctl ctls[] {
        { IDs::denoise, "Denoise", 60, 100, "%" }, { IDs::deroom, "De-room", 30, 100, "%" }, { IDs::deplosive, "De-plosive", 50, 100, "%" },
        { IDs::rumble, "Rumble Cut", 80, 300, "Hz" }, { IDs::resonance, "Resonance", 40, 100, "%" }, { IDs::smooth, "Smooth", 30, 100, "%" },
        { IDs::deess, "De-ess", 40, 100, "%" }, { IDs::consonant, "Consonant", 30, 100, "%" }, { IDs::breath, "Breath", 30, 100, "%" },
        { IDs::air, "Air", 1.5f, 6, "dB" }, { IDs::rider, "Rider", 4, 12, "dB" }, { IDs::comp, "Compress", 40, 100, "%" } };
    std::printf ("\n| Control | Setting | Time changed > 1 dB | > 3 dB | 95th pct change | Most in band | Overall level |\n|---|---|---|---|---|---|---|\n");
    for (const auto& c : ctls)
        if (only.isEmpty() || only == c.name)
        for (float v : { c.def, c.max })
        {
            const auto lv = analyze (render ([&] (VocalStudioAudioProcessor& p) { set (p, c.id, v); }));
            int active = 0, c1 = 0, c3 = 0; std::vector<float> mx; std::array<double, 9> bandSum {};
            double eOn = 0, eOff = 0;
            for (int f = 0; f < frames; ++f)
            {
                float m = 0; bool any = false;
                for (int b = 0; b < nb; ++b)
                {
                    const float r = ref[(size_t) f][(size_t) b], o = lv[(size_t) f][(size_t) b];
                    eOff += std::pow (10.0, r / 10.0); eOn += std::pow (10.0, o / 10.0);
                    if (r < top - 50.0f) continue;
                    any = true;
                    const float d = std::abs (o - r);
                    m = std::max (m, d);
                    bandSum[(size_t) b] += d;
                }
                if (! any) continue;
                ++active; mx.push_back (m);
                if (m > 1.0f) ++c1;
                if (m > 3.0f) ++c3;
            }
            std::sort (mx.begin(), mx.end());
            const float p95 = mx.empty() ? 0.0f : mx[(size_t) (0.95 * (mx.size() - 1))];
            int bb = 0; for (int b = 1; b < nb; ++b) if (bandSum[(size_t) b] > bandSum[(size_t) bb]) bb = b;
            const juce::String band = bands[bb] >= 1000 ? juce::String (bands[bb] / 1000.0, 0) + " kHz" : juce::String ((int) bands[bb]) + " Hz";
            std::printf ("| %s | %g %s | %.0f %% | %.0f %% | %.1f dB | %s | %+.1f dB |\n", c.name, v, c.unit, 100.0 * c1 / std::max (1, active),
                         100.0 * c3 / std::max (1, active), p95, band.toRawUTF8(), 10.0 * std::log10 (eOn / std::max (eOff, 1e-30)));
            std::fflush (stdout);
        }
}

// --diag-sib F: the sibilance the de-esser should see in a recording. Per 10 ms: energy 4.5-13 kHz vs 80 Hz-16 kHz
// (the de-esser's sibRatio) and the sibilant band's level against the singing (median voiced level).
void diagnoseSibilance (const juce::StringArray& args)
{
    VocalStudioAudioProcessor loader;
    const auto err = loader.loadFileTake (juce::File (args[0]));
    const auto* t = loader.player.getTake();
    if (err.isNotEmpty() || t == nullptr) return;
    const double fs = t->rate;
    std::vector<float> x ((size_t) t->audio.getNumSamples());
    for (size_t i = 0; i < x.size(); ++i) x[i] = t->audio.getSample (0, (int) i);
    auto band = [&] (double lo, double hi)
    {
        vs::Biquad a, b, c, d; a.setHighPass (fs, lo, 0.7); b = a; c.setLowPass (fs, std::min (hi, 0.45 * fs), 0.7); d = c;
        std::vector<float> y (x.size());
        for (size_t i = 0; i < x.size(); ++i) y[i] = d.process (c.process (b.process (a.process (x[i], 0), 0), 0), 0);
        return y;
    };
    const auto sib = band (4500, 13000), tot = band (80, 16000);
    const size_t h = (size_t) (0.01 * fs);
    std::vector<float> rat, sDb, tDb;
    for (size_t i = 0; i + h <= x.size(); i += h)
    {
        const double es = rms (sib, i, i + h), et = rms (tot, i, i + h);
        if (et < 1e-5) continue;
        rat.push_back ((float) (es * es / (et * et))); sDb.push_back ((float) db (es)); tDb.push_back ((float) db (et));
    }
    std::vector<float> loud; for (float v : tDb) loud.push_back (v);
    std::sort (loud.begin(), loud.end());
    const float vRef = loud[(size_t) (loud.size() * 0.8)];        // ~ the singing's level (80th percentile)
    std::printf ("frames %d, singing level (80th pct of 10 ms frames) %.1f dBFS\n", (int) rat.size(), vRef);
    int n3 = 0, n2 = 0, n1 = 0; std::vector<float> rel;
    for (size_t k = 0; k < rat.size(); ++k)
    {
        if (rat[k] > 0.3f) { ++n3; rel.push_back (sDb[k] - vRef); }
        if (rat[k] > 0.2f) ++n2;
        if (rat[k] > 0.1f) ++n1;
    }
    std::sort (rel.begin(), rel.end());
    std::printf ("frames with sibRatio > 0.3: %d (%.1f %%), > 0.2: %d, > 0.1: %d\n", n3, 100.0 * n3 / rat.size(), n2, n1);
    if (! rel.empty())
        std::printf ("their sibilant-band level vs the singing: median %.1f dB, 90th pct %.1f dB, max %.1f dB\n",
                     rel[rel.size() / 2], rel[(size_t) (rel.size() * 0.9)], rel.back());
    // the loudest 1 % of sibilant-band frames, whatever their ratio
    std::vector<std::pair<float, float>> bySib; for (size_t k = 0; k < rat.size(); ++k) bySib.push_back ({ sDb[k], rat[k] });
    std::sort (bySib.begin(), bySib.end());
    const auto& p99 = bySib[(size_t) (bySib.size() * 0.99)];
    std::printf ("loudest 1 %% of the sibilant band: %.1f dB vs the singing, sibRatio there %.2f\n", p99.first - vRef, p99.second);
}

// De-ess at real levels: sung notes with S sounds between them (5-10 kHz noise, 150 ms) at the levels measured
// on a real lead vocal: a typical S 21 dB below the singing, a loud one 10 dB below (1.3.7 and earlier needed an
// S within 6 dB of the singing and did nothing on real recordings).
void testDeessRealLevels()
{
    std::printf ("\n-- de-esser at real S levels --\n");
    const double fs = 48000.0;
    std::vector<Note> notes { { 0.2, 1.3, 57 }, { 1.7, 1.3, 60 }, { 3.2, 1.3, 59 }, { 4.7, 1.3, 57 } };
    auto v = voice (fs, notes, 6.2, 20, 0.25);
    const double vRms = rms (v, (size_t) (0.5 * fs), (size_t) (1.3 * fs));
    Rng rng (31);
    vs::Biquad bp1, bp2; bp1.setHighPass (fs, 5000, 0.7); bp2.setLowPass (fs, 10000, 0.7);
    const double sTimes[] { 1.52, 3.02, 4.52 };
    const double sRel[] { -21.0, -10.0, -21.0 };
    std::vector<float> in = v;
    for (int s = 0; s < 3; ++s)
    {
        std::vector<float> b ((size_t) (0.15 * fs));
        for (size_t i = 0; i < b.size(); ++i) b[i] = bp2.process (bp1.process (rng.gauss(), 0), 0) * (float) std::sin (kPi * (double) i / (double) b.size());
        const double g = vRms * std::pow (10.0, sRel[s] / 20.0) / rms (b, 0, b.size());
        for (size_t i = 0; i < b.size(); ++i) in[(size_t) (sTimes[s] * fs) + i] += (float) g * b[i];
    }
    auto runWith = [&] (float de)
    {
        Rig r (fs, false, [&] (VocalStudioAudioProcessor& p) { neutral (p); set (p, IDs::deess, de); });
        const int L = r.p->getLatencySamples();
        auto y = r.run (in, 512, L);
        return std::vector<float> (y.begin() + L, y.begin() + L + (long) in.size());
    };
    auto bandDb = [&] (const std::vector<float>& x, double t0, double t1, double lo, double hi)
    {
        vs::Biquad a, b; a.setHighPass (fs, lo, 0.7); b.setLowPass (fs, hi, 0.7);
        double e = 0; size_t n = 0;
        for (size_t i = 0; i < x.size(); ++i) { const float s = b.process (a.process (x[i], 0), 0); if (i > t0 * fs && i < t1 * fs) { e += s * s; ++n; } }
        return db (std::sqrt (e / (double) n));
    };
    const auto off = runWith (0);
    juce::String rep = "## De-esser at real S levels\n\nS sounds (5-10 kHz, 150 ms) between sung notes, at the levels measured on a real "
                       "lead vocal: typical 21 dB below the singing, loud 10 dB below.\n\n| De-ess | Typical S down | Loud S down | Vowels |\n|---|---|---|---|\n";
    for (float de : { 40.0f, 100.0f })
    {
        const auto on = runWith (de);
        const double typ = std::min (bandDb (off, 1.54, 1.65, 5000, 10000) - bandDb (on, 1.54, 1.65, 5000, 10000),
                                     bandDb (off, 4.54, 4.65, 5000, 10000) - bandDb (on, 4.54, 4.65, 5000, 10000));
        const double loud = bandDb (off, 3.04, 3.15, 5000, 10000) - bandDb (on, 3.04, 3.15, 5000, 10000);
        double vow = 0;
        for (const auto& nt : notes) vow = std::max (vow, std::abs (bandDb (on, nt.startSec + 0.2, nt.startSec + nt.durSec - 0.2, 150, 12000)
                                                                   - bandDb (off, nt.startSec + 0.2, nt.startSec + nt.durSec - 0.2, 150, 12000)));
        note ("De-ess " + juce::String ((int) de) + " %: typical S " + juce::String (typ, 1) + " dB down, loud S " + juce::String (loud, 1)
              + " dB down, vowels changed " + juce::String (vow, 2) + " dB");
        if (de < 50) { check (typ > 1.0, "De-ess 40 %: a typical S is turned down (more than 1 dB)"); check (loud > 5.0, "De-ess 40 %: a loud S is turned down more than 5 dB"); }
        else { check (typ > 6.0, "De-ess 100 %: a typical S is turned down more than 6 dB"); check (loud > 12.0, "De-ess 100 %: a loud S is turned down more than 12 dB"); }
        check (vow < 0.3, "De-ess " + juce::String ((int) de) + " %: the vowels are left alone (< 0.3 dB)");
        rep << "| " << (int) de << " % | " << juce::String (typ, 1) << " dB | " << juce::String (loud, 1) << " dB | " << juce::String (vow, 2) << " dB |\n";
    }
    report << rep << "\n";
}

// A sung line whose vowel changes from note to note (a, i, u, e: the formants move, as in real singing).
// ring > 0: one note (the 5th, an "ah") also rings: a narrow resonance (+ring dB, Q 12) at 2.8 kHz, as when a harmonic
// lands on a mic or room mode.
std::vector<float> vowelLine (double fs, double ringDb = 0.0, double vibCents = 20.0, double noteSec = 0.6, double gapSec = 0.0)
{
    const double V[4][3] { { 700, 1220, 2600 }, { 300, 2300, 3000 }, { 320, 870, 2240 }, { 500, 1900, 2500 } };
    const double midi[] { 57, 59, 60, 62, 60, 59, 57, 55 };
    const int nNotes = 8;
    const double total = 0.2 + nNotes * (noteSec + gapSec) + 0.5;
    std::vector<float> out ((size_t) (total * fs), 0.0f);
    Rng rng (13);
    for (int k = 0; k < nNotes; ++k)
    {
        Reson r[4];
        for (int j = 0; j < 3; ++j) r[j].set (V[k % 4][j], 80 + 40 * j, fs);
        r[3].set (3500, 250, fs);
        vs::Biquad ringF; ringF.setPeak (fs, 2800.0, 12.0, k == 4 ? (float) ringDb : 0.0f);
        const int s0 = (int) ((0.2 + k * (noteSec + gapSec)) * fs), len = (int) (noteSec * fs);
        double phase = 0, vib = 0, lp = 0;
        for (int i = 0; i < len; ++i)
        {
            const double t = i / fs;
            vib += 2.0 * kPi * 5.6 / fs;
            const double f0 = 440.0 * std::pow (2.0, (midi[k] - 69.0) / 12.0 + vibCents * std::clamp ((t - 0.15) / 0.3, 0.0, 1.0) * std::sin (vib) / 1200.0);
            phase += f0 / fs; if (phase >= 1.0) phase -= 1.0;
            const double op = 0.6;
            const double g = phase < op ? 0.5 * (1.0 - std::cos (kPi * phase / op)) : std::max (0.0, std::cos (kPi * (phase - op) / (2.0 * (1.0 - op))));
            const double src = (g - lp) * 8.0 + 0.02 * rng.gauss(); lp = g;
            double y = r[0].proc (src) + 0.6 * r[1].proc (src) + 0.35 * r[2].proc (src) + 0.2 * r[3].proc (src);
            const double env = std::min ({ 1.0, t / 0.03, (noteSec - t) / (gapSec > 0 ? 0.08 : 0.03) });
            out[(size_t) (s0 + i)] += ringF.process ((float) (0.25 * std::max (0.0, env) * y), 0);
        }
    }
    return out;
}

// 1/3-octave band levels (dB) per 20 ms frame
std::vector<std::vector<float>> thirdOctaves (const std::vector<float>& x, double fs, const std::vector<double>& centers)
{
    const int hop = (int) (0.02 * fs), frames = (int) x.size() / hop;
    std::vector<std::vector<float>> lv (centers.size(), std::vector<float> ((size_t) frames));
    for (size_t b = 0; b < centers.size(); ++b)
    {
        vs::Biquad h1, h2, l1, l2;
        h1.setHighPass (fs, centers[b] / std::pow (2.0, 1.0 / 6.0), 0.7); h2 = h1;
        l1.setLowPass (fs, centers[b] * std::pow (2.0, 1.0 / 6.0), 0.7); l2 = l1;
        double e = 0; int k = 0, f = 0;
        for (int i = 0; i < frames * hop; ++i)
        {
            const float s = l2.process (l1.process (h2.process (h1.process (x[(size_t) i], 0), 0), 0), 0);
            e += (double) s * s;
            if (++k == hop) { lv[b][(size_t) f++] = (float) (10.0 * std::log10 (e / hop + 1e-20)); e = 0; k = 0; }
        }
    }
    return lv;
}

// --diag-res [freq]: the Resonance detector's view of vowelLine (fs, 12) at one frequency: per frame, the narrow
// (+-1/12 oct) and 1-octave power averages and their difference (raw), every 4th frame.
void diagnoseResonance (double freq)
{
    const double fs = 48000.0;
    const auto x = vowelLine (fs, 12.0);
    const int N = 2048, hop = 512, nb = N / 2 + 1;
    vs::Fft fft; fft.prepare (N);
    std::vector<float> fr ((size_t) N); std::vector<std::complex<float>> X ((size_t) nb);
    std::vector<double> pre ((size_t) nb + 1);
    const int k = (int) std::lround (freq / (fs / N));
    auto win = [&] (double f) { return (int) std::lround (k * f); };
    const int lo3 = std::min (k - 1, win (std::pow (2.0, -1.0 / 12))), hi3 = std::max (k + 1, win (std::pow (2.0, 1.0 / 12)));
    const int lo4 = win (std::pow (2.0, -0.5)), hi4 = win (std::pow (2.0, 0.5));
    for (size_t s = 0; s + (size_t) N < x.size(); s += (size_t) hop)
    {
        for (int i = 0; i < N; ++i) fr[(size_t) i] = x[s + (size_t) i] * (float) std::sqrt (0.5 - 0.5 * std::cos (2 * kPi * i / N));
        fft.forwardReal (fr.data(), X.data());
        pre[0] = 0; for (int j = 0; j < nb; ++j) pre[(size_t) j + 1] = pre[(size_t) j] + std::norm (X[(size_t) j]);
        auto avg = [&] (int lo, int hi) { return 10.0 * std::log10 ((pre[(size_t) hi + 1] - pre[(size_t) lo]) / (hi - lo + 1) + 1e-20); };
        const double s1 = avg (lo3, hi3), s2 = avg (lo4, hi4);
        if ((s / hop) % 4 == 0) std::printf ("%6.2f s  narrow %6.1f  octave %6.1f  raw %+5.1f\n", (s + N / 2) / fs, s1, s2, s1 - s2);
    }
}

// De-room: a sung line in a room (the plugin's own room reverb, 0.7 s, 6 dB below the voice). It must take the
// room off between notes, and not warble: its gain may not flutter from one moment to the next on a held note.
void testDeroom()
{
    std::printf ("\n-- de-room: takes the room off, without warble --\n");
    const double fs = 48000.0;
    auto dry = vowelLine (fs, 0.0, 30.0, 1.0, 0.5);      // held notes with vibrato, gaps between them
    std::vector<float> wl = dry, wr = dry, inL = dry, inR = dry;
    vs::FdnReverb room; room.prepare (fs); room.setVoicing (0.45f, 0.3);
    room.setParams (0.3f, 0.7f, 5.0f, 6000.0f, 150.0f, 1.0f, true, 0.0f);
    room.process (wl.data(), wr.data(), (int) wl.size());
    std::vector<float> in (dry.size());
    for (size_t i = 0; i < dry.size(); ++i) in[i] = dry[i] + 0.5f * (wl[i] - dry[i]);
    auto runWith = [&] (float amt)
    {
        Rig r (fs, false, [&] (VocalStudioAudioProcessor& p) { neutral (p); set (p, IDs::deroom, amt); });
        const int L = r.p->getLatencySamples();
        auto y = r.run (in, 512, L);
        return std::vector<float> (y.begin() + L, y.begin() + L + (long) in.size());
    };
    const std::vector<double> centers { 630, 800, 1000, 1250, 1600, 2000, 2500, 3150, 4000, 5000 };
    const auto off = runWith (0);
    const auto lOff = thirdOctaves (off, fs, centers);
    juce::String rep = "## De-room\n\nA sung line with steady notes and gaps, in the plugin's own room reverb (0.7 s, 6 dB below the voice). "
                       "Room tail = level 0.1-0.4 s after each note, down vs De-room 0. Warble = how much the gain flutters on a held note "
                       "(mean over 1/3-octave bands 630 Hz-5 kHz of the standard deviation, over 20 ms steps, of the output against De-room 0).\n\n"
                       "| De-room | Room tail down | Held notes | Warble |\n|---|---|---|---|\n";
    for (float amt : { 30.0f, 60.0f, 100.0f })
    {
        const auto on = runWith (amt);
        const auto lOn = thirdOctaves (on, fs, centers);
        double tail = 0, held = 0, warble = 0; int nt = 0, nw = 0;
        for (int k = 0; k < 8; ++k)
        {
            const double t0 = 0.2 + k * 1.5, t1 = t0 + 1.0;
            tail += db (rms (off, (size_t) ((t1 + 0.1) * fs), (size_t) ((t1 + 0.4) * fs))) - db (rms (on, (size_t) ((t1 + 0.1) * fs), (size_t) ((t1 + 0.4) * fs)));
            held += db (rms (off, (size_t) ((t0 + 0.3) * fs), (size_t) ((t1 - 0.1) * fs))) - db (rms (on, (size_t) ((t0 + 0.3) * fs), (size_t) ((t1 - 0.1) * fs)));
            ++nt;
            for (size_t b = 0; b < centers.size(); ++b)
            {
                std::vector<double> d;
                for (int f = (int) ((t0 + 0.3) / 0.02); f < (int) ((t1 - 0.1) / 0.02); ++f) d.push_back (lOn[b][(size_t) f] - lOff[b][(size_t) f]);
                double m = 0; for (double v : d) m += v; m /= (double) d.size();
                double s = 0; for (double v : d) s += (v - m) * (v - m);
                warble += std::sqrt (s / (double) d.size()); ++nw;
            }
        }
        tail /= nt; held /= nt; warble /= nw;
        note ("De-room " + juce::String ((int) amt) + " %: room tail " + juce::String (tail, 1) + " dB down, held notes " + juce::String (held, 1)
              + " dB down, warble " + juce::String (warble, 2) + " dB");
        check (tail > amt * 0.06, "De-room " + juce::String ((int) amt) + " %: the room tail between notes is turned down (more than " + juce::String (amt * 0.06, 1) + " dB)");
        check (warble < 0.45, "De-room " + juce::String ((int) amt) + " %: no warble on held notes (gain flutter under 0.45 dB; 1.3.8 at 100 %: 0.84)");
        check (held < 2.5, "De-room " + juce::String ((int) amt) + " %: held notes keep their level (within 2.5 dB)");
        rep << "| " << (int) amt << " % | " << juce::String (tail, 1) << " dB | " << juce::String (held, 1) << " dB | " << juce::String (warble, 2) << " dB |\n";
    }
    report << rep << "\n";
}

// Resonance: a sung line with changing vowels must come through untouched (no mud, at any setting); one note that
// rings (a narrow +12 dB peak at 2.8 kHz) is tamed there.
void testResonance()
{
    std::printf ("\n-- resonance: tames a ringing peak, leaves the vowels alone --\n");
    const double fs = 48000.0;
    const auto clean = vowelLine (fs), ringing = vowelLine (fs, 12.0);
    auto runWith = [&] (const std::vector<float>& in, float amt)
    {
        Rig r (fs, false, [&] (VocalStudioAudioProcessor& p) { neutral (p); set (p, IDs::resonance, amt); });
        const int L = r.p->getLatencySamples();
        auto y = r.run (in, 512, L);
        return std::vector<float> (y.begin() + L, y.begin() + L + (long) in.size());
    };
    const std::vector<double> centers { 250, 315, 400, 500, 630, 800, 1000, 1250, 1600, 2000, 2500, 3150, 4000, 5000, 6300 };
    const auto cOff = runWith (clean, 0), rOff = runWith (ringing, 0);
    const auto bcOff = thirdOctaves (cOff, fs, centers);
    juce::String rep = "## Resonance\n\nA sung line whose vowel changes every note (no resonance), and the same line with one note ringing "
                       "(a narrow +12 dB peak at 2.8 kHz). Voice change = largest 1/3-octave band change, averaged over the line.\n\n"
                       "| Resonance | Overall level, clean line | Largest band change, clean line | Ringing peak down |\n|---|---|---|---|\n";
    const double n3a = 0.2 + 4 * 0.6 + 0.1, n3b = n3a + 0.4;
    for (float amt : { 40.0f, 100.0f })
    {
        const auto cOn = runWith (clean, amt), rOn = runWith (ringing, amt);
        const auto bcOn = thirdOctaves (cOn, fs, centers);
        const double lvl = db (rms (cOn, (size_t) (0.3 * fs), (size_t) (5.0 * fs))) - db (rms (cOff, (size_t) (0.3 * fs), (size_t) (5.0 * fs)));
        double worst = 0;
        for (size_t b = 0; b < centers.size(); ++b)
        {
            double eOn = 0, eOff = 0;
            for (int f = 15; f < 250; ++f) { eOn += std::pow (10.0, bcOn[b][(size_t) f] / 10.0); eOff += std::pow (10.0, bcOff[b][(size_t) f] / 10.0); }
            worst = std::max (worst, std::abs (10.0 * std::log10 (eOn / eOff)));
        }
        auto band = [&] (const std::vector<float>& x)
        {
            vs::Biquad p; p.setPeak (fs, 2800.0, 12.0, 0.0f);
            vs::Biquad a, b; a.setHighPass (fs, 2600, 0.7); b.setLowPass (fs, 3000, 0.7);
            double e = 0; size_t n = 0;
            for (size_t i = 0; i < x.size(); ++i) { const float s = b.process (a.process (x[i], 0), 0); if (i > n3a * fs && i < n3b * fs) { e += s * s; ++n; } }
            return db (std::sqrt (e / (double) n));
        };
        const double ring = band (rOff) - band (rOn);
        note ("Resonance " + juce::String ((int) amt) + " %: clean line overall " + juce::String (lvl, 2) + " dB, largest band change "
              + juce::String (worst, 2) + " dB; ringing peak " + juce::String (ring, 1) + " dB down");
        const double maxBand = amt < 50 ? 1.5 : 2.0;     // 1.3.8: 2.5 / 4.2 dB, and 2.1 / 3.4 dB off overall
        check (std::abs (lvl) < 0.3 && worst < maxBand, "Resonance " + juce::String ((int) amt) + " %: a voice with changing vowels keeps its level (< 0.3 dB) and its tone (every band < " + juce::String (maxBand, 1) + " dB)");
        check (ring > (amt < 50 ? 1.5 : 2.5), "Resonance " + juce::String ((int) amt) + " %: a ringing peak is turned down (more than " + juce::String (amt < 50 ? 1.5 : 2.5, 1) + " dB)");
        rep << "| " << (int) amt << " % | " << juce::String (lvl, 2) << " dB | " << juce::String (worst, 2) << " dB | " << juce::String (ring, 1) << " dB |\n";
    }
    report << rep << "\n";
}

void testDenoise()
{
    std::printf ("\n-- denoise (speech from Windows text-to-speech + pink noise) --\n");
    auto clean = loadSpeech (48000.0);
    if (clean.empty()) { note ("test-output/speech48.wav not found - skipped"); return; }
    const double fs = 48000.0;
    clean.resize (std::min (clean.size(), (size_t) (8 * fs)));
    auto nz = noise (fs, clean.size() / fs + 0.1, 0.01, 4321);
    std::vector<float> noisy (clean.size());
    for (size_t i = 0; i < noisy.size(); ++i) noisy[i] = clean[i] + nz[i];
    const auto cleanRef = rumbled (clean, fs);
    report << "## Noise removal\n\nSpeech with pink noise (input SNR measured below), Denoise 100 %, all else neutral:\n\n| Mode | SNR in | SNR out |\n|---|---|---|\n";
    for (bool track : { false, true })
    {
        Rig r (fs, track, [] (VocalStudioAudioProcessor& p) { neutral (p); set (p, IDs::denoise, 100); });
        const int L = r.p->getLatencySamples();
        auto y = r.run (noisy, 512, L);
        std::vector<float> out (y.begin() + L, y.begin() + L + (long) noisy.size());
        auto snr = [&] (const std::vector<float>& x)
        {
            double s = 0, e = 0;
            const auto& ref = (&x == &noisy) ? clean : cleanRef;
            for (size_t i = (size_t) fs; i < clean.size(); ++i) { s += (double) ref[i] * ref[i]; e += (x[i] - ref[i]) * (x[i] - ref[i]); }
            return 10 * std::log10 (s / e);
        };
        const juce::String m = track ? "Track (spectral)" : "Mix (neural)";
        note (m + ": SNR " + juce::String (snr (noisy), 1) + " -> " + juce::String (snr (out), 1) + " dB");
        check (snr (out) > snr (noisy) + (track ? 2.0 : 6.0), m + " denoiser improves SNR");
        report << "| " << m << " | " << juce::String (snr (noisy), 1) << " dB | " << juce::String (snr (out), 1) << " dB |\n";
    }
    report << "\n";
}

void testSustainedNote()
{
    std::printf ("\n-- a long, steady sung note survives the cleanup --\n");
    const double fs = 48000.0;
    // 0.5 s room tone, then a 4 s steady note (synthetic voice, light vibrato)
    auto v = voice (fs, { { 0.5, 4.0, 64 } }, 5.0, 10, 2.0);
    auto rt = noise (fs, 5.0, 0.0003, 11);
    for (size_t i = 0; i < v.size(); ++i) v[i] += rt[i];
    const double inDb = db (rms (v, (size_t) (2.0 * fs), (size_t) (4.0 * fs)));
    auto lossWith = [&] (const juce::String& name, std::function<void (VocalStudioAudioProcessor&)> setup)
    {
        Rig r (fs, false, setup);
        const int L = r.p->getLatencySamples();
        auto y = r.run (v, 512, L);
        const double outDb = db (rms (y, (size_t) (2.0 * fs) + (size_t) L, (size_t) (4.0 * fs) + (size_t) L));
        note (name + ": " + juce::String (outDb - inDb, 1) + " dB");
        return outDb - inDb;
    };
    const double dn = lossWith ("Denoise 100 % only", [] (VocalStudioAudioProcessor& p) { neutral (p); set (p, IDs::denoise, 100); });
    lossWith ("Resonance only", [] (VocalStudioAudioProcessor& p) { neutral (p); set (p, IDs::resonance, 40); });
    lossWith ("Smooth only", [] (VocalStudioAudioProcessor& p) { neutral (p); set (p, IDs::smooth, 30); });
    lossWith ("Compress only", [] (VocalStudioAudioProcessor& p) { neutral (p); set (p, IDs::comp, 40); });
    lossWith ("Rider only", [] (VocalStudioAudioProcessor& p) { neutral (p); set (p, IDs::rider, 4); });
    const double all = lossWith ("Defaults (Natural Polish)", {});
    // Track mode: the classic noise reduction (minimum statistics) would learn the note as noise
    auto lossTrack = [&] (const juce::String& name, std::function<void (VocalStudioAudioProcessor&)> setup)
    {
        Rig r (fs, true, setup);
        const int L = r.p->getLatencySamples();
        auto y = r.run (v, 512, L);
        const double outDb = db (rms (y, (size_t) (2.0 * fs) + (size_t) L, (size_t) (4.0 * fs) + (size_t) L));
        note (name + ": " + juce::String (outDb - inDb, 1) + " dB");
        return outDb - inDb;
    };
    const double tdn = lossTrack ("Track mode, Denoise 100 % only", [] (VocalStudioAudioProcessor& p) { neutral (p); set (p, IDs::denoise, 100); });
    const double tall = lossTrack ("Track mode, defaults", {});
    check (dn > -6.5, "the neural denoiser takes no more than 6 dB off a loud sustained note");
    check (all > -9.0, "the default chain keeps a sustained note within 9 dB");
    check (tdn > -4.0, "Track mode's noise reduction takes no more than 4 dB off a sustained note");
    check (tall > -9.0, "the default chain in Track mode keeps a sustained note within 9 dB");
    report << "## Sustained note\n\nA 4 s steady note after half a second of room tone: Denoise 100 % alone changes it by " << juce::String (dn, 1)
           << " dB (Track mode " << juce::String (tdn, 1) << " dB), the whole default chain by " << juce::String (all, 1)
           << " dB (Track mode " << juce::String (tall, 1) << " dB).\n\n";
}

// Things that must come back: pitch correction steady in noise, the dynamics following a lasting
// level drop, and the pitch corrector's output lining up with an untouched copy again after its
// settings moved and came back.
void testRecovery()
{
    std::printf ("\n-- steady in noise, and back to normal after changes --\n");
    const double fs = 48000.0;
    auto peakHz = [&] (const std::vector<float>& y, double t0)
    {
        const int N = 32768;
        vs::Fft fft; fft.prepare (N);
        std::vector<float> fr ((size_t) N); std::vector<std::complex<float>> X ((size_t) N / 2 + 1);
        for (int i = 0; i < N; ++i) fr[(size_t) i] = y[(size_t) (t0 * fs) + (size_t) i] * (float) (0.5 - 0.5 * std::cos (2 * kPi * i / N));
        fft.forwardReal (fr.data(), X.data());
        int best = 0; double bv = 0;
        for (int k = (int) (900.0 * N / fs); k < (int) (1100.0 * N / fs); ++k) if (std::abs (X[(size_t) k]) > bv) { bv = std::abs (X[(size_t) k]); best = k; }
        const double l = std::log (std::abs (X[(size_t) best - 1]) + 1e-20), c = std::log (bv + 1e-20), r = std::log (std::abs (X[(size_t) best + 1]) + 1e-20);
        return (best + 0.5 * (l - r) / (l - 2 * c + r)) * fs / N;
    };
    auto corrector = [&] (const std::vector<float>& x, std::function<float (int)> tolAt, int64_t* pulled = nullptr)
    {
        vs::PitchCorrector pc; pc.prepare (fs, 512, 100.0);
        vs::PitchCorrector::Params pp; pp.strength = 0.7f; pp.speed = 0.35f;
        pc.setEnabled (true);
        std::vector<float> y (x);
        for (int s = 0; s < (int) y.size(); s += 512)
        {
            pp.toleranceCents = tolAt (s);
            pc.setParams (pp);
            pc.process (&y[(size_t) s], std::min (512, (int) y.size() - s));
        }
        if (pulled) *pulled = pc.statPulled;
        return y;
    };
    // a 999.76 Hz tone (20.9 cents sharp of B5) with pink noise 15 dB down: 70 % of (20.9 - 8) cents off
    {
        const int n = (int) (8 * fs);
        auto x = noise (fs, 8.0, 0.03, 21);
        for (int i = 0; i < n; ++i) x[(size_t) i] += 0.25f * (float) std::sin (2 * kPi * 999.76 * i / fs);
        auto y = corrector (x, [] (int) { return 8.0f; });
        const double want = 999.76 * std::pow (2.0, -0.7 * (20.89 - 8.0) / 1200.0);
        double worst = 0;
        for (double t : { 2.0, 3.5, 5.0, 6.5 }) worst = std::max (worst, std::abs (1200.0 * std::log2 (peakHz (y, t) / want)));
        note ("tone in noise: corrected pitch within " + juce::String (worst, 1) + " cents of the target");
        check (worst < 3.0, "pitch correction holds a tone in noise (15 dB down) within 3 cents of its target");
    }
    // a clean tone; Tolerance at 50 cents (no correction) for 2 s, then back
    {
        const int n = (int) (11 * fs);
        std::vector<float> x ((size_t) n);
        for (int i = 0; i < n; ++i) x[(size_t) i] = 0.25f * (float) std::sin (2 * kPi * 999.76 * i / fs);
        auto a = corrector (x, [] (int) { return 8.0f; });
        auto b = corrector (x, [&] (int s) { return s >= (int) (3 * fs) && s < (int) (5 * fs) ? 50.0f : 8.0f; });
        double e = 0, ea = 0;
        for (size_t i = (size_t) (9 * fs); i < (size_t) (10 * fs); ++i) { const double d = (double) b[i] - a[i]; e += d * d; ea += (double) a[i] * a[i]; }
        const double nullDb = 10 * std::log10 ((e + 1e-30) / (ea + 1e-30));
        note ("tolerance 50 cents for 2 s and back: null against an untouched copy 4 s later " + juce::String (nullDb, 1) + " dB");
        check (nullDb < -60.0, "after a pitch setting returns, a steady tone lines up with an untouched copy again");
    }
    // a sung voice (vibrato) never triggers the grid drift
    {
        auto v = voice (fs, { { 0.0, 2.0, 57.3 }, { 2.2, 2.2, 63.75 } }, 4.5, 25.0);
        int64_t pulled = 0;
        corrector (v, [] (int) { return 8.0f; }, &pulled);
        check (pulled == 0, "the grid drift leaves a sung voice (vibrato) alone");
    }
    // tones far above any sung note (30 cents off a note, so a correction would show) pass untouched
    {
        vs::PitchCorrector probe; probe.prepare (fs, 512, 100.0);
        const int L = probe.getLatency();
        double worst = -400;
        for (double hz : { 1500.0, 3000.0, 6000.0, 10000.0 })
        {
            const int n = (int) (4 * fs);
            std::vector<float> x ((size_t) n);
            const double f = hz * std::pow (2.0, 30.0 / 1200.0);
            for (int i = 0; i < n; ++i) x[(size_t) i] = 0.25f * (float) std::sin (2 * kPi * f * i / fs);
            auto y = corrector (x, [] (int) { return 0.0f; });
            double e = 0, ea = 0;
            for (int i = (int) fs; i < n; ++i) { const double d = (double) y[(size_t) i] - x[(size_t) (i - L)]; e += d * d; ea += (double) x[(size_t) i] * x[(size_t) i]; }
            const double nl = 10 * std::log10 ((e + 1e-30) / (ea + 1e-30));
            if (nl > -100.0) note ("  " + juce::String (hz, 0) + " Hz: null " + juce::String (nl, 1) + " dB");
            worst = std::max (worst, nl);
        }
        note ("tones at 1.5, 3, 6 and 10 kHz: worst null against the input " + juce::String (worst, 1) + " dB");
        check (worst < -100.0, "pitch correction leaves tones above the singing range alone");
    }
    // compressor and rider: 6 s loud, then 20 dB quieter for good; vs only the quieter part
    {
        auto loud = noise (fs, 16.0, 0.1, 31);
        std::vector<float> drop (loud), quiet (loud);
        for (size_t i = 0; i < loud.size(); ++i) { quiet[i] *= 0.1f; if (i >= (size_t) (6 * fs)) drop[i] *= 0.1f; }
        vs::VocalCompressor c1, c2; c1.prepare (fs); c2.prepare (fs); c1.setAmount (0.4f); c2.setAmount (0.4f); c1.reset(); c2.reset();
        vs::Rider r1, r2; r1.prepare (fs); r2.prepare (fs); r1.setRange (4); r2.setRange (4);
        std::vector<float> yc1 (drop), yc2 (quiet), yr1 (drop), yr2 (quiet);
        for (size_t s = 0; s < drop.size(); s += 512)
        {
            const int m = (int) std::min<size_t> (512, drop.size() - s);
            c1.process (&yc1[s], m); c2.process (&yc2[s], m); r1.process (&yr1[s], m); r2.process (&yr2[s], m);
        }
        const size_t a0 = (size_t) (14 * fs), a1 = (size_t) (16 * fs);
        const double dc = db (rms (yc1, a0, a1)) - db (rms (yc2, a0, a1)), dr = db (rms (yr1, a0, a1)) - db (rms (yr2, a0, a1));
        note ("after a lasting 20 dB drop: compressor " + juce::String (dc, 2) + " dB, rider " + juce::String (dr, 2) + " dB from a copy that only heard the quiet part");
        check (std::abs (dc) < 1.0 && std::abs (dr) < 1.0, "compressor and rider follow a lasting level drop");
    }
    // the first phrase after room tone (which the denoiser cleans to near silence) must not be
    // squashed by dynamics that learned the cleaned room tone as the voice's level
    {
        auto phrase = voice (fs, { { 0.0, 3.0, 62 } }, 3.0, 25, 6.0);    // about -15 dBFS RMS
        auto room = noise (fs, 8.0, 0.03, 17);                             // -30 dBFS
        std::vector<float> withRoom (room), withSilence (room.size(), 0.0f);
        withRoom.insert (withRoom.end(), phrase.begin(), phrase.end());
        withSilence.insert (withSilence.end(), phrase.begin(), phrase.end());
        auto render = [&] (const std::vector<float>& x)
        {
            Rig r (fs, true, [] (VocalStudioAudioProcessor& p) { set (p, IDs::pitchOn, 0); set (p, IDs::revType, 0); });
            const int L = r.p->getLatencySamples();
            auto y = r.run (x, 512, L);
            return db (rms (y, (size_t) (8.5 * fs) + (size_t) L, (size_t) (10.5 * fs) + (size_t) L));
        };
        const double diffDb = render (withRoom) - render (withSilence);
        note ("first phrase after 8 s of room tone vs after silence (Track mode, Denoise 60 %): " + juce::String (diffDb, 1) + " dB");
        check (diffDb > -3.0, "the first phrase after room tone isn't squashed");
    }
}

//==============================================================================
// THE_LAB's own kinds of signals (steady tone, sweep, noise), at the default settings.
void testLabSignals()
{
    std::printf ("\n-- THE_LAB-style signals at default settings --\n");
    const double fs = 48000.0;
    const int n = (int) (6 * fs);
    // a) steady 999.76 Hz tone at -6 dBFS: level kept, no DC, same twice
    {
        std::vector<float> tone ((size_t) n);
        for (int i = 0; i < n; ++i) tone[(size_t) i] = 0.5f * (float) std::sin (2 * kPi * 999.76 * i / fs);
        auto runOnce = [&] (float denoise)
        {
            Rig r (fs, false, [denoise] (VocalStudioAudioProcessor& p) { set (p, IDs::denoise, denoise); });
            const int L = r.p->getLatencySamples(); auto y = r.run (tone, 512, L);
            return std::vector<float> (y.begin() + L, y.end());
        };
        auto y1 = runOnce (60), y2 = runOnce (60), y0 = runOnce (0);
        double mean = 0; for (int i = (int) (3 * fs); i < (int) (5 * fs); ++i) mean += y1[(size_t) i];
        mean /= 2 * fs;
        const double lv = db (rms (y1, (size_t) (3 * fs), (size_t) (5 * fs))) - db (rms (tone, 0, tone.size()));
        const double lv0 = db (rms (y0, (size_t) (3 * fs), (size_t) (5 * fs))) - db (rms (tone, 0, tone.size()));
        const double dc = db (std::abs (mean)) - db (rms (y1, (size_t) (3 * fs), (size_t) (5 * fs)) + 1e-12);
        double diff = 0; for (size_t i = 0; i < y1.size(); ++i) diff = std::max (diff, (double) std::abs (y1[i] - y2[i]));
        note ("1 kHz tone: level " + juce::String (lv0, 1) + " dB with Denoise 0, " + juce::String (lv, 1) + " dB at the default Denoise 60 % (a constant tone is noise to the denoiser), DC "
              + juce::String (dc, 1) + " dB re tone, run-to-run " + juce::String (db (diff), 1) + " dBFS");
        check (lv0 > -6.0, "with Denoise off, a steady tone keeps its level (within 6 dB)");
        check (dc < -60.0 || lv < -20.0, "no DC offset on a steady tone");
        check (diff == 0.0, "same output on every run");
        report << "## THE_LAB-style signals (default settings)" << juce::newLine << juce::newLine
               << "- Steady 999.76 Hz tone at -6 dBFS: level " << juce::String (lv0, 1) << " dB with Denoise at 0 (pitch correction pulls it toward B5); at the default Denoise 60 % "
               << juce::String (lv, 1) << " dB, because the denoiser removes constant tones (hum, buzz, whine) as noise. DC "
               << juce::String (dc, 1) << " dB re the tone, two runs identical: " << (diff == 0.0 ? "yes" : "no") << "." << juce::newLine;
    }
    // b) polarity on a sine sweep
    {
        std::vector<float> sw ((size_t) n);
        double ph = 0;
        for (int i = 0; i < n; ++i)
        {
            const double f = 20.0 * std::pow (1000.0, (double) i / n);
            ph += 2 * kPi * f / fs;
            sw[(size_t) i] = 0.25f * (float) std::sin (ph);
        }
        for (bool neut : { false, true })
        {
            Rig r (fs, false, neut ? std::function<void (VocalStudioAudioProcessor&)> (neutral) : std::function<void (VocalStudioAudioProcessor&)> {});
            const int L = r.p->getLatencySamples();
            auto y = r.run (sw, 512, L);
            double c = 0, e1 = 0, e2 = 0;
            for (int i = (int) fs; i < n; ++i) { c += (double) sw[(size_t) i] * y[(size_t) (i + L)]; e1 += (double) sw[(size_t) i] * sw[(size_t) i]; e2 += (double) y[(size_t) (i + L)] * y[(size_t) (i + L)]; }
            const double corr = c / std::sqrt (e1 * e2 + 1e-30);
            note (juce::String (neut ? "neutral" : "defaults") + ": sweep correlation with the input " + juce::String (corr, 3));
            check (corr > 0.3, juce::String (neut ? "neutral" : "default") + " settings keep the polarity");
            report << "- Sine sweep 20 Hz - 20 kHz, " << (neut ? "neutral" : "default") << " settings: correlation with the input " << juce::String (corr, 2) << " (positive = polarity kept)." << juce::newLine;
        }
    }
    // c) rumble filter excursion (Track mode, pitch off): the sound comes back afterwards
    {
        const int n2 = (int) (12 * fs);
        auto x = noise (fs, 12.0, 0.03, 21);
        for (int i = 0; i < n2; ++i) x[(size_t) i] += 0.25f * (float) std::sin (2 * kPi * 999.76 * i / fs);
        auto setup = [] (VocalStudioAudioProcessor& p) { set (p, IDs::pitchOn, 0); };
        Rig ref (fs, true, setup);
        auto a = ref.run (x);
        Rig r (fs, true, setup);
        auto b = r.run (x, 512, 0, nullptr, [&] (int64_t s)
        {
            if (s == (int64_t) (1 * fs) / 512 * 512) set (*r.p, IDs::rumble, 20);
            if (s == (int64_t) (2 * fs) / 512 * 512) set (*r.p, IDs::rumble, 300);
            if (s == (int64_t) (3 * fs) / 512 * 512) set (*r.p, IDs::rumble, 80);
        });
        auto levelAt = [&] (double t0, double t1) { return db (rms (b, (size_t) (t0 * fs), (size_t) (t1 * fs))) - db (rms (a, (size_t) (t0 * fs), (size_t) (t1 * fs))); };
        const double lv2 = levelAt (5.0, 6.0), lv7 = levelAt (10.0, 12.0);
        note ("Rumble 80 -> 20 -> 300 -> 80 Hz (Track mode, all adaptive stages on): level " + juce::String (lv2, 2) + " dB off 2 s after it's back, "
              + juce::String (lv7, 2) + " dB off 7-9 s after");
        check (std::abs (lv2) < 3.0 && std::abs (lv7) < 1.5, "Rumble Filter recovers after its extremes (within 3 dB at once, 1.5 dB once the adaptive stages settle)");
        report << "- Rumble Filter 80 -> 20 -> 300 -> 80 Hz on noise + tone (Track mode, defaults): level " << juce::String (lv2, 2) << " dB off 2 s after it returns, "
               << juce::String (lv7, 2) << " dB off 7-9 s after (the denoiser's noise estimate, the rider and the compressor relearn the level)." << juce::newLine;
    }
    // d) pink noise response, 96 vs 48 kHz (third octaves, 100 Hz - 10 kHz)
    {
        auto bands = [] (double rate)
        {
            const int len = (int) (8 * rate);
            auto x = noise (rate, 8.0, 0.05, 31);
            Rig r (rate);
            const int L = r.p->getLatencySamples();
            auto y = r.run (x, 512, L);
            std::vector<double> out;
            for (double fc = 100; fc <= 10000; fc *= std::pow (2.0, 1.0 / 3.0))
            {
                vs::Biquad a, b, c, d; a.setHighPass (rate, fc / 1.12, 0.7); b = a; c.setLowPass (rate, fc * 1.12, 0.7); d = c;
                vs::Biquad a2 = a, b2 = a, c2 = c, d2 = c;
                double ei = 0, eo = 0;
                for (int i = (int) (3 * rate); i < len; ++i)
                {
                    const float vi = d.process (c.process (b.process (a.process (x[(size_t) i], 0), 0), 0), 0);
                    const float vo = d2.process (c2.process (b2.process (a2.process (y[(size_t) (i + L)], 0), 0), 0), 0);
                    ei += vi * vi; eo += vo * vo;
                }
                out.push_back (10 * std::log10 ((eo + 1e-20) / (ei + 1e-20)));
            }
            return out;
        };
        auto r48 = bands (48000.0), r96 = bands (96000.0);
        double worst = 0; int wi = 0;
        for (size_t i = 0; i < r48.size(); ++i) if (std::abs (r48[i] - r96[i]) > worst) { worst = std::abs (r48[i] - r96[i]); wi = (int) i; }
        note ("pink noise, 96 vs 48 kHz: worst band difference " + juce::String (worst, 2) + " dB at " + juce::String ((int) (100 * std::pow (2.0, wi / 3.0))) + " Hz");
        check (worst < 1.0, "same response on noise at 96 kHz as at 48 kHz");
        report << "- Pink noise, third octaves 100 Hz - 10 kHz: 96 kHz vs 48 kHz worst difference " << juce::String (worst, 2) << " dB." << juce::newLine << juce::newLine;
    }
}

// --diag: which stage does what to a steady tone and a sweep (from neutral, one stage on at a time)
void diagnose()
{
    const double fs = 48000.0;
    const int n = (int) (6 * fs);
    std::vector<float> tone ((size_t) n), sw ((size_t) n);
    double ph = 0;
    for (int i = 0; i < n; ++i)
    {
        tone[(size_t) i] = 0.5f * (float) std::sin (2 * kPi * 999.76 * i / fs);
        ph += 2 * kPi * 20.0 * std::pow (1000.0, (double) i / n) / fs;
        sw[(size_t) i] = 0.25f * (float) std::sin (ph);
    }
    std::vector<std::pair<juce::String, std::vector<std::pair<const char*, double>>>> cases {
        { "neutral", {} }, { "denoise 60", { { IDs::denoise, 60 } } }, { "deplosive 50", { { IDs::deplosive, 50 } } },
        { "pitch 70", { { IDs::pitchOn, 1 } } }, { "resonance 40", { { IDs::resonance, 40 } } }, { "smooth 30", { { IDs::smooth, 30 } } },
        { "deess 40", { { IDs::deess, 40 } } }, { "air 1.5", { { IDs::air, 1.5f } } }, { "rider 4", { { IDs::rider, 4 } } },
        { "comp 40", { { IDs::comp, 40 } } }, { "plate 18", { { IDs::revType, 1 } } }, { "rumble 80", { { IDs::rumble, 80 } } } };
    for (auto& [name, vals] : cases)
    {
        auto setup = [&vals] (VocalStudioAudioProcessor& p) { neutral (p); for (auto& [id, v] : vals) set (p, id, (float) v); };
        Rig r1 (fs, false, setup); const int L = r1.p->getLatencySamples();
        auto y = r1.run (tone, 512, L);
        double mean = 0; for (int i = (int) (3 * fs); i < (int) (5 * fs); ++i) mean += y[(size_t) (i + L)];
        mean /= 2 * fs;
        const double r = rms (y, (size_t) (3 * fs) + (size_t) L, (size_t) (5 * fs) + (size_t) L);
        Rig r2 (fs, false, setup);
        auto z = r2.run (sw, 512, L);
        double c = 0, e1 = 0, e2 = 0;
        for (int i = (int) fs; i < n; ++i) { c += (double) sw[(size_t) i] * z[(size_t) (i + L)]; e1 += (double) sw[(size_t) i] * sw[(size_t) i]; e2 += (double) z[(size_t) (i + L)] * z[(size_t) (i + L)]; }
        std::printf ("%-14s tone %6.1f dB  DC %6.1f dB  sweep corr %6.3f\n", name.toRawUTF8(), db (r) - db (0.5 / std::sqrt (2.0)),
                     db (std::abs (mean)) - db (r), c / std::sqrt (e1 * e2 + 1e-30));
    }
}

void diagnoseRumble()
{
    const double fs = 48000.0;
    const int n = (int) (6 * fs);
    auto x = noise (fs, 6.0, 0.03, 21);
    for (int i = 0; i < n; ++i) x[(size_t) i] += 0.25f * (float) std::sin (2 * kPi * 999.76 * i / fs);
    std::vector<std::pair<juce::String, std::vector<std::pair<const char*, double>>>> cases {
        { "neutral", {} }, { "denoise 60", { { IDs::denoise, 60 } } }, { "resonance 40", { { IDs::resonance, 40 } } },
        { "smooth 30", { { IDs::smooth, 30 } } }, { "deess 40", { { IDs::deess, 40 } } }, { "rider 4", { { IDs::rider, 4 } } },
        { "comp 40", { { IDs::comp, 40 } } }, { "plate 18", { { IDs::revType, 1 } } }, { "deplosive 50", { { IDs::deplosive, 50 } } } };
    for (auto& [name, vals] : cases)
    {
        auto setup = [&vals] (VocalStudioAudioProcessor& p) { neutral (p); set (p, IDs::rumble, 80); for (auto& [id, v] : vals) set (p, id, (float) v); };
        Rig ref (fs, true, setup);
        auto a = ref.run (x);
        Rig r (fs, true, setup);
        auto b = r.run (x, 512, 0, nullptr, [&] (int64_t s)
        {
            if (s == (int64_t) (1 * fs) / 512 * 512) set (*r.p, IDs::rumble, 20);
            if (s == (int64_t) (2 * fs) / 512 * 512) set (*r.p, IDs::rumble, 300);
            if (s == (int64_t) (3 * fs) / 512 * 512) set (*r.p, IDs::rumble, 80);
        });
        double e = 0, s = 0;
        for (size_t i = (size_t) (5 * fs); i < (size_t) n; ++i) { e += (a[i] - b[i]) * (a[i] - b[i]); s += (double) a[i] * a[i]; }
        std::printf ("%-14s difference 2 s after %6.1f dB\n", name.toRawUTF8(), 10 * std::log10 (e / s + 1e-30));
    }
}

// A stopped DAW (digital silence) must not change how the plugin treats what comes after it,
// and a constant buzz must be removed as noise, not protected as a "voice".
void testSilenceAndBuzz()
{
    std::printf ("\n-- after silence, and a constant buzz --\n");
    const double fs = 48000.0;
    {
        const int n = (int) (16 * fs);
        auto x = noise (fs, 16.0, 0.1, 5);
        for (int i = 0; i < n; ++i) x[(size_t) i] += 0.25f * (float) std::sin (2 * kPi * 440.0 * i / fs);
        std::vector<float> gap (x);
        for (int i = (int) (6 * fs); i < (int) (8 * fs); ++i) gap[(size_t) i] = 0.0f;
        Rig a (fs); auto ya = a.run (x);
        Rig b (fs); auto yb = b.run (gap);
        double worst = 0;
        for (double t : { 9.0, 10.0, 11.0, 13.0, 15.0 })
            worst = std::max (worst, std::abs (db (rms (yb, (size_t) (t * fs), (size_t) ((t + 0.5) * fs))) - db (rms (ya, (size_t) (t * fs), (size_t) ((t + 0.5) * fs)))));
        note ("2 s of silence in the middle (a stopped DAW): level afterwards differs by at most " + juce::String (worst, 2) + " dB from 1 to 7 s later");
        check (worst < 1.0, "a stretch of silence doesn't change the level that follows (< 1 dB)");
        report << "## After silence" << juce::newLine << juce::newLine << "2 s of digital silence in the middle of noise + tone, default settings: from 1 to 7 s later the level differs by at most "
               << juce::String (worst, 2) << " dB from an uninterrupted run (the denoiser, rider and compressor keep their state through silence)." << juce::newLine << juce::newLine;
    }
    {
        // 100 Hz buzz (harmonics to 5 kHz) at about -30 dBFS, plus faint room noise, for 8 s
        const int n = (int) (8 * fs);
        auto x = noise (fs, 8.0, 0.002, 6);
        for (int h = 1; h * 100 <= 5000; ++h)
            for (int i = 0; i < n; ++i) x[(size_t) i] += (float) (0.03 / h * std::sin (2 * kPi * 100.0 * h * i / fs + h));
        Rig r (fs, false, [] (VocalStudioAudioProcessor& p) { neutral (p); set (p, IDs::denoise, 100); });
        const int L = r.p->getLatencySamples();
        auto y = r.run (x, 512, L);
        const double red = db (rms (x, (size_t) (4 * fs), (size_t) (8 * fs))) - db (rms (y, (size_t) (4 * fs) + (size_t) L, (size_t) (8 * fs) + (size_t) L));
        note ("constant 100 Hz buzz, Denoise 100 %: " + juce::String (red, 1) + " dB removed");
        check (red > 10.0, "a constant buzz is removed (more than 10 dB), not protected as a voice");
        report << "A constant 100 Hz buzz with harmonics to 5 kHz, Denoise 100 %: " << juce::String (red, 1) << " dB removed." << juce::newLine << juce::newLine;
    }
}

void testAudioThread()
{
    std::printf ("\n-- audio thread: no allocation while processing --\n");
    const double fs = 48000.0;
    for (bool track : { false, true })
        for (int preset : { 0, 1, 3 })
        {
            Rig r (fs, track, [preset] (VocalStudioAudioProcessor& p) { p.loadFactoryPreset (preset); set (p, IDs::doubler, 30); set (p, IDs::dlyOn, 1); });
            auto v = voice (fs, { { 0.1, 2.0, 57.3 }, { 2.3, 2.0, 62.6 } }, 5.0, 25, 2.0);
            auto nz = noise (fs, 5.0, 0.01, 77);
            for (size_t i = 0; i < v.size(); ++i) v[i] += nz[i];
            juce::AudioBuffer<float> b (2, 512);
            juce::MidiBuffer midi;
            int allocBlocks = 0, blocks = 0;
            for (size_t s = 0; s + 512 <= v.size(); s += 512)
            {
                for (int i = 0; i < 512; ++i) { b.setSample (0, i, v[s + (size_t) i]); b.setSample (1, i, v[s + (size_t) i]); }
                if (s == (size_t) (2.5 * fs) / 512 * 512) { set (*r.p, IDs::comp, 70); set (*r.p, IDs::eq (3), -3); }   // control moves too
                gAudioAllocs = 0; gInAudio = true;
                r.p->processBlock (b, midi);
                gInAudio = false;
                if (s > (size_t) fs) { ++blocks; if (gAudioAllocs.load() > 0) ++allocBlocks; }
            }
            const juce::String name = juce::String (track ? "Track" : "Mix") + ", " + r.p->getProgramName (preset);
            note (name + ": allocations in " + juce::String (allocBlocks) + " of " + juce::String (blocks) + " buffers");
            check (allocBlocks == 0, "no memory allocation in the audio callback (" + name + ")");
            if (! track && preset == 0) report << "## Audio thread" << juce::newLine << juce::newLine;
            report << "- " << name << " (plus doubler and delay, two controls moved midway): allocations in " << allocBlocks << " of " << blocks << " buffers." << juce::newLine;
            if (track && preset == 3) report << juce::newLine;
        }
}

// --diag-rumble2: defaults with one stage off at a time (Track mode): level 7-9 s after the excursion
void diagnoseRumble2()
{
    const double fs = 48000.0;
    const int n = (int) (12 * fs);
    auto x = noise (fs, 12.0, 0.03, 21);
    for (int i = 0; i < n; ++i) x[(size_t) i] += 0.25f * (float) std::sin (2 * kPi * 999.76 * i / fs);
    std::vector<std::pair<const char*, std::pair<const char*, double>>> cases {
        { "defaults", { IDs::outGain, 0 } }, { "- rider", { IDs::rider, 0 } }, { "- comp", { IDs::comp, 0 } },
        { "- denoise", { IDs::denoise, 0 } }, { "- resonance", { IDs::resonance, 0 } }, { "- smooth", { IDs::smooth, 0 } },
        { "- deess", { IDs::deess, 0 } }, { "- reverb", { IDs::revType, 0 } }, { "- deplosive", { IDs::deplosive, 0 } } };
    for (auto& [name, off] : cases)
    {
        auto setup = [&off] (VocalStudioAudioProcessor& p) { set (p, IDs::pitchOn, 0); set (p, off.first, (float) off.second); };
        Rig ref (fs, true, setup); auto a = ref.run (x);
        Rig r (fs, true, setup);
        auto b = r.run (x, 512, 0, nullptr, [&] (int64_t s)
        {
            if (s == (int64_t) (1 * fs) / 512 * 512) set (*r.p, IDs::rumble, 20);
            if (s == (int64_t) (2 * fs) / 512 * 512) set (*r.p, IDs::rumble, 300);
            if (s == (int64_t) (3 * fs) / 512 * 512) set (*r.p, IDs::rumble, 80);
        });
        std::printf ("%-12s level off: 2 s after %5.2f dB, 7-9 s after %5.2f dB\n", name,
                     db (rms (b, (size_t) (5 * fs), (size_t) (6 * fs))) - db (rms (a, (size_t) (5 * fs), (size_t) (6 * fs))),
                     db (rms (b, (size_t) (10 * fs), (size_t) n)) - db (rms (a, (size_t) (10 * fs), (size_t) n)));
    }
}

// --diag-loudness: level change of music-like material (pink noise bursts peaking near -1 dBFS)
// through the default chain with Denoise 0 and pitch off, with one stage off at a time
void diagnoseLoudness()
{
    const double fs = 48000.0;
    const int n = (int) (12 * fs);
    auto x = noise (fs, 12.0, 0.12, 41);
    for (int i = 0; i < n; ++i) x[(size_t) i] *= (float) (0.6 + 0.4 * std::sin (2 * kPi * 1.7 * i / fs));   // some movement
    float pk = 0; for (float v : x) pk = std::max (pk, std::abs (v));
    for (auto& v : x) v *= 0.89f / pk;
    auto kw = [&] (const std::vector<float>& y, size_t from)
    {
        vs::Biquad hp, sh; hp.setHighPass (fs, 60.0, 0.5); sh.setHighShelf (fs, 1500.0, 4.0);
        double e = 0; for (size_t i = from; i < y.size(); ++i) { const float k = sh.process (hp.process (y[i], 0), 0); if (i > from + (size_t) (4 * fs)) e += k * k; }
        return 10 * std::log10 (e / (double) (y.size() - from - (size_t) (4 * fs)));
    };
    const double inL = kw (x, 0);
    std::vector<std::pair<const char*, std::pair<const char*, double>>> cases {
        { "as measured", { IDs::outGain, 0 } }, { "- rumble", { IDs::rumble, 20 } }, { "- compress", { IDs::comp, 0 } },
        { "- rider", { IDs::rider, 0 } }, { "- resonance", { IDs::resonance, 0 } }, { "- smooth", { IDs::smooth, 0 } },
        { "- de-ess", { IDs::deess, 0 } }, { "- air", { IDs::air, 0 } }, { "- reverb", { IDs::revType, 0 } }, { "- de-plosive", { IDs::deplosive, 0 } } };
    for (auto& [name, off] : cases)
    {
        Rig r (fs, false, [&off] (VocalStudioAudioProcessor& p) { set (p, IDs::denoise, 0); set (p, IDs::pitchOn, 0); set (p, off.first, (float) off.second); });
        const int L = r.p->getLatencySamples();
        auto y = r.run (x, 512, L);
        std::printf ("%-13s %6.2f dB (K-weighted, 4-12 s)\n", name, kw (y, (size_t) L) - inL);
    }
}

// --diag-rates: response on noise at 48 vs 96 kHz, per stage, 1/6 octave 30 Hz - 10 kHz
static double gDiagFrom = 4.0, gDiagTo = 10.0;
static bool gDiagPink = false, gDiagPitch = false;
void diagnoseRates()
{
    struct Case { const char* name; std::vector<std::pair<const char*, double>> vals; bool fromNeutral; };
    std::vector<Case> cases {
        { "defaults", {}, false }, { "neutral", {}, true }, { "denoise 60", { { IDs::denoise, 60 } }, true },
        { "pitch 70", { { IDs::pitchOn, 1 } }, true }, { "resonance 40", { { IDs::resonance, 40 } }, true },
        { "smooth 30", { { IDs::smooth, 30 } }, true }, { "deess 40", { { IDs::deess, 40 } }, true },
        { "deplosive 50", { { IDs::deplosive, 50 } }, true }, { "rider+comp", { { IDs::rider, 4 }, { IDs::comp, 40 } }, true },
        { "plate", { { IDs::revType, 1 } }, true } };
    for (double rms0 : gDiagPink ? std::vector<double> { 0.1, 0.01 } : std::vector<double> { 0.25, 0.05 })
        for (auto& cs : cases)
        {
            auto bands = [&] (double rate)
            {
                const int len = (int) (10 * rate);
                std::vector<float> x ((size_t) len);
                Rng rng (99);
                if (gDiagPink) x = noise (rate, 10.0, rms0, 99); else for (auto& v : x) v = (float) (rms0 * rng.gauss());
                Rig r (rate, false, [&] (VocalStudioAudioProcessor& p) { if (cs.fromNeutral) neutral (p); for (auto& [id, v] : cs.vals) set (p, id, (float) v); });
                const int L = r.p->getLatencySamples();
                auto y = r.run (x, 512, L);
                std::vector<std::pair<double, double>> out;
                for (double fc = 30; fc <= 10000; fc *= std::pow (2.0, 1.0 / 6.0))
                {
                    vs::Biquad a, c; a.setHighPass (rate, fc / 1.06, 2.0); c.setLowPass (rate, fc * 1.06, 2.0);
                    vs::Biquad b = a, d = c, a2 = a, b2 = a, c2 = c, d2 = c;
                    double ei = 0, eo = 0;
                    for (int i = 0; i < len; ++i)
                    {
                        const float vi = d.process (c.process (b.process (a.process (x[(size_t) i], 0), 0), 0), 0);
                        const float vo = d2.process (c2.process (b2.process (a2.process (y[(size_t) (i + L)], 0), 0), 0), 0);
                        if (i > (int) (gDiagFrom * rate) && i < (int) (gDiagTo * rate)) { ei += vi * vi; eo += vo * vo; }
                    }
                    out.push_back ({ fc, 10 * std::log10 ((eo + 1e-20) / (ei + 1e-20)) });
                }
                return out;
            };
            auto r48 = bands (48000.0), r96 = bands (96000.0);
            double worst = 0, wf = 0, a48 = 0, a96 = 0;
            for (size_t i = 0; i < r48.size(); ++i)
                if (std::abs (r48[i].second - r96[i].second) > worst) { worst = std::abs (r48[i].second - r96[i].second); wf = r48[i].first; a48 = r48[i].second; a96 = r96[i].second; }
            std::printf ("noise %5.1f dBFS  %-13s worst %5.2f dB at %6.0f Hz (48k %6.1f, 96k %6.1f)\n", db (rms0), cs.name, worst, wf, a48, a96);
        }
}

// --diag-tone: where does pitch correction put a 999.76 Hz tone at each sample rate?
void diagnoseTone()
{
    for (double rate : { 44100.0, 48000.0, 96000.0 })
        for (double lvl : { 0.5, 0.0316 })
        {
            const int n = (int) (6 * rate);
            std::vector<float> x ((size_t) n);
            auto nz = noise (rate, 6.0, lvl * 0.3, 7);
            for (int i = 0; i < n; ++i) x[(size_t) i] = (float) (lvl * std::sin (2 * kPi * 999.76 * i / rate)) + nz[(size_t) i];
            for (bool defaults : { false, true })
            {
                Rig r (rate, false, [defaults] (VocalStudioAudioProcessor& p) { if (! defaults) { neutral (p); if (gDiagPitch) set (p, IDs::pitchOn, 1); } });
                const int L = r.p->getLatencySamples();
                auto y = r.run (x, 512, L);
                std::vector<float> out (y.begin() + L, y.end());
                std::vector<double> tm;
                auto tr = yinTrack (out, rate, 0.02, tm);
                double sum = 0; int cnt = 0;
                for (size_t i = 0; i < tr.size(); ++i) if (tm[i] > 2.0 && tm[i] < 5.5 && tr[i] > 0) { sum += tr[i]; ++cnt; }
                std::printf ("%6.0f Hz rate, tone %5.1f dBFS + noise, %-8s: output pitch %8.2f Hz (%d voiced frames), level %6.1f dB\n", rate, db (lvl / std::sqrt (2.0)),
                             defaults ? "defaults" : "pitch", cnt ? sum / cnt : 0.0, cnt,
                             db (rms (out, (size_t) (2 * rate), (size_t) (5.5 * rate))) - db (rms (x, (size_t) (2 * rate), (size_t) (5.5 * rate))));
            }
        }
}

// --diag-rider: the rider's gain and learned level through a 2 s gap
void diagnoseRider()
{
    const double fs = 48000.0;
    const int n = (int) (16 * fs);
    auto x = noise (fs, 16.0, 0.1, 5);
    for (int i = 0; i < n; ++i) x[(size_t) i] += 0.25f * (float) std::sin (2 * kPi * 440.0 * i / fs);
    std::vector<float> gap (x);
    for (int i = (int) (6 * fs); i < (int) (8 * fs); ++i) gap[(size_t) i] = 0.0f;
    vs::Rider a, b; a.prepare (fs); b.prepare (fs); a.setRange (4); b.setRange (4);
    for (int s = 0; s < n; s += 480)
    {
        a.process (&x[(size_t) s], 480); b.process (&gap[(size_t) s], 480);
        const double t = (s + 480) / fs;
        if (std::abs (t - std::round (t * 2) / 2) < 0.005 && t > 5.4)
            std::printf ("%5.1f s  continuous: gain %5.2f long %6.2f   gap: gain %5.2f long %6.2f\n", t, a.gainDb.load(), a.getLongDb(), b.gainDb.load(), b.getLongDb());
    }
}

// --diag-transport: does a silent stretch (a stopped DAW) change the level afterwards?
void diagnoseTransport()
{
    const double fs = 48000.0;
    const int n = (int) (16 * fs);
    auto x = noise (fs, 16.0, 0.1, 5);
    for (int i = 0; i < n; ++i) x[(size_t) i] += 0.25f * (float) std::sin (2 * kPi * 440.0 * i / fs);
    std::vector<float> gap (x);
    for (int i = (int) (6 * fs); i < (int) (8 * fs); ++i) gap[(size_t) i] = 0.0f;
    struct Case { const char* name; std::vector<std::pair<const char*, double>> vals; bool fromNeutral; };
    std::vector<Case> cases { { "defaults", {}, false }, { "denoise 60", { { IDs::denoise, 60 } }, true },
        { "pitch 70", { { IDs::pitchOn, 1 } }, true }, { "resonance 40", { { IDs::resonance, 40 } }, true },
        { "smooth+deess", { { IDs::smooth, 30 }, { IDs::deess, 40 } }, true }, { "rider 4", { { IDs::rider, 4 } }, true },
        { "comp 40", { { IDs::comp, 40 } }, true }, { "plate", { { IDs::revType, 1 } }, true } };
    for (auto& cs : cases)
    {
        auto setup = [&] (VocalStudioAudioProcessor& p) { if (cs.fromNeutral) neutral (p); for (auto& [id, v] : cs.vals) set (p, id, (float) v); };
        Rig a (fs, false, setup); auto ya = a.run (x);
        Rig b (fs, false, setup); auto yb = b.run (gap);
        std::printf ("%-13s level change after 2 s of silence:", cs.name);
        for (double t : { 8.5, 9.5, 11.0, 13.0, 15.0 })
            std::printf (" %5.1f", db (rms (yb, (size_t) (t * fs), (size_t) ((t + 0.5) * fs))) - db (rms (ya, (size_t) (t * fs), (size_t) ((t + 0.5) * fs))));
        std::printf (" dB (at 8.5 / 9.5 / 11 / 13 / 15 s)\n");
    }
}

// --diag-steps: stepped sine at -12 dBFS (each frequency held 1 s), Track mode, pitch off, reverb off:
// level per step - does the denoiser take held tones for hum once the whole run passes ~6 s?
void diagnoseSteps()
{
    const double fs = 48000.0;
    std::vector<double> freqs;
    for (double f = 100; f < 20000; f *= std::pow (2.0, 0.5)) freqs.push_back (f);
    const int step = (int) fs;
    std::vector<float> x ((size_t) step * freqs.size());
    double ph = 0;
    for (size_t s = 0; s < freqs.size(); ++s)
        for (int i = 0; i < step; ++i) { ph += 2 * kPi * freqs[s] / fs; x[s * (size_t) step + (size_t) i] = 0.251f * (float) std::sin (ph); }
    for (double dn : { 0.0, 60.0 })
    {
        Rig r (fs, true, [dn] (VocalStudioAudioProcessor& p) { set (p, IDs::pitchOn, 0); set (p, IDs::revType, 0); set (p, IDs::denoise, (float) dn);
                                                            set (p, IDs::rider, 0); set (p, IDs::comp, 0); });
        const int L = r.p->getLatencySamples();
        auto y = r.run (x, 512, L);
        std::printf ("denoise %3.0f, rider/comp off:", dn);
        for (size_t s = 0; s < freqs.size(); ++s)
        {
            const size_t a = s * (size_t) step + (size_t) (0.5 * fs), b = (s + 1) * (size_t) step;
            std::printf (" %.0f:%.1f", freqs[s], db (rms (y, a + (size_t) L, b + (size_t) L)) - db (rms (x, a, b)));
        }
        std::printf ("\n");
    }
}

// --diag-entry: first phrase after room tone vs after silence, several levels (Track, Denoise 60)
void diagnoseEntry()
{
    const double fs = 48000.0;
    for (double lvl : { 0.3, 1.0 })
    {
        auto v = voice (fs, { { 0.0, 3.0, 62 } }, 3.0, 25, lvl);
        std::printf ("voice level %.1f: RMS %.1f dBFS (pink room tone 0.01 / 0.03 / 0.1 = %.1f / %.1f / %.1f dBFS)\n", lvl,
                     db (rms (v, (size_t) (0.5 * fs), (size_t) (2.5 * fs))), db (0.01), db (0.03), db (0.1));
    }
    for (double roomRms : { 0.03, 0.06, 0.1 })
        for (double lvl : { 0.3, 1.0 })
        {
            auto phrase = voice (fs, { { 0.0, 3.0, 62 } }, 3.0, 25, lvl);
            auto room = noise (fs, 8.0, roomRms, 17);
            std::vector<float> a (room), b (room.size(), 0.0f);
            a.insert (a.end(), phrase.begin(), phrase.end());
            b.insert (b.end(), phrase.begin(), phrase.end());
            auto render = [&] (const std::vector<float>& x, double t0, double t1)
            {
                Rig r (fs, true, [] (VocalStudioAudioProcessor& p) { set (p, IDs::pitchOn, 0); set (p, IDs::revType, 0); });
                const int L = r.p->getLatencySamples();
                auto y = r.run (x, 512, L);
                return db (rms (y, (size_t) (t0 * fs) + (size_t) L, (size_t) (t1 * fs) + (size_t) L));
            };
            std::printf ("room %.2f, voice %.1f: first second %5.1f dB, 1-3 s %5.1f dB\n", roomRms, lvl,
                         render (a, 8.05, 9.0) - render (b, 8.05, 9.0), render (a, 9.0, 11.0) - render (b, 9.0, 11.0));
        }
    // realistic: the room tone goes on under the voice; voice level kept? (output minus the room-only
    // output's power, vs the voice through the chain with Denoise 0, same window)
    // a held 6 s note over continuous room tone (-40 dBFS), dynamics off: voice kept early and late
    for (double lvl : { 1.0, 2.0 })
    {
        auto ph = voice (fs, { { 0.0, 6.0, 62 } }, 6.0, 15, lvl);
        auto rm = noise (fs, 14.0, 0.01, 17);
        std::vector<float> mix (rm), roomOnly (rm), voiceOnly (rm.size(), 0.0f);
        for (size_t i = 0; i < ph.size(); ++i) { mix[(size_t) (8 * fs) + i] += ph[i]; voiceOnly[(size_t) (8 * fs) + i] = ph[i]; }
        auto pw = [&] (const std::vector<float>& x, float dn, double t0, double t1)
        {
            Rig r (fs, true, [dn] (VocalStudioAudioProcessor& p) { set (p, IDs::pitchOn, 0); set (p, IDs::revType, 0); set (p, IDs::denoise, dn); set (p, IDs::rider, 0); set (p, IDs::comp, 0); });
            const int L = r.p->getLatencySamples();
            auto y = r.run (x, 512, L);
            const double v = rms (y, (size_t) (t0 * fs) + (size_t) L, (size_t) (t1 * fs) + (size_t) L);
            return v * v;
        };
        auto kept = [&] (double t0, double t1)
        { return 10 * std::log10 (std::max (1e-12, pw (mix, 60, t0, t1) - pw (roomOnly, 60, t0, t1)) / pw (voiceOnly, 0, t0, t1)); };
        std::printf ("held note %.1f dB above the room tone: voice kept %5.1f dB (0.5-1.5 s), %5.1f dB (3-5.5 s); room tone %5.1f dB\n",
                     db (rms (ph, (size_t) fs, (size_t) (5 * fs))) - db (0.01), kept (8.5, 9.5), kept (11.0, 13.5),
                     10 * std::log10 (pw (roomOnly, 60, 2.0, 7.5) / pw (roomOnly, 0, 2.0, 7.5)));
    }
    // one stage off at a time (room 0.1, voice 0.3)
    auto phrase = voice (fs, { { 0.0, 3.0, 62 } }, 3.0, 25, 0.3);
    auto room = noise (fs, 8.0, 0.1, 17);
    std::vector<float> a (room), b (room.size(), 0.0f);
    a.insert (a.end(), phrase.begin(), phrase.end());
    b.insert (b.end(), phrase.begin(), phrase.end());
    std::vector<std::pair<const char*, std::vector<std::pair<const char*, double>>>> offs {
        { "as set", {} }, { "denoise 0", { { IDs::denoise, 0 } } }, { "rider+comp 0", { { IDs::rider, 0 }, { IDs::comp, 0 } } },
        { "smooth/deess/res 0", { { IDs::smooth, 0 }, { IDs::deess, 0 }, { IDs::resonance, 0 } } }, { "deplosive 0", { { IDs::deplosive, 0 } } },
        { "air 0", { { IDs::air, 0 } } } };
    for (auto& [name, vals] : offs)
    {
        auto render = [&] (const std::vector<float>& x)
        {
            Rig r (fs, true, [&vals] (VocalStudioAudioProcessor& p) { set (p, IDs::pitchOn, 0); set (p, IDs::revType, 0); for (auto& [id, v] : vals) set (p, id, (float) v); });
            const int L = r.p->getLatencySamples();
            auto y = r.run (x, 512, L);
            return db (rms (y, (size_t) (9.0 * fs) + (size_t) L, (size_t) (11.0 * fs) + (size_t) L));
        };
        std::printf ("  %-20s 1-3 s %5.1f dB\n", name, render (a) - render (b));
    }
}

// --diag-context: the same 5.5 s sweep, preceded by different things in the same instance (no gap),
// Track mode, pitch off: which context makes Denoise take a sweep down ~16 dB?
void diagnoseContext()
{
    const double fs = 48000.0;
    const int len = 1 << 18;
    std::vector<float> sw ((size_t) len);
    const double f1 = 20.0, f2 = 22000.0, T = len / fs, K = T / std::log (f2 / f1);
    for (int i = 0; i < len; ++i)
        sw[(size_t) i] = (float) (0.251 * std::min ({ 1.0, i / 480.0, (len - i) / 480.0 }) * std::sin (2 * kPi * f1 * K * (std::exp (i / fs / K) - 1.0)));
    const int pre = (int) (8 * fs);
    auto tone = [&] { std::vector<float> v ((size_t) pre); for (int i = 0; i < pre; ++i) v[(size_t) i] = 0.5f * (float) std::sin (2 * kPi * 999.76 * i / fs); return v; };
    auto pink = [&] (double r) { return noise (fs, 8.0, r, 3); };
    std::vector<std::pair<const char*, std::vector<float>>> ctx {
        { "fresh", {} }, { "after 8 s tone -6 dBFS", tone() }, { "after 8 s pink -12 dBFS", pink (0.25) },
        { "after 8 s pink -30 dBFS", pink (0.03) }, { "after 3 sweeps", {} } };
    ctx[4].second.reserve ((size_t) len * 3);
    for (int k = 0; k < 3; ++k) ctx[4].second.insert (ctx[4].second.end(), sw.begin(), sw.end());
    const int N = len * 2;
    vs::Fft fft; fft.prepare (N);
    std::vector<std::complex<float>> X ((size_t) N / 2 + 1), Y ((size_t) N / 2 + 1);
    { std::vector<float> xc ((size_t) N, 0.0f); std::copy (sw.begin(), sw.end(), xc.begin()); fft.forwardReal (xc.data(), X.data()); }
    for (auto& [name, before] : ctx)
        for (double dn : { 0.0, 60.0 })
        {
            std::vector<float> x (before);
            const size_t start = x.size();
            x.insert (x.end(), sw.begin(), sw.end());
            x.resize (x.size() + (size_t) len, 0.0f);
            Rig r (fs, true, [dn] (VocalStudioAudioProcessor& p) { set (p, IDs::pitchOn, 0); set (p, IDs::revType, 0); set (p, IDs::denoise, (float) dn); });
            const int L = r.p->getLatencySamples();
            auto y = r.run (x, 512, L);
            std::vector<float> ya ((size_t) N, 0.0f);
            for (int i = 0; i < N; ++i) ya[(size_t) i] = y[start + (size_t) i + (size_t) L];
            fft.forwardReal (ya.data(), Y.data());
            std::printf ("%-24s denoise %2.0f:", name, dn);
            for (double f : { 100.0, 1000.0, 4000.0, 10000.0 })
            {
                std::complex<double> cxy = 0; double ex = 0;
                for (int k = (int) (f / std::pow (2.0, 1.0 / 12) * N / fs); k <= (int) (f * std::pow (2.0, 1.0 / 12) * N / fs); ++k)
                { cxy += std::complex<double> (Y[(size_t) k]) * std::conj (std::complex<double> (X[(size_t) k])); ex += std::norm (X[(size_t) k]); }
                std::printf ("  %5.0f Hz %6.1f", f, 20 * std::log10 (std::abs (cxy) / ex));
            }
            std::printf ("\n");
        }
}

// --diag-sweep: THE_LAB-style frequency response - log sweep at -12 dBFS from a fresh instance,
// deconvolved (output spectrum / input spectrum, latency removed), Track mode, reverb off
void diagnoseSweep()
{
    const double fs = 48000.0;
    struct Cfg { const char* name; std::vector<std::pair<const char*, double>> vals; };
    std::vector<Cfg> cfgs {
        { "as reported", { { IDs::revType, 0 } } },
        { "pitch off", { { IDs::revType, 0 }, { IDs::pitchOn, 0 } } },
        { "denoise 0", { { IDs::revType, 0 }, { IDs::denoise, 0 } } },
        { "rider+comp 0", { { IDs::revType, 0 }, { IDs::rider, 0 }, { IDs::comp, 0 } } },
        { "both off", { { IDs::revType, 0 }, { IDs::denoise, 0 }, { IDs::pitchOn, 0 } } } };
    for (int len : { 1 << 18, 1 << 20 })   // 5.5 s and 22 s: a slow sweep is corrected like a sung glide
    {
        const int N = len * 2;
        std::vector<float> x ((size_t) N, 0.0f);
        const double f1 = 20.0, f2 = 22000.0, T = len / fs, K = T / std::log (f2 / f1);
        for (int i = 0; i < len; ++i)
        {
            const double t = i / fs;
            const double fade = std::min ({ 1.0, i / 480.0, (len - i) / 480.0 });
            x[(size_t) i] = (float) (0.251 * fade * std::sin (2 * kPi * f1 * K * (std::exp (t / K) - 1.0)));
        }
        vs::Fft fft; fft.prepare (N);
        std::vector<std::complex<float>> X ((size_t) N / 2 + 1), Y ((size_t) N / 2 + 1);
        auto xc = x; fft.forwardReal (xc.data(), X.data());
        for (auto& cf : cfgs)
        {
            Rig r (fs, true, [&cf] (VocalStudioAudioProcessor& p) { for (auto& [id, v] : cf.vals) set (p, id, (float) v); });
            const int L = r.p->getLatencySamples();
            auto y = r.run (x, 512, L);
            std::vector<float> ya ((size_t) N, 0.0f);
            for (int i = 0; i < N; ++i) ya[(size_t) i] = y[(size_t) (i + L)];
            fft.forwardReal (ya.data(), Y.data());
            std::printf ("sweep %4.1f s  %-13s", T, cf.name);
            for (double f : { 100.0, 1000.0, 4000.0, 10000.0 })
            {
                // 1/6-octave power average of |Y|^2 / |X|^2
                double ey = 0, ex = 0;
                for (int k = (int) (f / std::pow (2.0, 1.0 / 12) * N / fs); k <= (int) (f * std::pow (2.0, 1.0 / 12) * N / fs); ++k)
                { ey += std::norm (Y[(size_t) k]); ex += std::norm (X[(size_t) k]); }
                // coherent part: |sum Y X*| / sum |X|^2
                std::complex<double> cxy = 0;
                for (int k = (int) (f / std::pow (2.0, 1.0 / 12) * N / fs); k <= (int) (f * std::pow (2.0, 1.0 / 12) * N / fs); ++k)
                    cxy += std::complex<double> (Y[(size_t) k]) * std::conj (std::complex<double> (X[(size_t) k]));
                std::printf ("  %5.0f Hz %6.1f (coh %6.1f)", f, 10 * std::log10 (ey / ex), 20 * std::log10 (std::abs (cxy) / ex));
            }
            std::printf ("\n");
        }
    }
}

// --diag-click: the click scan's Input jump (-24 -> +24 -> -24 dB on a sung note, Track mode), stage by stage
void diagnoseClick()
{
    const double fs = 48000.0;
    auto v = voice (fs, { { 0.0, 3.0, 60 } }, 3.0, 20, 2.0);
    auto spikes = [&] (const std::vector<float>& y, double& at)
    {
        double mx = 0, sum = 0; size_t n = 0;
        for (size_t i = (size_t) (0.5 * fs); i + 3 < y.size() - 4800; ++i)
        {
            const double d = y[i + 3] - 3.0 * y[i + 2] + 3.0 * y[i + 1] - y[i];
            if (std::abs (d) > mx) { mx = std::abs (d); at = i / fs; }
            sum += std::abs (d); ++n;
        }
        return mx / (sum / (double) n + 1e-12);
    };
    std::vector<std::pair<const char*, std::vector<std::pair<const char*, double>>>> cases {
        { "defaults", {} }, { "pitch off", { { IDs::pitchOn, 0 } } }, { "denoise 0", { { IDs::denoise, 0 } } },
        { "rider 0", { { IDs::rider, 0 } } }, { "comp 0", { { IDs::comp, 0 } } }, { "smooth+deess+res 0", { { IDs::smooth, 0 }, { IDs::deess, 0 }, { IDs::resonance, 0 } } },
        { "deplosive 0", { { IDs::deplosive, 0 } } }, { "reverb off", { { IDs::revType, 0 } } } };
    for (auto& [name, vals] : cases)
    {
        auto setup = [&vals] (VocalStudioAudioProcessor& p) { for (auto& [id, val] : vals) set (p, id, (float) val); };
        Rig r (fs, true, setup); double at0 = 0; const double b0 = spikes (r.run (v), at0);
        Rig r2 (fs, true, setup);
        set (*r2.p, IDs::inGain, -24);
        auto y = r2.run (v, 512, 0, nullptr, [&] (int64_t s)
        {
            if (s == (int64_t) (1.0 * fs) / 512 * 512) set (*r2.p, IDs::inGain, 24);
            if (s == (int64_t) (2.0 * fs) / 512 * 512) set (*r2.p, IDs::inGain, -24);
        });
        double at = 0; const double b1 = spikes (y, at);
        double pk = 0; for (size_t i = (size_t) (1.2 * fs); i < (size_t) (1.9 * fs); ++i) pk = std::max (pk, (double) std::abs (y[i]));
        double mx = 0, ref = 0; for (size_t i = (size_t) (1.2 * fs); i < (size_t) (1.9 * fs); ++i) { mx = std::max (mx, (double) std::abs (y[i + 3] - 3 * y[i + 2] + 3 * y[i + 1] - y[i])); ref = std::max (ref, (double) std::abs (y[i])); }
        std::printf ("%-20s x%.2f (worst spike at %.3f s); steady +24 dB stretch: peak %.2f, largest 3rd difference %.3f\n", name, b1 / b0, at, pk, mx);
    }
}

// --diag-input: Input +24 dB for 2 s, Track mode, pitch off, denoise 0; one stage off at a time
void diagnoseInput()
{
    const double fs = 48000.0;
    const int n = (int) (16 * fs);
    auto x = noise (fs, 16.0, 0.03, 21);
    for (int i = 0; i < n; ++i) x[(size_t) i] += 0.25f * (float) std::sin (2 * kPi * 999.76 * i / fs);
    std::vector<std::pair<const char*, std::pair<const char*, double>>> cases {
        { "as set", { IDs::outGain, 0 } }, { "- rider", { IDs::rider, 0 } }, { "- comp", { IDs::comp, 0 } },
        { "- resonance", { IDs::resonance, 0 } }, { "- smooth", { IDs::smooth, 0 } }, { "- deess", { IDs::deess, 0 } },
        { "- deplosive", { IDs::deplosive, 0 } }, { "- air", { IDs::air, 0 } } };
    for (auto& [name, off] : cases)
    {
        auto setup = [&off] (VocalStudioAudioProcessor& p) { set (p, IDs::pitchOn, 0); set (p, IDs::denoise, 0); set (p, IDs::revType, 0); set (p, off.first, (float) off.second); };
        Rig ref (fs, true, setup); auto a = ref.run (x);
        Rig r (fs, true, setup);
        auto b = r.run (x, 512, 0, nullptr, [&] (int64_t s)
        {
            if (s == (int64_t) (3 * fs) / 512 * 512) set (*r.p, IDs::inGain, 24);
            if (s == (int64_t) (5 * fs) / 512 * 512) set (*r.p, IDs::inGain, 0);
        });
        std::printf ("%-12s level after return:", name);
        for (double t : { 5.5, 6.5, 8.0, 10.0, 13.0 })
            std::printf (" %5.1f", db (rms (b, (size_t) (t * fs), (size_t) ((t + 1) * fs))) - db (rms (a, (size_t) (t * fs), (size_t) ((t + 1) * fs))));
        std::printf (" dB\n");
    }
}

// --diag-extremes: THE_LAB-style extremes (a control to its minimum or maximum for 2 s, then back)
// with noise + tone in; level and null against an instance whose control never moved
void diagnoseExtremes()
{
    const double fs = 48000.0;
    const int n = (int) (16 * fs);
    auto x = noise (fs, 16.0, 0.03, 21);
    for (int i = 0; i < n; ++i) x[(size_t) i] += 0.25f * (float) std::sin (2 * kPi * 999.76 * i / fs);
    struct Cfg { const char* name; bool track; std::vector<std::pair<const char*, double>> vals; };
    std::vector<Cfg> cfgs {
        { "Track, denoise 60, pitch on", true, { { IDs::revType, 0 } } },
        { "Track, denoise 0, pitch on", true, { { IDs::revType, 0 }, { IDs::denoise, 0 } } },
        { "Track, denoise 60, pitch off", true, { { IDs::revType, 0 }, { IDs::pitchOn, 0 } } },
        { "Track, denoise 0, pitch off", true, { { IDs::revType, 0 }, { IDs::denoise, 0 }, { IDs::pitchOn, 0 } } },
        { "Mix, defaults, reverb off", false, { { IDs::revType, 0 } } } };
    struct Ctl { const char* id; double lo, hi, def; };
    std::vector<Ctl> ctls { { IDs::inGain, -24, 24, 0 }, { IDs::pitchTolerance, 0, 50, 8 }, { IDs::rumble, 20, 300, 80 },
                            { IDs::denoise, 0, 100, 60 }, { IDs::pitchStrength, 0, 100, 70 }, { IDs::comp, 0, 100, 40 },
                            { IDs::rider, 0, 12, 4 }, { IDs::outGain, -24, 12, 0 } };
    for (auto& cf : cfgs)
    {
        std::printf ("== %s\n", cf.name);
        auto setup = [&cf] (VocalStudioAudioProcessor& p) { for (auto& [id, v] : cf.vals) set (p, id, (float) v); };
        Rig ref (fs, cf.track, setup); auto a = ref.run (x);
        for (auto& c : ctls)
            for (double ext : { c.lo, c.hi })
            {
                double def = c.def;
                for (auto& [id, v] : cf.vals) if (juce::String (id) == c.id) def = v;
                Rig r (fs, cf.track, setup);
                auto b = r.run (x, 512, 0, nullptr, [&] (int64_t s)
                {
                    if (s == (int64_t) (3 * fs) / 512 * 512) set (*r.p, c.id, (float) ext);
                    if (s == (int64_t) (5 * fs) / 512 * 512) set (*r.p, c.id, (float) def);
                });
                std::printf ("  %-16s %6.1f  level dB / null dB after return:", c.id, ext);
                for (double t : { 5.5, 6.5, 8.0, 10.0, 13.0 })
                {
                    const size_t s0 = (size_t) (t * fs), s1 = (size_t) ((t + 1.0) * fs);
                    double e = 0, ea = 0;
                    for (size_t i = s0; i < s1; ++i) { const double d = (double) b[i] - a[i]; e += d * d; ea += (double) a[i] * a[i]; }
                    std::printf ("  %5.1f/%6.1f", db (rms (b, s0, s1)) - db (rms (a, s0, s1)), 10 * std::log10 ((e + 1e-30) / (ea + 1e-30)));
                }
                std::printf ("\n");
            }
    }
}

// --diag-psola: the pitch corrector alone; tolerance 50 cents for 2 s, then back: null vs untouched
//==============================================================================
// --diag-natural: how natural the pitch correction is, measured on sung phrases with known pitch curves
namespace natdiag
{
    inline double nan() { return std::numeric_limits<double>::quiet_NaN(); }
    inline bool gLog = false;      // print the corrector's decisions while it runs
    // pitch track (MIDI) every 5 ms; NaN where unvoiced
    inline std::vector<double> midiTrack (const std::vector<float>& x, double fs, std::vector<double>& times)
    {
        const auto f = yinTrack (x, fs, 0.005, times);
        std::vector<double> m (f.size());
        for (size_t i = 0; i < f.size(); ++i) m[i] = f[i] > 0 ? 69.0 + 12.0 * std::log2 (f[i] / 440.0) : nan();
        return m;
    }
    // x through a PitchCorrector, output moved back by its latency (lined up with x)
    inline std::vector<float> correct (const std::vector<float>& x, double fs, const vs::PitchCorrector::Params& pp, double minHz = 60.0)
    {
        vs::PitchCorrector pc;
        pc.prepare (fs, 512, minHz);
        pc.setParams (pp);
        pc.setEnabled (true);
        const int L = pc.getLatency();
        std::vector<float> y (x.size() + (size_t) L + 512, 0.0f);
        std::copy (x.begin(), x.end(), y.begin());
        for (size_t s = 0; s < y.size(); s += 512)
        {
            pc.process (&y[s], (int) std::min<size_t> (512, y.size() - s));
            if (gLog && s % 2560 == 0)   // every ~53 ms: the analysis time is about half a frame behind the input
                std::printf ("      t %.2f s: pitch %.2f, note %d, correction %+.1f c\n", s / fs, pc.curMidi.load(), pc.curNote.load(), pc.curCorrCents.load());
        }
        return std::vector<float> (y.begin() + L, y.begin() + L + (long) x.size());
    }
    // mean / standard deviation of v over [t0, t1) (NaNs skipped), in cents relative to 'ref'
    inline std::pair<double, double> stats (const std::vector<double>& v, const std::vector<double>& tm, double t0, double t1, double ref)
    {
        double s = 0, s2 = 0; int n = 0;
        for (size_t i = 0; i < v.size(); ++i)
            if (tm[i] >= t0 && tm[i] < t1 && ! std::isnan (v[i])) { const double c = 100.0 * (v[i] - ref); s += c; s2 += c * c; ++n; }
        if (n == 0) return { nan(), nan() };
        const double m = s / n;
        return { m, std::sqrt (std::max (0.0, s2 / n - m * m)) };
    }
    // moving average over +-half seconds (the "center" of the sung pitch, vibrato averaged out)
    inline std::vector<double> center (const std::vector<double>& v, double half)
    {
        const int h = (int) std::lround (half / 0.005);
        std::vector<double> c (v.size(), nan());
        for (size_t i = 0; i < v.size(); ++i)
        {
            double s = 0; int n = 0;
            for (int k = -h; k <= h; ++k)
            {
                const long j = (long) i + k;
                if (j >= 0 && j < (long) v.size() && ! std::isnan (v[(size_t) j])) { s += v[(size_t) j]; ++n; }
            }
            if (n > h) c[i] = s / n;
        }
        return c;
    }
    // aperiodicity (YIN dip at the period, 0 = perfectly periodic) averaged over [t0, t1)
    inline double aperiodicity (const std::vector<float>& x, double fs, double t0, double t1)
    {
        const int W = 1024, maxLag = (int) (fs / 70.0);
        double acc = 0; int n = 0;
        std::vector<double> d ((size_t) maxLag + 2);
        for (size_t s = (size_t) (t0 * fs); s + (size_t) (W + maxLag) < (size_t) (t1 * fs) && s + (size_t) (W + maxLag) < x.size(); s += 480)
        {
            double run = 0; d[0] = 1;
            for (int tau = 1; tau <= maxLag; ++tau)
            {
                double v = 0; for (int k = 0; k < W; ++k) { const double e = x[s + (size_t) k] - x[s + (size_t) (k + tau)]; v += e * e; }
                run += v; d[(size_t) tau] = run > 0 ? v * tau / run : 1;
            }
            double best = 1.0;
            for (int tau = (int) (fs / 1200); tau <= maxLag; ++tau)
                if (d[(size_t) tau] < 0.3) { while (tau + 1 <= maxLag && d[(size_t) tau + 1] < d[(size_t) tau]) ++tau; best = d[(size_t) tau]; break; }
            acc += best; ++n;
        }
        return n ? acc / n : nan();
    }
    // smoothed log spectrum (dB) averaged over [t0, t1): the vowel's formant envelope
    inline std::vector<double> envelope (const std::vector<float>& x, double fs, double t0, double t1)
    {
        const int N = 2048;
        vs::Fft fft; fft.prepare (N);
        std::vector<float> fr ((size_t) N);
        std::vector<vs::Fft::cpx> X ((size_t) N / 2 + 1);
        std::vector<double> acc ((size_t) N / 2 + 1, 0.0);
        int frames = 0;
        for (size_t s = (size_t) (t0 * fs); s + N < (size_t) (t1 * fs) && s + N < x.size(); s += 1024, ++frames)
        {
            for (int i = 0; i < N; ++i) fr[(size_t) i] = x[s + (size_t) i] * (float) (0.5 - 0.5 * std::cos (2 * kPi * i / N));
            fft.forwardReal (fr.data(), X.data());
            for (size_t b = 0; b < X.size(); ++b) acc[b] += std::norm (X[b]);
        }
        // smooth across +-250 Hz so single harmonics don't matter, only the envelope
        std::vector<double> env (acc.size(), 0.0);
        const int w = (int) (250.0 * N / fs);
        for (size_t b = 0; b < acc.size(); ++b)
        {
            double s = 0; int n = 0;
            for (int k = -w; k <= w; ++k) { const long j = (long) b + k; if (j >= 0 && j < (long) acc.size()) { s += acc[(size_t) j]; ++n; } }
            env[b] = 10.0 * std::log10 (s / std::max (1, n) / std::max (1, frames) + 1e-20);
        }
        return env;
    }
}

void diagnoseNatural()
{
    using namespace natdiag;
    const double fs = 48000.0;
    auto vib = [] (double t, double t0, double cents) { const double d = std::clamp ((t - t0 - 0.3) / 0.4, 0.0, 1.0); return 0.01 * cents * d * std::sin (2 * kPi * 5.6 * (t - t0)); };
    auto smooth = [] (double x) { x = std::clamp (x, 0.0, 1.0); return x * x * (3 - 2 * x); };
    vs::PitchCorrector::Params full; full.strength = 1.0f; full.speed = 0.35f; full.toleranceCents = 0.0f;
    vs::PitchCorrector::Params def; def.strength = 0.85f; def.speed = 0.45f; def.toleranceCents = 5.0f;
    std::printf ("Pitch correction, measured on sung phrases with known pitch curves (Chromatic). Output pitch tracked\n"
                 "every 5 ms with YIN; 'center' = pitch averaged over +-90 ms (one vibrato cycle). Cents re the nearest note.\n\n");

    // A: a held note 30 cents flat, with vibrato (+-25 cents at 5.6 Hz, fading in after 0.3 s)
    {
        auto curve = [&] (double t) { return t < 0.2 || t > 3.2 ? nan() : 60.0 - 0.30 + vib (t, 0.2, 25.0); };
        const auto x = voiceCurve (fs, 3.6, curve);
        for (int setting = 0; setting < 3; ++setting)
        {
            auto pp = setting == 0 ? full : def;
            if (setting == 2) { pp = full; pp.speed = 1.0f; }
            const auto y = correct (x, fs, pp);
            std::vector<double> tm, tmi;
            const auto out = midiTrack (y, fs, tm), in = midiTrack (x, fs, tmi);
            const auto so = stats (out, tm, 1.0, 3.0, 60.0), si = stats (in, tmi, 1.0, 3.0, 60.0);
            const auto co = center (out, 0.09);
            double settle = nan();
            for (size_t i = 0; i < co.size(); ++i) if (tm[i] > 0.25 && ! std::isnan (co[i]) && std::abs (100.0 * (co[i] - 60.0)) < 5.0) { settle = tm[i] - 0.2; break; }
            std::printf ("A  held note -30 c, vibrato, %-28s center %+6.1f c (in %+6.1f), vibrato depth %3.0f %% of the input, center within 5 c after %.2f s\n",
                         setting == 0 ? "strength 100, speed 35:" : setting == 1 ? "default (85 / 45 / tol 5):" : "strength 100, speed 100:",
                         so.first, si.first, 100.0 * so.second / si.second, settle);
        }
        // quality: aperiodicity and formant envelope of the corrected note vs the input
        const auto y = correct (x, fs, full);
        const double ai = aperiodicity (x, fs, 1.0, 3.0), ao = aperiodicity (y, fs, 1.0, 3.0);
        const auto ei = envelope (x, fs, 1.0, 3.0), eo = envelope (y, fs, 1.0, 3.0);
        // reference: the same voice synthesized 30 cents higher (a perfect shift with the formants kept)
        const auto xr = voiceCurve (fs, 3.6, [&] (double t) { const double m = curve (t); return std::isnan (m) ? m : m + 0.30; });
        const auto er = envelope (xr, fs, 1.0, 3.0);
        const double ar = aperiodicity (xr, fs, 1.0, 3.0);
        double dsum = 0, rsum = 0; int dn = 0;
        for (size_t b = 0; b < ei.size(); ++b)
        {
            const double f = b * fs / 2048.0;
            if (f > 300 && f < 4500) { dsum += std::abs (eo[b] - ei[b]); rsum += std::abs (er[b] - ei[b]); ++dn; }
        }
        std::printf ("   quality (shifted +30 c): aperiodicity in %.4f, out %.4f (a perfect shift %.4f); formant envelope 300 Hz-4.5 kHz"
                     " moves %.2f dB on average (a perfect shift: %.2f dB)\n", ai, ao, ar, dsum / dn, rsum / dn);
    }
    // B: a slow drift within a note: -40 c rising to +10 c over 1.2 s, small vibrato
    {
        auto curve = [&] (double t) { return t < 0.2 || t > 2.6 ? nan() : 62.0 - 0.40 + 0.50 * smooth ((t - 0.4) / 1.2) + vib (t, 0.2, 10.0); };
        const auto x = voiceCurve (fs, 3.0, curve);
        const auto y = correct (x, fs, full);
        std::vector<double> tm, tmi;
        const auto out = center (midiTrack (y, fs, tm), 0.09), in = center (midiTrack (x, fs, tmi), 0.09);
        std::printf ("B  slow drift -40 -> +10 c (strength 100, speed 35), center in -> out:");
        double worst = 0;
        for (double t : { 0.5, 0.8, 1.1, 1.4, 1.7, 2.0, 2.3 })
        {
            const size_t i = (size_t) std::lround ((t - tm[0]) / 0.005);
            std::printf ("  %.1fs %+.0f->%+.0f", t, 100 * (in[i] - 62), 100 * (out[i] - 62));
        }
        for (size_t i = 0; i < out.size(); ++i) if (tm[i] > 0.5 && tm[i] < 2.4 && ! std::isnan (out[i])) worst = std::max (worst, std::abs (100 * (out[i] - 62)));
        std::printf ("\n   largest center error after 0.3 s: %.1f c (a lagging center overshoots the other way while the voice drifts)\n", worst);
    }
    // C: legato steps between notes that are each off (-25, +20, -15 c), 80 ms glides
    {
        auto curve = [&] (double t)
        {
            if (t < 0.2 || t > 3.0) return nan();
            double m;
            if (t < 1.0) m = 60.0 - 0.25;
            else if (t < 1.08) m = 60.0 - 0.25 + (4.0 + 0.45) * smooth ((t - 1.0) / 0.08);
            else if (t < 1.9) m = 64.0 + 0.20;
            else if (t < 1.98) m = 64.0 + 0.20 + (3.0 - 0.35) * smooth ((t - 1.9) / 0.08);
            else m = 67.0 - 0.15;
            const double t0 = t < 1.0 ? 0.2 : t < 1.9 ? 1.0 : 1.9;
            return m + vib (t, t0, 20.0);
        };
        const auto x = voiceCurve (fs, 3.3, curve);
        gLog = std::getenv ("VS_NATLOG") != nullptr;
        const auto y = correct (x, fs, full);
        gLog = false;
        std::vector<double> tm;
        const auto out = midiTrack (y, fs, tm);
        const auto co = center (out, 0.09);
        std::printf ("C  legato steps (-25, +20, -15 c), strength 100: note centers");
        for (auto [a, b, ref] : { std::tuple<double, double, double> { 0.6, 0.95, 60.0 }, { 1.4, 1.85, 64.0 }, { 2.3, 2.9, 67.0 } })
            std::printf ("  %+.1f c", stats (out, tm, a, b, ref).first);
        // during each step: does the output overshoot the new note or bounce back?
        double over = 0;
        for (size_t i = 0; i < co.size(); ++i)
        {
            if (std::isnan (co[i])) continue;
            if (tm[i] > 1.1 && tm[i] < 1.5) over = std::max (over, 100 * (co[i] - 64.0));
            if (tm[i] > 2.0 && tm[i] < 2.4) over = std::max (over, 100 * (co[i] - 67.0));
        }
        std::printf ("; largest center overshoot right after a step: %+.1f c\n", over);
    }
    // D: a note sung right between two semitones (+45 c) with wide vibrato: does the target flip?
    {
        auto curve = [&] (double t) { return t < 0.2 || t > 2.8 ? nan() : 60.0 + 0.45 + vib (t, 0.2, 30.0); };
        const auto x = voiceCurve (fs, 3.1, curve);
        const auto y = correct (x, fs, full);
        std::vector<double> tm;
        const auto co = center (midiTrack (y, fs, tm), 0.09);
        int flips = 0; int side = 0; double lo = 1e9, hi = -1e9;
        for (size_t i = 0; i < co.size(); ++i)
        {
            if (tm[i] < 0.5 || tm[i] > 2.7 || std::isnan (co[i])) continue;
            const int s = co[i] < 60.5 ? -1 : 1;
            if (side != 0 && s != side) ++flips;
            side = s; lo = std::min (lo, co[i]); hi = std::max (hi, co[i]);
        }
        std::printf ("D  between two notes (+45 c, vibrato +-30 c), strength 100: output center %.2f .. %.2f (MIDI), target changes %d\n", lo, hi, flips);
    }
    // E: a scoop into a note (from 150 c below over 120 ms), landing 20 c flat
    {
        auto curve = [&] (double t) { return t < 0.2 || t > 1.8 ? nan() : 64.0 - 1.5 + 1.3 * smooth ((t - 0.2) / 0.12) + vib (t, 0.2, 20.0); };
        const auto x = voiceCurve (fs, 2.1, curve);
        const auto y = correct (x, fs, full);
        std::vector<double> tm, tmi;
        const auto out = midiTrack (y, fs, tm), in = midiTrack (x, fs, tmi);
        double scoopDiff = 0; int n = 0;
        for (size_t i = 0; i < out.size() && i < in.size(); ++i)
            if (tm[i] > 0.24 && tm[i] < 0.30 && ! std::isnan (out[i]) && ! std::isnan (in[i])) { scoopDiff += std::abs (100 * (out[i] - in[i])); ++n; }
        const auto co = center (out, 0.09);
        double over = 0; for (size_t i = 0; i < co.size(); ++i) if (tm[i] > 0.3 && tm[i] < 1.0 && ! std::isnan (co[i])) over = std::max (over, 100 * (co[i] - 64.0));
        std::printf ("E  scoop from -150 c into a note 20 c flat: during the scoop out vs in %.1f c on average; center later %+.1f c at most; settled %+.1f c\n",
                     n ? scoopDiff / n : nan(), over, stats (out, tm, 1.0, 1.7, 64.0).first);
    }
    // F: a fast run (110 ms notes, each 15 c sharp), then a held note
    {
        const int run[] = { 60, 62, 64, 65, 67, 65, 64, 62, 60, 62, 64, 65 };
        auto curve = [&] (double t)
        {
            if (t < 0.2 || t > 2.6) return nan();
            const int k = (int) ((t - 0.2) / 0.11);
            if (k < 12) return run[k] + 0.15;
            return 67.0 + 0.15 + vib (t, 0.2 + 12 * 0.11, 20.0);
        };
        const auto x = voiceCurve (fs, 2.9, curve);
        const auto y = correct (x, fs, full);
        std::vector<double> tm, tmi;
        const auto out = midiTrack (y, fs, tm), in = midiTrack (x, fs, tmi);
        int glitches = 0, frames = 0; double moved = 0;
        for (size_t i = 0; i < out.size() && i < in.size(); ++i)
            if (tm[i] > 0.25 && tm[i] < 0.2 + 12 * 0.11 && ! std::isnan (out[i]) && ! std::isnan (in[i]))
            {
                const double d = 100 * (out[i] - in[i]);
                moved += d; ++frames;
                if (std::abs (d) > 40) ++glitches;
            }
        std::printf ("F  fast run (110 ms notes, +15 c): output moved %+.1f c on average during the run, %d of %d frames off by more than 40 c; held note after: %+.1f c\n",
                     frames ? moved / frames : nan(), glitches, frames, stats (out, tm, 2.0, 2.5, 67.0).first);
    }
}

// --diag-labtone: THE_LAB's distortion tones (999.76 Hz and 6.3 kHz at -6 dBFS) through the whole plugin
// at Natural Polish with Denoise 0 and Reverb off, Mix / Track, pitch correction on / off: the strongest
// spectral peaks after 6.5 s, in dB re the strongest one (Blackman-Harris, FFT 65536)
void diagnoseLabTone()
{
    const double fs = 48000.0;
    const int N = 65536;
    vs::Fft fft; fft.prepare (N);
    std::vector<float> fr ((size_t) N), win ((size_t) N);
    for (int i = 0; i < N; ++i)
    {
        const double a = 2 * kPi * i / (N - 1);
        win[(size_t) i] = (float) (0.35875 - 0.48829 * std::cos (a) + 0.14128 * std::cos (2 * a) - 0.01168 * std::cos (3 * a));
    }
    std::vector<vs::Fft::cpx> X ((size_t) N / 2 + 1);
    for (double f0 : { 999.76, 6300.0 })
        for (int track = 0; track < 2; ++track)
            for (int pitchOn = 0; pitchOn < 2; ++pitchOn)
            {
                Rig r (fs, track == 1, [&] (VocalStudioAudioProcessor& p)
                {
                    set (p, IDs::denoise, 0); set (p, IDs::revType, 0); set (p, IDs::doubler, 0); set (p, IDs::pitchOn, (float) pitchOn);
                });
                std::vector<float> x ((size_t) (8.5 * fs));
                for (size_t i = 0; i < x.size(); ++i) x[i] = 0.5f * (float) std::sin (2 * kPi * f0 * (double) i / fs);
                const auto y = r.run (x);
                const size_t s0 = y.size() - (size_t) N;
                for (int i = 0; i < N; ++i) fr[(size_t) i] = y[s0 + (size_t) i] * win[(size_t) i];
                fft.forwardReal (fr.data(), X.data());
                std::vector<double> mag (X.size());
                for (size_t b = 0; b < X.size(); ++b) mag[b] = 20.0 * std::log10 (std::abs (X[b]) + 1e-20);
                // local maxima, strongest first
                std::vector<std::pair<double, size_t>> peaks;
                for (size_t b = 3; b + 3 < mag.size(); ++b)
                    if (mag[b] > mag[b - 1] && mag[b] >= mag[b + 1] && mag[b] > mag[b - 2] && mag[b] >= mag[b + 2]) peaks.push_back ({ mag[b], b });
                std::sort (peaks.begin(), peaks.end(), [] (auto& a, auto& b) { return a.first > b.first; });
                const double top = peaks.empty() ? 0.0 : peaks[0].first;
                std::printf ("%7.2f Hz, %s, pitch %s:", f0, track ? "Track" : "Mix  ", pitchOn ? "on " : "off");
                int shown = 0;
                for (auto& [m, b] : peaks)
                {
                    // skip the main lobe's own shoulders (within 6 bins of a stronger peak already shown)
                    if (shown >= 8 || m < top - 120.0) break;
                    std::printf ("  %.1f Hz %+.1f dB", b * fs / N, m - top);
                    ++shown;
                }
                std::printf ("\n");
            }
}

// --diag-defaults: which Speed, Strength and Tolerance sound most natural? Speed: vibrato kept vs how
// far the center lags (overshoot on drifts, after scoops and legato steps). Strength and Tolerance:
// where notes that are 5 to 50 cents off end up.
void diagnoseDefaults()
{
    using namespace natdiag;
    const double fs = 48000.0;
    auto vib = [] (double t, double t0, double cents) { const double d = std::clamp ((t - t0 - 0.3) / 0.4, 0.0, 1.0); return 0.01 * cents * d * std::sin (2 * kPi * 5.6 * (t - t0)); };
    auto smooth = [] (double x) { x = std::clamp (x, 0.0, 1.0); return x * x * (3 - 2 * x); };
    const auto held = voiceCurve (fs, 3.6, [&] (double t) { return t < 0.2 || t > 3.2 ? nan() : 60.0 - 0.30 + vib (t, 0.2, 25.0); });
    const auto drift = voiceCurve (fs, 3.0, [&] (double t) { return t < 0.2 || t > 2.6 ? nan() : 62.0 - 0.40 + 0.50 * smooth ((t - 0.4) / 1.2) + vib (t, 0.2, 10.0); });
    const auto scoop = voiceCurve (fs, 2.1, [&] (double t) { return t < 0.2 || t > 1.8 ? nan() : 64.0 - 1.5 + 1.3 * smooth ((t - 0.2) / 0.12) + vib (t, 0.2, 20.0); });
    const auto legato = voiceCurve (fs, 3.3, [&] (double t)
    {
        if (t < 0.2 || t > 3.0) return nan();
        double m;
        if (t < 1.0) m = 60.0 - 0.25;
        else if (t < 1.08) m = 60.0 - 0.25 + 4.45 * smooth ((t - 1.0) / 0.08);
        else if (t < 1.9) m = 64.2;
        else if (t < 1.98) m = 64.2 + 2.65 * smooth ((t - 1.9) / 0.08);
        else m = 66.85;
        return m + vib (t, t < 1.0 ? 0.2 : t < 1.9 ? 1.0 : 1.9, 20.0);
    });
    std::printf ("Speed (strength 100, tolerance 0):\n  speed  vibrato kept  center settled  drift overshoot  after a scoop  legato notes (err / overshoot)\n");
    for (float sp : { 0.15f, 0.25f, 0.35f, 0.45f, 0.55f, 0.70f })
    {
        vs::PitchCorrector::Params pp; pp.strength = 1.0f; pp.speed = sp; pp.toleranceCents = 0.0f;
        std::vector<double> tm, tmi;
        const auto yo = midiTrack (correct (held, fs, pp), fs, tm);
        const auto yi = midiTrack (held, fs, tmi);
        const double vk = stats (yo, tm, 1.0, 3.0, 60.0).second / stats (yi, tmi, 1.0, 3.0, 60.0).second;
        const auto co = center (yo, 0.09);
        double settle = nan();
        for (size_t i = 0; i < co.size(); ++i) if (tm[i] > 0.25 && ! std::isnan (co[i]) && std::abs (100.0 * (co[i] - 60.0)) < 5.0) { settle = tm[i] - 0.2; break; }
        auto worstFrom = [&] (const std::vector<float>& x, double ref, double t0, double t1, bool signedUp)
        {
            std::vector<double> t2;
            const auto c = center (midiTrack (correct (x, fs, pp), fs, t2), 0.09);
            double w = 0;
            for (size_t i = 0; i < c.size(); ++i)
                if (t2[i] > t0 && t2[i] < t1 && ! std::isnan (c[i])) w = std::max (w, signedUp ? 100 * (c[i] - ref) : std::abs (100 * (c[i] - ref)));
            return w;
        };
        const double dr = worstFrom (drift, 62.0, 0.5, 2.4, false), sc = worstFrom (scoop, 64.0, 0.3, 1.0, true);
        std::vector<double> t3;
        const auto lo = midiTrack (correct (legato, fs, pp), fs, t3);
        const double e2 = stats (lo, t3, 1.4, 1.85, 64.0).first, e3 = stats (lo, t3, 2.3, 2.9, 67.0).first;
        const auto lc = center (lo, 0.09);
        double ov = 0;
        for (size_t i = 0; i < lc.size(); ++i)
        {
            if (std::isnan (lc[i])) continue;
            if (t3[i] > 1.1 && t3[i] < 1.5) ov = std::max (ov, 100 * (lc[i] - 64.0));
            if (t3[i] > 2.0 && t3[i] < 2.4) ov = std::max (ov, 100 * (lc[i] - 67.0));
        }
        std::printf ("  %3.0f %%     %4.0f %%        %.2f s          %5.1f c          %+5.1f c       %+5.1f / %+5.1f c,  %+5.1f c\n",
                     sp * 100.0f, 100.0 * vk, settle, dr, sc, e2, e3, ov);
    }
    std::printf ("\nWhere held notes end up (speed 35, cents re the note; in: how far off it was sung):\n  strength  tol     in: -5      -15      -30      -50\n");
    std::vector<std::vector<float>> notes;
    for (double off : { 0.05, 0.15, 0.30, 0.50 })
        notes.push_back (voiceCurve (fs, 2.4, [&, off] (double t) { return t < 0.2 || t > 2.2 ? nan() : 60.0 - off + vib (t, 0.2, 20.0); }));
    for (float st : { 0.7f, 0.8f, 0.85f, 0.9f, 1.0f })
        for (float tol : { 5.0f, 8.0f, 10.0f })
        {
            vs::PitchCorrector::Params pp; pp.strength = st; pp.speed = 0.35f; pp.toleranceCents = tol;
            std::printf ("  %4.0f %%  %4.0f c ", st * 100.0f, tol);
            for (auto& x : notes)
            {
                std::vector<double> tm;
                std::printf ("  %+6.1f c", stats (midiTrack (correct (x, fs, pp), fs, tm), tm, 0.9, 2.1, 60.0).first);
            }
            std::printf ("\n");
        }
}

// Natural pitch correction: sung phrases with known pitch curves through the corrector
void testNaturalCorrection()
{
    using namespace natdiag;
    std::printf ("\n-- natural pitch correction (sung phrases with known pitch curves) --\n");
    const double fs = 48000.0;
    auto vib = [] (double t, double t0, double cents) { const double d = std::clamp ((t - t0 - 0.3) / 0.4, 0.0, 1.0); return 0.01 * cents * d * std::sin (2 * kPi * 5.6 * (t - t0)); };
    auto smooth = [] (double x) { x = std::clamp (x, 0.0, 1.0); return x * x * (3 - 2 * x); };
    const vs::PitchCorrector::Params def;                        // the plugin's defaults
    vs::PitchCorrector::Params full = def; full.strength = 1.0f; full.toleranceCents = 0.0f;
    juce::String rows;

    // legato: C 25 c flat, an 80 ms glide to E 20 c sharp, then to G 15 c flat
    {
        const auto x = voiceCurve (fs, 3.3, [&] (double t)
        {
            if (t < 0.2 || t > 3.0) return nan();
            double m;
            if (t < 1.0) m = 60.0 - 0.25;
            else if (t < 1.08) m = 60.0 - 0.25 + 4.45 * smooth ((t - 1.0) / 0.08);
            else if (t < 1.9) m = 64.2;
            else if (t < 1.98) m = 64.2 + 2.65 * smooth ((t - 1.9) / 0.08);
            else m = 66.85;
            return m + vib (t, t < 1.0 ? 0.2 : t < 1.9 ? 1.0 : 1.9, 20.0);
        });
        std::vector<double> tm;
        const auto out = midiTrack (correct (x, fs, full), fs, tm);
        const double e2 = stats (out, tm, 1.4, 1.85, 64.0).first, e3 = stats (out, tm, 2.3, 2.9, 67.0).first;
        const auto c = center (out, 0.09);
        double ov = 0;
        for (size_t i = 0; i < c.size(); ++i)
        {
            if (std::isnan (c[i])) continue;
            if (tm[i] > 1.1 && tm[i] < 1.5) ov = std::max (ov, 100 * (c[i] - 64.0));
            if (tm[i] > 2.0 && tm[i] < 2.4) ov = std::max (ov, 100 * (c[i] - 67.0));
        }
        note ("legato steps, strength 100: notes after the steps " + juce::String (e2, 1) + " and " + juce::String (e3, 1)
              + " c (1.3.0: +19.0 and -4.1), largest overshoot " + juce::String (ov, 1) + " c (1.3.0: 23.6)");
        check (std::abs (e2) < 5.0 && std::abs (e3) < 5.0, "legato: a note reached by a smooth glide is corrected (within 5 cents)");
        check (ov < 10.0, "legato: no overshoot of 10 cents or more after a step");
        rows << "| Legato steps (C -25 c, glide to E +20 c, to G -15 c), strength 100 | notes after the steps " << juce::String (e2, 1) << " / "
             << juce::String (e3, 1) << " c, overshoot " << juce::String (ov, 1) << " c | +19.0 / -4.1 c, overshoot 23.6 c |\n";
    }
    // vibrato: kept at the default Speed, reduced (not widened) at Speed 100
    {
        const auto x = voiceCurve (fs, 3.6, [&] (double t) { return t < 0.2 || t > 3.2 ? nan() : 60.0 - 0.30 + vib (t, 0.2, 25.0); });
        std::vector<double> tmi;
        const double vin = stats (midiTrack (x, fs, tmi), tmi, 1.0, 3.0, 60.0).second;
        vs::PitchCorrector::Params fast = full; fast.speed = 1.0f;
        std::vector<double> t1, t2;
        const auto o1 = midiTrack (correct (x, fs, def), fs, t1), o2 = midiTrack (correct (x, fs, fast), fs, t2);
        const double k1 = stats (o1, t1, 1.0, 3.0, 60.0).second / vin, k2 = stats (o2, t2, 1.0, 3.0, 60.0).second / vin;
        const double c1 = stats (o1, t1, 1.0, 3.0, 60.0).first;
        note ("held note 30 c flat with vibrato: defaults leave it " + juce::String (c1, 1) + " c, vibrato " + juce::String (juce::roundToInt (100 * k1))
              + " %; Speed 100: vibrato " + juce::String (juce::roundToInt (100 * k2)) + " % (1.3.0: 112 %)");
        check (k1 > 0.95 && k1 < 1.05, "the default Speed keeps vibrato as sung");
        check (k2 < 0.8, "Speed 100 flattens vibrato (it used to widen it)");
        check (c1 > -10.0 && c1 < -3.0, "the defaults bring a note 30 cents flat to within 10 cents, and leave a little");
        rows << "| Held note 30 c flat, vibrato +-25 c | defaults: " << juce::String (c1, 1) << " c, vibrato " << juce::String (juce::roundToInt (100 * k1))
             << " %; Speed 100: vibrato " << juce::String (juce::roundToInt (100 * k2)) << " % | defaults (70/35/8): -14.7 c; Speed 100: vibrato 112 % |\n";
    }
    // a scoop into a note: kept as sung, and no overshoot after it; a slow drift: little overshoot
    {
        const auto x = voiceCurve (fs, 2.1, [&] (double t) { return t < 0.2 || t > 1.8 ? nan() : 64.0 - 1.5 + 1.3 * smooth ((t - 0.2) / 0.12) + vib (t, 0.2, 20.0); });
        std::vector<double> tm, tmi;
        const auto out = midiTrack (correct (x, fs, full), fs, tm), in = midiTrack (x, fs, tmi);
        double d = 0; int n = 0;
        for (size_t i = 0; i < out.size() && i < in.size(); ++i)
            if (tm[i] > 0.24 && tm[i] < 0.30 && ! std::isnan (out[i]) && ! std::isnan (in[i])) { d += std::abs (100 * (out[i] - in[i])); ++n; }
        const auto c = center (out, 0.09);
        double ov = 0; for (size_t i = 0; i < c.size(); ++i) if (tm[i] > 0.3 && tm[i] < 1.0 && ! std::isnan (c[i])) ov = std::max (ov, 100 * (c[i] - 64.0));
        const auto y = voiceCurve (fs, 3.0, [&] (double t) { return t < 0.2 || t > 2.6 ? nan() : 62.0 - 0.40 + 0.50 * smooth ((t - 0.4) / 1.2) + vib (t, 0.2, 10.0); });
        std::vector<double> t3;
        const auto dc = center (midiTrack (correct (y, fs, full), fs, t3), 0.09);
        double dr = 0; for (size_t i = 0; i < dc.size(); ++i) if (t3[i] > 0.5 && t3[i] < 2.4 && ! std::isnan (dc[i])) dr = std::max (dr, std::abs (100 * (dc[i] - 62.0)));
        note ("scoop: kept within " + juce::String (n ? d / n : 99.0, 1) + " c of the input, overshoot after " + juce::String (ov, 1)
              + " c (1.3.0: 13.9); slow drift: center off by " + juce::String (dr, 1) + " c at most (1.3.0: 14.8)");
        check (n > 0 && d / n < 8.0, "a scoop into a note stays as sung");
        check (ov < 6.0, "no overshoot after a scoop");
        check (dr < 12.0, "a slow drift within a note is followed without a large overshoot");
        rows << "| Scoop from -150 c into a note 20 c flat, strength 100 | overshoot after it " << juce::String (ov, 1) << " c | 13.9 c |\n"
             << "| Slow drift -40 to +10 c in 1.2 s, strength 100 | center off by " << juce::String (dr, 1) << " c at most | 14.8 c |\n";
    }
    report << "## Natural pitch correction\n\nSung phrases with known pitch curves, through the pitch corrector alone (Chromatic). "
              "Output pitch tracked every 5 ms; 'center' = averaged over one vibrato cycle. `VocalTest --diag-natural` and "
              "`--diag-defaults` have the full measurements.\n\n| Phrase | 1.3.1 | 1.3.0 |\n|---|---|---|\n" << rows << "\n";
}

// Which note a sung note is corrected to: the nearest one the Key, Scale and note switches allow. Worked out
// here independently of the corrector (the test writes its scales out again).
namespace pitchtargets
{
    inline int allowedPitchClasses (int key, int scaleMask, int notesOff)
    {
        int m = 0;
        for (int i = 0; i < 12; ++i) if ((scaleMask >> i) & 1) m |= 1 << ((i + key) % 12);
        m &= ~notesOff & 0xfff;
        return m == 0 ? 0xfff : m;              // no note allowed at all = every note (the plugin's rule)
    }
    inline int nearestAllowedNote (double sung, int allowed)
    {
        int best = -1; double bd = 1e9;
        for (int n = (int) std::floor (sung) - 8; n <= (int) std::ceil (sung) + 8; ++n)
            if (n >= 0 && ((allowed >> (n % 12)) & 1) != 0 && std::abs (sung - n) < bd) { bd = std::abs (sung - n); best = n; }
        return best;
    }
    inline juce::String noteName (int midi) { return juce::String (vs::Scales::noteName (midi)) + juce::String (midi / 12 - 1); }
    inline int maskOf (std::initializer_list<int> intervals) { int m = 0; for (int i : intervals) m |= 1 << i; return m; }
}

// Key, Scale and the 12 note switches pick the target note: through the whole plugin, Strength 100 %,
// Tolerance 0, at 44.1 / 48 / 96 kHz, in Mix and Track mode.
void testPitchTargets()
{
    using namespace pitchtargets;
    std::printf ("\n-- pitch correction: Key, Scale and the note switches pick the target note --\n");
    const int chromatic = 0xfff, major = maskOf ({ 0, 2, 4, 5, 7, 9, 11 }), minor = maskOf ({ 0, 2, 3, 5, 7, 8, 10 });
    struct Case { const char* name; int key, scale, scaleMask, notesOff; };    // notesOff: switched-off pitch classes, bit 0 = C
    const Case cases[] {
        { "Chromatic", 0, 0, chromatic, 0 },
        { "C Major", 0, 1, major, 0 },
        { "E Minor", 4, 2, minor, 0 },
        { "C Major, Note E off", 0, 1, major, 1 << 4 },
        { "Chromatic, Notes F# and B off", 0, 0, chromatic, (1 << 6) | (1 << 11) },
        { "C Major, every note switch off", 0, 1, major, 0xfff },
    };
    struct Run { int c; double fs; bool track; };
    const Run runs[] {
        { 0, 48000, false }, { 0, 44100, false }, { 0, 96000, false }, { 0, 48000, true }, { 0, 96000, true },
        { 1, 48000, false }, { 1, 44100, false }, { 1, 96000, false }, { 1, 48000, true },
        { 2, 48000, false }, { 2, 48000, true },
        { 3, 48000, false }, { 4, 48000, false }, { 5, 48000, false } };
    juce::String rows;
    for (const auto& rn : runs)
    {
        const Case& c = cases[rn.c];
        const double fs = rn.fs;
        // twelve notes G3..F#4, each sung 30 cents sharp or flat (alternately), 15-cent vibrato, 0.2 s apart
        const double noteSec = 1.4, step = 1.6, first = 0.2;
        std::vector<Note> notes; std::vector<double> sung;
        for (int i = 0; i < 12; ++i)
        {
            sung.push_back (55 + i + (i % 2 == 0 ? 0.30 : -0.30));
            notes.push_back ({ first + i * step, noteSec, sung.back() });
        }
        const auto v = voice (fs, notes, first + 12 * step + 0.3, 15.0, 0.25);
        Rig r (fs, rn.track, [&c] (VocalStudioAudioProcessor& p)
        {
            neutral (p);
            set (p, IDs::pitchOn, 1); set (p, IDs::pitchStrength, 100); set (p, IDs::pitchSpeed, 50); set (p, IDs::pitchTolerance, 0);
            set (p, IDs::key, (float) c.key); set (p, IDs::scale, (float) c.scale);
            for (int pc = 0; pc < 12; ++pc) set (p, IDs::note (pc), ((c.notesOff >> pc) & 1) != 0 ? 0.0f : 1.0f);
        });
        const int L = r.p->getLatencySamples();
        const auto y = r.run (v, 512, L);
        const std::vector<float> out (y.begin() + L, y.begin() + L + (long) v.size());
        std::vector<double> tm;
        const auto tr = yinTrack (out, fs, 0.01, tm);
        const int allowed = allowedPitchClasses (c.key, c.scaleMask, c.notesOff);
        double worst = 0; juce::String moved;
        for (int i = 0; i < 12; ++i)
        {
            const int want = nearestAllowedNote (sung[(size_t) i], allowed);
            const double t0 = notes[(size_t) i].startSec;
            const double e = meanCents (tr, tm, t0 + 0.7, t0 + 1.25, want);
            worst = std::max (worst, std::abs (e));
            if (want != 55 + i)
                moved << (moved.isEmpty() ? "" : ", ") << noteName (55 + i) << (i % 2 == 0 ? " +30 c" : " -30 c") << " -> " << noteName (want);
        }
        const juce::String where = juce::String (rn.track ? "Track" : "Mix") + " @ " + juce::String (fs / 1000.0, 1) + " kHz";
        note (juce::String (c.name) + ", " + where + ": worst " + juce::String (worst, 1) + " c" + (moved.isEmpty() ? juce::String() : "; " + moved));
        check (worst < 6.0, juce::String (c.name) + " (" + where + "): every note within 6 cents of the nearest allowed note");
        rows << "| " << c.name << " | " << where << " | " << juce::String (worst, 1) << " c | " << (moved.isEmpty() ? juce::String ("-") : moved) << " |\n";
    }
    report << "## Pitch correction: Key, Scale and note switches\n\n"
              "Twelve synthetic sung notes (G3 to F#4, each 30 cents sharp or flat, 15-cent vibrato) through the whole plugin, "
              "Strength 100 %, Tolerance 0. Each note must end up on the nearest note the Key, Scale and note switches allow, "
              "worked out in the test independently of the corrector. Error = the corrected pitch's mean against that note, "
              "0.7 to 1.25 s into the note. With every note switched off, the plugin corrects to every note.\n\n"
              "| Key / Scale / switches | Mode | Worst error | Sent to another note |\n|---|---|---|---|\n" << rows << "\n";
}

void diagnosePsola()
{
    const double fs = 48000.0;
    const int n = (int) (14 * fs);
    for (double minHz : { 100.0, 60.0 })
        for (double nz : { 0.0, 0.03 })
        {
            auto x = noise (fs, 14.0, nz > 0 ? nz : 1e-9, 21);
            for (int i = 0; i < n; ++i) x[(size_t) i] += 0.25f * (float) std::sin (2 * kPi * 999.76 * i / fs);
            int64_t shifted = 0, pulled = 0;
            auto render = [&] (bool moved)
            {
                vs::PitchCorrector pc; pc.prepare (fs, 512, minHz);
                struct S { vs::PitchCorrector& p; int64_t& a; int64_t& b; ~S() { a += p.statShifted; b += p.statPulled; } } st { pc, shifted, pulled };
                vs::PitchCorrector::Params pp; pp.strength = 0.7f; pp.speed = 0.35f; pp.toleranceCents = 8.0f;
                pc.setParams (pp); pc.setEnabled (true);
                std::vector<float> y (x);
                for (int s = 0; s < n; s += 512)
                {
                    pp.toleranceCents = (moved && s >= (int) (3 * fs) && s < (int) (5 * fs)) ? 50.0f : 8.0f;
                    pc.setParams (pp);
                    pc.process (&y[(size_t) s], std::min (512, n - s));
                    if (! moved && nz > 0 && minHz > 99 && s % 12288 == 0 && s < (int) (3 * fs))
                        std::printf ("    t %.2f s: detected %.2f Hz, correction %.2f cents\n", s / fs, 440.0 * std::pow (2.0, (pc.curMidi.load() - 69.0) / 12.0), pc.curCorrCents.load());
                }
                return y;
            };
            auto a = render (false), b = render (true);
            std::printf ("\n");
            for (auto* y : { &a, &b })
            {
                std::printf ("  %s peak Hz (from 1.5, 5.5, 7, 9, 11 s):", y == &a ? "untouched" : "moved    ");
                const int N = 32768;
                vs::Fft fft; fft.prepare (N);
                std::vector<float> fr ((size_t) N); std::vector<std::complex<float>> X ((size_t) N / 2 + 1);
                for (double t0 : { 1.5, 5.5, 7.0, 9.0, 11.0 })
                {
                    for (int i = 0; i < N; ++i) fr[(size_t) i] = (*y)[(size_t) (t0 * fs) + (size_t) i] * (float) (0.5 - 0.5 * std::cos (2 * kPi * i / N));
                    fft.forwardReal (fr.data(), X.data());
                    int best = 0; double bv = 0;
                    for (int k = (int) (900.0 * N / fs); k < (int) (1100.0 * N / fs); ++k) if (std::abs (X[(size_t) k]) > bv) { bv = std::abs (X[(size_t) k]); best = k; }
                    const double l = std::log (std::abs (X[(size_t) best - 1]) + 1e-20), c = std::log (bv + 1e-20), r = std::log (std::abs (X[(size_t) best + 1]) + 1e-20);
                    std::printf (" %8.2f", (best + 0.5 * (l - r) / (l - 2 * c + r)) * fs / N);
                }
                std::printf ("\n");
            }
            std::printf ("minHz %3.0f noise %.2f  null after return:", minHz, nz);
            for (double t : { 2.0, 5.5, 6.5, 8.0, 10.0, 12.5 })
            {
                const size_t s0 = (size_t) (t * fs), s1 = (size_t) ((t + 1.0) * fs);
                double e = 0, ea = 0;
                for (size_t i = s0; i < s1; ++i) { const double d = (double) b[i] - a[i]; e += d * d; ea += (double) a[i] * a[i]; }
                std::printf (" %6.1f", 10 * std::log10 ((e + 1e-30) / (ea + 1e-30)));
            }
            std::printf ("   (grains shifted %lld, drifting %lld)\n", (long long) shifted, (long long) pulled);
        }
    // a sung voice (vibrato, glides): does the grid drift ever engage?
    {
        auto v = voice (fs, { { 0.0, 2.0, 57.3 }, { 2.2, 2.2, 63.75 } }, 4.5);
        auto flat = voice (fs, { { 0.0, 2.0, 57.3 }, { 2.2, 2.2, 63.75 } }, 4.5, 0.0);
        v.insert (v.end(), flat.begin(), flat.end());
        vs::PitchCorrector pc; pc.prepare (fs, 512, 60.0);
        vs::PitchCorrector::Params pp; pp.strength = 0.7f; pp.speed = 0.35f; pp.toleranceCents = 8.0f;
        pc.setParams (pp); pc.setEnabled (true);
        for (size_t s = 0; s < v.size(); s += 512) pc.process (&v[s], (int) std::min<size_t> (512, v.size() - s));
        std::printf ("sung notes (with vibrato, then straight): grains shifted %lld, drifting %lld\n", (long long) pc.statShifted, (long long) pc.statPulled);
    }
}

// --diag-trackfx: a steady 999.76 Hz tone and a sine sweep through Track mode, stage by stage
void diagnoseTrackFx()
{
    const double fs = 48000.0;
    struct Cfg { const char* name; std::vector<std::pair<const char*, double>> vals; };
    std::vector<Cfg> cfgs {
        { "as reported", { { IDs::revType, 0 } } },
        { "pitch off", { { IDs::revType, 0 }, { IDs::pitchOn, 0 } } },
        { "denoise 0", { { IDs::revType, 0 }, { IDs::denoise, 0 } } },
        { "both off", { { IDs::revType, 0 }, { IDs::denoise, 0 }, { IDs::pitchOn, 0 } } } };
    // tone: spectrum of 65536 samples from 5 s on
    const int N = 65536;
    vs::Fft fft; fft.prepare (N);
    for (auto& cf : cfgs)
    {
        const int n = (int) (8 * fs);
        std::vector<float> x ((size_t) n);
        for (int i = 0; i < n; ++i) x[(size_t) i] = 0.501f * (float) std::sin (2 * kPi * 999.76 * i / fs);
        Rig r (fs, true, [&cf] (VocalStudioAudioProcessor& p) { for (auto& [id, v] : cf.vals) set (p, id, (float) v); });
        const int L = r.p->getLatencySamples();
        auto y = r.run (x, 512, L);
        std::vector<float> fr ((size_t) N), in ((size_t) N);
        std::vector<std::complex<float>> X ((size_t) N / 2 + 1), XI ((size_t) N / 2 + 1);
        const size_t s0 = (size_t) (5 * fs);
        for (int i = 0; i < N; ++i)
        {
            const float w = (float) (0.5 - 0.5 * std::cos (2 * kPi * i / N));
            fr[(size_t) i] = y[s0 + (size_t) L + (size_t) i] * w; in[(size_t) i] = x[s0 + (size_t) i] * w;
        }
        fft.forwardReal (fr.data(), X.data()); fft.forwardReal (in.data(), XI.data());
        const double binHz = fs / N;
        const int kt = (int) std::lround (999.76 / binHz);
        const double ref = std::abs (XI[(size_t) kt]);
        // peaks between 900 and 1100 Hz
        std::vector<std::pair<double, double>> pk;
        for (int k = (int) (900 / binHz); k < (int) (1100 / binHz); ++k)
        {
            const double v = std::abs (X[(size_t) k]);
            if (v > std::abs (X[(size_t) k - 1]) && v >= std::abs (X[(size_t) k + 1])) pk.push_back ({ db (v / ref), k * binHz });
        }
        std::sort (pk.begin(), pk.end(), [] (auto& a, auto& b) { return a.first > b.first; });
        std::printf ("%-12s tone: level %6.1f dB; peaks (dB re input tone @Hz):", cf.name, db (rms (y, s0 + (size_t) L, s0 + (size_t) L + (size_t) N)) - db (rms (x, s0, s0 + (size_t) N)));
        for (size_t i = 0; i < std::min<size_t> (6, pk.size()); ++i) std::printf (" %.1f@%.1f", pk[i].first, pk[i].second);
        double dc = 0; for (int i = 0; i < N; ++i) dc += y[s0 + (size_t) L + (size_t) i];
        std::printf ("  DC %.1f dBFS\n", db (std::abs (dc / N)));

        // log sweep 20 Hz - 22 kHz, -12 dBFS, 6 s, after 1 s of silence: gain by time window
        const double T = 6.0, f1 = 20.0, f2 = 22000.0;
        const int ns = (int) ((T + 2) * fs);
        std::vector<float> sw ((size_t) ns, 0.0f);
        for (int i = 0; i < (int) (T * fs); ++i)
        {
            const double t = i / fs, K = T / std::log (f2 / f1);
            sw[(size_t) i + (size_t) fs] = 0.251f * (float) std::sin (2 * kPi * f1 * K * (std::exp (t / K) - 1.0));
        }
        Rig r2 (fs, true, [&cf] (VocalStudioAudioProcessor& p) { for (auto& [id, v] : cf.vals) set (p, id, (float) v); });
        auto ys = r2.run (sw, 512, L);
        std::printf ("%-12s sweep gain:", cf.name);
        for (double f : { 100.0, 200.0, 500.0, 1000.0, 2000.0, 4000.0, 8000.0, 16000.0 })
        {
            const double t = T * std::log (f / f1) / std::log (f2 / f1);
            const size_t c0 = (size_t) ((1.0 + t - 0.02) * fs), c1 = (size_t) ((1.0 + t + 0.02) * fs);
            std::printf (" %.0fHz %5.1f", f, db (rms (ys, c0 + (size_t) L, c1 + (size_t) L)) - db (rms (sw, c0, c1)));
        }
        std::printf ("\n");
    }
}

void testAnalyze()
{
    std::printf ("\n-- Analyze: auto EQ and key detection --\n");
    const double fs = 48000.0;
    // a melody in D major (D E F# G A B C# D), with a boxy, dull tone to correct
    std::vector<Note> mel;
    const double ns[] = { 62, 64, 66, 67, 69, 71, 73, 74, 69, 66, 62, 67, 71, 74, 69, 62 };
    double t = 0.1;
    for (double m : ns) { mel.push_back ({ t, 0.55, m }); t += 0.65; }
    auto v = voice (fs, mel, t + 0.5, 20, 2.0);
    vs::Biquad box; box.setPeak (fs, 400, 1.2, 6.0);
    vs::Biquad dull; dull.setHighShelf (fs, 4000, -6.0);
    for (auto& s : v) s = dull.process (box.process (s, 0), 0);
    Rig r (fs, false, [] (VocalStudioAudioProcessor& p) { set (p, IDs::pitchStrength, 0); });
    // USE DETECTED before anything was sung: Key and Scale stay as they are (it used to set C major)
    {
        set (*r.p, IDs::key, 4); set (*r.p, IDs::scale, 2);
        const bool applied = r.p->applyDetectedKey();
        const bool kept = (int) r.p->apvts.getRawParameterValue (IDs::key)->load() == 4 && (int) r.p->apvts.getRawParameterValue (IDs::scale)->load() == 2;
        check (! applied && kept && ! r.p->detectedKeyUsable(), "USE DETECTED does nothing until a key has been detected");
        set (*r.p, IDs::key, 0); set (*r.p, IDs::scale, 0);
    }
    r.p->startAnalyze();
    r.run (v);
    const auto msg = r.p->stopAnalyzeAndApply();
    note (msg);
    {
        set (*r.p, IDs::key, 0); set (*r.p, IDs::scale, 0);
        const bool applied = r.p->applyDetectedKey();
        check (applied && (int) r.p->apvts.getRawParameterValue (IDs::key)->load() == 2 && (int) r.p->apvts.getRawParameterValue (IDs::scale)->load() == 1,
               "USE DETECTED sets the detected key (D major)");
    }
    std::array<float, vs::VocalEq::kBands> g {};
    juce::String gs;
    for (int b = 0; b < vs::VocalEq::kBands; ++b) { g[(size_t) b] = r.p->apvts.getRawParameterValue (IDs::eq (b))->load(); gs << juce::String (g[(size_t) b], 1) << " "; }
    note ("EQ gains (63 Hz .. 12.5 kHz): " + gs);
    const int key = (int) r.p->apvts.getRawParameterValue (IDs::key)->load();
    const int scale = (int) r.p->apvts.getRawParameterValue (IDs::scale)->load();
    check (key == 2 && scale == 1, "detects D major");
    check (g[3] < -1.0f || g[2] < -1.0f, "cuts the boxy 250-500 Hz region");
    check (g[6] > 1.0f || g[7] > 1.0f || g[8] > 1.0f, "brightens the dull top");
    report << "## Analyze\n\nA D-major melody with a +6 dB boxy bump at 400 Hz and a -6 dB dull top: \"" << msg << "\" EQ gains (63 Hz to 12.5 kHz): " << gs << "dB.\n\n";
}

// Standalone file player and SAVE PROCESSED
void testFilePlayer()
{
    std::printf ("\n-- standalone: playing a file, and saving it processed --\n");
    const double fs = 48000.0;
    auto v = voice (fs, { { 0.1, 1.0, 57.3 }, { 1.3, 1.0, 62.6 } }, 2.5, 25, 2.0);
    auto nz = noise (fs, 2.5, 0.01, 4);
    for (size_t i = 0; i < v.size(); ++i) v[i] += nz[i];
    const int len = (int) v.size();
    auto setup = [] (VocalStudioAudioProcessor& p) { set (p, IDs::revType, 0); set (p, IDs::doubler, 40); };
    auto makeTake = [&] (const std::vector<float>& x, double rate)
    {
        auto t = std::make_unique<vs::FilePlayer::Take>();
        t->audio.setSize (1, (int) x.size());
        for (int i = 0; i < (int) x.size(); ++i) t->audio.setSample (0, i, x[(size_t) i]);
        t->rate = rate; t->name = "test.wav";
        return t;
    };
    for (int track = 0; track < 2; ++track)
    {
        const juce::String mode = track ? "Track" : "Mix";
        Rig live (fs, track == 1, setup);
        const int L = live.p->getLatencySamples();
        auto ref = live.run (v, 512, L);
        // playing the file = singing the same thing into the input
        Rig fp (fs, track == 1, setup);
        fp.p->player.swapTake (makeTake (v, fs));
        fp.p->player.source.store (true);
        fp.p->player.playing.store (true);
        auto out = fp.run (std::vector<float> ((size_t) len + (size_t) L, 0.0f), 333);
        double d = 0; for (size_t i = 0; i < out.size(); ++i) d = std::max (d, (double) std::abs (out[i] - ref[i]));
        note (mode + ": file played through the chain vs the same audio as live input: " + juce::String (db (d), 1) + " dBFS");
        check (d < 1e-6, "playing a file gives exactly what the same audio through the input gives (" + mode + " mode)");
        check (! fp.p->player.playing.load(), "playback stops at the end of the file (" + mode + " mode)");

        // SAVE PROCESSED: the whole file through a copy of the chain, lined up with the original
        auto take = makeTake (v, fs);
        const auto f = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("vs_render_test.wav");
        OfflineRender rd (*live.p, *take, f);
        rd.run();
        double e = 0;
        for (int i = 0; i < len; ++i) e = std::max (e, (double) std::abs (rd.result.getSample (0, i) - ref[(size_t) (i + L)]));
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatReader> rr (wav.createReaderFor (f.createInputStream().release(), true));
        const bool fileOk = rr != nullptr && rr->lengthInSamples == rd.result.getNumSamples() && rr->numChannels == 2 && (int) rr->sampleRate == (int) fs;
        double fe = 1;
        if (fileOk)
        {
            juce::AudioBuffer<float> back (2, (int) rr->lengthInSamples);
            rr->read (&back, 0, back.getNumSamples(), 0, true, true);
            fe = 0; for (int i = 0; i < back.getNumSamples(); ++i) fe = std::max (fe, (double) std::abs (back.getSample (0, i) - rd.result.getSample (0, i)));
        }
        rr.reset(); f.deleteFile();
        note (mode + ": saved file vs live processing, latency (" + juce::String (rd.latencyTrimmed()) + " samples) trimmed: " + juce::String (db (e), 1)
              + " dBFS; written WAV vs render " + juce::String (db (fe), 1) + " dBFS");
        check (rd.error.isEmpty() && e < 1e-6, "SAVE PROCESSED matches live processing sample for sample, latency trimmed (" + mode + " mode)");
        check (fileOk && fe < 2e-7, "SAVE PROCESSED writes a 24-bit stereo WAV at the file's rate (" + mode + " mode)");
    }
    // a 44.1 kHz file played while the app runs at 48 kHz: converted, pitch and level kept
    {
        const double fr = 44100.0;
        std::vector<float> tone ((size_t) (3 * fr));
        for (size_t i = 0; i < tone.size(); ++i) tone[i] = 0.25f * (float) std::sin (2 * kPi * 1000.0 * (double) i / fr);
        Rig fp (fs, true, [] (VocalStudioAudioProcessor& p) { neutral (p); });
        fp.p->player.swapTake (makeTake (tone, fr));
        fp.p->player.source.store (true);
        fp.p->player.playing.store (true);
        auto out = fp.run (std::vector<float> ((size_t) (3.2 * fs), 0.0f));
        int zc = 0; const size_t a = (size_t) (1.0 * fs), b = (size_t) (2.0 * fs);
        for (size_t i = a + 1; i < b; ++i) if (out[i - 1] < 0 && out[i] >= 0) ++zc;
        const double lvl = db (rms (out, a, b)) - db (0.25 / std::sqrt (2.0));
        note ("44.1 kHz file at 48 kHz: " + juce::String (zc) + " Hz, level " + juce::String (lvl, 2) + " dB");
        check (std::abs (zc - 1000) <= 1 && std::abs (lvl) < 0.5, "a file at another sample rate plays at the right pitch and level");
    }
}

void testDelaySync()
{
    std::printf ("\n-- delay sync and reverb --\n");
    const double fs = 48000.0;
    Rig r (fs, true, [] (VocalStudioAudioProcessor& p)
    {
        neutral (p);
        set (p, IDs::dlyOn, 1); set (p, IDs::dlySync, 1); set (p, IDs::dlyNote, 5); set (p, IDs::dlyMix, 50); set (p, IDs::dlyFeedback, 0);
        set (p, IDs::dlyDuck, 0); set (p, IDs::dlyWidth, 0);
    });
    const int L = r.p->getLatencySamples();
    std::vector<float> imp ((size_t) fs, 0.0f);
    for (int i = 0; i < 48; ++i) imp[(size_t) (4800 + i)] = (float) std::sin (kPi * i / 48.0) * 0.5f;   // short burst
    auto y = r.run (imp, 512, 0);
    // find the echo after the direct sound
    size_t direct = 4800 + (size_t) L, best = 0; double bv = 0;
    for (size_t i = direct + 1000; i < y.size(); ++i) if (std::abs (y[i]) > bv) { bv = std::abs (y[i]); best = i; }
    const double ms = (double) (best - direct) * 1000.0 / fs;
    note ("1/16 at 120 BPM: echo after " + juce::String (ms, 1) + " ms");
    check (std::abs (ms - 125.0) < 2.0, "tempo-synced delay: 1/16 note at 120 BPM = 125 ms");

    for (int type : { 1, 2 })
    {
        Rig rr (fs, true, [type] (VocalStudioAudioProcessor& p) { neutral (p); set (p, IDs::revType, (float) type); set (p, IDs::revMix, 50); set (p, IDs::revDuck, 0); });
        auto yr = rr.run (imp, 512, 0);
        const double tail = rms (yr, (size_t) (0.4 * fs), (size_t) (0.6 * fs));
        note (juce::String (type == 1 ? "Plate" : "Room") + " tail level 0.3 s after: " + juce::String (db (tail), 1) + " dBFS");
        check (db (tail) > -80.0, juce::String (type == 1 ? "plate" : "room") + " reverb produces a tail");
    }
}

// 1.3.11: a Mode / pitch change's deferred reconfigure (the plugin's message thread; on Linux its own thread) and the
// host's prepareToPlay (another thread) must never run configure() at the same time. In 1.3.10 they could, and
// pluginval's parameter fuzzing on Linux corrupted the heap. Here both threads hammer it, then the plugin must still
// report its latency right and play clean audio.
void testPrepareRace()
{
    Rig r (48000.0);
    auto& p = *r.p;
    std::atomic<bool> stop { false };
    std::thread msg ([&]
    {
        for (int k = 0; ! stop.load(); ++k)
        {
            set (p, IDs::mode, (float) (k & 1));
            set (p, IDs::pitchOn, (float) ((k >> 1) & 1));
            p.reconfigureNow();
        }
    });
    const double rates[] = { 44100.0, 96000.0, 48000.0 };
    for (int k = 0; k < 45; ++k)
    {
        p.setRateAndBufferSizeDetails (rates[k % 3], 512);
        p.prepareToPlay (rates[k % 3], 512);
    }
    stop = true;
    msg.join();
    // settle in Mix mode at 48 kHz and check that everything still fits
    set (p, IDs::mode, 0.0f);
    p.reconfigureNow();
    p.setRateAndBufferSizeDetails (48000.0, 512);
    p.prepareToPlay (48000.0, 512);
    r.fs = 48000.0;
    auto x = voice (48000.0, { { 0.1, 0.8, 57.0 } }, 1.0);
    auto y = r.run (x, 512, 24000);
    bool finite = true; double pk = 0;
    for (float v : y) { finite = finite && std::isfinite (v); pk = std::max (pk, (double) std::abs (v)); }
    check (finite && pk > 0.01 && p.getLatencySamples() == p.chainLatency(),
           "prepareToPlay and a Mode change at the same time on two threads: no crash, the plugin still plays");
}

// 1.3.3: an ON switch per section. Off = exactly the section's knobs at zero (same smoothing, sound and latency), no
// click when switched while singing, presets switch every section back on, and a project saved before 1.3.3 (no
// switches in it) opens with every section on.
void testSectionSwitches()
{
    std::printf ("\n-- section ON switches --\n");
    const double fs = 48000.0;
    auto v = voice (fs, { { 0.1, 1.4, 60 }, { 1.6, 1.2, 64 } }, 3.0, 25, 2.0);
    auto nz = noise (fs, 3.0, 0.01, 5);
    for (size_t i = 0; i < v.size(); ++i) v[i] += nz[i];
    // every section doing something: the defaults plus De-room, Breath, Consonant, an EQ curve, the delay and the doubler
    auto busy = [] (VocalStudioAudioProcessor& p)
    {
        set (p, IDs::deroom, 30); set (p, IDs::breath, 20); set (p, IDs::consonant, 30); set (p, IDs::doubler, 30);
        set (p, IDs::dlyOn, 1); set (p, IDs::eq (2), 4); set (p, IDs::eq (6), -3);
    };
    struct Sec { const char* id; const char* name; std::vector<std::pair<const char*, float>> zero; };
    const std::vector<Sec> secs {
        { IDs::cleanOn, "CLEAN", { { IDs::denoise, 0.0f }, { IDs::deroom, 0.0f }, { IDs::deplosive, 0.0f }, { IDs::rumble, 20.0f } } },
        { IDs::toneOn, "TONE", { { IDs::resonance, 0.0f }, { IDs::smooth, 0.0f }, { IDs::deess, 0.0f }, { IDs::consonant, 0.0f }, { IDs::breath, 0.0f }, { IDs::air, 0.0f } } },
        { IDs::eqOn, "TONE EQ", { { IDs::eqAmount, 0.0f } } },
        { IDs::dynOn, "DYNAMICS", { { IDs::rider, 0.0f }, { IDs::comp, 0.0f } } },
        { IDs::spaceOn, "SPACE", { { IDs::revType, 0.0f }, { IDs::dlyOn, 0.0f }, { IDs::doubler, 0.0f } } } };

    for (bool track : { true, false })
        for (auto& s : secs)
        {
            if (! track && juce::String (s.id) != IDs::cleanOn) continue;   // Mix mode (neural denoiser): CLEAN is what differs
            Rig on (fs, track, busy);
            Rig off (fs, track, [&] (VocalStudioAudioProcessor& p) { busy (p); set (p, s.id, 0); });
            Rig zero (fs, track, [&] (VocalStudioAudioProcessor& p) { busy (p); for (auto [id, val] : s.zero) set (p, id, val); });
            std::vector<float> rOn, rOff, rZero;
            auto yOn = on.run (v, 512, 0, &rOn), yOff = off.run (v, 512, 0, &rOff), yZero = zero.run (v, 512, 0, &rZero);
            double same = 0, change = 0, sig = 0;
            for (size_t i = 0; i < v.size(); ++i)
            {
                same = std::max (same, (double) std::max (std::abs (yOff[i] - yZero[i]), std::abs (rOff[i] - rZero[i])));
                change += (double) (yOn[i] - yOff[i]) * (yOn[i] - yOff[i]);
                sig += (double) yOn[i] * yOn[i];
            }
            const juce::String m = track ? " (Track)" : " (Mix)";
            note (juce::String (s.name) + m + ": off vs on " + juce::String (10 * std::log10 (change / sig + 1e-30), 1)
                  + " dB; off vs its knobs at zero: largest difference " + juce::String (same, 9) + "; latency "
                  + juce::String (off.p->getLatencySamples()) + " (on " + juce::String (on.p->getLatencySamples()) + ")");
            check (same == 0.0 && change > 1.0e-6 * sig && off.p->getLatencySamples() == on.p->getLatencySamples(),
                   juce::String (s.name) + m + " off sounds exactly like its knobs at zero, at the same latency");
        }

    // switched off at 1 s and on at 2 s while singing: no click (the click scan's detector)
    auto spikes = [fs] (const std::vector<float>& y)
    {
        const size_t W = (size_t) (0.01 * fs);
        std::vector<double> d3 (y.size(), 0.0), pre (y.size() + 1, 0.0);
        for (size_t i = 0; i + 3 < y.size(); ++i) d3[i] = std::abs (y[i + 3] - 3.0 * y[i + 2] + 3.0 * y[i + 1] - y[i]);
        for (size_t i = 0; i < y.size(); ++i) pre[i + 1] = pre[i] + d3[i];
        double worst = 0;
        for (size_t i = (size_t) (0.5 * fs); i + 3 < y.size() - 4800; ++i)
            worst = std::max (worst, d3[i] / ((pre[i + W] - pre[i - W]) / (double) (2 * W) + 1e-9));
        return worst;
    };
    auto sung = voice (fs, { { 0.0, 3.0, 60 } }, 3.0, 20, 2.0);
    int clicks = 0; double worstRatio = 0; juce::String worstName = "-";
    for (auto& s : secs)
    {
        Rig base (fs, true, busy);
        const double b0 = spikes (base.run (sung));
        Rig r (fs, true, busy);
        auto y = r.run (sung, 512, 0, nullptr, [&] (int64_t at)
        {
            if (at == (int64_t) (1.0 * fs) / 512 * 512) set (*r.p, s.id, 0);
            if (at == (int64_t) (2.0 * fs) / 512 * 512) set (*r.p, s.id, 1);
        });
        const double ratio = spikes (y) / std::max (b0, 1e-9);
        if (ratio > worstRatio) { worstRatio = ratio; worstName = s.name; }
        if (ratio > 3.0) { ++clicks; note ("possible click: " + juce::String (s.name) + " (x" + juce::String (ratio, 1) + ")"); }
    }
    note ("switched off and on while singing: worst " + worstName + " x" + juce::String (worstRatio, 2) + " of its baseline");
    check (clicks == 0, "no click when a section is switched off and on while singing");

    const char* ids[] = { IDs::cleanOn, IDs::toneOn, IDs::eqOn, IDs::dynOn, IDs::spaceOn };
    auto offCount = [&ids] (VocalStudioAudioProcessor& p) { int n = 0; for (auto* id : ids) n += p.apvts.getRawParameterValue (id)->load() < 0.5f ? 1 : 0; return n; };
    {
        // a project from before 1.3.3: the same state without the switches (and without the exact positions)
        VocalStudioAudioProcessor a;
        juce::MemoryBlock st; a.getStateInformation (st);
        auto tree = juce::ValueTree::fromXml (*juce::AudioProcessor::getXmlFromBinary (st.getData(), (int) st.getSize()));
        for (auto* id : ids) tree.removeChild (tree.getChildWithProperty ("id", juce::String (id)), nullptr);
        for (auto c : tree) c.removeProperty ("norm", nullptr);
        juce::MemoryBlock old; juce::AudioProcessor::copyXmlToBinary (*tree.createXml(), old);
        VocalStudioAudioProcessor b;
        for (auto* id : ids) set (b, id, 0);
        b.setStateInformation (old.getData(), (int) old.getSize());
        check (offCount (b) == 0, "a project from before 1.3.3 opens with every section on (in a copy that had them all off)");

        VocalStudioAudioProcessor c;
        set (c, IDs::eqOn, 0); set (c, IDs::spaceOn, 0);
        juce::MemoryBlock st2; c.getStateInformation (st2);
        VocalStudioAudioProcessor d;
        d.setStateInformation (st2.getData(), (int) st2.getSize());
        check (offCount (d) == 2 && d.apvts.getRawParameterValue (IDs::eqOn)->load() < 0.5f && d.apvts.getRawParameterValue (IDs::spaceOn)->load() < 0.5f,
               "sections switched off stay off when the project reopens");

        for (auto* id : ids) set (d, id, 0);
        d.loadFactoryPreset (1);
        check (offCount (d) == 0, "picking a preset switches every section back on");
    }
}

void testStateAndModes()
{
    std::printf ("\n-- state recall, presets, mode switch --\n");
    VocalStudioAudioProcessor a;
    a.loadFactoryPreset (3);
    set (a, IDs::eq (4), -3.3f);
    set (a, IDs::note (6), 0);
    juce::MemoryBlock mb;
    a.getStateInformation (mb);
    VocalStudioAudioProcessor b;
    b.setStateInformation (mb.getData(), (int) mb.getSize());
    bool same = true;
    for (auto* prm : a.getParameters())
        if (auto* rp = dynamic_cast<juce::RangedAudioParameter*> (prm))
            same &= std::abs (rp->getValue() - b.apvts.getParameter (rp->getParameterID())->getValue()) < 1e-6f;
    check (same, "every parameter restored exactly from saved state");
    check (b.getCurrentProgram() == 3, "preset number restored");
    {
        // a host re-sending the current program after loading a project must not reset the knobs moved since
        b.setCurrentProgram (3);
        check (std::abs (b.apvts.getRawParameterValue (IDs::eq (4))->load() + 3.3f) < 0.01f,
               "a host re-sending the current preset number leaves the knobs as they are");
    }
    {
        // your own presets (1.3.5): save, load back exactly, remembered by a project, delete
        const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("ovs-preset-test");
        dir.deleteRecursively();
        dir.createDirectory();
        VocalStudioAudioProcessor::setUserPresetFolderOverride (dir);
        {
            VocalStudioAudioProcessor p;
            auto get = [&p] (const juce::String& id) { return p.apvts.getRawParameterValue (id)->load(); };
            bool ok = true;
            for (int i = 0; i < p.getNumPrograms(); ++i)
            {
                p.loadFactoryPreset (i);
                ok &= ! p.isPresetModified() && p.getCurrentPresetName() == p.getProgramName (i) && ! p.isCurrentPresetUser();
            }
            check (ok, "every factory preset (" + juce::String (p.getNumPrograms()) + ") loads and reads as not edited");
            p.loadFactoryPreset (1);
            set (p, IDs::comp, 72.0f);
            set (p, IDs::eq (3), 2.5f);
            set (p, IDs::dynOn, 0);
            check (p.isPresetModified(), "moving a knob marks the preset edited");
            set (p, IDs::compare, 1);
            check (p.saveUserPreset ("My Test") && p.getUserPresetNames().contains ("My Test"), "a preset of your own saves");
            p.loadFactoryPreset (0);
            check (p.loadUserPreset ("My Test") && std::abs (get (IDs::comp) - 72.0f) < 0.01f && std::abs (get (IDs::eq (3)) - 2.5f) < 0.01f
                       && get (IDs::dynOn) < 0.5f && ! p.isPresetModified() && p.getCurrentPresetName() == "My Test",
                   "and loads back exactly (knobs, EQ bands, section switches)");
            // the family rule (1.3.6): presets never set Compare, Input, Output, Key, Scale or the note switches
            set (p, IDs::compare, 0); set (p, IDs::inGain, 4.0f); set (p, IDs::outGain, -3.0f);
            set (p, IDs::key, 9); set (p, IDs::scale, 2); set (p, IDs::note (1), 1); set (p, IDs::note (6), 0);
            auto setupKept = [&] { return get (IDs::compare) < 0.5f && std::abs (get (IDs::inGain) - 4.0f) < 0.01f && std::abs (get (IDs::outGain) + 3.0f) < 0.01f
                                          && (int) get (IDs::key) == 9 && (int) get (IDs::scale) == 2 && get (IDs::note (1)) > 0.5f && get (IDs::note (6)) < 0.5f; };
            p.loadUserPreset ("My Test");
            const bool keptByOwn = setupKept();
            p.loadFactoryPreset (2);
            const bool keptByFactory = setupKept();
            check (keptByOwn && keptByFactory, "presets (factory and your own) leave Compare, Input, Output, Key, Scale and the note switches alone");
            set (p, IDs::key, 4); set (p, IDs::outGain, 1.0f);
            check (! p.isPresetModified(), "moving Input, Output, Key or a note switch doesn't mark the preset edited");
            p.loadUserPreset ("My Test");
            juce::MemoryBlock st;
            p.getStateInformation (st);
            VocalStudioAudioProcessor q;
            q.setStateInformation (st.getData(), (int) st.getSize());
            check (q.getCurrentPresetName() == "My Test" && q.isCurrentPresetUser() && ! q.isPresetModified(), "a project remembers which preset it uses");
            check (p.deleteUserPreset ("My Test") && ! p.getUserPresetNames().contains ("My Test"), "a preset of your own deletes");
        }
        VocalStudioAudioProcessor::setUserPresetFolderOverride (juce::File());
        dir.deleteRecursively();
    }
    {
        // pluginval's state test: every control at a random position (switches first left between their steps,
        // 0.70 = ON), saved, moved to other random positions (0.95: the same ON), restored - back exactly as saved
        VocalStudioAudioProcessor c;
        std::vector<juce::RangedAudioParameter*> ps;
        for (auto* prm : c.getParameters())
            if (auto* rp = dynamic_cast<juce::RangedAudioParameter*> (prm)) ps.push_back (rp);
        juce::Random rnd (7);
        int wrong = 0, switches = 0;
        for (auto* rp : ps) switches += rp->getNumSteps() == 2 ? 1 : 0;
        for (int round = 0; round < 4; ++round)
        {
            std::vector<float> want;
            for (auto* rp : ps) { rp->setValueNotifyingHost (round == 0 && rp->getNumSteps() == 2 ? 0.7f : rnd.nextFloat()); want.push_back (rp->getValue()); }
            juce::MemoryBlock st; c.getStateInformation (st);
            for (auto* rp : ps) rp->setValueNotifyingHost (round == 0 && rp->getNumSteps() == 2 ? 0.95f : rnd.nextFloat());
            c.setStateInformation (st.getData(), (int) st.getSize());
            for (size_t i = 0; i < ps.size(); ++i)
                if (std::abs (ps[i]->getValue() - want[i]) > 1.0e-4f && ++wrong <= 6)
                    note ("not restored: " + ps[i]->getName (40) + " = " + juce::String (ps[i]->getValue(), 4) + " instead of " + juce::String (want[i], 4));
        }
        check (wrong == 0, "pluginval's state test: random positions and switches left between steps (" + juce::String (switches)
                           + " switches) come back exactly, 4 rounds");
    }

    Rig r (48000.0);
    const int mixL = r.p->getLatencySamples();
    set (*r.p, IDs::pitchOn, 0);
    set (*r.p, IDs::mode, 1);
    r.p->reconfigureNow();
    const int trL = r.p->getLatencySamples();
    set (*r.p, IDs::pitchOn, 1);
    r.p->reconfigureNow();
    const int trPitchL = r.p->getLatencySamples();
    note ("latency: Mix " + juce::String (mixL / 48.0, 1) + " ms, Track " + juce::String (trL / 48.0, 1) + " ms, Track + pitch " + juce::String (trPitchL / 48.0, 1) + " ms");
    check (trL < mixL && trPitchL > trL, "mode and pitch switches reconfigure the latency");
    report << "## Latency by mode (48 kHz, defaults)\n\nMix " << juce::String (mixL / 48.0, 1) << " ms (reported to the DAW, which compensates), Track "
           << juce::String (trL / 48.0, 1) << " ms with pitch correction off, " << juce::String (trPitchL / 48.0, 1) << " ms with it on.\n\n";
}

void testCpu()
{
    std::printf ("\n-- CPU (48 kHz, percent of one core) --\n");
    report << "## CPU\n\n48 kHz, 512-sample blocks, sung voice, real-time mode (denoiser on its worker thread):\n\n| Setting | % of one core |\n|---|---|\n";
    const double fs = 48000.0, T = 8.0;
    auto v = voice (fs, { { 0.1, 3.5, 57 }, { 4.0, 3.5, 62 } }, T, 25, 2.0);
    auto measure = [&] (const juce::String& name, bool track, std::function<void (VocalStudioAudioProcessor&)> setup)
    {
        Rig r (fs, track, setup);
        r.p->setNonRealtime (false);
        auto t0 = std::chrono::steady_clock::now();
        r.run (v);
        const double pct = std::chrono::duration<double> (std::chrono::steady_clock::now() - t0).count() / T * 100.0;
        note (name + ": " + juce::String (pct, 1) + " %");
        report << "| " << name << " | " << juce::String (pct, 1) << " % |\n";
        return pct;
    };
    const double full = measure ("Mix mode, defaults (Natural Polish)", false, {});
    measure ("Mix mode, Pop Lead (delay on)", false, [] (VocalStudioAudioProcessor& p) { p.loadFactoryPreset (1); });
    measure ("Track mode, defaults", true, {});
    measure ("Neutral (everything off)", false, neutral);
    check (full < 50.0, "whole plugin under 50 % of one core in Mix mode");
    report << "\nThe neural denoiser runs on the audio thread (included above).\n\n";
}

// Where the time goes: each stage of the chain in % of one core (48 kHz, real-time mode, sung voice with a little
// noise), best of 3 runs per setting. For comparing builds (instruction sets) and finding what to speed up.
void diagnoseProfile()
{
    const double fs = 48000.0, T = 8.0;
    auto v = voice (fs, { { 0.1, 3.5, 57 }, { 4.0, 3.5, 62 } }, T, 25, 2.0);
    auto nz = noise (fs, T, 0.003, 9);
    for (size_t i = 0; i < v.size(); ++i) v[i] += nz[i];
    for (bool track : { false, true })
    {
        std::array<double, VocalStudioAudioProcessor::kStages> best {}; double bestTotal = 1e30;
        for (int run = 0; run < 3; ++run)
        {
            Rig r (fs, track);
            r.p->setNonRealtime (false);
            r.run (std::vector<float> (v.begin(), v.begin() + (long) fs));      // warm up (1 s), then measure
            r.p->profileNs = {};
            auto t0 = std::chrono::steady_clock::now();
            r.run (v);
            const double total = std::chrono::duration<double, std::nano> (std::chrono::steady_clock::now() - t0).count();
            if (total < bestTotal) { bestTotal = total; best = r.p->profileNs; }
        }
        auto pct = [T] (double ns) { return ns / (T * 1e9) * 100.0; };
        std::printf ("%s mode: total %.2f %% of one core\n", track ? "Track" : "Mix", pct (bestTotal));
        double staged = 0;
        for (int k = 0; k < VocalStudioAudioProcessor::kStages; ++k)
        {
            staged += best[(size_t) k];
            if (best[(size_t) k] > 0) std::printf ("  %-24s %6.2f %%\n", VocalStudioAudioProcessor::stageName (k), pct (best[(size_t) k]));
        }
        std::printf ("  %-24s %6.2f %%\n", "rest (in/out, compare)", pct (bestTotal - staged));
    }
}
} // namespace

// Renders the editor (after some audio, so meters and readouts show something) to a PNG.
static bool gShotReverbOff = false, gShotSomeOff = false, gShotCMajor = false;
void screenshot (const juce::String& file)
{
    const double fs = 48000.0;
    Rig r (fs, false, [] (VocalStudioAudioProcessor& p)
    {
        if (gShotReverbOff) { set (p, IDs::revType, 0); set (p, IDs::dlyOn, 1); }
        if (gShotSomeOff) { set (p, IDs::eqOn, 0); set (p, IDs::dynOn, 0); set (p, IDs::eq (2), 3); set (p, IDs::eq (6), -2); }   // to review the dimming
        if (gShotCMajor) { set (p, IDs::key, 0); set (p, IDs::scale, 1); set (p, IDs::note (5), 0); }                              // C major, F switched off
    });
    auto v = voice (fs, { { 0.1, 2.5, 64.3 } }, 2.6, 25, 2.0);
    auto nz = noise (fs, 2.6, 0.003, 9);
    for (size_t i = 0; i < v.size(); ++i) v[i] += nz[i];
    r.p->setNonRealtime (false);
    r.run (v);
    std::unique_ptr<juce::AudioProcessorEditor> ed (r.p->createEditorIfNeeded());
    ed->setSize (VocalStudioAudioProcessorEditor::kBaseW, static_cast<VocalStudioAudioProcessorEditor*> (ed.get())->getBaseHeight());
    for (int i = 0; i < 5; ++i) juce::MessageManager::getInstance()->runDispatchLoopUntil (40);
    auto img = ed->createComponentSnapshot (ed->getLocalBounds(), true, 1.0f);
    juce::File f = juce::File::getCurrentWorkingDirectory().getChildFile (file);
    f.getParentDirectory().createDirectory(); f.deleteFile();
    juce::FileOutputStream os (f);
    juce::PNGImageFormat().writeImageToStream (img, os);
    r.p->editorBeingDeleted (ed.get());
    std::printf ("screenshot written to %s\n", f.getFullPathName().toRawUTF8());
}

//==============================================================================
// --diag-key: key detection on sung melodies and on chord progressions, in all 12 keys, with the
// current key profiles and the alternatives from the literature
namespace keydiag
{
    constexpr int kFeat = 5;
}
namespace keydiag
{
    struct Tune { const char* name; int tonic; bool minor; std::vector<std::pair<int, double>> notes; };   // (MIDI, beats)

    inline std::vector<Tune> melodies()
    {
        return {
            { "Twinkle Twinkle (C)", 0, false, { {60,1},{60,1},{67,1},{67,1},{69,1},{69,1},{67,2},{65,1},{65,1},{64,1},{64,1},{62,1},{62,1},{60,2},
                                                 {67,1},{67,1},{65,1},{65,1},{64,1},{64,1},{62,2},{67,1},{67,1},{65,1},{65,1},{64,1},{64,1},{62,2},
                                                 {60,1},{60,1},{67,1},{67,1},{69,1},{69,1},{67,2},{65,1},{65,1},{64,1},{64,1},{62,1},{62,1},{60,2} } },
            { "Ode to Joy (C)", 0, false, { {64,1},{64,1},{65,1},{67,1},{67,1},{65,1},{64,1},{62,1},{60,1},{60,1},{62,1},{64,1},{64,1.5},{62,.5},{62,2},
                                            {64,1},{64,1},{65,1},{67,1},{67,1},{65,1},{64,1},{62,1},{60,1},{60,1},{62,1},{64,1},{62,1.5},{60,.5},{60,2} } },
            { "Mary Had a Little Lamb (C)", 0, false, { {64,1},{62,1},{60,1},{62,1},{64,1},{64,1},{64,2},{62,1},{62,1},{62,2},{64,1},{67,1},{67,2},
                                                         {64,1},{62,1},{60,1},{62,1},{64,1},{64,1},{64,1},{64,1},{62,1},{62,1},{64,1},{62,1},{60,4} } },
            { "Frere Jacques (C)", 0, false, { {60,1},{62,1},{64,1},{60,1},{60,1},{62,1},{64,1},{60,1},{64,1},{65,1},{67,2},{64,1},{65,1},{67,2},
                                               {67,.5},{69,.5},{67,.5},{65,.5},{64,1},{60,1},{67,.5},{69,.5},{67,.5},{65,.5},{64,1},{60,1},
                                               {60,1},{55,1},{60,2},{60,1},{55,1},{60,2} } },
            // a pop-style verse that leans on D, F and A (the ii and IV chords) and resolves to C
            { "Pop verse on D-F-A (C)", 0, false, { {62,1},{65,1},{69,1},{67,1},{65,1},{64,1},{62,2},{62,1},{65,1},{69,1},{67,1},{65,1},{64,1},{62,2},
                                                    {65,1},{69,1},{72,1},{71,1},{69,1},{67,1},{65,2},{64,1},{65,1},{64,1},{62,1},{60,4} } },
            { "Greensleeves (Am)", 9, true, { {57,1},{60,2},{62,1},{64,1.5},{65,.5},{64,1},{62,2},{59,1},{55,1.5},{57,.5},{59,1},{60,2},{57,1},
                                              {57,1.5},{56,.5},{57,1},{59,2},{56,1},{52,2},{57,1},{60,2},{62,1},{64,1.5},{65,.5},{64,1},{62,2},{59,1},
                                              {55,1.5},{57,.5},{59,1},{60,1.5},{59,.5},{57,1},{56,1.5},{54,.5},{56,1},{57,3} } },
            { "God Rest Ye (Am)", 9, true, { {57,1},{57,1},{64,1},{64,1},{62,1},{60,1},{59,1},{57,1},{55,1},{57,1},{59,1},{60,1},{62,1},{64,2},
                                             {57,1},{57,1},{64,1},{64,1},{62,1},{60,1},{59,1},{57,1},{55,1},{57,1},{59,1},{60,1},{62,1},{64,2},
                                             {64,1},{65,1},{62,1},{64,1},{65,1},{67,1},{69,1},{64,1},{62,1},{60,1},{57,1},{59,1},{60,1},{62,1},{64,1},{62,1},{60,1},{59,1},{57,2} } },
            { "Minor pop (Am)", 9, true, { {64,1},{64,1},{62,1},{60,1},{62,1},{64,2},{57,2},{64,1},{64,1},{62,1},{60,1},{59,1},{57,3},
                                           {60,1},{62,1},{64,1},{65,1},{64,1},{62,1},{60,2},{59,1},{57,4} } },
            { "Minor ballad (Am)", 9, true, { {57,1},{60,1},{64,2},{62,1},{60,1},{59,2},{57,1},{59,1},{60,1},{62,1},{64,3},
                                              {65,1},{64,1},{62,1},{60,1},{59,1},{56,1},{57,4} } },
        };
    }

    // chord progressions: per chord (root offset from the tonic, minor triad?, raised 7th as a dominant?)
    struct Prog { const char* name; bool minor; std::vector<std::pair<int, int>> chords; };   // (root, quality 0 maj 1 min)
    inline std::vector<Prog> progressions()
    {
        return {
            { "I-V-vi-IV", false, { {0,0},{7,0},{9,1},{5,0} } },
            { "vi-IV-I-V", false, { {9,1},{5,0},{0,0},{7,0} } },
            { "I-IV-V-I", false, { {0,0},{5,0},{7,0},{0,0} } },
            { "ii-V-I", false, { {2,1},{7,0},{0,0},{0,0} } },
            { "i-iv-V-i", true, { {0,1},{5,1},{7,0},{0,1} } },
            { "i-VI-III-VII", true, { {0,1},{8,0},{3,0},{10,0} } },
            { "i-VII-VI-V", true, { {0,1},{10,0},{8,0},{7,0} } },
        };
    }

    struct Profile { const char* name; double maj[12], mnr[12]; };
    inline const std::vector<Profile>& profiles()
    {
        static const std::vector<Profile> p {
            { "Krumhansl-Kessler 1982", { 6.35, 2.23, 3.48, 2.33, 4.38, 4.09, 2.52, 5.19, 2.39, 3.66, 2.29, 2.88 },
                                        { 6.33, 2.68, 3.52, 5.38, 2.60, 3.53, 2.54, 4.75, 3.98, 2.69, 3.34, 3.17 } },
            { "Temperley 1999",         { 5.0, 2.0, 3.5, 2.0, 4.5, 4.0, 2.0, 4.5, 2.0, 3.5, 1.5, 4.0 },
                                        { 5.0, 2.0, 3.5, 4.5, 2.0, 4.0, 2.0, 4.5, 3.5, 2.0, 1.5, 4.0 } },
            { "Temperley 2007 (Kostka-Payne)", { 0.748, 0.060, 0.488, 0.082, 0.670, 0.460, 0.096, 0.715, 0.104, 0.366, 0.057, 0.400 },
                                               { 0.712, 0.084, 0.474, 0.618, 0.049, 0.460, 0.105, 0.747, 0.404, 0.067, 0.133, 0.330 } },
            { "Albrecht-Shanahan 2013", { 0.238, 0.006, 0.111, 0.006, 0.137, 0.094, 0.016, 0.214, 0.009, 0.080, 0.008, 0.081 },
                                        { 0.220, 0.006, 0.104, 0.123, 0.019, 0.103, 0.012, 0.214, 0.062, 0.022, 0.061, 0.052 } },
            { "T2007 + A-S average",    { 0.207, 0.010, 0.113, 0.012, 0.147, 0.101, 0.019, 0.191, 0.017, 0.083, 0.011, 0.088 },
                                        { 0.195, 0.013, 0.111, 0.134, 0.015, 0.104, 0.017, 0.193, 0.075, 0.019, 0.046, 0.065 } },
        };
        return p;
    }

    inline double pearson (const std::array<double, 12>& h, const double* p, int key)
    {
        double mh = 0, mp = 0;
        for (int i = 0; i < 12; ++i) { mh += h[(size_t) i]; mp += p[(i - key + 12) % 12]; }
        mh /= 12; mp /= 12;
        double sxy = 0, sxx = 0, syy = 0;
        for (int i = 0; i < 12; ++i)
        {
            const double a = h[(size_t) i] - mh, b = p[(i - key + 12) % 12] - mp;
            sxy += a * b; sxx += a * a; syy += b * b;
        }
        return sxx <= 0 || syy <= 0 ? 0.0 : sxy / std::sqrt (sxx * syy);
    }
    inline std::pair<int, bool> bestKey (const std::array<double, 12>& h, const Profile& p)
    {
        double b = -2; std::pair<int, bool> r { 0, false };
        for (int m = 0; m < 2; ++m)
            for (int k = 0; k < 12; ++k)
            {
                const double v = pearson (h, m ? p.mnr : p.maj, k);
                if (v > b) { b = v; r = { k, m == 1 }; }
            }
        return r;
    }
    // how a detected key relates to the true one
    inline const char* relation (int tk, bool tm, int dk, bool dm)
    {
        if (tk == dk && tm == dm) return "correct";
        const int rel = tm ? (tk + 3) % 12 : (tk + 9) % 12;      // relative major / minor
        if (dk == rel && dm != tm) return "relative";
        if (dk == tk && dm != tm) return "parallel";
        if (dm == tm && (dk == (tk + 7) % 12 || dk == (tk + 5) % 12)) return "fifth";
        return "other";
    }

    // the detector up to 1.3.0: a duration-weighted tally of the sung notes from the pitch tracker
    inline double gMonoShare = 0.0;       // of the last features(): share of frames that were one voice
    inline double gVoicedFrac = 0.0;      // of the last melodyHistogram: time with one clear pitch / time with sound
    inline std::array<double, 12> melodyHistogram (const std::vector<float>& x, double fs)
    {
        vs::PitchCorrector pc;
        pc.prepare (fs, 512, 60.0);
        pc.setEnabled (false);
        std::array<double, 12> h {};
        std::vector<float> buf (120);
        double voicedT = 0.0, soundT = 0.0;
        for (size_t pos = 0; pos < x.size(); pos += 120)
        {
            const int n = (int) std::min<size_t> (120, x.size() - pos);
            std::copy (x.begin() + (long) pos, x.begin() + (long) pos + n, buf.begin());
            pc.process (buf.data(), n);
            if (pc.curNote.load() >= 0) h[(size_t) (((int) std::lround (pc.curMidi.load()) % 12 + 12) % 12)] += n / fs;
            double e = 0; for (int i = 0; i < n; ++i) e += (double) x[pos + (size_t) i] * x[pos + (size_t) i];
            if (std::sqrt (e / n) > 0.003) { soundT += n / fs; if (pc.curNote.load() >= 0) voicedT += n / fs; }
        }
        gVoicedFrac = soundT > 0 ? voicedT / soundT : 0.0;
        return h;
    }
}
void diagnoseKey()
{
    using namespace keydiag;
    const double fs = 48000.0;
    const auto& profs = profiles();
    const char* featNames[] = { "pitch track", "chroma", "HPCP 4 harm.", "solo notes", "auto (plugin)" };

    auto features = [&] (const std::vector<float>& x)
    {
        std::array<std::array<double, 12>, kFeat> f {};
        f[0] = melodyHistogram (x, fs);
        for (int v = 0; v < 2; ++v)
        {
            vs::ChromaAnalyzer ca;
            ca.harmonics = v == 0 ? 1 : 4;
            ca.prepare (fs);
            for (size_t pos = 0; pos < x.size(); pos += 512) ca.push (x.data() + pos, (int) std::min<size_t> (512, x.size() - pos));
            if (v == 0) { f[1] = ca.chroma; continue; }
            f[2] = ca.chroma; f[3] = ca.notes; f[4] = ca.keyHistogram();
            gMonoShare = ca.monoShare();
        }
        return f;
    };
    std::printf ("Key detection: each test in all 12 keys. Melodies sung by the test voice (vibrato, +-15 cent random detune\n"
                 "per note); chords = triads + bass; songs = a melody over chords and bass in its key.\n"
                 "Cells: correct / tests (relative major-minor mix-ups in brackets).\n\n");
    auto run = [&] (const char* title, int count, auto&& makeSignal, auto&& truth, auto&& label)
    {
        int good[kFeat][8] = {}, rel[kFeat][8] = {}, total = 0;
        std::vector<std::string> misses;
        std::vector<double> marginsGood, marginsBad;
        std::vector<double> vfs; int switchGood[4] = {};
        for (int item = 0; item < count; ++item)
            for (int k = 0; k < 12; ++k)
            {
                const auto x = makeSignal (item, k);
                const auto f = features (x);
                const auto [tk, tm] = truth (item, k);
                ++total;
                const double vf = gMonoShare;
                vfs.push_back (vf);
                for (int ti = 0; ti < 4; ++ti)
                {
                    const auto [sk, sm] = bestKey (vf > 0.4 + 0.1 * ti ? f[3] : f[2], profs[3]);
                    if (sk == tk && sm == tm) ++switchGood[ti];
                }
                for (int fi = 0; fi < kFeat; ++fi)
                    for (size_t p = 0; p < profs.size(); ++p)
                    {
                        const auto [dk, dm] = bestKey (f[(size_t) fi], profs[p]);
                        const std::string r = relation (tk, tm, dk, dm);
                        if (r == "correct") ++good[fi][p];
                        if (r == "relative") ++rel[fi][p];
                        if (fi == 4 && p == 3 && r != "correct")
                            misses.push_back (std::string (label (item)) + " in " + vs::Scales::noteName (tk) + (tm ? "m" : "") + " -> "
                                              + vs::Scales::noteName (dk) + (dm ? "m" : "") + " (" + r + ")");
                        if (fi == 4 && p == 3)
                        {
                            int kk; bool mm; double margin;
                            vs::KeyProfiles::best (f[(size_t) fi], kk, mm, margin, profs[p].maj, profs[p].mnr);
                            (r == "correct" ? marginsGood : marginsBad).push_back (margin);
                        }
                    }
            }
        auto pct = [] (std::vector<double> v, double q) { if (v.empty()) return 0.0; std::sort (v.begin(), v.end()); return v[(size_t) (q * (double) (v.size() - 1))]; };
        std::printf ("== %s (%d tests)\n  %-14s", title, total, "");
        for (auto& p : profs) std::printf ("  %-30s", p.name);
        std::printf ("\n");
        for (int fi = 0; fi < kFeat; ++fi)
        {
            std::printf ("  %-14s", featNames[fi]);
            for (size_t p = 0; p < profs.size(); ++p) std::printf ("  %3d (rel %3d)%-17s", good[fi][p], rel[fi][p], "");
            std::printf ("\n");
        }
        std::printf ("  auto + Albrecht-Shanahan: margin over the runner-up when right: min %.3f, 10%% %.3f, median %.3f;"
                     " when wrong: median %.3f, max %.3f\n", pct (marginsGood, 0.0), pct (marginsGood, 0.1), pct (marginsGood, 0.5),
                     pct (marginsBad, 0.5), pct (marginsBad, 1.0));
        std::printf ("  solo-voice share: min %.2f, median %.2f, max %.2f; solo notes if above 0.4 / 0.5 / 0.6 / 0.7, else HPCP 4 (A-S): %d / %d / %d / %d\n",
                     pct (vfs, 0.0), pct (vfs, 0.5), pct (vfs, 1.0), switchGood[0], switchGood[1], switchGood[2], switchGood[3]);
        std::printf ("  misses with auto + Albrecht-Shanahan (%d):", (int) misses.size());
        for (size_t i = 0; i < misses.size() && i < 12; ++i) std::printf ("%s %s", i ? ";" : "", misses[i].c_str());
        std::printf ("\n\n");
    };

    const auto tunes = melodies();
    const auto progs = progressions();
    auto melodyNotes = [&] (int item, int k, double level, Rng& rng, double tune = 0.0)
    {
        const auto& t = tunes[(size_t) item];
        std::vector<Note> notes; double time = 0.3;
        for (auto [m, beats] : t.notes)
        {
            int mm = m + k; if (mm > 74) mm -= 12;
            notes.push_back ({ time, beats * 0.42 - 0.04, mm + tune + 0.15 * rng.bip() });
            time += beats * 0.42;
        }
        juce::ignoreUnused (level);
        return std::make_pair (notes, time);
    };
    auto chordNotes = [&] (const Prog& pr, int k, double totalSec, double chordSec, double tune = 0.0)
    {
        std::vector<Note> notes;
        int ci = 0;
        for (double time = 0.2; time < totalSec - 0.5; time += chordSec, ++ci)
        {
            const auto [root, minorChord] = pr.chords[(size_t) (ci % (int) pr.chords.size())];
            const int r = 48 + ((root + k) % 12);
            for (int iv : { 0, minorChord ? 3 : 4, 7 }) notes.push_back ({ time, chordSec - 0.1, (double) (r + 12 + iv) + tune });
            notes.push_back ({ time, chordSec - 0.1, (double) (r - 12 + (r - 12 < 36 ? 12 : 0)) + tune });
        }
        return notes;
    };

    {
        Rng rng (11);
        run ("Melodies (solo voice)", (int) tunes.size(),
             [&] (int item, int k) { auto [n, t] = melodyNotes (item, k, 0.25, rng); return voice (fs, n, t + 0.5, 20.0, 0.25); },
             [&] (int item, int k) { return std::pair<int, bool> { (tunes[(size_t) item].tonic + k) % 12, tunes[(size_t) item].minor }; },
             [&] (int item) { return tunes[(size_t) item].name; });
    }
    run ("Chord progressions", (int) progs.size(),
         [&] (int item, int k) { const auto n = chordNotes (progs[(size_t) item], k, 16.4, 2.0); return voice (fs, n, 16.5, 0.0, 0.12); },
         [&] (int item, int k) { return std::pair<int, bool> { k % 12, progs[(size_t) item].minor }; },
         [&] (int item) { return progs[(size_t) item].name; });
    {
        Rng rng (23);
        run ("Songs (melody over chords and bass)", (int) tunes.size(),
             [&] (int item, int k)
             {
                 auto [n, t] = melodyNotes (item, k, 0.25, rng);
                 auto x = voice (fs, n, t + 0.5, 20.0, 0.25);
                 // a progression in the same mode, two chords per bar of four beats
                 std::vector<const Prog*> same;
                 for (auto& p : progs) if (p.minor == tunes[(size_t) item].minor) same.push_back (&p);
                 const int tonic = (tunes[(size_t) item].tonic + k) % 12;
                 const auto cn = chordNotes (*same[(size_t) item % same.size()], tonic, t + 0.5, 4 * 0.42);
                 const auto bed = voice (fs, cn, t + 0.5, 0.0, 0.10);
                 for (size_t i = 0; i < x.size() && i < bed.size(); ++i) x[i] += bed[i];
                 return x;
             },
             [&] (int item, int k) { return std::pair<int, bool> { (tunes[(size_t) item].tonic + k) % 12, tunes[(size_t) item].minor }; },
             [&] (int item) { return tunes[(size_t) item].name; });
    }
    {
        Rng rng (23);
        const double tune = -0.32;      // A = 432 Hz
        run ("Songs tuned to A = 432 Hz", (int) tunes.size(),
             [&] (int item, int k)
             {
                 auto [n, t] = melodyNotes (item, k, 0.25, rng, tune);
                 auto x = voice (fs, n, t + 0.5, 20.0, 0.25);
                 std::vector<const Prog*> same;
                 for (auto& p : progs) if (p.minor == tunes[(size_t) item].minor) same.push_back (&p);
                 const int tonic = (tunes[(size_t) item].tonic + k) % 12;
                 const auto cn = chordNotes (*same[(size_t) item % same.size()], tonic, t + 0.5, 4 * 0.42, tune);
                 const auto bed = voice (fs, cn, t + 0.5, 0.0, 0.10);
                 for (size_t i = 0; i < x.size() && i < bed.size(); ++i) x[i] += bed[i];
                 return x;
             },
             [&] (int item, int k) { return std::pair<int, bool> { (tunes[(size_t) item].tonic + k) % 12, tunes[(size_t) item].minor }; },
             [&] (int item) { return tunes[(size_t) item].name; });
    }
}



// --diag-pitchfile F [--key K] [--scale S] [--track] [--strength N] [--speed N] [--tol N]: a real recording
// through the plugin with pitch correction on and everything else neutral (pitch settings: the plugin's
// defaults unless given). For every sung note of 150 ms or longer: how far it sits from its target note
// before and after, and how much of its movement (vibrato, drift) is left. Writes
// test-output/pitch-<file>.md and the corrected audio (test-output/pitch-<file>-corrected.wav).
void diagnosePitchFile (const juce::StringArray& args)
{
    using namespace pitchtargets;
    juce::String path, suffix; int key = 0, scale = 0; bool track = false;
    float strength = -1, speed = -1, tol = -1;                     // -1 = the plugin's default
    auto keyFrom = [] (const juce::String& s)
    {
        if (s.containsOnly ("0123456789")) return juce::jlimit (0, 11, s.getIntValue());
        static const std::pair<const char*, int> names[] { { "C", 0 }, { "C#", 1 }, { "Db", 1 }, { "D", 2 }, { "D#", 3 }, { "Eb", 3 },
            { "E", 4 }, { "F", 5 }, { "F#", 6 }, { "Gb", 6 }, { "G", 7 }, { "G#", 8 }, { "Ab", 8 }, { "A", 9 }, { "A#", 10 }, { "Bb", 10 }, { "B", 11 } };
        for (const auto& [n, k] : names) if (s.equalsIgnoreCase (n)) return k;
        return 0;
    };
    auto scaleFrom = [] (const juce::String& s)
    {
        if (s.containsOnly ("0123456789")) return juce::jlimit (0, vs::Scales::kCount - 1, s.getIntValue());
        for (int i = 0; i < vs::Scales::kCount; ++i) if (s.equalsIgnoreCase (vs::Scales::name (i))) return i;
        return 0;
    };
    for (int i = 0; i < args.size(); ++i)
    {
        const auto a = args[i];
        auto next = [&] { return i + 1 < args.size() ? args[++i] : juce::String(); };
        if (a == "--key") key = keyFrom (next());
        else if (a == "--scale") scale = scaleFrom (next());
        else if (a == "--track") track = true;
        else if (a == "--strength") strength = next().getFloatValue();
        else if (a == "--speed") speed = next().getFloatValue();
        else if (a == "--tol") tol = next().getFloatValue();
        else if (a == "--suffix") suffix = next();
        else if (! a.startsWith ("--")) path = a;
    }
    VocalStudioAudioProcessor loader;
    const auto err = loader.loadFileTake (juce::File (path));
    const auto* t = loader.player.getTake();
    if (err.isNotEmpty() || t == nullptr) { std::printf ("%s: %s\n", path.toRawUTF8(), err.toRawUTF8()); return; }
    const double fs = t->rate;
    std::vector<float> x ((size_t) t->audio.getNumSamples());
    for (size_t i = 0; i < x.size(); ++i)
    {
        float s = 0; for (int c = 0; c < t->audio.getNumChannels(); ++c) s += t->audio.getSample (c, (int) i);
        x[i] = s / (float) t->audio.getNumChannels();
    }
    std::printf ("%s (%.1f s, %.0f Hz)\n", t->name.toRawUTF8(), x.size() / fs, fs);

    Rig r (fs, track, [&] (VocalStudioAudioProcessor& p)
    {
        neutral (p);
        set (p, IDs::pitchOn, 1); set (p, IDs::key, (float) key); set (p, IDs::scale, (float) scale);
        if (strength >= 0) set (p, IDs::pitchStrength, strength);
        if (speed >= 0) set (p, IDs::pitchSpeed, speed);
        if (tol >= 0) set (p, IDs::pitchTolerance, tol);
    });
    auto val = [&r] (const char* id) { return r.p->apvts.getRawParameterValue (id)->load(); };
    const juce::String settings = juce::String (track ? "Track" : "Mix") + " mode, Key " + vs::Scales::noteName (key) + " " + vs::Scales::name (scale)
        + ", Strength " + juce::String (juce::roundToInt (val (IDs::pitchStrength))) + " %, Speed " + juce::String (juce::roundToInt (val (IDs::pitchSpeed)))
        + " %, Tolerance " + juce::String (val (IDs::pitchTolerance), 1) + " cents";
    std::printf ("  %s\n", settings.toRawUTF8());
    const int L = r.p->getLatencySamples();
    const auto y = r.run (x, 512, L);
    const std::vector<float> out (y.begin() + L, y.begin() + L + (long) x.size());

    // pitch every 10 ms, input and corrected output (lined up: the latency is taken off)
    std::vector<double> ti, to;
    const auto fi = yinTrack (x, fs, 0.01, ti), fo = yinTrack (out, fs, 0.01, to);
    const size_t n = std::min (fi.size(), fo.size());
    const double nanv = std::numeric_limits<double>::quiet_NaN();
    std::vector<double> mi (n), mo (n);
    for (size_t k = 0; k < n; ++k)
    {
        mi[k] = fi[k] > 0 ? 69.0 + 12.0 * std::log2 (fi[k] / 440.0) : nanv;
        mo[k] = fo[k] > 0 ? 69.0 + 12.0 * std::log2 (fo[k] / 440.0) : nanv;
    }
    // notes in the input: the nearest semitone of a 90 ms average; a note ends after 30 ms without pitch
    // or when that semitone changes for 60 ms or more
    std::vector<int> q (n, -1);
    for (size_t k = 0; k < n; ++k)
    {
        if (std::isnan (mi[k])) continue;
        double s = 0; int c = 0;
        for (size_t j = k >= 4 ? k - 4 : 0; j <= std::min (n - 1, k + 4); ++j) if (! std::isnan (mi[j])) { s += mi[j]; ++c; }
        q[k] = (int) std::lround (s / c);
    }
    struct Seg { size_t a, b; };
    std::vector<Seg> segs;
    for (size_t k = 0; k < n;)
    {
        if (q[k] < 0) { ++k; continue; }
        const size_t a = k; size_t last = k, j = k + 1;
        for (; j < n; ++j)
        {
            if (q[j] < 0) { if (j - last > 3) break; continue; }
            if (q[j] != q[a])
            {
                bool lasting = true;
                for (size_t k2 = j; k2 < j + 6; ++k2) if (k2 >= n || q[k2] != q[j]) { lasting = false; break; }
                if (lasting) break;
            }
            last = j;
        }
        segs.push_back ({ a, last + 1 });
        k = j;
    }
    // per note: median pitch (robust against single wrong frames) against the target, and the movement
    // around it (RMS, frames within 3 semitones of the median)
    const int allowed = allowedPitchClasses (key, vs::Scales::mask (scale), 0);
    auto median = [] (std::vector<double> v) { std::sort (v.begin(), v.end()); return v.empty() ? 0.0 : v[v.size() / 2]; };
    auto movement = [] (const std::vector<double>& v, double m)
    {
        double s = 0; int c = 0;
        for (double e : v) if (std::abs (e - m) < 3.0) { s += 1.0e4 * (e - m) * (e - m); ++c; }
        return c ? std::sqrt (s / c) : 0.0;
    };
    struct Row { double t, len; int target; double inC, outC, inMove, outMove; };
    std::vector<Row> rows;
    for (const auto& sg : segs)
    {
        if (sg.b - sg.a < 15) continue;                           // 150 ms and longer
        std::vector<double> vi, vo;
        for (size_t k = sg.a + 4; k + 3 < sg.b; ++k)              // without the onset (40 ms) and the release (30 ms)
        {
            if (! std::isnan (mi[k])) vi.push_back (mi[k]);
            if (! std::isnan (mo[k])) vo.push_back (mo[k]);
        }
        if (vi.size() < 8 || vo.size() < 8) continue;
        const double a = median (vi), b = median (vo);
        const int target = nearestAllowedNote (a, allowed);
        rows.push_back ({ ti[sg.a], (double) (sg.b - sg.a) * 0.01, target, 100.0 * (a - target), 100.0 * (b - target), movement (vi, a), movement (vo, b) });
    }
    if (rows.empty()) { std::printf ("  no sung notes found\n"); return; }

    auto share = [&rows] (bool corrected, double lim)
    { int c = 0; for (auto& rw : rows) if (std::abs (corrected ? rw.outC : rw.inC) <= lim) ++c; return 100.0 * c / (double) rows.size(); };
    auto medAbs = [&rows, &median] (bool corrected) { std::vector<double> v; for (auto& rw : rows) v.push_back (std::abs (corrected ? rw.outC : rw.inC)); return median (v); };
    double mvIn = 0, mvOut = 0; int other = 0, worse = 0;
    for (auto& rw : rows)
    {
        mvIn += rw.inMove; mvOut += rw.outMove;
        if (std::abs (rw.outC) > 50.0) ++other;
        if (std::abs (rw.outC) > std::abs (rw.inC) + 10.0) ++worse;
    }
    auto pct = [] (double v) { return juce::String (juce::roundToInt (v)) + " %"; };
    auto cents = [] (double v) { return (v >= 0 ? "+" : "") + juce::String (v, 1) + " c"; };

    juce::String md;
    md << "# Pitch correction: " << t->name << "\n\n"
       << settings << "; everything else neutral (no denoiser, EQ, dynamics or reverb). " << juce::String (x.size() / fs, 1) << " s at "
       << juce::roundToInt (fs) << " Hz. Pitch measured with YIN every 10 ms, on the input and on the corrected output (latency taken off). "
       << "A note = 150 ms or longer on one semitone; its pitch = the median over the note without the first 40 ms and the last 30 ms; "
       << "its target = the nearest note the Key and Scale allow.\n\n"
       << "| " << (int) rows.size() << " notes | Sung | Corrected |\n|---|---|---|\n"
       << "| Median distance from the target note | " << juce::String (medAbs (false), 1) << " c | " << juce::String (medAbs (true), 1) << " c |\n"
       << "| Notes within 10 cents | " << pct (share (false, 10)) << " | " << pct (share (true, 10)) << " |\n"
       << "| Notes within 20 cents | " << pct (share (false, 20)) << " | " << pct (share (true, 20)) << " |\n"
       << "| Movement within a note (vibrato, drift), mean RMS | " << juce::String (mvIn / rows.size(), 1) << " c | "
       << juce::String (mvOut / rows.size(), 1) << " c (" << pct (100.0 * mvOut / std::max (1e-9, mvIn)) << " kept) |\n"
       << "| Notes moved 10 cents or more further from their note | | " << worse << " |\n"
       << "| Notes that ended up on another note (more than 50 c off) | | " << other << " |\n\n"
       << "| # | Time | Note | Length | Sung | Corrected | Movement sung / corrected |\n|---|---|---|---|---|---|---|\n";
    for (size_t i = 0; i < rows.size(); ++i)
    {
        const auto& rw = rows[i];
        const int mins = (int) (rw.t / 60.0);
        md << "| " << (int) i + 1 << " | " << mins << ":" << juce::String (rw.t - 60.0 * mins, 2).paddedLeft ('0', 5) << " | " << noteName (rw.target)
           << " | " << juce::String (rw.len, 2) << " s | " << cents (rw.inC) << " | " << cents (rw.outC) << (std::abs (rw.outC) > 50.0 ? " (other note)" : "")
           << " | " << juce::roundToInt (rw.inMove) << " / " << juce::roundToInt (rw.outMove) << " c |\n";
    }
    const auto tag = (scale == 0 ? juce::String ("Chromatic") : juce::String (vs::Scales::noteName (key)) + "-" + juce::String (vs::Scales::name (scale)).replaceCharacter (' ', '-'))
                     + (track ? "-Track" : "") + suffix;
    const auto base = juce::File::createLegalFileName (juce::File (path).getFileNameWithoutExtension()) + "-" + tag;
    const auto dir = juce::File::getCurrentWorkingDirectory().getChildFile ("test-output");
    dir.createDirectory();
    const auto mdFile = dir.getChildFile ("pitch-" + base + ".md"), wavFile = dir.getChildFile ("pitch-" + base + "-corrected.wav");
    mdFile.replaceWithText (md);
    wavFile.deleteFile();
    {
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::OutputStream> os (wavFile.createOutputStream());
        std::unique_ptr<juce::AudioFormatWriter> w (os != nullptr ? wav.createWriterFor (os.get(), fs, 1, 24, {}, 0) : nullptr);
        if (w != nullptr)
        {
            os.release();
            const float* ch[] { out.data() };
            w->writeFromFloatArrays (ch, 1, (int) out.size());
        }
    }
    std::printf ("  %d notes. Median distance from the target: sung %.1f c, corrected %.1f c. Within 10 c: %.0f %% -> %.0f %%; within 20 c: %.0f %% -> %.0f %%\n",
                 (int) rows.size(), medAbs (false), medAbs (true), share (false, 10), share (true, 10), share (false, 20), share (true, 20));
    std::printf ("  movement within notes: %.1f c -> %.1f c (%.0f %% kept); moved 10 c or more further off: %d; on another note: %d\n",
                 mvIn / rows.size(), mvOut / rows.size(), 100.0 * mvOut / std::max (1e-9, mvIn), worse, other);
    std::printf ("  written: %s\n           %s\n", mdFile.getFullPathName().toRawUTF8(), wavFile.getFullPathName().toRawUTF8());
}

// --diag-pitchtrace F T0 T1: the pitch corrector alone (defaults, Chromatic, Mix mode's 60 Hz floor) on a
// stretch of a real recording, every 10 ms: the pitch it reads, the note center, the note it heads for,
// dev after the tolerance, the slide fade, the note segment, and the correction applied to that moment;
// plus YIN on the input and on the output (latency taken off). Starts 3 s early so its state is real
// (--from S: at S seconds instead). --plugin: through the whole plugin in Mix mode instead.
void diagnosePitchTrace (const juce::StringArray& args)
{
    using namespace pitchtargets;
    if (args.size() < 3) { std::printf ("usage: --diag-pitchtrace FILE T0 T1 [--plugin] [--from SECONDS]\n"); return; }
    const double t0 = args[1].getDoubleValue(), t1 = args[2].getDoubleValue();
    VocalStudioAudioProcessor loader;
    const auto err = loader.loadFileTake (juce::File (args[0]));
    const auto* t = loader.player.getTake();
    if (err.isNotEmpty() || t == nullptr) { std::printf ("%s\n", err.toRawUTF8()); return; }
    const int fromArg = args.indexOf ("--from");
    const double fs = t->rate, from = fromArg >= 0 && fromArg + 1 < args.size() ? args[fromArg + 1].getDoubleValue() : std::max (0.0, t0 - 3.0);
    const auto a = (size_t) (from * fs), b = std::min ((size_t) t->audio.getNumSamples(), (size_t) ((t1 + 0.5) * fs));
    std::vector<float> x (b - a);
    for (size_t i = 0; i < x.size(); ++i)
    {
        float s = 0; for (int c = 0; c < t->audio.getNumChannels(); ++c) s += t->audio.getSample (c, (int) (a + i));
        x[i] = s / (float) t->audio.getNumChannels();
    }
    // --plugin: the whole plugin (Mix mode, neutral, pitch defaults; its analysis hears the input before the
    // denoiser): the correction applied at each moment, the output pitch, and the note logic's state
    if (args.contains ("--plugin"))
    {
        struct Run { std::vector<double> corrAtFrame; int hop = 0, look = 0, lead = 0; double off = 0; std::vector<float> out;
                     std::vector<vs::PitchCorrector::DebugState> st; std::vector<float> midi; };
        Run runs[1];
        for (auto& rn : runs)
        {
            Rig r (fs, false, [] (VocalStudioAudioProcessor& p) { neutral (p); set (p, IDs::pitchOn, 1); });
            const auto& pc = r.p->pitchForTests();
            const auto d0 = pc.debugState();
            rn.hop = d0.hop; rn.look = d0.lookahead; rn.lead = d0.lead; rn.off = d0.frameOffset;
            const int L = r.p->getLatencySamples();
            std::vector<float> y;
            std::vector<float> xin (x); xin.resize (x.size() + (size_t) L, 0.0f);
            y.reserve (xin.size());
            for (size_t s = 0; s < xin.size(); s += (size_t) rn.hop)
            {
                const int n = (int) std::min<size_t> ((size_t) rn.hop, xin.size() - s);
                std::vector<float> blk (xin.begin() + (long) s, xin.begin() + (long) s + n);
                auto o = r.run (blk, n);
                y.insert (y.end(), o.begin(), o.end());
                rn.corrAtFrame.push_back (pc.debugState().corr);
                rn.st.push_back (pc.debugState()); rn.midi.push_back (pc.curMidi.load());
            }
            rn.out.assign (y.begin() + L, y.begin() + L + (long) x.size());
        }
        const int D = runs[0].lead;                                // the chain's delay before the pitch stage
        std::vector<double> ti, ta;
        const auto fi = yinTrack (x, fs, 0.005, ti), fa = yinTrack (runs[0].out, fs, 0.005, ta);
        auto at = [] (const std::vector<double>& f, const std::vector<double>& tm, double tt)
        {
            size_t best = 0; for (size_t i = 0; i < tm.size(); ++i) if (std::abs (tm[i] - tt) < std::abs (tm[best] - tt)) best = i;
            return f.empty() || f[best] <= 0 ? 0.0 : 69.0 + 12.0 * std::log2 (f[best] / 440.0);
        };
        auto pc2 = [] (double m) { if (m <= 0) return juce::String ("     -     "); const int nn = (int) std::lround (m);
                                   return (noteName (nn) + juce::String (100.0 * (m - nn) >= 0 ? "+" : "") + juce::String (juce::roundToInt (100.0 * (m - nn)))).paddedRight (' ', 11); };
        auto corrAt = [&] (const Run& rn, double hostSec)
        {
            // frame k sits at x-time k*hop + off; x runs D samples behind the host input (lead runs: off includes D)
            const double xs = (hostSec - from) * fs + D;
            const long k = std::lround ((xs - rn.off) / rn.hop);
            const long j = k + rn.look;                               // decided when that many more frames were in
            return j >= 0 && j < (long) rn.corrAtFrame.size() ? 100.0 * rn.corrAtFrame[(size_t) j] : 0.0;
        };
        std::printf ("%s %.2f-%.2f s, plugin Mix mode (look-ahead %d frames, analysis lead %d samples)\n",
                     t->name.toRawUTF8(), t0, t1, runs[0].look, runs[0].lead);
        // the note logic's state at the frame analyzed for that moment: reads / center / note / segment
        auto stateAt = [&] (const Run& rn, double hostSec)
        {
            const double xs = (hostSec - from) * fs + D;
            const long k = std::lround ((xs - rn.off) / rn.hop);
            if (k < 0 || k >= (long) rn.st.size()) return juce::String();
            const auto& s = rn.st[(size_t) k];
            if (! s.voiced) return juce::String ("   (unvoiced)            seg ") + juce::String ((int) (s.seg % 1000));
            return pc2 (rn.midi[(size_t) k]) + " " + pc2 (s.center) + " " + (s.note > 0 ? noteName (s.note) : juce::String ("-")).paddedRight (' ', 4)
                   + " seg " + juce::String ((int) (s.seg % 1000));
        };
        std::printf ("  time    | YIN in      | corr     out         | reads / center / note\n");
        for (double tt = t0 - 0.2; tt <= t1 + 0.1; tt += 0.01)
            std::printf ("  %7.3f | %s | %+6.1f c %s | %s\n", tt, pc2 (at (fi, ti, tt - from)).toRawUTF8(),
                         corrAt (runs[0], tt), pc2 (at (fa, ta, tt - from)).toRawUTF8(), stateAt (runs[0], tt).toRawUTF8());
        return;
    }
    vs::PitchCorrector pc;
    pc.prepare (fs, 512, 60.0);
    pc.setParams ({});
    pc.setEnabled (true);
    const auto d0 = pc.debugState();
    const int hop = d0.hop, look = d0.lookahead, L = pc.getLatency();
    std::vector<float> y (x.size() + (size_t) L, 0.0f);
    std::copy (x.begin(), x.end(), y.begin());
    struct Row { double t; float m; vs::PitchCorrector::DebugState s; };
    std::vector<Row> rows;
    for (size_t s = 0; s < y.size(); s += (size_t) hop)
    {
        const int n = (int) std::min<size_t> ((size_t) hop, y.size() - s);
        pc.process (&y[s], n);
        rows.push_back ({ from + ((double) (s + (size_t) n) - fs / 60.0) / fs, pc.curMidi.load(), pc.debugState() });   // frame center ~ half a YIN span back
    }
    const std::vector<float> out (y.begin() + L, y.begin() + L + (long) x.size());
    std::vector<double> ti, to;
    const auto fi = yinTrack (x, fs, 0.005, ti), fo = yinTrack (out, fs, 0.005, to);
    auto at = [] (const std::vector<double>& f, const std::vector<double>& tm, double tt)
    {
        size_t best = 0; for (size_t i = 0; i < tm.size(); ++i) if (std::abs (tm[i] - tt) < std::abs (tm[best] - tt)) best = i;
        return f.empty() || f[best] <= 0 ? 0.0 : 69.0 + 12.0 * std::log2 (f[best] / 440.0);
    };
    auto pc2 = [] (double m) { if (m <= 0) return juce::String ("     -     "); const int nn = (int) std::lround (m);
                               return (noteName (nn) + juce::String (100.0 * (m - nn) >= 0 ? "+" : "") + juce::String (juce::roundToInt (100.0 * (m - nn)))).paddedRight (' ', 11); };
    std::printf ("%s %.2f-%.2f s (hop %d, lookahead %d frames = %.0f ms, latency %d)\n", t->name.toRawUTF8(), t0, t1, hop, look, 1000.0 * look * hop / fs, L);
    std::printf ("  time    | corrector reads | center      | note | dev    tf    seg | corr applied | YIN in      | YIN out\n");
    for (size_t k = 0; k < rows.size(); k += 4)
    {
        const auto& r = rows[k];
        if (r.t < t0 - 0.3 || r.t > t1 + 0.2) continue;
        const double corrApplied = k + (size_t) look < rows.size() ? rows[k + (size_t) look].s.corr : 0.0;
        std::printf ("  %7.3f | %s | %s | %-4s | %+5.0f  %.2f  %3d | %+6.1f c     | %s | %s\n", r.t,
                     (r.s.voiced ? pc2 (r.m) : juce::String ("     -     ")).toRawUTF8(), (r.s.voiced ? pc2 (r.s.center) : juce::String ("     -     ")).toRawUTF8(),
                     r.s.voiced && r.s.note > 0 ? noteName (r.s.note).toRawUTF8() : "-", 100.0 * r.s.dev, (double) r.s.tf, (int) (r.s.seg % 1000), 100.0 * corrApplied,
                     pc2 (at (fi, ti, r.t - from)).toRawUTF8(), pc2 (at (fo, to, r.t - from)).toRawUTF8());
    }
}

// --diag-keyfile F...: the key of real recordings, as the new detector and as 1.3.0's read it
void diagnoseKeyFile (const juce::StringArray& files)
{
    using namespace keydiag;
    auto name = [] (int k, bool m) { return juce::String (vs::Scales::noteName (k)) + (m ? " minor" : " major"); };
    for (auto& path : files)
    {
        VocalStudioAudioProcessor p;
        const auto err = p.loadFileTake (juce::File (path));
        const auto* t = p.player.getTake();
        if (err.isNotEmpty() || t == nullptr) { std::printf ("%s: %s\n", path.toRawUTF8(), err.toRawUTF8()); continue; }
        const double fs = t->rate;
        std::vector<float> x ((size_t) t->audio.getNumSamples());
        for (size_t i = 0; i < x.size(); ++i)
        {
            float s = 0; for (int c = 0; c < t->audio.getNumChannels(); ++c) s += t->audio.getSample (c, (int) i);
            x[i] = s / (float) t->audio.getNumChannels();
        }
        std::printf ("%s (%.1f s, %.0f Hz)\n", t->name.toRawUTF8(), x.size() / fs, fs);
        // the new detector over the whole file, as ANALYZE would hear it
        vs::ChromaAnalyzer ca; ca.prepare (fs);
        for (size_t pos = 0; pos < x.size(); pos += 512) ca.push (x.data() + pos, (int) std::min<size_t> (512, x.size() - pos));
        int k; bool m; float conf; ca.detect (k, m, conf);
        int kc, kn; bool mc, mn; double mgc, mgn;
        vs::KeyProfiles::best (ca.chroma, kc, mc, mgc);
        vs::KeyProfiles::best (ca.notes, kn, mn, mgn);
        std::printf ("  1.3.1: %s (%.0f %% sure; %s). Heard as a solo voice %.0f %% of the time; tuning %+.0f cents from A = 440 Hz\n",
                     name (k, m).toRawUTF8(), 100.0 * conf, conf >= 0.15f ? "ANALYZE would set it" : "ANALYZE would call it unclear",
                     100.0 * ca.monoShare(), ca.tuningCents());
        std::printf ("         from the whole spectrum: %s (lead %.3f); from the sung notes: %s (lead %.3f)\n",
                     name (kc, mc).toRawUTF8(), mgc, name (kn, mn).toRawUTF8(), mgn);
        for (int which = 0; which < 2; ++which)
        {
            const auto& hh = which ? ca.notes : ca.chroma;
            double tot = 0; for (double v : hh) tot += v;
            std::printf ("         %s:", which ? "sung notes   " : "spectrum     ");
            for (int i = 0; i < 12; ++i) std::printf (" %s %4.1f%%", vs::Scales::noteName (i), 100.0 * hh[(size_t) i] / std::max (1e-9, tot));
            std::printf ("\n");
        }
        // every profile set on both tallies
        for (const auto& pf : profiles())
        {
            const auto a = bestKey (ca.chroma, pf), b = bestKey (ca.notes, pf);
            std::printf ("         %-32s spectrum %-9s notes %s\n", pf.name, name (a.first, a.second).toRawUTF8(), name (b.first, b.second).toRawUTF8());
        }
        // 1.3.0: the pitch tracker's note tally with the 1982 profiles
        const auto h = melodyHistogram (x, fs);
        const auto old = bestKey (h, profiles()[0]);
        std::printf ("  1.3.0 (pitch tracker + Krumhansl-Kessler 1982): %s\n", name (old.first, old.second).toRawUTF8());
        // the running "Detected" display while the song plays (it forgets with a ~60 s time constant)
        {
            vs::ChromaAnalyzer run; run.prepare (fs);
            std::printf ("  running display:");
            for (size_t pos = 0; pos < x.size(); pos += 512)
            {
                const int n = (int) std::min<size_t> (512, x.size() - pos);
                run.push (x.data() + pos, n);
                run.decay (std::exp (-(double) n / (60.0 * fs)));
                if ((pos / 512) % (size_t) std::lround (15.0 * fs / 512) == 0 && pos > 0)
                {
                    int rk; bool rm; float rc; run.detect (rk, rm, rc);
                    std::printf ("  %.0fs %s%s %.0f%%", pos / fs, vs::Scales::noteName (rk), rm ? "m" : "", 100.0 * rc);
                }
            }
            std::printf ("\n");
        }
        // the new detector on each 30-second stretch: does the song stay in one key?
        std::printf ("  per 30 s:");
        for (size_t s0 = 0; s0 < x.size(); s0 += (size_t) (30 * fs))
        {
            vs::ChromaAnalyzer seg; seg.prepare (fs);
            const size_t s1 = std::min (x.size(), s0 + (size_t) (30 * fs));
            for (size_t pos = s0; pos < s1; pos += 512) seg.push (x.data() + pos, (int) std::min<size_t> (512, s1 - pos));
            int sk; bool sm; float sc; seg.detect (sk, sm, sc);
            std::printf ("  %.0f-%.0f s %s%s", s0 / fs, s1 / fs, vs::Scales::noteName (sk), sm ? "m" : "");
        }
        std::printf ("\n");
    }
}

// Key detection through the whole plugin (ANALYZE, then the Key / Scale it sets)
namespace keydiag
{
    // a melody (index into melodies()) and/or a progression (index into progressions()), in 'tonic'
    // (0 = C), optionally detuned (semitones; -0.32 = A at 432 Hz)
    inline std::vector<float> song (double fs, int tuneIndex, int progIndex, int tonic, double detune = 0.0, double seconds = 0.0)
    {
        const auto tunes = melodies();
        const auto progs = progressions();
        Rng rng (5);
        std::vector<Note> mel; double t = 0.3;
        if (tuneIndex >= 0)
        {
            const auto& tu = tunes[(size_t) tuneIndex];
            const int shift = ((tonic - tu.tonic) % 12 + 12) % 12;
            while (seconds <= 0.0 ? mel.empty() : t < seconds - 1.0)
                for (auto [m, beats] : tu.notes)
                {
                    int mm = m + shift; if (mm > 74) mm -= 12;
                    mel.push_back ({ t, beats * 0.42 - 0.04, mm + detune + 0.15 * rng.bip() });
                    t += beats * 0.42;
                }
        }
        const double total = tuneIndex < 0 && seconds <= 0.0 ? 16.0 : std::max (seconds, t + 0.5);
        auto x = voice (fs, mel, total, 20.0, 0.25);
        if (progIndex >= 0)
        {
            const auto& pr = progs[(size_t) progIndex];
            std::vector<Note> ch; int ci = 0;
            for (double time = 0.2; time < total - 0.5; time += 4 * 0.42, ++ci)
            {
                const auto [root, minorChord] = pr.chords[(size_t) (ci % (int) pr.chords.size())];
                const int r = 48 + ((root + tonic) % 12);
                for (int iv : { 0, minorChord ? 3 : 4, 7 }) ch.push_back ({ time, 4 * 0.42 - 0.1, r + 12 + iv + detune });
                ch.push_back ({ time, 4 * 0.42 - 0.1, r - 12 + (r - 12 < 36 ? 12 : 0) + detune });
            }
            const auto bed = voice (fs, ch, total, 0.0, 0.10);
            for (size_t i = 0; i < x.size(); ++i) x[i] += bed[i];
        }
        return x;
    }
}

void testKeyDetection()
{
    using namespace keydiag;
    std::printf ("\n-- key detection (ANALYZE, USE DETECTED) --\n");
    const double fs = 48000.0;
    struct Case { const char* what; int tune, prog, tonic; bool minor; double detune; bool track; };
    const Case cases[] = {
        { "a song in C whose verse leans on D, F and A (1.3.0 said D minor)", 4, 0, 0, false, 0.0, false },
        { "Greensleeves over i-iv-V-i in E minor", 5, 4, 4, true, 0.0, false },
        { "a pop song in Bb tuned to A = 432 Hz", 0, 0, 10, false, -0.32, false },
        { "chords alone (I-IV-V-I in A), Track mode, pitch correction off", -1, 2, 9, false, 0.0, true },
    };
    juce::String rows;
    for (const auto& c : cases)
    {
        Rig r (fs, c.track, [&] (VocalStudioAudioProcessor& p) { set (p, IDs::pitchStrength, 0); if (c.track) set (p, IDs::pitchOn, 0); });
        r.p->startAnalyze();
        r.run (song (fs, c.tune, c.prog, c.tonic, c.detune));
        r.p->stopAnalyzeAndApply();
        const int key = (int) r.p->apvts.getRawParameterValue (IDs::key)->load();
        const int scale = (int) r.p->apvts.getRawParameterValue (IDs::scale)->load();
        const juce::String got = juce::String (vs::Scales::noteName (key)) + (scale == 2 ? " minor" : " major");
        const juce::String want = juce::String (vs::Scales::noteName (c.tonic)) + (c.minor ? " minor" : " major");
        note (juce::String (c.what) + ": " + got);
        check (key == c.tonic && scale == (c.minor ? 2 : 1), juce::String ("detects ") + want + " in " + c.what);
        rows << "| " << c.what << " | " << want << " | " << got << " |\n";
    }
    // a solo voice is harder (no chords or bass): "Mary Had a Little Lamb" in all 12 keys. 1.3.0 read it
    // as the relative minor in every key; now a solo voice is recognized and its sung notes decide
    {
        int right = 0, unclear = 0, wrong = 0;
        for (int k = 0; k < 12; ++k)
        {
            Rig r (fs, true, [] (VocalStudioAudioProcessor& p) { set (p, IDs::pitchOn, 0); set (p, IDs::key, 0); set (p, IDs::scale, 0); });
            r.p->startAnalyze();
            r.run (song (fs, 2, -1, k));
            r.p->stopAnalyzeAndApply();
            const int key = (int) r.p->apvts.getRawParameterValue (IDs::key)->load();
            const int scale = (int) r.p->apvts.getRawParameterValue (IDs::scale)->load();
            if (scale == 0) ++unclear; else if (key == k && scale == 1) ++right; else ++wrong;
        }
        note ("Mary Had a Little Lamb, voice alone, in all 12 keys: " + juce::String (right) + " right, " + juce::String (unclear)
              + " left unclear, " + juce::String (wrong) + " wrong");
        check (wrong == 0 && right >= 10, "a solo melody in 12 keys: no wrong key, at least 10 right");
        rows << "| Mary Had a Little Lamb, voice alone, in all 12 keys (1.3.0: the relative minor in every key) | 12 keys | "
             << right << " right, " << unclear << " left unclear, " << wrong << " wrong |\n";
    }
    // the running "Detected" key follows the music: 40 s of a song in C, then 100 s of one in E minor
    {
        Rig r (fs, true, [] (VocalStudioAudioProcessor& p) { set (p, IDs::pitchOn, 0); });
        r.run (song (fs, 0, 0, 0, 0.0, 40.0));
        int k1; bool m1; float c1; r.p->detectedKey (k1, m1, c1);
        r.run (song (fs, 6, 4, 4, 0.0, 100.0));
        int k2; bool m2; float c2; r.p->detectedKey (k2, m2, c2);
        note (juce::String ("running detection: after the song in C ") + vs::Scales::noteName (k1) + (m1 ? "m" : "")
              + ", 100 s into the one in E minor " + vs::Scales::noteName (k2) + (m2 ? "m" : ""));
        check (k1 == 0 && ! m1 && k2 == 4 && m2, "the running detected key follows a change of song within 100 s");
    }
    report << "## Key detection\n\nANALYZE on synthetic songs (sung melody, triads and bass), through the whole plugin. "
              "The key is read from the input spectrum (harmonic pitch-class profile, tuning estimated) and matched "
              "against Temperley's (2007) key profiles. `VocalTest --diag-key` compares methods over 408 tests in all 12 keys; `--diag-keyfile` reads recordings.\n\n"
              "| Material | Key | Detected |\n|---|---|---|\n" << rows << "\n";
}

// --diag-load F...: open files with the standalone's loader; length, rate, channels, level, and the
// largest difference from the first file (encode the same audio in several formats to compare them)
void diagnoseLoad (const juce::StringArray& files)
{
    std::vector<float> first;
    for (auto& path : files)
    {
        VocalStudioAudioProcessor p;
        const auto err = p.loadFileTake (juce::File (path));
        const auto* t = p.player.getTake();
        if (err.isNotEmpty() || t == nullptr) { std::printf ("%-40s FAILED: %s\n", juce::File (path).getFileName().toRawUTF8(), err.toRawUTF8()); continue; }
        std::vector<float> x ((size_t) t->audio.getNumSamples());
        for (size_t i = 0; i < x.size(); ++i) x[i] = t->audio.getSample (0, (int) i);
        double diff = 0;
        if (first.empty()) first = x;
        else for (size_t i = 0; i < std::min (x.size(), first.size()); ++i) diff = std::max (diff, (double) std::abs (x[i] - first[i]));
        std::printf ("%-40s %.3f s, %.0f Hz, %d ch, RMS %.1f dBFS, vs first file %.1f dB\n", t->name.toRawUTF8(),
                     (double) x.size() / t->rate, t->rate, t->audio.getNumChannels(), db (rms (x, 0, x.size())), db (diff));
    }
}

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI gui;
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--diag-sib" && i + 1 < argc) { juce::StringArray a; a.add (argv[i + 1]); diagnoseSibilance (a); return 0; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--diag-res") { diagnoseResonance (i + 1 < argc ? std::atof (argv[i + 1]) : 2800.0); return 0; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--test-roomres") { testDeroom(); testResonance(); std::printf ("%d failure(s)\n", failures); return failures; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--test-breath") { testBreath(); testDeessRealLevels(); testDeessAndPlosive(); std::printf ("%d failure(s)\n", failures); return failures; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--diag-controls")
    {
        juce::StringArray a; for (int j = i + 1; j < argc; ++j) a.add (argv[j]);
        diagnoseControls (a); return 0;
    }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--diag-breathfile")
    {
        juce::StringArray a; for (int j = i + 1; j < argc; ++j) a.add (argv[j]);
        diagnoseBreathFile (a); return 0;
    }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--diag-key") { diagnoseKey(); return 0; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--diag-keyfile")
    {
        juce::StringArray f; for (int j = i + 1; j < argc; ++j) f.add (argv[j]);
        diagnoseKeyFile (f); return 0;
    }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--diag-pitchtrace")
    {
        juce::StringArray a; for (int j = i + 1; j < argc; ++j) a.add (argv[j]);
        diagnosePitchTrace (a); return 0;
    }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--diag-pitchfile")
    {
        juce::StringArray a; for (int j = i + 1; j < argc; ++j) a.add (argv[j]);
        diagnosePitchFile (a); return 0;
    }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--diag-natural") { diagnoseNatural(); return 0; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--diag-defaults") { diagnoseDefaults(); return 0; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--diag-labtone") { diagnoseLabTone(); return 0; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--diag-load")
    {
        juce::StringArray f; for (int j = i + 1; j < argc; ++j) f.add (argv[j]);
        diagnoseLoad (f); return 0;
    }
    juce::String labFile;
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--lab" && i + 1 < argc) labFile = argv[i + 1];
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--diag") { diagnose(); return 0; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--diag-rumble") { diagnoseRumble(); return 0; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--diag-loudness") { diagnoseLoudness(); return 0; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--diag-rumble2") { diagnoseRumble2(); return 0; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--diag-rates") { for (int j = 1; j < argc; ++j) if (juce::String (argv[j]) == "--pink") gDiagPink = true; if (i + 2 < argc) { gDiagFrom = std::atof (argv[i + 1]); gDiagTo = std::atof (argv[i + 2]); } diagnoseRates(); return 0; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--diag-transport") { diagnoseTransport(); return 0; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--diag-tone") { for (int j = 1; j < argc; ++j) if (juce::String (argv[j]) == "--pitch") gDiagPitch = true; diagnoseTone(); return 0; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--diag-rider") { diagnoseRider(); return 0; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--diag-extremes") { diagnoseExtremes(); return 0; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--diag-trackfx") { diagnoseTrackFx(); return 0; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--diag-psola") { diagnosePsola(); return 0; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--diag-input") { diagnoseInput(); return 0; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--diag-click") { diagnoseClick(); return 0; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--diag-sweep") { diagnoseSweep(); return 0; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--diag-steps") { diagnoseSteps(); return 0; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--diag-context") { diagnoseContext(); return 0; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--diag-entry") { diagnoseEntry(); return 0; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--only-recovery") { testRecovery(); return failures; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--only-consonant") { testConsonant(); return failures; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--only-blocks") { testBlockSizeIndependence(); return failures; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--only-file") { testFilePlayer(); testAnalyze(); return failures; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--only-key") { testAnalyze(); testKeyDetection(); return failures; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--only-natural") { testNaturalCorrection(); return failures; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--only-pitch") { testPitch(); testNaturalCorrection(); testPitchTargets(); return failures; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--only-switches") { testSectionSwitches(); testStateAndModes(); testPrepareRace(); return failures; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--only-cpu") { testCpu(); return failures; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--diag-profile") { diagnoseProfile(); return 0; }
    for (int i = 1; i < argc; ++i) if (juce::String (argv[i]) == "--screenshot" && i + 1 < argc)
    {
        for (int j = 1; j < argc; ++j) if (juce::String (argv[j]) == "--reverb-off") gShotReverbOff = true;   // and the delay on
        for (int j = 1; j < argc; ++j) if (juce::String (argv[j]) == "--some-off") gShotSomeOff = true;       // TONE EQ and DYNAMICS off
        for (int j = 1; j < argc; ++j) if (juce::String (argv[j]) == "--c-major") gShotCMajor = true;         // pitch in C major, F off
        for (int j = 1; j < argc; ++j) if (juce::String (argv[j]) == "--standalone") VocalStudioAudioProcessor::forceStandaloneUi = true;
        screenshot (argv[i + 1]); return 0;
    }

    report << "# " << VS_PRODUCT_NAME << " " << VS_VERSION << " - measurements\n\n"
           << "Generated by `VocalTest.exe --lab` (Tests/VocalTest.cpp), in the spirit of THE_LAB: latency reported vs measured, "
              "nulls, true peak, clicks, and what each processor actually does to test signals.\n\n";
    testLatencyAndNull();
    testBlockSizeIndependence();
    testSilenceAndExtremes();
    testPitch();
    testDeessAndPlosive();
    testBreath();
    testDeessRealLevels();
    testDeroom();
    testResonance();
    testConsonant();
    testDenoise();
    testSustainedNote();
    testRecovery();
    testNaturalCorrection();
    testPitchTargets();
    testLabSignals();
    testSilenceAndBuzz();
    testAudioThread();
    testAnalyze();
    testKeyDetection();
    testFilePlayer();
    testDelaySync();
    testStateAndModes();
    testSectionSwitches();
    testPrepareRace();
    testClickScan();
    testCpu();

    std::printf ("\n%d failure(s)\n", failures);
    if (labFile.isNotEmpty())
    {
        juce::File f = juce::File::getCurrentWorkingDirectory().getChildFile (labFile);
        f.getParentDirectory().createDirectory();
        f.replaceWithText (report);
        std::printf ("report written to %s\n", f.getFullPathName().toRawUTF8());
    }
    return failures;
}
