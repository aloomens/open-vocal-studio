#include "PluginProcessor.h"
#include "PluginEditor.h"
#include <juce_audio_formats/juce_audio_formats.h>

using namespace juce;

// Stage timing for VocalTest --diag-profile only: VS_PROFILE is defined for the test app, never for the plugin.
#if VS_PROFILE
 #include <chrono>
 #define VS_STAGE(k, ...) do { const auto t0_ = std::chrono::steady_clock::now(); __VA_ARGS__; \
                               profileNs[(size_t) (k)] += std::chrono::duration<double, std::nano> (std::chrono::steady_clock::now() - t0_).count(); } while (false)
#else
 #define VS_STAGE(k, ...) do { __VA_ARGS__; } while (false)
#endif

namespace
{
const StringArray kModes { "Mix (best quality)", "Track (low latency)" };
const StringArray kKeys { "C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B" };
const StringArray kRevTypes { "Off", "Plate", "Room" };
const StringArray kNotes { "1/64", "1/32T", "1/32", "1/16T", "1/32D", "1/16", "1/8T", "1/16D", "1/8" };
constexpr double kNoteBeats[] = { 0.0625, 1.0 / 12.0, 0.125, 1.0 / 6.0, 0.1875, 0.25, 1.0 / 3.0, 0.375, 0.5 };

StringArray scaleNames()
{
    StringArray s;
    for (int i = 0; i < vs::Scales::kCount; ++i) s.add (vs::Scales::name (i));
    return s;
}

struct Preset { const char* name; std::vector<std::pair<String, double>> values; };

const std::vector<Preset>& presets()
{
    static const std::vector<Preset> p {
        { "Natural Polish", {} },
        { "Pop Lead", { { IDs::comp, 55 }, { IDs::air, 3.0f }, { IDs::smooth, 40 }, { IDs::resonance, 50 }, { IDs::deess, 50 },
                        { IDs::revMix, 20 }, { IDs::revDecay, 1.8f }, { IDs::dlyOn, 1 }, { IDs::dlySync, 1 }, { IDs::dlyNote, 5 },
                        { IDs::dlyMix, 12 }, { IDs::dlyFeedback, 18 }, { IDs::pitchStrength, 80 }, { IDs::pitchSpeed, 45 } } },
        { "Intimate Ballad", { { IDs::comp, 30 }, { IDs::rider, 6 }, { IDs::revMix, 26 }, { IDs::revDecay, 2.6f }, { IDs::revPreDelay, 40 },
                               { IDs::deess, 50 }, { IDs::breath, 20 }, { IDs::pitchStrength, 55 }, { IDs::pitchSpeed, 20 }, { IDs::air, 2.0f } } },
        { "Rock Lead", { { IDs::comp, 70 }, { IDs::smooth, 45 }, { IDs::resonance, 55 }, { IDs::revType, 2 }, { IDs::revMix, 14 },
                         { IDs::revDecay, 0.9f }, { IDs::dlyOn, 1 }, { IDs::dlySync, 0 }, { IDs::dlyTime, 115 }, { IDs::dlyMix, 16 },
                         { IDs::dlyFeedback, 10 }, { IDs::doubler, 25 }, { IDs::pitchStrength, 60 } } },
        { "Spoken Word", { { IDs::pitchOn, 0 }, { IDs::revType, 0 }, { IDs::denoise, 80 }, { IDs::deroom, 40 }, { IDs::comp, 50 },
                           { IDs::breath, 35 }, { IDs::rider, 6 }, { IDs::air, 1.0f }, { IDs::deess, 45 } } },
        { "Tracking (Low Latency)", { { IDs::mode, 1 }, { IDs::pitchOn, 0 }, { IDs::revMix, 15 }, { IDs::revDecay, 1.2f } } },
    };
    return p;
}

// What presets (factory and your own) never set, the family rule since 1.3.6: Compare (listening), Input and
// Output (levels for this recording and mix), Key, Scale and the note switches (the song).
bool notInPresets (const String& id)
{
    return id == IDs::compare || id == IDs::inGain || id == IDs::outGain || id == IDs::key || id == IDs::scale
        || (id.startsWith ("note") && id.length() > 4 && id.substring (4).containsOnly ("0123456789"));
}
} // namespace

