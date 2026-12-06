#pragma once

// Open Vocal Studio - Breath: turns down breaths between phrases.
//
// The detector listens to the input before any processing, which runs ahead of the point where the gain
// is applied by the latency of the stages in between (denoiser, de-plosive, pitch correction, spectral
// stage): in Mix mode that is enough to know a breath is one before it starts, so the whole breath is
// turned down, not only its tail. With less lead (Track mode) it acts as soon as it is sure.
//
// Every ~10 ms it looks at the last ~85 ms of the input:
//  - voiced or not: the periodicity of the 60 Hz - 3 kHz band after flattening its spectral envelope
//    (formants), so a resonant breath doesn't pass for a sung note;
//  - level: below the sung voice's own level (learned from voiced frames only) by an amount the Breath
//    knob sets, and above the background (the quietest level of the last 8 s) - room noise in a pause is
//    not a breath;
//  - not a sibilant / fricative: the energy above 4.5 kHz doesn't dominate;
//  - not voice-shaped: the band below 900 Hz doesn't dominate the 1-8 kHz band.
// A run of such frames lasting 100 ms or more (with a few uncertain frames allowed inside it) is a
// breath, all of it from its first frame. The gain glides (10 ms down, 8 ms up) and comes back up
// 10 ms before the voice returns - at once, too, when a fast (3 ms) level of the input rises toward the
// singing. Everything runs on a per-object sample counter: the result is the
// same at every host buffer size.

#include "Base.h"
#include "Fft.h"
#include <atomic>
#include <vector>
#include <array>

namespace vs
{
class BreathControl
{
public:
    // lead: how many samples the analysis input runs ahead of the audio given to apply()
    void prepare (double fs, int leadSamples)
    {
        sr = fs;
        lead = std::max (0, leadSamples);
        // ~85-93 ms at every rate
        W = fs < 32000.0 ? 2048 : fs < 64000.0 ? 4096 : fs < 128000.0 ? 8192 : 16384;
        M = 2 * W;
        hopD = W / 8;
        fft.prepare (M);
        hist.assign ((size_t) W, 0.0f); hPos = 0;
        win.resize ((size_t) W);
        double wsum2 = 0;
        for (int i = 0; i < W; ++i)
        {
            const double w = 0.5 - 0.5 * std::cos (2.0 * kPiD * (i + 0.5) / W);
            win[(size_t) i] = (float) w; wsum2 += w * w;
        }
        // power scale: a full-scale sine reads about 0 dB
        pScale = (float) (2.0 / (wsum2 * (double) W) * 2.0);
        buf.assign ((size_t) M, 0.0f); X.assign ((size_t) M / 2 + 1, {}); acf.assign ((size_t) M, 0.0f);
        P.assign ((size_t) M / 2 + 1, 0.0f); pre.assign ((size_t) M / 2 + 2, 0.0);
        binHz = (float) (fs / M);
        // Hann window autocorrelation, to undo the taper in the periodicity measure
        wac.assign ((size_t) W, 0.0f);
        {
            std::vector<double> w2 ((size_t) W);
            for (int i = 0; i < W; ++i) w2[(size_t) i] = win[(size_t) i];
            double r0 = 0; for (int i = 0; i < W; ++i) r0 += w2[(size_t) i] * w2[(size_t) i];
            const int maxLag = (int) std::ceil (fs / 70.0) + 2;
            for (int L = 0; L < std::min (W, maxLag); ++L)
            {
                double r = 0; for (int i = 0; i + L < W; ++i) r += w2[(size_t) i] * w2[(size_t) (i + L)];
                wac[(size_t) L] = (float) (r / r0);
            }
        }
        lagMin = std::max (2, (int) std::floor (fs / 1100.0));
        lagMax = std::min (W / 2, (int) std::ceil (fs / 70.0));
        const double frameSec = hopD / fs;
        holdFrames = std::max (2, (int) std::lround (0.10 / frameSec));
        graceMax = std::max (1, (int) std::lround (0.03 / frameSec));
        cLong = (float) (1.0 - std::exp (-frameSec / 3.0));
        cRelearn = (float) (1.0 - std::exp (-frameSec / 1.0));
        relearnLen = (int) std::lround (2.0 / frameSec);
        subLen = std::max (1, (int) std::lround (1.0 / frameSec));
        preSamples = (int) std::lround (0.010 * fs);
        attCoef = (float) (1.0 - std::exp (-1.0 / (0.010 * fs)));
        relCoef = (float) (1.0 - std::exp (-1.0 / (0.008 * fs)));
        relFast = (float) (1.0 - std::exp (-1.0 / (0.001 * fs)));
        // fast level of the input (3 ms mean square), kept for as long as the lead plus the early release
        msCoef = (float) (1.0 - std::exp (-1.0 / (0.003 * fs)));
        msRing.assign ((size_t) (lead + preSamples + 2), 0.0f);
        reset();
    }

