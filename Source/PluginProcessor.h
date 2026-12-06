#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include "Base.h"
#include "DeepFilter.h"
#include "Pitch.h"
#include "Spectral.h"
#include "Breath.h"
#include "Dynamics.h"
#include "FilePlayer.h"
#include "Effects.h"

namespace IDs
{
    #define VS_ID(name) inline constexpr const char* name = #name;
    VS_ID (mode) VS_ID (inGain) VS_ID (rumble)
    VS_ID (denoise) VS_ID (deroom) VS_ID (deplosive)
    VS_ID (pitchOn) VS_ID (pitchStrength) VS_ID (pitchSpeed) VS_ID (pitchTolerance) VS_ID (key) VS_ID (scale)
    VS_ID (resonance) VS_ID (smooth) VS_ID (deess) VS_ID (breath)
    VS_ID (eqAmount) VS_ID (air)
    VS_ID (rider) VS_ID (comp)
    VS_ID (revType) VS_ID (revMix) VS_ID (revDecay) VS_ID (revPreDelay) VS_ID (revDuck)
    VS_ID (dlyOn) VS_ID (dlySync) VS_ID (dlyTime) VS_ID (dlyNote) VS_ID (dlyFeedback) VS_ID (dlyMix) VS_ID (dlyDuck) VS_ID (dlyWidth)
    VS_ID (doubler) VS_ID (outGain) VS_ID (compare)
    VS_ID (consonant)                                  // added in 1.2.4 (default 0: older projects sound the same)
    VS_ID (cleanOn) VS_ID (toneOn) VS_ID (eqOn) VS_ID (dynOn) VS_ID (spaceOn)   // section switches, 1.3.3 (default on)
    #undef VS_ID
    inline juce::String eq (int b) { return "eq" + juce::String (b); }
    inline juce::String note (int pc) { return "note" + juce::String (pc); }
}

class VocalStudioAudioProcessor : public juce::AudioProcessor,
                                  private juce::AudioProcessorValueTreeState::Listener,
                                  private juce::AsyncUpdater
{
public:
    VocalStudioAudioProcessor();
    ~VocalStudioAudioProcessor() override;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using AudioProcessor::processBlock;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return VS_PRODUCT_NAME; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 5.0; }

    int getNumPrograms() override;
    int getCurrentProgram() override { return currentProgram; }
    void setCurrentProgram (int index) override;
    const juce::String getProgramName (int index) override;
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout();
    juce::AudioProcessorValueTreeState apvts;

    // presets (1.3.5): the factory list (loadFactoryPreset always applies; setCurrentProgram ignores a host re-sending
    // the current one) and the user's own, small XML files in Documents\Open Vocal Studio\Presets (the app and the
    // plugin share them). Neither changes Compare, Input, Output, Key, Scale or the note switches. Call from the message thread.
    void loadFactoryPreset (int index);
    static juce::File getUserPresetFolder();
    static void setUserPresetFolderOverride (const juce::File& folder);   // for tests
    juce::StringArray getUserPresetNames() const;
    bool userPresetExists (const juce::String& name) const;
    bool saveUserPreset (const juce::String& name);
    bool loadUserPreset (const juce::String& name);
    bool deleteUserPreset (const juce::String& name);       // moves the file to the Recycle Bin
    juce::String getCurrentPresetName();
    bool isCurrentPresetUser() const { return currentPresetIsUser.load(); }
    bool isPresetModified() const;                           // knobs moved since the preset was loaded

    // ---- for the editor / tests ----
    bool isStandaloneApp() const { return wrapperType == wrapperType_Standalone || forceStandaloneUi; }
    static inline bool forceStandaloneUi = false;  // tests: show the standalone-only parts of the window
    void reconfigureNow();                       // apply Mode / pitch-on changes (message thread)
    int chainLatency() const { return latencyNow; }
    bool neuralActive() const { return dfnActive; }
    bool isMixMode() const { return mixMode; }

    void startAnalyze();
    juce::String stopAnalyzeAndApply();          // returns a short report for the status line
    bool isAnalyzing() const { return spectral.isAnalyzing(); }
    double analyzeSeconds() const { return spectral.analyzedSeconds(); }
    void detectedKey (int& key, bool& minor, float& confidence) const { keyChroma.detect (key, minor, confidence); }
    double keyHeardSeconds() const { return keyChroma.activeSeconds(); }   // music the key detector has heard (recent)
    bool detectedKeyUsable() const;              // a key detected with enough confidence to use
    bool applyDetectedKey();                     // sets Key and Scale; false (nothing changed) if none yet
    float currentMidi() const { return pitch.curMidi.load(); }
    float currentCorrection() const { return pitch.curCorrCents.load(); }
    int currentNote() const { return pitch.curNote.load(); }

    struct Meters
    {
        std::atomic<float> in { -100 }, out { -100 }, rider { 0 }, comp { 0 }, deess { 0 }, plosive { 0 }, consonant { 0 }, breath { 0 }, limiter { 0 }, matchDb { 0 };
    } meters;
    vs::SpectralStage spectral;                  // display curve read by the editor
    vs::BreathControl breath;                    // after the spectral stage; listens to the raw input (read by tests)
    int editorWidth = 0, editorHeight = 0;

    // standalone file player: plays a loaded file into the chain instead of the live input
    vs::FilePlayer player;
    juce::String loadFileTake (const juce::File& f);   // message thread; returns an error, or empty

    static constexpr int kInternalBlock = 512;