//==============================================================================
AudioProcessorValueTreeState::ParameterLayout VocalStudioAudioProcessor::createLayout()
{
    AudioProcessorValueTreeState::ParameterLayout l;
    // values carry their unit in the text ("60 %", "+1.5 dB"), as in Clean Tone Studio and Open Mastering
    // Studio: the knobs and the DAW show the same thing (typing "60" or "60 %" both work)
    auto unitText = [] (const String& unit) -> std::function<String (float, int)>
    {
        if (unit == "%")  return [] (float v, int) { return String (roundToInt (v)) + " %"; };
        if (unit == "dB") return [] (float v, int) { return (v > 0.05f ? "+" : "") + String (std::abs (v) < 0.05f ? 0.0f : v, 1) + " dB"; };
        if (unit == "Hz") return [] (float v, int) { return v < 1000.0f ? String (roundToInt (v)) + " Hz" : String (v / 1000.0f, 1) + " kHz"; };
        if (unit == "ms") return [] (float v, int) { return String (roundToInt (v)) + " ms"; };          // all whole ms here
        if (unit == "s")  return [] (float v, int) { return String (v, 1) + " s"; };
        return [unit] (float v, int) { return String (v, 1) + " " + unit; };
    };
    auto pct = [unitText] (const char* id, const char* name, float def, int version = 1)
    {
        return std::make_unique<AudioParameterFloat> (ParameterID { id, version }, name, NormalisableRange<float> (0.0f, 100.0f, 0.1f), def,
                                                      AudioParameterFloatAttributes().withStringFromValueFunction (unitText ("%")));
    };
    auto fl = [unitText] (const String& id, const String& name, float lo, float hi, float step, float def, const char* unit, float skewMid = 0.0f)
    {
        NormalisableRange<float> r (lo, hi, step);
        if (skewMid > 0.0f) r.setSkewForCentre (skewMid);
        return std::make_unique<AudioParameterFloat> (ParameterID { id, 1 }, name, r, def,
                                                      AudioParameterFloatAttributes().withStringFromValueFunction (unitText (unit)));
    };
    auto ch = [] (const char* id, const char* name, const StringArray& c, int def)
    { return std::make_unique<AudioParameterChoice> (ParameterID { id, 1 }, name, c, def); };
    auto bo = [] (const String& id, const String& name, bool def, int version = 1)
    { return std::make_unique<AudioParameterBool> (ParameterID { id, version }, name, def); };

    l.add (ch (IDs::mode, "Mode", kModes, 0));
    l.add (fl (IDs::inGain, "Input", -24, 24, 0.1f, 0, "dB"));
    l.add (fl (IDs::rumble, "Rumble Filter", 20, 300, 1, 80, "Hz", 80));
    l.add (pct (IDs::denoise, "Denoise", 60));
    l.add (pct (IDs::deroom, "De-room", 0));
    l.add (pct (IDs::deplosive, "De-plosive", 50));
    l.add (bo (IDs::pitchOn, "Pitch Correction", true));
    l.add (pct (IDs::pitchStrength, "Pitch Strength", 85));      // 1.3.1: the most natural (VocalTest --diag-defaults)
    l.add (pct (IDs::pitchSpeed, "Pitch Speed", 45));
    l.add (fl (IDs::pitchTolerance, "Pitch Tolerance", 0, 50, 0.5f, 5, "cents"));
    l.add (ch (IDs::key, "Key", kKeys, 0));
    l.add (ch (IDs::scale, "Scale", scaleNames(), 0));
    for (int pc = 0; pc < 12; ++pc) l.add (bo (IDs::note (pc), String ("Note ") + kKeys[pc], true));
    l.add (pct (IDs::resonance, "Resonance", 40));
    l.add (pct (IDs::smooth, "Smooth", 30));
    l.add (pct (IDs::deess, "De-ess", 40));
    l.add (pct (IDs::breath, "Breath", 0));
    l.add (pct (IDs::eqAmount, "EQ Amount", 100));
    for (int b = 0; b < vs::VocalEq::kBands; ++b)
    {
        const float f = vs::VocalEq::kFreqs[b];
        l.add (fl (IDs::eq (b), "EQ " + (f >= 1000 ? String (f / 1000.0f, 1) + " kHz" : String ((int) f) + " Hz"), -12, 12, 0.1f, 0, "dB"));
    }
    l.add (fl (IDs::air, "Air", 0, 6, 0.1f, 1.5f, "dB"));
    l.add (fl (IDs::rider, "Rider", 0, 12, 0.1f, 4, "dB"));
    l.add (pct (IDs::comp, "Compress", 40));
    l.add (ch (IDs::revType, "Reverb", kRevTypes, 1));
    l.add (pct (IDs::revMix, "Reverb Mix", 18));
    l.add (fl (IDs::revDecay, "Reverb Decay", 0.3f, 4.0f, 0.01f, 1.6f, "s", 1.4f));
    l.add (fl (IDs::revPreDelay, "Pre-delay", 0, 120, 1, 25, "ms"));
    l.add (pct (IDs::revDuck, "Reverb Duck", 40));
    l.add (bo (IDs::dlyOn, "Delay", false));
    l.add (bo (IDs::dlySync, "Delay Sync", true));
    l.add (fl (IDs::dlyTime, "Delay Time", 60, 150, 1, 110, "ms"));
    l.add (ch (IDs::dlyNote, "Delay Note", kNotes, 5));
    l.add (pct (IDs::dlyFeedback, "Delay Feedback", 15));
    l.add (pct (IDs::dlyMix, "Delay Mix", 12));
    l.add (pct (IDs::dlyDuck, "Delay Duck", 50));
    l.add (pct (IDs::dlyWidth, "Delay Width", 50));
    l.add (pct (IDs::doubler, "Doubler", 0));
    l.add (fl (IDs::outGain, "Output", -24, 12, 0.1f, 0, "dB"));
    l.add (bo (IDs::compare, "Compare (A/B)", false));
    // added in 1.2.4 at the end of the list (hosts key automation by ID; the order is cosmetic)
    l.add (pct (IDs::consonant, "Consonant", 0, 2));
    // added in 1.3.3: an ON switch per section (PITCH has had one from the start); on by default, so older
    // projects sound the same
    l.add (bo (IDs::cleanOn, "Clean", true, 3));
    l.add (bo (IDs::toneOn, "Tone", true, 3));
    l.add (bo (IDs::eqOn, "Tone EQ", true, 3));
    l.add (bo (IDs::dynOn, "Dynamics", true, 3));
    l.add (bo (IDs::spaceOn, "Space", true, 3));
    return l;
}