    void reset()
    {
        std::fill (hist.begin(), hist.end(), 0.0f); hPos = 0;
        count = 0; frameIdx = -1;
        conf.fill (0); runLen = 0; grace = 0;
        vRef = -30.0f; lowFrames = 0; voicedSeen = false; runLvl = -200.0f;
        floorWin.fill (0.0f); floorCur = 0.0f; floorSub = 0; floorIdx = 0; floorFilled = 0;
        grDbNow = 0.0f;
        std::fill (msRing.begin(), msRing.end(), 0.0f); msFast = 0.0f; guardMs = 0.0f;
        grDb.store (0.0f);
    }

    void setAmount (float a) { amount = std::clamp (a, 0.0f, 1.0f); }

    // raw: the analysis input (lead samples ahead of x); x: the audio to turn down, in place
    void process (const float* raw, float* x, int n)
    {
        float maxGr = 0.0f;
        for (int i = 0; i < n; ++i)
        {
            hist[(size_t) hPos] = raw[i];
            if (++hPos == W) hPos = 0;
            msFast += msCoef * (raw[i] * raw[i] - msFast);
            const long long R = (long long) msRing.size();
            msRing[(size_t) (count % R)] = msFast;
            ++count;
            if (count % hopD == 0) analyzeFrame();

            // the audio in x[i] entered the chain lead samples ago. The frames decide; the fast level lets go at
            // once when the singing comes back (with little lead, the frames hear it ~45 ms late).
            const long long tau = count - 1 - lead;
            const long long tg = std::min (tau + preSamples, count - 1);
            const bool loud = tg >= 0 && msRing[(size_t) (tg % R)] > guardMs;
            const bool on = ! loud && confirmedAt (tau) && confirmedAt (tau + preSamples);
            const float target = on ? kMaxDb * amount : 0.0f;
            grDbNow += (target > grDbNow ? attCoef : loud ? relFast : relCoef) * (target - grDbNow);
            if (grDbNow > 1.0e-4f) x[i] *= dbToGain (-grDbNow);
            else grDbNow = 0.0f;
            maxGr = std::max (maxGr, grDbNow);
        }
        grDb.store (-maxGr);
    }

    std::atomic<float> grDb { 0.0f };          // <= 0, for the meter
    static constexpr float kMaxDb = 20.0f;     // at 100 %

    // last frame's measurements (tests and diagnostics)
    struct Frame { float levelDb, voiceRefDb, floorDb, periodicity, lowVsHighDb, sibRatio; int kind; };
    Frame lastFrame {};
    enum Kind { kVoice = 0, kBreathy = 1, kUnsure = 2 };

private:
    static constexpr int kRing = 512;          // frames remembered (~5 s): far more than any lead

    bool confirmedAt (long long t) const
    {
        if (frameIdx < 0 || t < 0) return false;
        // the frame whose window is centered nearest to t (window k ends at sample (k+1)*hopD - 1)
        long long k = (t + W / 2 + hopD / 2) / hopD - 1;
        k = std::min (k, frameIdx);
        if (k < 0 || frameIdx - k >= kRing) return false;
        return conf[(size_t) (k % kRing)] != 0;
    }