private:
    void parameterChanged (const juce::String& id, float) override;
    void handleAsyncUpdate() override { reconfigureNow(); }
    void configure();
    void processChunk (float* const* io, int numIn, int numOut, int n);
    float p (const char* id) const { return apvts.getRawParameterValue (id)->load(); }
    std::array<std::atomic<float>*, vs::VocalEq::kBands> eqRaw {};
    std::array<std::atomic<float>*, 12> noteRaw {};

    double fs = 48000.0;
    int maxBlock = kInternalBlock;
    bool prepared = false, mixMode = true, pitchInChain = true, dfnActive = false, pitchLead = false;
    int latencyNow = 0;
    int currentProgram = 0;
    std::atomic<bool> configDirty { false };

    void captureSnapshot();
    juce::File presetFile (const juce::String& name) const;
    juce::String userPresetName;        // message thread only
    std::atomic<bool> currentPresetIsUser { false };
    std::vector<std::atomic<float>*> snapshotParams;
    std::vector<float> snapshot;
    mutable juce::SpinLock snapshotLock;

    vs::DeepFilter dfn;
    vs::RumbleFilter rumble;
    vs::Deplosive deplosive;
    vs::PitchCorrector pitch;
    vs::ChromaAnalyzer keyChroma;            // key detection from the input spectrum (before the denoiser)
    double keyFs = 0.0;
    vs::VocalEq eq;
    vs::Rider rider;
    vs::VocalCompressor comp;
    vs::Doubler doubler;
    vs::SmoothDelay delay;
    vs::FdnReverb plate, room;
    vs::TruePeakLimiter limiter;
    std::array<vs::DelayLine, 2> dryDelay;       // A/B compare: the input, delayed by the latency

    std::vector<float> mono, wetL, wetR, dryL, dryR, dryLTmp, dryRTmp, roomL, roomR, preDenoise, breathIn;
    vs::Glide inGainG, outGainG, compareG;
    float paramCoef = 0.01f;
    // loudness of input and output for the level-matched compare
    vs::Biquad kIn, kOut;
    float msIn = 0, msOut = 0, longIn = -100, longOut = -100, matchDb = 0;
    float msCoef = 0.001f, longCoef = 0.0001f;
    float meterIn = 0, meterOut = 0;
    double lastBpm = 120.0;

#if VS_PROFILE
public:   // VocalTest --diag-profile: time spent in each stage of processChunk (ns)
    static constexpr int kStages = 11;
    std::array<double, kStages> profileNs {};
    static const char* stageName (int k)
    {
        static const char* names[kStages] = { "key detection", "neural denoiser", "de-plosive + consonant", "pitch correction", "rumble filter",
                                              "spectral stage", "tone EQ + air", "rider + compressor", "doubler + delay", "reverbs", "limiter" };
        return names[k];
    }
    const vs::PitchCorrector& pitchForTests() const { return pitch; }   // VocalTest --diag-pitchtrace --plugin
private:
#endif
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (VocalStudioAudioProcessor)
};