VocalStudioAudioProcessor::VocalStudioAudioProcessor()
    : AudioProcessor (BusesProperties()
                          .withInput ("Input", AudioChannelSet::stereo(), true)
                          .withOutput ("Output", AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "VocalStudio", createLayout())
{
    apvts.addParameterListener (IDs::mode, this);
    apvts.addParameterListener (IDs::pitchOn, this);
    // looked up once: building their names in processBlock would allocate on the audio thread
    for (int b = 0; b < vs::VocalEq::kBands; ++b) eqRaw[(size_t) b] = apvts.getRawParameterValue (IDs::eq (b));
    for (int pc = 0; pc < 12; ++pc) noteRaw[(size_t) pc] = apvts.getRawParameterValue (IDs::note (pc));
    // what a preset holds (see notInPresets), to tell when it's been edited
    for (auto* prm : getParameters())
        if (auto* rp = dynamic_cast<RangedAudioParameter*> (prm))
            if (! notInPresets (rp->getParameterID()))
                snapshotParams.push_back (apvts.getRawParameterValue (rp->getParameterID()));
    snapshot.assign (snapshotParams.size(), 0.0f);
    captureSnapshot();
}

VocalStudioAudioProcessor::~VocalStudioAudioProcessor()
{
    apvts.removeParameterListener (IDs::mode, this);
    apvts.removeParameterListener (IDs::pitchOn, this);
    // A Linux plugin (LV2) has its own message thread, and the host may delete the plugin from another thread while
    // a Mode change's deferred reconfigure runs there (1.3.10: it wrote into the freed plugin). Holding the message
    // manager lock waits for a running reconfigure to finish and keeps a pending one from starting, as JUCE advises
    // for an AsyncUpdater deleted off the message thread. On the message thread itself this costs nothing.
    if (MessageManager::getInstanceWithoutCreating() != nullptr)
    {
        const MessageManagerLock mml;
        cancelPendingUpdate();
    }
    else cancelPendingUpdate();
}

bool VocalStudioAudioProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto in = layouts.getMainInputChannelSet(), out = layouts.getMainOutputChannelSet();
    const bool inOk = in == AudioChannelSet::mono() || in == AudioChannelSet::stereo();
    const bool outOk = out == AudioChannelSet::mono() || out == AudioChannelSet::stereo();
    return inOk && outOk;
}

//==============================================================================
void VocalStudioAudioProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    // the same lock as reconfigureNow(): on Linux a plugin has its own message thread, so a mode change's deferred
    // reconfigure can run while the host calls prepareToPlay on another thread (two configure() calls at once
    // corrupted the heap in pluginval's parameter fuzzing, 1.3.10)
    const ScopedLock sl (getCallbackLock());
    fs = sampleRate;
    maxBlock = kInternalBlock;
    juce::ignoreUnused (samplesPerBlock);
    mono.assign ((size_t) maxBlock, 0.0f);
    preDenoise.assign ((size_t) maxBlock, 0.0f);
    breathIn.assign ((size_t) maxBlock, 0.0f);
    wetL.assign ((size_t) maxBlock, 0.0f); wetR = wetL; dryL = wetL; dryR = wetL;
    for (auto* v : { &dryLTmp, &dryRTmp, &roomL, &roomR }) v->reserve ((size_t) maxBlock);   // assign() below never allocates
    paramCoef = vs::onePoleCoef (12.0, fs);
    kIn.setHighShelf (fs, 1500.0, 4.0); kOut = kIn;
    msCoef = vs::onePoleCoef (400.0, fs);
    longCoef = vs::onePoleCoef (3000.0, fs);
    configure();
    player.prepare (sampleRate);
    prepared = true;
}