    void analyzeFrame()
    {
        ++frameIdx;
        conf[(size_t) (frameIdx % kRing)] = 0;

        // window the last W samples, zero-padded to M
        for (int i = 0; i < W; ++i) buf[(size_t) i] = hist[(size_t) ((hPos + i) % W)] * win[(size_t) i];
        std::fill (buf.begin() + W, buf.end(), 0.0f);
        fft.forwardReal (buf.data(), X.data());
        const int nb = M / 2 + 1;
        double eTot = 0, eLo = 0, eHi = 0, eSib = 0;
        for (int k = 0; k < nb; ++k)
        {
            const float p = std::norm (X[(size_t) k]) * pScale;
            P[(size_t) k] = p;
            const float f = k * binHz;
            if (f > 80 && f < 14000) eTot += p;
            if (f > 80 && f < 900) eLo += p;
            if (f > 1000 && f < 8000) eHi += p;
            if (f > 4500 && f < 14000) eSib += p;
        }
        const float level = 10.0f * std::log10 ((float) eTot + 1e-12f);
        const float lowVsHigh = 10.0f * std::log10 ((float) ((eLo + 1e-12) / (eHi + 1e-12)));
        const float sibRatio = (float) (eSib / (eTot + 1e-12));

        // periodicity: autocorrelation of the 60 Hz - 3 kHz band with its envelope flattened
        const int k0 = std::max (1, (int) std::ceil (60.0f / binHz)), k1 = std::min (nb - 2, (int) std::floor (3000.0f / binHz));
        pre[0] = 0.0;
        for (int k = 0; k < nb; ++k) pre[(size_t) k + 1] = pre[(size_t) k] + P[(size_t) k];
        for (int k = 0; k < nb; ++k) X[(size_t) k] = {};
        double wsum = 0;
        for (int k = k0; k <= k1; ++k)
        {
            const int lo = std::max (1, (int) std::floor (k * 0.84)), hi = std::min (nb - 1, (int) std::ceil (k * 1.19));   // +-1/4 octave
            const double env = (pre[(size_t) hi + 1] - pre[(size_t) lo]) / (hi - lo + 1);
            // soft band edges
            const float f = k * binHz;
            const float edge = std::min ({ 1.0f, (f - 60.0f) / 40.0f + 0.05f, (3000.0f - f) / 500.0f + 0.05f });
            const double w = (double) P[(size_t) k] / (env + 1e-20) * std::max (0.0f, edge);
            X[(size_t) k] = { (float) w, 0.0f };
            wsum += w;
        }
        float period = 0.0f;
        if (wsum > 0.0 && eTot > 1e-10)
        {
            fft.inverseReal (X.data(), acf.data());
            const float r0 = acf[0];
            if (r0 > 0.0f)
                for (int L = lagMin; L <= lagMax; ++L)
                {
                    const float wl = wac[(size_t) L];
                    if (wl < 0.2f) break;
                    period = std::max (period, acf[(size_t) L] / (r0 * wl));
                }
        }

        const bool voiced = period > 0.5f && lowVsHigh > -6.0f && level > -80.0f;

        // the sung voice's level: voiced frames only
        if (voiced)
        {
            if (! voicedSeen) { vRef = level; voicedSeen = true; }
            if (level > vRef - 12.0f) { vRef += cLong * (level - vRef); lowFrames = 0; }
            else if (++lowFrames > relearnLen) vRef += cRelearn * (level - vRef);    // a quieter take for good
            if (level > vRef + 6.0f) vRef += 0.3f * (level - vRef - 6.0f);
        }

        // background: the quietest frame of the last 8 s (8 sub-windows of 1 s)
        floorCur = floorSub == 0 ? level : std::min (floorCur, level);
        if (++floorSub >= subLen)
        {
            floorWin[(size_t) floorIdx] = floorCur;
            floorIdx = (floorIdx + 1) % (int) floorWin.size();
            floorFilled = std::min (floorFilled + 1, (int) floorWin.size());
            floorSub = 0;
        }
        float bg = floorSub > 0 ? floorCur : 0.0f;
        for (int j = 0; j < floorFilled; ++j) bg = std::min (bg, floorWin[(size_t) j]);
        if (floorFilled == 0 && floorSub == 0) bg = level;

        // how close to the voice a breath may come: 14 dB below at low settings, 6 dB at 100 %
        const float upper = vRef - (14.0f - 8.0f * amount);
        int kind;
        if (voiced || level >= upper || sibRatio > 0.5f || ! voicedSeen) kind = kVoice;
        else if (period < 0.4f && lowVsHigh < 6.0f && level > vRef - 50.0f && level > bg + 6.0f && level > -75.0f) kind = kBreathy;
        else kind = kUnsure;

        if (kind == kBreathy)
        {
            // the breath's loudest frame so far (kept until the next breath starts: with look-ahead, the audio
            // being turned down is from earlier in the breath than the frame just heard)
            runLvl = runLen == 0 ? level : std::max (runLvl, level);
            ++runLen; grace = 0;
            if (runLen >= holdFrames)
                for (int j = 0; j < std::min (runLen, kRing - 1); ++j)
                    conf[(size_t) ((frameIdx - j) % kRing)] = 1;
        }
        else if (kind == kUnsure && runLen > 0 && grace < graceMax) { ++runLen; ++grace; }
        else { runLen = 0; grace = 0; }
        // the fast level lets go 9 dB above the breath (never more than 8 dB above the breath limit)
        guardMs = voicedSeen ? 0.5f * std::pow (10.0f, std::min (runLvl + 9.0f, upper + 8.0f) * 0.1f) : 0.0f;

        lastFrame = { level, vRef, bg, period, lowVsHigh, sibRatio, kind };
    }

    double sr = 48000.0;
    int lead = 0, W = 4096, M = 8192, hopD = 512, hPos = 0, lagMin = 40, lagMax = 680;
    long long count = 0, frameIdx = -1;
    Fft fft;
    std::vector<float> hist, win, buf, acf, P, wac;
    std::vector<std::complex<float>> X;
    std::vector<double> pre;
    float pScale = 1.0f, binHz = 1.0f, amount = 0.0f;
    std::array<uint8_t, kRing> conf {};
    int runLen = 0, grace = 0, holdFrames = 9, graceMax = 3, preSamples = 480;
    float vRef = -30.0f, cLong = 0.003f, cRelearn = 0.01f; int lowFrames = 0, relearnLen = 190; bool voicedSeen = false;
    std::array<float, 8> floorWin {}; float floorCur = 0.0f; int floorSub = 0, floorIdx = 0, floorFilled = 0, subLen = 94;
    float attCoef = 0.002f, relCoef = 0.002f, grDbNow = 0.0f;
    std::vector<float> msRing; float msFast = 0.0f, msCoef = 0.007f, guardMs = 0.0f, relFast = 0.02f, runLvl = -200.0f;
};
}