void VocalStudioAudioProcessor::configure()
{
    mixMode = p (IDs::mode) < 0.5f;
    const bool pitchOn = p (IDs::pitchOn) > 0.5f;
    if (mixMode)
    {
        dfn.prepare (fs, maxBlock);
        dfnActive = dfn.isLoaded();
    }
    else dfnActive = false;
    rumble.prepare (fs);
    deplosive.prepare (fs, mixMode ? (int) std::lround (0.003 * fs) : 0);
    // Mix mode: pitch analysis hears the input before the denoiser and de-plosive, which delay the audio
    // it corrects - its note decisions see that much further ahead, at no extra latency
    const int lead = mixMode ? (dfnActive ? dfn.getLatency() : 0) + deplosive.getLatency() : 0;
    pitch.prepare (fs, maxBlock, mixMode ? 60.0 : 100.0, 1100.0, lead);
    pitchLead = lead > 0;
    pitchInChain = mixMode || pitchOn;
    if (fs != keyFs) { keyChroma.prepare (fs); keyFs = fs; }      // (a mode switch keeps what it has heard)
    spectral.prepare (fs, ! mixMode);
    eq.prepare (fs);
    rider.prepare (fs);
    comp.prepare (fs);
    doubler.prepare (fs);
    delay.prepare (fs);
    plate.prepare (fs); room.prepare (fs);
    plate.setVoicing (0.0f, 0.5);
    room.setVoicing (0.45f, 0.3);
    limiter.prepare (fs, (int) std::lround ((mixMode ? 0.0015 : 0.0005) * fs));
    limiter.setCeilingDb (-1.0f);

    latencyNow = (dfnActive ? dfn.getLatency() : 0) + deplosive.getLatency()
                 + (pitchInChain ? pitch.getLatency() : 0) + spectral.getLatency() + limiter.getLatency();
    for (auto& d : dryDelay) { d.prepare (latencyNow + 8); d.setDelay (latencyNow); d.clear(); }
    inGainG.snap (vs::dbToGain (p (IDs::inGain)));
    outGainG.snap (vs::dbToGain (p (IDs::outGain)));
    compareG.snap (p (IDs::compare) > 0.5f ? 1.0f : 0.0f);
    msIn = msOut = 0; longIn = longOut = -100; matchDb = 0;
    // Breath hears the input before the stages that delay the audio (its look-ahead) and turns the audio
    // down right after the spectral stage
    breath.prepare (fs, latencyNow - limiter.getLatency());
    setLatencySamples (latencyNow);
    configDirty = false;
}

void VocalStudioAudioProcessor::releaseResources() {}

void VocalStudioAudioProcessor::parameterChanged (const String&, float)
{
    configDirty = true;
    triggerAsyncUpdate();
}

void VocalStudioAudioProcessor::reconfigureNow()
{
    if (! prepared) return;
    const bool wantMix = p (IDs::mode) < 0.5f;
    const bool wantPitch = wantMix || p (IDs::pitchOn) > 0.5f;
    if (wantMix == mixMode && wantPitch == pitchInChain) { configDirty = false; return; }
    suspendProcessing (true);
    {
        const ScopedLock sl (getCallbackLock());
        configure();
    }
    suspendProcessing (false);
}

//==============================================================================
void VocalStudioAudioProcessor::processBlock (AudioBuffer<float>& buffer, MidiBuffer&)
{
    ScopedNoDenormals noDenormals;
    const int numIn = getTotalNumInputChannels(), numOut = getTotalNumOutputChannels();
    const int n = buffer.getNumSamples();
    for (int c = numIn; c < numOut; ++c) buffer.clear (c, 0, n);
    if (! prepared) return;
    // standalone app, FILE source: the loaded file replaces the sound card input
    if (player.source.load (std::memory_order_relaxed)) player.render (buffer.getArrayOfWritePointers(), numIn, n);

    if (auto* ph = getPlayHead())
        if (auto pos = ph->getPosition())
            if (auto bpm = pos->getBpm()) lastBpm = jlimit (20.0, 400.0, *bpm);

    // module settings (once per host block). A section switched off works as if its knobs were at zero (they stay
    // where they are), through the same smoothing as the knobs: no clicks, and the latency doesn't change.
    const bool cleanOn = p (IDs::cleanOn) > 0.5f, toneOn = p (IDs::toneOn) > 0.5f, eqOn = p (IDs::eqOn) > 0.5f,
               dynOn = p (IDs::dynOn) > 0.5f, spaceOn = p (IDs::spaceOn) > 0.5f;
    auto amt = [this] (bool on, const char* id) { return on ? p (id) * 0.01f : 0.0f; };
    const float denoise = amt (cleanOn, IDs::denoise);
    dfn.setAmount (denoise);
    vs::SpectralStage::Params sp;
    sp.noise = dfnActive ? 0.0f : denoise;
    sp.deroom = amt (cleanOn, IDs::deroom);
    sp.resonance = amt (toneOn, IDs::resonance);
    sp.smooth = amt (toneOn, IDs::smooth);
    sp.deess = amt (toneOn, IDs::deess);
    spectral.setParams (sp);
    breath.setAmount (amt (toneOn, IDs::breath));
    rumble.setCutoff (cleanOn ? p (IDs::rumble) : 20.0f);      // 20 Hz, its lowest setting, is its "off"
    deplosive.setAmount (amt (cleanOn, IDs::deplosive));
    deplosive.setConsonant (amt (toneOn, IDs::consonant));

    vs::PitchCorrector::Params pp;
    const bool pitchOn = p (IDs::pitchOn) > 0.5f;
    pp.strength = pitchOn ? p (IDs::pitchStrength) * 0.01f : 0.0f;
    pp.speed = p (IDs::pitchSpeed) * 0.01f;
    pp.toleranceCents = p (IDs::pitchTolerance);
    pp.key = (int) p (IDs::key);
    pp.scale = (int) p (IDs::scale);
    int mask = 0;
    for (int pc = 0; pc < 12; ++pc) if (noteRaw[(size_t) pc]->load() > 0.5f) mask |= 1 << pc;
    pp.noteMask = mask;
    pitch.setParams (pp);
    pitch.setEnabled (pitchOn);

    std::array<float, vs::VocalEq::kBands> g {};
    for (int b = 0; b < vs::VocalEq::kBands; ++b) g[(size_t) b] = eqRaw[(size_t) b]->load();
    eq.setGains (g, amt (eqOn, IDs::eqAmount), toneOn ? p (IDs::air) : 0.0f);     // (Air is a TONE control)
    rider.setRange (dynOn ? p (IDs::rider) : 0.0f);
    comp.setAmount (amt (dynOn, IDs::comp));

    // SPACE off: as the reverb set to OFF and the delay switched off (their tails ring out), doubler at 0
    const int rt = spaceOn ? (int) p (IDs::revType) : 0;
    plate.setParams (0.25f, p (IDs::revDecay), p (IDs::revPreDelay), 7000.0f, 220.0f, p (IDs::revMix) * 0.01f, rt == 1, p (IDs::revDuck) * 0.01f);
    room.setParams (0.12f, p (IDs::revDecay) * 0.6f, p (IDs::revPreDelay) * 0.5f, 4500.0f, 180.0f, p (IDs::revMix) * 0.01f, rt == 2, p (IDs::revDuck) * 0.01f);
    const double beats = kNoteBeats[jlimit (0, 8, (int) p (IDs::dlyNote))];
    const float dlyMs = p (IDs::dlySync) > 0.5f ? (float) (60000.0 / lastBpm * beats) : p (IDs::dlyTime);
    delay.setParams (dlyMs, p (IDs::dlyFeedback) * 0.01f, 5500.0f, 0.08f, p (IDs::dlyDuck) * 0.01f,
                     p (IDs::dlyWidth) * 0.01f, p (IDs::dlyMix) * 0.01f, spaceOn && p (IDs::dlyOn) > 0.5f, false);
    doubler.setLevel (amt (spaceOn, IDs::doubler));

    for (int pos = 0; pos < n; pos += maxBlock)
    {
        const int m = jmin (maxBlock, n - pos);
        float* io[2] = { buffer.getWritePointer (0, pos), numOut > 1 ? buffer.getWritePointer (1, pos) : nullptr };
        processChunk (io, numIn, numOut, m);
    }
}

void VocalStudioAudioProcessor::processChunk (float* const* io, int numIn, int numOut, int n)
{
    float* L = io[0];
    float* R = numOut > 1 ? io[1] : nullptr;
    const float inGainT = vs::dbToGain (p (IDs::inGain)), outGainT = vs::dbToGain (p (IDs::outGain));
    const float compareT = p (IDs::compare) > 0.5f ? 1.0f : 0.0f;

    // input: mono sum (a vocal is a mono source), plus the delayed original for Compare
    float peakIn = 0.0f;
    for (int i = 0; i < n; ++i)
    {
        const float l = L[i], r = (numIn > 1 && R != nullptr) ? R[i] : l;
        dryL[(size_t) i] = dryDelay[0].process (l);
        dryR[(size_t) i] = dryDelay[1].process (r);
        const float gIn = inGainG.next (inGainT, paramCoef);
        const float m = 0.5f * (l + r) * gIn;
        mono[(size_t) i] = m;
        peakIn = std::max (peakIn, std::abs (m));
        const float k = kIn.process (0.5f * (l + r), 0);
        msIn += msCoef * (k * k - msIn);
    }
    meters.in.store (vs::gainToDb (peakIn));

    float* x = mono.data();
    // key detection hears the input before any cleanup (the speech-trained denoiser would take most of
    // a full mix away). Outside ANALYZE it forgets with a ~60 s time constant, so it follows the song.
    VS_STAGE (0, keyChroma.push (x, n); if (! spectral.isAnalyzing()) keyChroma.decay (std::exp (-(double) n / (60.0 * fs))));
    if (pitchLead) std::copy (x, x + n, preDenoise.begin());
    std::copy (x, x + n, breathIn.begin());
    VS_STAGE (1, if (dfnActive) dfn.process (x, n));
    VS_STAGE (2, deplosive.process (x, n));
    VS_STAGE (3, if (pitchInChain) pitch.process (x, n, pitchLead ? preDenoise.data() : nullptr));
    VS_STAGE (4, rumble.process (x, n));          // after pitch correction: also clears any DC its grains leave
    VS_STAGE (5, spectral.process (x, n); breath.process (breathIn.data(), x, n));
    VS_STAGE (6, eq.process (x, n));
    VS_STAGE (7, rider.process (x, n); comp.process (x, n));

    // stereo: dry voice in the center, then doubler, delay and reverb around it
    for (int i = 0; i < n; ++i) { wetL[(size_t) i] = x[i]; wetR[(size_t) i] = x[i]; }
    float* oL = wetL.data();
    float* oR = wetR.data();
    VS_STAGE (8, doubler.process (x, oL, oR, n); delay.process (oL, oR, n));
    // plate and room each work on the same input; their tails are added
    std::vector<float>& tL = dryLTmp, & tR = dryRTmp;
    VS_STAGE (9,
    {
        tL.assign (oL, oL + n); tR.assign (oR, oR + n);
        plate.process (oL, oR, n);
        std::vector<float>& rL = roomL, & rR = roomR;
        rL.assign (tL.begin(), tL.end()); rR.assign (tR.begin(), tR.end());
        room.process (rL.data(), rR.data(), n);
        for (int i = 0; i < n; ++i) { oL[i] += rL[(size_t) i] - tL[(size_t) i]; oR[i] += rR[(size_t) i] - tR[(size_t) i]; }
    });
    for (int i = 0; i < n; ++i)
    {
        const float go = outGainG.next (outGainT, paramCoef);
        oL[i] *= go; oR[i] *= go;
    }
    VS_STAGE (10, limiter.process (oL, oR, n));

    // output loudness, level-matched Compare, meters
    float peakOut = 0.0f;
    for (int i = 0; i < n; ++i)
    {
        const float k = kOut.process (0.5f * (oL[i] + oR[i]), 0);
        msOut += msCoef * (k * k - msOut);
    }
    const float stIn = 10.0f * std::log10 (msIn + 1e-12f), stOut = 10.0f * std::log10 (msOut + 1e-12f);
    const float blockCoef = 1.0f - std::pow (1.0f - longCoef, (float) n);
    if (stIn > -55.0f) longIn += (longIn < -90.0f ? 1.0f : blockCoef) * (stIn - longIn);
    if (stOut > -55.0f) longOut += (longOut < -90.0f ? 1.0f : blockCoef) * (stOut - longOut);
    if (longIn > -90.0f && longOut > -90.0f) matchDb = jlimit (-24.0f, 24.0f, longOut - longIn);
    meters.matchDb.store (matchDb);
    const float matchG = vs::dbToGain (matchDb);
    for (int i = 0; i < n; ++i)
    {
        const float c = compareG.next (compareT, paramCoef);
        float l = oL[i], r = oR[i];
        if (c > 0.0f)
        {
            l += c * (dryL[(size_t) i] * matchG - l);
            r += c * (dryR[(size_t) i] * matchG - r);
        }
        if (R != nullptr) { L[i] = l; R[i] = r; }
        else L[i] = 0.5f * (l + r);
        peakOut = std::max (peakOut, std::max (std::abs (l), std::abs (r)));
    }
    meters.out.store (vs::gainToDb (peakOut));
    meters.rider.store (rider.gainDb.load());
    meters.comp.store (comp.grDb.load());
    meters.deess.store (spectral.deessDb.load());
    meters.plosive.store (deplosive.grDb.load());
    meters.consonant.store (deplosive.consGrDb.load());
    meters.breath.store (breath.grDb.load());
    meters.limiter.store (limiter.grDb.load());
}

//==============================================================================
void VocalStudioAudioProcessor::startAnalyze()
{
    keyChroma.requestClear();
    spectral.setAnalyzing (true);
}

String VocalStudioAudioProcessor::stopAnalyzeAndApply()
{
    const double secs = spectral.analyzedSeconds();
    const auto ltas = spectral.getLtas();
    spectral.setAnalyzing (false);
    if (secs < 4.0)
        return "Analyze needs at least 4 seconds of singing (got " + String (secs, 1) + " s). Nothing changed.";
    const auto gains = vs::VocalEq::matchFromLtas (fs, ltas);
    for (int b = 0; b < vs::VocalEq::kBands; ++b)
        if (auto* prm = apvts.getParameter (IDs::eq (b))) prm->setValueNotifyingHost (prm->convertTo0to1 (gains[(size_t) b]));
    String msg = "EQ matched from " + String (secs, 0) + " s of voice";
    int key; bool minor; float conf;
    keyChroma.detect (key, minor, conf);
    if (detectedKeyUsable())
    {
        applyDetectedKey();
        msg << "; key " << kKeys[key] << (minor ? " minor" : " major");
    }
    else msg << "; key unclear, scale left as it was";
    return msg + ".";
}

bool VocalStudioAudioProcessor::detectedKeyUsable() const
{
    // at least 4 s of music, and not a near-tie: the key ahead of the runner-up by 0.015 in correlation
    // (confidence 0.15). VocalTest --diag-key: when right the lead is typically 0.2, a sparse melody such
    // as "Mary Had a Little Lamb" about 0.02; songs it gets wrong lead by at most about 0.06.
    int key; bool minor; float conf;
    keyChroma.detect (key, minor, conf);
    return keyChroma.activeSeconds() > 4.0 && conf >= 0.15f;
}

bool VocalStudioAudioProcessor::applyDetectedKey()
{
    // nothing detected yet (or too unsure): leave Key and Scale alone - an empty detector would
    // otherwise report C major
    if (! detectedKeyUsable()) return false;
    int key; bool minor; float conf;
    keyChroma.detect (key, minor, conf);
    if (auto* k = apvts.getParameter (IDs::key)) k->setValueNotifyingHost (k->convertTo0to1 ((float) key));
    if (auto* s = apvts.getParameter (IDs::scale)) s->setValueNotifyingHost (s->convertTo0to1 (minor ? 2.0f : 1.0f));
    return true;
}

String VocalStudioAudioProcessor::loadFileTake (const File& f)
{
    AudioFormatManager fm;
    fm.registerBasicFormats();
    std::unique_ptr<AudioFormatReader> r (fm.createReaderFor (f));
    if (r == nullptr) return "Can't read " + f.getFileName() + " (WAV, AIFF, FLAC, MP3 or Ogg).";
    if (r->lengthInSamples <= 0 || r->sampleRate <= 0) return f.getFileName() + " has no audio.";
    if (r->lengthInSamples > (int64) (r->sampleRate * 60.0 * 30.0)) return "Files up to 30 minutes long, please.";
    auto t = std::make_unique<vs::FilePlayer::Take>();
    const int ch = jlimit (1, 2, (int) r->numChannels);
    t->audio.setSize (ch, (int) r->lengthInSamples);
    r->read (&t->audio, 0, (int) r->lengthInSamples, 0, true, ch > 1);
    t->rate = r->sampleRate;
    t->name = f.getFileName();
    std::unique_ptr<vs::FilePlayer::Take> old;
    {
        const ScopedLock sl (getCallbackLock());        // the audio callback holds this while it runs
        old = player.swapTake (std::move (t));
    }
    return {};                                          // 'old' is freed here, outside the lock
}

//==============================================================================
int VocalStudioAudioProcessor::getNumPrograms() { return (int) presets().size(); }
const String VocalStudioAudioProcessor::getProgramName (int index)
{
    return isPositiveAndBelow (index, (int) presets().size()) ? String (presets()[(size_t) index].name) : String();
}

void VocalStudioAudioProcessor::setCurrentProgram (int index)
{
    // Hosts (Cubase among them) re-send the current program number after loading a project. Re-applying it would
    // reset every knob moved since, so that's ignored (since 1.3.5); the plugin's own menu uses loadFactoryPreset(),
    // which always applies.
    if (index == currentProgram) return;
    loadFactoryPreset (index);
}

void VocalStudioAudioProcessor::loadFactoryPreset (int index)
{
    if (! isPositiveAndBelow (index, (int) presets().size())) return;
    currentProgram = index;
    currentPresetIsUser = false;
    // every parameter a preset holds back to its default (EQ gains included), then the preset's values
    for (auto* prm : getParameters())
        if (auto* r = dynamic_cast<RangedAudioParameter*> (prm))
            if (! notInPresets (r->getParameterID()))
                r->setValueNotifyingHost (r->getDefaultValue());
    for (auto& [id, v] : presets()[(size_t) index].values)
        if (auto* prm = apvts.getParameter (id)) prm->setValueNotifyingHost (prm->convertTo0to1 ((float) v));
    captureSnapshot();
    // tell the host which preset is now loaded (a preset picked in the plugin window would
    // otherwise leave the host showing the previous one)
    updateHostDisplay (AudioProcessorListener::ChangeDetails().withProgramChanged (true));
}

namespace { File presetFolderOverride; }
static constexpr const char* kPresetExt = ".ovspreset";
static constexpr const char* kPresetTag = "OpenVocalStudioPreset";

File VocalStudioAudioProcessor::getUserPresetFolder()
{
    if (presetFolderOverride != File()) return presetFolderOverride;
    return File::getSpecialLocation (File::userDocumentsDirectory).getChildFile (VS_PRODUCT_NAME).getChildFile ("Presets");
}

void VocalStudioAudioProcessor::setUserPresetFolderOverride (const File& folder) { presetFolderOverride = folder; }

File VocalStudioAudioProcessor::presetFile (const String& name) const
{
    return getUserPresetFolder().getChildFile (File::createLegalFileName (name.trim()) + kPresetExt);
}

StringArray VocalStudioAudioProcessor::getUserPresetNames() const
{
    StringArray names;
    for (const auto& f : getUserPresetFolder().findChildFiles (File::findFiles, false, String ("*") + kPresetExt))
        names.add (f.getFileNameWithoutExtension());
    names.sortNatural();
    return names;
}

bool VocalStudioAudioProcessor::userPresetExists (const String& name) const { return presetFile (name).existsAsFile(); }

bool VocalStudioAudioProcessor::saveUserPreset (const String& rawName)
{
    const auto name = File::createLegalFileName (rawName.trim());
    if (name.isEmpty()) return false;
    XmlElement xml (kPresetTag);
    xml.setAttribute ("version", VS_VERSION);
    xml.setAttribute ("name", name);
    for (auto* prm : getParameters())
        if (auto* rp = dynamic_cast<RangedAudioParameter*> (prm))
            if (! notInPresets (rp->getParameterID()))
            {
                auto* e = xml.createNewChildElement ("PARAM");
                e->setAttribute ("id", rp->getParameterID());
                e->setAttribute ("value", (double) rp->convertFrom0to1 (rp->getValue()));
            }
    const auto file = presetFile (name);
    if (! file.getParentDirectory().createDirectory().wasOk() || ! xml.writeTo (file)) return false;
    userPresetName = name;
    currentPresetIsUser = true;
    captureSnapshot();
    return true;
}

bool VocalStudioAudioProcessor::loadUserPreset (const String& name)
{
    auto xml = XmlDocument::parse (presetFile (name));
    if (xml == nullptr || ! xml->hasTagName (kPresetTag)) return false;
    for (auto* prm : getParameters())
        if (auto* rp = dynamic_cast<RangedAudioParameter*> (prm))
        {
            const auto id = rp->getParameterID();
            if (notInPresets (id)) continue;
            float norm = rp->getDefaultValue();           // a parameter newer than the preset: its default
            for (auto* e : xml->getChildWithTagNameIterator ("PARAM"))
                if (e->getStringAttribute ("id") == id) norm = rp->convertTo0to1 ((float) e->getDoubleAttribute ("value"));
            rp->setValueNotifyingHost (norm);
        }
    userPresetName = presetFile (name).getFileNameWithoutExtension();
    currentPresetIsUser = true;
    captureSnapshot();
    return true;
}

bool VocalStudioAudioProcessor::deleteUserPreset (const String& name)
{
    const auto file = presetFile (name);
    if (! file.existsAsFile()) return false;
    const bool testing = presetFolderOverride != File();      // tests: don't fill the Recycle Bin
    return testing ? file.deleteFile() : (file.moveToTrash() || file.deleteFile());
}

String VocalStudioAudioProcessor::getCurrentPresetName() { return currentPresetIsUser ? userPresetName : getProgramName (currentProgram); }

void VocalStudioAudioProcessor::captureSnapshot()
{
    const SpinLock::ScopedLockType sl (snapshotLock);
    for (size_t i = 0; i < snapshotParams.size(); ++i) snapshot[i] = snapshotParams[i]->load();
}

bool VocalStudioAudioProcessor::isPresetModified() const
{
    const SpinLock::ScopedLockType sl (snapshotLock);
    for (size_t i = 0; i < snapshotParams.size(); ++i)
        if (std::abs (snapshot[i] - snapshotParams[i]->load()) > 1.0e-4f * std::max (1.0f, std::abs (snapshot[i]))) return true;
    return false;
}

namespace
{
// Each parameter's exact 0..1 position goes into the saved state too ("norm", since 1.3.3): APVTS saves the real
// value, and a switch the host left between its steps (0.70 = ON) can't be told from 1.00 by that alone.
void storeExactPositions (AudioProcessorValueTreeState& apvts, ValueTree& state)
{
    for (auto child : state)
        if (auto* rp = apvts.getParameter (child.getProperty ("id").toString()))
            child.setProperty ("norm", (double) rp->getValue(), nullptr);
}

// After replaceState: APVTS skips a parameter whose real value already matches (a switch the host left at 0.70
// still reads ON), so put each one exactly where the state says - its saved 0..1 position while that still means the
// saved value (sessions before 1.3.3 have none), else the value itself.
void restoreExactPositions (AudioProcessorValueTreeState& apvts, const ValueTree& state)
{
    for (const auto& child : state)
    {
        auto* rp = apvts.getParameter (child.getProperty ("id").toString());
        if (rp == nullptr || ! child.hasProperty ("value")) continue;
        const float value = child.getProperty ("value");
        const double norm = child.getProperty ("norm", -1.0);
        const bool normFits = norm >= 0.0 && norm <= 1.0
                              && std::abs (rp->convertFrom0to1 ((float) norm) - value) <= 1.0e-3f * jmax (1.0f, std::abs (value));
        const float target = normFits ? (float) norm : rp->convertTo0to1 (value);
        if (! exactlyEqual (rp->getValue(), target)) rp->setValueNotifyingHost (target);
    }
}
} // namespace

void VocalStudioAudioProcessor::getStateInformation (MemoryBlock& destData)
{
    auto state = apvts.copyState();
    storeExactPositions (apvts, state);
    state.setProperty ("version", VS_VERSION, nullptr);
    state.setProperty ("program", currentProgram, nullptr);
    state.setProperty ("userPreset", currentPresetIsUser ? userPresetName : String(), nullptr);
    state.setProperty ("editorW", editorWidth, nullptr);
    state.setProperty ("editorH", editorHeight, nullptr);
    if (auto xml = state.createXml()) copyXmlToBinary (*xml, destData);
}

void VocalStudioAudioProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    if (auto xml = getXmlFromBinary (data, sizeInBytes))
        if (xml->hasTagName (apvts.state.getType()))
        {
            auto t = ValueTree::fromXml (*xml);
            currentProgram = jlimit (0, getNumPrograms() - 1, (int) t.getProperty ("program", 0));
            userPresetName = t.getProperty ("userPreset", String()).toString();
            currentPresetIsUser = userPresetName.isNotEmpty();
            editorWidth = t.getProperty ("editorW", 0);
            editorHeight = t.getProperty ("editorH", 0);
            apvts.replaceState (t);
            restoreExactPositions (apvts, t);
            // a project from before 1.3.3 has no section switches: all on, as it was made (replaceState leaves a
            // parameter the state doesn't mention as it was, which could be a section switched off here)
            for (auto* id : { IDs::cleanOn, IDs::toneOn, IDs::eqOn, IDs::dynOn, IDs::spaceOn })
                if (! t.getChildWithProperty ("id", String (id)).isValid())
                    if (auto* rp = apvts.getParameter (id)) rp->setValueNotifyingHost (1.0f);
            captureSnapshot();
            configDirty = true;
            triggerAsyncUpdate();
        }
}

AudioProcessorEditor* VocalStudioAudioProcessor::createEditor() { return new VocalStudioAudioProcessorEditor (*this); }

AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new VocalStudioAudioProcessor(); }
