#pragma once

// Zoro VST Viewer 3 - analysis primitives (split out of the v2.5 PlaybackEngine.h).
//
// TestSignalGenerator : built-in test signals.
// SideMeter           : peak / true peak / RMS / BS.1770-4 loudness / LRA / correlation for one side.
// AnalysisEngine      : input vs output metering, spectrum, spectrogram, scope rings, transfer curve.
// buildPlaybackReport : the JSON report (unchanged schema zoro-viewer-playback-report/1).

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_graphics/juce_graphics.h>
#include <array>
#include <atomic>
#include <cmath>
#include <memory>
#include <vector>

namespace zoro
{
constexpr float kFloorDb = -120.0f;

inline float toDb(double lin)
{
    return lin > 1.0e-6 ? static_cast<float>(20.0 * std::log10(lin)) : kFloorDb;
}

inline float powToDb(double pw)
{
    return pw > 1.0e-12 ? static_cast<float>(10.0 * std::log10(pw)) : kFloorDb;
}

//==============================================================================
enum class TestSignalType { sine = 1, sweep, pink, white, impulse, drums, mixed };

inline juce::StringArray testSignalNames()
{
    return { "Sine", "Log sweep", "Pink noise", "White noise", "Impulse train", "Drum loop", "Mixed" };
}

inline const char* testSignalId(TestSignalType t)
{
    switch (t)
    {
        case TestSignalType::sine:    return "sine";
        case TestSignalType::sweep:   return "sweep";
        case TestSignalType::pink:    return "pink";
        case TestSignalType::white:   return "white";
        case TestSignalType::impulse: return "impulse";
        case TestSignalType::drums:   return "drums";
        case TestSignalType::mixed:   return "mixed";
    }
    return "pink";
}

inline TestSignalType parseTestSignal(const juce::String& s)
{
    const auto k = s.trim().toLowerCase();
    for (int i = 1; i <= 7; ++i)
        if (k == testSignalId(static_cast<TestSignalType>(i))) return static_cast<TestSignalType>(i);
    return TestSignalType::pink;
}

class TestSignalGenerator
{
public:
    void prepare(double sr) { sampleRate = sr; reset(); }

    void reset()
    {
        counter = 0; phase = sweepPhase = kickPhase = bodyPhase = 0.0;
        std::fill(std::begin(pinkState), std::end(pinkState), 0.0f);
        impulseCountdown = 0; lastWhite = 0.0f;
        rng.setSeed(0x5EED);
    }

    void setType(TestSignalType t) { type = t; }
    void setFrequency(double f) { freq = juce::jlimit(20.0, 20000.0, f); }

    float next()
    {
        float v = 0.0f;
        switch (type)
        {
            case TestSignalType::sine:    v = nextSine(); break;
            case TestSignalType::sweep:   v = nextSweep(); break;
            case TestSignalType::pink:    v = nextPink(); break;
            case TestSignalType::white:   v = nextWhite() * 0.5f; break;
            case TestSignalType::impulse: v = nextImpulse(); break;
            case TestSignalType::drums:   v = nextDrums(); break;
            case TestSignalType::mixed:   v = nextMixed(); break;
        }
        ++counter;
        return juce::jlimit(-1.0f, 1.0f, v);
    }

private:
    static constexpr double kTwoPi = 6.283185307179586;

    float nextWhite() { return rng.nextFloat() * 2.0f - 1.0f; }

    float nextSine()
    {
        const auto v = static_cast<float>(std::sin(phase));
        phase += kTwoPi * freq / sampleRate;
        if (phase > kTwoPi) phase -= kTwoPi;
        return v;
    }

    float nextSweep()
    {
        const double cycle = 8.0;
        const auto t = static_cast<double>(counter % static_cast<juce::int64>(cycle * sampleRate)) / sampleRate;
        const double f = 20.0 * std::pow(1000.0, t / cycle);
        const auto v = static_cast<float>(std::sin(sweepPhase));
        sweepPhase += kTwoPi * f / sampleRate;
        if (sweepPhase > kTwoPi) sweepPhase -= kTwoPi;
        return v;
    }

    float nextPink()
    {
        const float w = nextWhite();
        pinkState[0] = 0.99886f * pinkState[0] + w * 0.0555179f;
        pinkState[1] = 0.99332f * pinkState[1] + w * 0.0750759f;
        pinkState[2] = 0.96900f * pinkState[2] + w * 0.1538520f;
        pinkState[3] = 0.86650f * pinkState[3] + w * 0.3104856f;
        pinkState[4] = 0.55000f * pinkState[4] + w * 0.5329522f;
        pinkState[5] = -0.7616f * pinkState[5] - w * 0.0168980f;
        const float pink = pinkState[0] + pinkState[1] + pinkState[2] + pinkState[3]
                         + pinkState[4] + pinkState[5] + pinkState[6] + w * 0.5362f;
        pinkState[6] = w * 0.115926f;
        return pink * 0.25f;
    }

    float nextImpulse()
    {
        if (impulseCountdown <= 0)
        {
            impulseCountdown = static_cast<int>(sampleRate / 10.0);
            return 1.0f;
        }
        --impulseCountdown;
        return 0.0f;
    }

    float nextMixed()
    {
        const float tones = static_cast<float>(0.12 * std::sin(phase)
                                              + 0.08 * std::sin(phase * 3.0)
                                              + 0.05 * std::sin(phase * 0.1));
        phase += kTwoPi * 440.0 / sampleRate;
        if (phase > kTwoPi * 1000.0) phase -= kTwoPi * 1000.0;
        return nextPink() * 0.6f + tones;
    }

    // 120 BPM four-on-the-floor loop: kick, snare on 2/4, 8th hats.
    float nextDrums()
    {
        const auto beat = static_cast<juce::int64>(sampleRate * 0.5);
        const auto inBeat = counter % beat;
        const auto beatIdx = (counter / beat) % 4;
        const double tb = static_cast<double>(inBeat) / sampleRate;

        // kick
        if (inBeat == 0) kickPhase = 0.0;
        const double kf = 45.0 + 105.0 * std::exp(-tb / 0.03);
        kickPhase += kTwoPi * kf / sampleRate;
        float v = static_cast<float>(std::sin(kickPhase) * std::exp(-tb / 0.18) * 0.9);

        // snare
        if (beatIdx % 2 == 1)
        {
            if (inBeat == 0) bodyPhase = 0.0;
            bodyPhase += kTwoPi * 190.0 / sampleRate;
            v += static_cast<float>((nextWhite() * 0.45 + std::sin(bodyPhase) * 0.3) * std::exp(-tb / 0.07));
        }

        // hats
        const auto half = beat / 2;
        const double th = static_cast<double>(counter % half) / sampleRate;
        const float w = nextWhite();
        const float hp = w - lastWhite; lastWhite = w;
        v += static_cast<float>(hp * 0.3 * std::exp(-th / 0.018));
        return v * 0.8f;
    }

    TestSignalType type = TestSignalType::pink;
    double sampleRate = 44100.0, freq = 1000.0;
    juce::Random rng { 0x5EED };
    float pinkState[7] = {};
    double phase = 0.0, sweepPhase = 0.0, kickPhase = 0.0, bodyPhase = 0.0;
    juce::int64 counter = 0;
    int impulseCountdown = 0;
    float lastWhite = 0.0f;
};

//==============================================================================
struct SideStats
{
    float peakDb = kFloorDb, truePeakDb = kFloorDb, rmsDb = kFloorDb;
    float peakLDb = kFloorDb, peakRDb = kFloorDb, rmsLDb = kFloorDb, rmsRDb = kFloorDb;
    float maxPeakDb = kFloorDb, maxTruePeakDb = kFloorDb, sessionRmsDb = kFloorDb;
    float lufsM = kFloorDb, lufsS = kFloorDb, lufsI = kFloorDb;
    float lra = 0.0f, widthPct = 0.0f;
    float crestDb = 0.0f, dcOffset = 0.0f, correlation = 1.0f;
    juce::uint64 clipSamples = 0, nonFinite = 0;
};

// Per-side (input or output) audio-thread accumulator. K-weighted loudness
// follows ITU-R BS.1770-4 (100 ms sub-blocks, 400 ms / 3 s windows, relative gate).
class SideMeter
{
public:
    static constexpr int kHistBins = 800; // -70.0 .. +10.0 LUFS in 0.1 LU steps

    void prepare(double sr)
    {
        sampleRate = sr;
        subBlockLen = juce::jmax(1, static_cast<int>(sr * 0.1));
        for (auto& ch : kw) { ch.stage1 = {}; ch.stage2 = {}; }
        designKWeighting(sr);
        reset();
    }

    void reset()
    {
        stats = {};
        sessionSq = 0.0; sessionCount = 0;
        msL = msR = 0.0; dc = 0.0; sLR = sLL = sRR = 0.0;
        subAcc = 0.0; subCount = 0;
        ring.fill(0.0); ringPos = 0; ringFilled = 0;
        histCount.fill(0); histEnergy.fill(0.0); lraCount.fill(0); lraEnergy.fill(0.0);
        sMM = sSS = 0.0;
        for (auto& ch : kw) { ch.stage1.z1 = ch.stage1.z2 = ch.stage2.z1 = ch.stage2.z2 = 0.0; }
        for (auto& h : hist) h = { 0, 0, 0, 0 };
    }

    void process(const juce::AudioBuffer<float>& b, int n)
    {
        const int numCh = juce::jmin(2, b.getNumChannels());
        if (numCh == 0 || n <= 0) return;

        const float* l = b.getReadPointer(0);
        const float* r = numCh > 1 ? b.getReadPointer(1) : l;

        float pkL = 0, pkR = 0, tpk = 0;
        double sqL = 0, sqR = 0, sumLR = 0, sumL = 0, sqM = 0, sqS = 0;

        for (int i = 0; i < n; ++i)
        {
            const float xl = l[i], xr = r[i];
            if (! std::isfinite(xl) || ! std::isfinite(xr)) { ++stats.nonFinite; continue; }

            const float al = std::fabs(xl), ar = std::fabs(xr);
            if (al > pkL) pkL = al;
            if (ar > pkR) pkR = ar;
            if (al >= 0.99999f || ar >= 0.99999f) ++stats.clipSamples;
            sqL += static_cast<double>(xl) * xl;
            sqR += static_cast<double>(xr) * xr;
            sumLR += static_cast<double>(xl) * xr;
            sumL += 0.5 * (xl + xr);
            { const double m = 0.5 * (xl + xr), sd = 0.5 * (xl - xr); sqM += m * m; sqS += sd * sd; }

            // 4x true-peak estimate (Catmull-Rom) on both channels.
            tpk = juce::jmax(tpk, trueSample(0, xl), trueSample(1, xr));

            // K-weighted energy for loudness
            const double kl = kw[0].process(xl);
            const double kr = numCh > 1 ? kw[1].process(xr) : 0.0;
            subAcc += kl * kl + kr * kr;
            if (++subCount >= subBlockLen) endSubBlock();
        }

        const double nD = static_cast<double>(n);
        const double a = std::exp(-nD / (0.3 * sampleRate));
        msL = msL * a + (sqL / nD) * (1.0 - a);
        msR = msR * a + (sqR / nD) * (1.0 - a);
        dc  = dc  * a + (sumL / nD) * (1.0 - a);
        sLL = sLL * a + (sqL / nD) * (1.0 - a);
        sRR = sRR * a + (sqR / nD) * (1.0 - a);
        sLR = sLR * a + (sumLR / nD) * (1.0 - a);
        sMM = sMM * a + (sqM / nD) * (1.0 - a);
        sSS = sSS * a + (sqS / nD) * (1.0 - a);
        stats.widthPct = static_cast<float>(100.0 * std::sqrt(sSS) / (std::sqrt(sMM) + std::sqrt(sSS) + 1.0e-12));
        sessionSq += sqL + sqR; sessionCount += static_cast<juce::uint64>(n) * 2u;

        stats.peakLDb = toDb(pkL); stats.peakRDb = toDb(pkR);
        stats.peakDb = toDb(juce::jmax(pkL, pkR));
        stats.truePeakDb = toDb(tpk);
        stats.maxPeakDb = juce::jmax(stats.maxPeakDb, stats.peakDb);
        stats.maxTruePeakDb = juce::jmax(stats.maxTruePeakDb, stats.truePeakDb);
        stats.rmsLDb = powToDb(msL) * 1.0f; stats.rmsRDb = powToDb(msR);
        stats.rmsDb = powToDb(0.5 * (msL + msR));
        stats.sessionRmsDb = sessionCount ? powToDb(sessionSq / static_cast<double>(sessionCount)) : kFloorDb;
        stats.crestDb = stats.maxPeakDb > kFloorDb && stats.sessionRmsDb > kFloorDb
                          ? stats.maxPeakDb - stats.sessionRmsDb : 0.0f;
        stats.dcOffset = static_cast<float>(dc);
        stats.correlation = static_cast<float>(sLR / std::sqrt(sLL * sRR + 1.0e-20));
    }

    const SideStats& get() const { return stats; }

private:
    struct Biquad
    {
        double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
        double run(double x)
        {
            const double y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            return y;
        }
    };
    struct KW
    {
        Biquad stage1, stage2;
        double process(double x) { return stage2.run(stage1.run(x)); }
    };

    void designKWeighting(double fs)
    {
        const double pi = juce::MathConstants<double>::pi;
        {   // high shelf
            const double f0 = 1681.974450955533, G = 3.999843853973347, Q = 0.7071752369554196;
            const double K = std::tan(pi * f0 / fs);
            const double Vh = std::pow(10.0, G / 20.0);
            const double Vb = std::pow(Vh, 0.4996667741545416);
            const double a0 = 1.0 + K / Q + K * K;
            Biquad s;
            s.b0 = (Vh + Vb * K / Q + K * K) / a0;
            s.b1 = 2.0 * (K * K - Vh) / a0;
            s.b2 = (Vh - Vb * K / Q + K * K) / a0;
            s.a1 = 2.0 * (K * K - 1.0) / a0;
            s.a2 = (1.0 - K / Q + K * K) / a0;
            for (auto& ch : kw) ch.stage1 = s;
        }
        {   // high pass (RLB)
            const double f0 = 38.13547087602444, Q = 0.5003270373238773;
            const double K = std::tan(pi * f0 / fs);
            const double a0 = 1.0 + K / Q + K * K;
            Biquad s;
            s.b0 = 1.0; s.b1 = -2.0; s.b2 = 1.0;
            s.a1 = 2.0 * (K * K - 1.0) / a0;
            s.a2 = (1.0 - K / Q + K * K) / a0;
            for (auto& ch : kw) ch.stage2 = s;
        }
    }

    float trueSample(int ch, float x)
    {
        auto& h = hist[static_cast<size_t>(ch)];
        // h = {s0, s1, s2, s3}: s3 is the newest sample
        h.s0 = h.s1; h.s1 = h.s2; h.s2 = h.s3; h.s3 = x;
        float m = std::fabs(h.s2);
        for (float t : { 0.25f, 0.5f, 0.75f })
        {
            const float t2 = t * t, t3 = t2 * t;
            const float p = 0.5f * ((2.0f * h.s1) + (-h.s0 + h.s2) * t
                                    + (2.0f * h.s0 - 5.0f * h.s1 + 4.0f * h.s2 - h.s3) * t2
                                    + (-h.s0 + 3.0f * h.s1 - 3.0f * h.s2 + h.s3) * t3);
            m = juce::jmax(m, std::fabs(p));
        }
        return m;
    }

    void endSubBlock()
    {
        const double e = subAcc / static_cast<double>(subCount);
        subAcc = 0.0; subCount = 0;
        ring[static_cast<size_t>(ringPos)] = e;
        ringPos = (ringPos + 1) % 30;
        ringFilled = juce::jmin(30, ringFilled + 1);

        auto meanLast = [this](int count)
        {
            double s = 0; const int c = juce::jmin(count, ringFilled);
            if (c == 0) return 0.0;
            for (int i = 0; i < c; ++i) s += ring[static_cast<size_t>((ringPos - 1 - i + 60) % 30)];
            return s / c;
        };

        const double m = meanLast(4);
        stats.lufsM = lufsOf(m);
        stats.lufsS = lufsOf(meanLast(30));
        if (ringFilled >= 30 && stats.lufsS > -70.0f)
        {
            const int lb = juce::jlimit(0, kHistBins - 1, static_cast<int>((stats.lufsS + 70.0f) * 10.0f));
            ++lraCount[static_cast<size_t>(lb)];
            lraEnergy[static_cast<size_t>(lb)] += meanLast(30);
            updateLra();
        }

        if (ringFilled >= 4 && stats.lufsM > -70.0f)
        {
            const int bin = juce::jlimit(0, kHistBins - 1, static_cast<int>((stats.lufsM + 70.0f) * 10.0f));
            ++histCount[static_cast<size_t>(bin)];
            histEnergy[static_cast<size_t>(bin)] += m;

            double eSum = 0; juce::uint64 cSum = 0;
            for (int i = 0; i < kHistBins; ++i) { eSum += histEnergy[static_cast<size_t>(i)]; cSum += histCount[static_cast<size_t>(i)]; }
            const float gate = lufsOf(eSum / static_cast<double>(cSum)) - 10.0f;
            double e2 = 0; juce::uint64 c2 = 0;
            for (int i = 0; i < kHistBins; ++i)
                if (-70.0f + static_cast<float>(i) * 0.1f >= gate)
                { e2 += histEnergy[static_cast<size_t>(i)]; c2 += histCount[static_cast<size_t>(i)]; }
            stats.lufsI = c2 ? lufsOf(e2 / static_cast<double>(c2)) : kFloorDb;
        }
    }

    void updateLra()
    {
        double eSum = 0; juce::uint64 cSum = 0;
        for (int i = 0; i < kHistBins; ++i) { eSum += lraEnergy[static_cast<size_t>(i)]; cSum += lraCount[static_cast<size_t>(i)]; }
        if (cSum == 0) return;
        const float gate = lufsOf(eSum / static_cast<double>(cSum)) - 20.0f;
        juce::uint64 total = 0;
        for (int i = 0; i < kHistBins; ++i)
            if (-70.0f + static_cast<float>(i) * 0.1f >= gate) total += lraCount[static_cast<size_t>(i)];
        if (total < 2) return;
        const auto lo = static_cast<juce::uint64>(total * 0.10), hi = static_cast<juce::uint64>(total * 0.95);
        juce::uint64 run = 0; float p10 = 0, p95 = 0; bool g10 = false, g95 = false;
        for (int i = 0; i < kHistBins; ++i)
        {
            if (-70.0f + static_cast<float>(i) * 0.1f < gate) continue;
            run += lraCount[static_cast<size_t>(i)];
            const float v = -70.0f + static_cast<float>(i) * 0.1f;
            if (! g10 && run > lo) { p10 = v; g10 = true; }
            if (! g95 && run >= hi) { p95 = v; g95 = true; break; }
        }
        stats.lra = juce::jmax(0.0f, p95 - p10);
    }

    static float lufsOf(double meanEnergy)
    {
        return meanEnergy > 1.0e-12 ? static_cast<float>(-0.691 + 10.0 * std::log10(meanEnergy)) : kFloorDb;
    }

    struct Hist4 { float s0, s1, s2, s3; };

    double sampleRate = 44100.0;
    int subBlockLen = 4410;
    std::array<KW, 2> kw;
    std::array<Hist4, 2> hist {};
    SideStats stats;
    double sessionSq = 0.0; juce::uint64 sessionCount = 0;
    double msL = 0, msR = 0, dc = 0, sLR = 0, sLL = 0, sRR = 0;
    double subAcc = 0; int subCount = 0;
    std::array<double, 30> ring {}; int ringPos = 0, ringFilled = 0;
    std::array<juce::uint32, kHistBins> histCount {};
    std::array<double, kHistBins> histEnergy {};
    std::array<juce::uint32, kHistBins> lraCount {};
    std::array<double, kHistBins> lraEnergy {};
    double sMM = 0, sSS = 0;
};

//==============================================================================
//==============================================================================
// Small radix-2 FFT + Hann window (avoids a dependency on juce_dsp).
class SimpleFft
{
public:
    explicit SimpleFft(int order) : n(1 << order), tw(static_cast<size_t>(1 << order) / 2), win(static_cast<size_t>(1 << order)), re(static_cast<size_t>(1 << order)), im(static_cast<size_t>(1 << order))
    {
        for (int i = 0; i < n / 2; ++i)
        {
            const double a = -2.0 * juce::MathConstants<double>::pi * i / n;
            tw[static_cast<size_t>(i)] = { static_cast<float>(std::cos(a)), static_cast<float>(std::sin(a)) };
        }
        for (int i = 0; i < n; ++i)
            win[static_cast<size_t>(i)] = static_cast<float>(0.5 - 0.5 * std::cos(2.0 * juce::MathConstants<double>::pi * i / n));
    }

    // data: n real samples in, n/2+1 magnitudes out (first n/2+1 entries).
    void magnitudes(float* data)
    {
        for (int i = 0; i < n; ++i) { re[static_cast<size_t>(i)] = data[i] * win[static_cast<size_t>(i)]; im[static_cast<size_t>(i)] = 0.0f; }
        for (int i = 1, j = 0; i < n; ++i)
        {
            int bit = n >> 1;
            for (; j & bit; bit >>= 1) j ^= bit;
            j ^= bit;
            if (i < j) { std::swap(re[static_cast<size_t>(i)], re[static_cast<size_t>(j)]); std::swap(im[static_cast<size_t>(i)], im[static_cast<size_t>(j)]); }
        }
        for (int len = 2; len <= n; len <<= 1)
        {
            const int half = len / 2, step = n / len;
            for (int i = 0; i < n; i += len)
                for (int k = 0; k < half; ++k)
                {
                    const auto w = tw[static_cast<size_t>(k * step)];
                    const auto a = static_cast<size_t>(i + k), b = static_cast<size_t>(i + k + half);
                    const float xr = re[b] * w.first - im[b] * w.second;
                    const float xi = re[b] * w.second + im[b] * w.first;
                    re[b] = re[a] - xr; im[b] = im[a] - xi;
                    re[a] += xr; im[a] += xi;
                }
        }
        for (int i = 0; i <= n / 2; ++i)
            data[i] = std::sqrt(re[static_cast<size_t>(i)] * re[static_cast<size_t>(i)] + im[static_cast<size_t>(i)] * im[static_cast<size_t>(i)]);
    }

private:
    int n;
    std::vector<std::pair<float, float>> tw;
    std::vector<float> win, re, im;
};

struct AnalysisSnapshot
{
    static constexpr int kTransferBins = 90; // -80 .. +10 dB, 1 dB steps

    SideStats in, out;
    float cpuAvgPct = 0, cpuMaxPct = 0;
    juce::uint64 blocks = 0;
    double elapsedSec = 0, sampleRate = 44100.0;
    int blockSize = 512, latencySamples = 0;
    std::array<juce::uint32, kTransferBins> tCount {};
    std::array<float, kTransferBins> tMeanOut {}, tMinOut {}, tMaxOut {};
};

class AnalysisEngine
{
public:
    static constexpr int kFftOrder = 13;
    static constexpr int kFftSize = 1 << kFftOrder;
    static constexpr int kNumBins = kFftSize / 2 + 1;
    static constexpr int kRing = 1 << 15;
    static constexpr int kSpecCols = 640;
    static constexpr int kSpecRows = 256;

    AnalysisEngine()
        : fft(kFftOrder),
          spectrogram(juce::Image::RGB, kSpecCols, kSpecRows, true)
    {
        fftData.assign(2 * kFftSize, 0.0f);
        readBuf.assign(kFftSize, 0.0f);
        dispIn.assign(kNumBins, kFloorDb); dispOut.assign(kNumBins, kFloorDb);
        avgPowIn.assign(kNumBins, 0.0); avgPowOut.assign(kNumBins, 0.0);
        ringIn.assign(kRing, 0.0f); ringOut.assign(kRing, 0.0f); ringOutL.assign(kRing, 0.0f); ringOutR.assign(kRing, 0.0f);
        prepare(44100.0, 512);
    }

    void prepare(double sr, int block)
    {
        const juce::SpinLock::ScopedLockType sl(lock);
        sampleRate = sr; blockSize = block;
        inMeter.prepare(sr); outMeter.prepare(sr);
        resetLocked();
    }

    void reset()
    {
        const juce::SpinLock::ScopedLockType sl(lock);
        inMeter.reset(); outMeter.reset();
        resetLocked();
    }

    void setLatency(int samples) { latency = samples; }

    // ---- audio thread -------------------------------------------------------
    // `in` is the main-bus input the plugin received, `out` is its main-bus output.
    void pushBlock(const juce::AudioBuffer<float>& in, const juce::AudioBuffer<float>& out,
                   int n, double procSeconds, double budgetSeconds)
    {
        const juce::SpinLock::ScopedLockType sl(lock);
        inMeter.process(in, n);
        outMeter.process(out, n);

        // mono taps for spectrum / scope + block RMS for the transfer curve
        double sqIn = 0, sqOut = 0;
        for (int i = 0; i < n; ++i)
        {
            const float mi = monoAt(in, i), mo = monoAt(out, i);
            const auto w = static_cast<int>(ringPos & (kRing - 1));
            ringIn[static_cast<size_t>(w)] = mi;
            ringOut[static_cast<size_t>(w)] = mo;
            ringOutL[static_cast<size_t>(w)] = out.getSample(0, i);
            ringOutR[static_cast<size_t>(w)] = out.getNumChannels() > 1 ? out.getSample(1, i) : out.getSample(0, i);
            ++ringPos;
            if (std::isfinite(mi)) sqIn += static_cast<double>(mi) * mi;
            if (std::isfinite(mo)) sqOut += static_cast<double>(mo) * mo;
        }
        ringWrite.store(ringPos, std::memory_order_release);

        if (n > 0)
        {
            const float inDb = powToDb(sqIn / n), outDb = powToDb(sqOut / n);
            if (inDb > -80.0f)
            {
                const int bin = juce::jlimit(0, AnalysisSnapshot::kTransferBins - 1, static_cast<int>(std::floor(inDb + 80.0f)));
                const auto b = static_cast<size_t>(bin);
                snap.tMeanOut[b] = (snap.tMeanOut[b] * static_cast<float>(snap.tCount[b]) + outDb)
                                   / static_cast<float>(snap.tCount[b] + 1);
                snap.tMinOut[b] = snap.tCount[b] ? juce::jmin(snap.tMinOut[b], outDb) : outDb;
                snap.tMaxOut[b] = snap.tCount[b] ? juce::jmax(snap.tMaxOut[b], outDb) : outDb;
                ++snap.tCount[b];
            }
        }

        if (budgetSeconds > 0.0)
        {
            const float pct = static_cast<float>(100.0 * procSeconds / budgetSeconds);
            cpuAvg = cpuAvg * 0.95f + pct * 0.05f;
            cpuMax = juce::jmax(cpuMax, pct);
        }
        ++blocksDone;
        samplesDone += static_cast<juce::uint64>(n);
    }

    // ---- any thread ----------------------------------------------------------
    AnalysisSnapshot getSnapshot() const
    {
        const juce::SpinLock::ScopedLockType sl(lock);
        AnalysisSnapshot s = snap;
        s.in = inMeter.get(); s.out = outMeter.get();
        s.cpuAvgPct = cpuAvg; s.cpuMaxPct = cpuMax;
        s.blocks = blocksDone;
        s.sampleRate = sampleRate; s.blockSize = blockSize;
        s.elapsedSec = static_cast<double>(samplesDone) / sampleRate;
        s.latencySamples = latency;
        return s;
    }

    // ---- message thread / offline -------------------------------------------
    // Computes the display spectra, appends a spectrogram column and
    // accumulates the long-term average power spectrum.
    void updateSpectrum()
    {
        const juce::int64 end = ringWrite.load(std::memory_order_acquire);
        if (end < kFftSize) return;

        computeSpectrum(ringIn, end, dispIn, avgPowIn, false);
        computeSpectrum(ringOut, end, dispOut, avgPowOut, true);
        ++avgCount;
        pushSpectrogramColumn();
    }

    void copyScope(std::vector<float>& in, std::vector<float>& out, int length) const
    {
        const juce::int64 end = ringWrite.load(std::memory_order_acquire);
        in.assign(static_cast<size_t>(length), 0.0f); out = in;
        const juce::int64 start = end - length;
        for (int i = 0; i < length; ++i)
        {
            const auto idx = static_cast<int>((start + i) & (kRing - 1));
            if (start + i >= 0) { in[static_cast<size_t>(i)] = ringIn[static_cast<size_t>(idx)]; out[static_cast<size_t>(i)] = ringOut[static_cast<size_t>(idx)]; }
        }
    }

    void copyStereo(std::vector<float>& l, std::vector<float>& r, int length) const
    {
        const juce::int64 end = ringWrite.load(std::memory_order_acquire);
        l.assign(static_cast<size_t>(length), 0.0f); r = l;
        for (int i = 0; i < length; ++i)
        {
            const juce::int64 pos = end - length + i;
            if (pos < 0) continue;
            l[static_cast<size_t>(i)] = ringOutL[static_cast<size_t>(pos & (kRing - 1))];
            r[static_cast<size_t>(i)] = ringOutR[static_cast<size_t>(pos & (kRing - 1))];
        }
    }

    // Low (<250 Hz) / mid (250 Hz-4 kHz) / high (>4 kHz) share of the average spectrum, in percent.
    std::array<float, 3> balance(bool output) const
    {
        const auto& pw = output ? avgPowOut : avgPowIn;
        const double binHz = sampleRate / kFftSize;
        double lo = 0, mid = 0, hi = 0;
        for (int k = 1; k < kNumBins; ++k)
        {
            const double f = k * binHz, v = pw[static_cast<size_t>(k)];
            if (f < 20.0) continue;
            if (f < 250.0) lo += v; else if (f < 4000.0) mid += v; else hi += v;
        }
        const double t = lo + mid + hi;
        if (t < 1.0e-18) return { 0, 0, 0 };
        return { static_cast<float>(100.0 * lo / t), static_cast<float>(100.0 * mid / t), static_cast<float>(100.0 * hi / t) };
    }

    const std::vector<float>& displayIn() const  { return dispIn; }
    const std::vector<float>& displayOut() const { return dispOut; }
    const juce::Image& getSpectrogram() const    { return spectrogram; }
    double getSampleRate() const { return sampleRate; }

    // 1/3-octave band levels (dB, sine-amplitude units) from the average spectrum.
    static const std::array<double, 31>& bandCentres()
    {
        static const std::array<double, 31> c { 20, 25, 31.5, 40, 50, 63, 80, 100, 125, 160, 200, 250, 315, 400, 500,
                                                630, 800, 1000, 1250, 1600, 2000, 2500, 3150, 4000, 5000, 6300, 8000,
                                                10000, 12500, 16000, 20000 };
        return c;
    }

    std::vector<float> bandLevels(bool output) const
    {
        const auto& pw = output ? avgPowOut : avgPowIn;
        std::vector<float> res(31, kFloorDb);
        if (avgCount == 0) return res;
        const double binHz = sampleRate / kFftSize;
        for (size_t b = 0; b < 31; ++b)
        {
            const double lo = bandCentres()[b] / std::pow(2.0, 1.0 / 6.0);
            const double hi = bandCentres()[b] * std::pow(2.0, 1.0 / 6.0);
            double sum = 0;
            for (int k = juce::jmax(1, static_cast<int>(std::ceil(lo / binHz))); k < kNumBins && k * binHz < hi; ++k)
                sum += pw[static_cast<size_t>(k)];
            res[b] = powToDb(sum / avgCount / 1.5);
        }
        return res;
    }

    double spectralCentroid(bool output) const
    {
        const auto& pw = output ? avgPowOut : avgPowIn;
        double num = 0, den = 0;
        const double binHz = sampleRate / kFftSize;
        for (int k = 1; k < kNumBins; ++k) { num += k * binHz * pw[static_cast<size_t>(k)]; den += pw[static_cast<size_t>(k)]; }
        return den > 1.0e-18 ? num / den : 0.0;
    }

private:
    static float monoAt(const juce::AudioBuffer<float>& b, int i)
    {
        const int ch = b.getNumChannels();
        if (ch == 0) return 0.0f;
        return ch > 1 ? 0.5f * (b.getSample(0, i) + b.getSample(1, i)) : b.getSample(0, i);
    }

    void resetLocked()
    {
        snap = {};
        for (auto& v : snap.tMinOut) v = 0.0f;
        cpuAvg = cpuMax = 0.0f; blocksDone = 0; samplesDone = 0;
        ringPos = 0; ringWrite.store(0);
        std::fill(ringIn.begin(), ringIn.end(), 0.0f);
        std::fill(ringOut.begin(), ringOut.end(), 0.0f);
        std::fill(ringOutL.begin(), ringOutL.end(), 0.0f);
        std::fill(ringOutR.begin(), ringOutR.end(), 0.0f);
        std::fill(dispIn.begin(), dispIn.end(), kFloorDb);
        std::fill(dispOut.begin(), dispOut.end(), kFloorDb);
        std::fill(avgPowIn.begin(), avgPowIn.end(), 0.0);
        std::fill(avgPowOut.begin(), avgPowOut.end(), 0.0);
        avgCount = 0;
        spectrogram.clear(spectrogram.getBounds(), juce::Colour(0xff0b0e13));
    }

    void computeSpectrum(const std::vector<float>& ring, juce::int64 end, std::vector<float>& disp,
                         std::vector<double>& avg, bool)
    {
        const juce::int64 start = end - kFftSize;
        for (int i = 0; i < kFftSize; ++i)
            fftData[static_cast<size_t>(i)] = ring[static_cast<size_t>((start + i) & static_cast<juce::int64>(kRing - 1))];
        std::fill(fftData.begin() + kFftSize, fftData.end(), 0.0f);
        fft.magnitudes(fftData.data());

        const float norm = 1.0f / (kFftSize * 0.25f);
        for (int k = 0; k < kNumBins; ++k)
        {
            const float mag = fftData[static_cast<size_t>(k)] * norm;
            const float db = toDb(mag);
            auto& d = disp[static_cast<size_t>(k)];
            d = d <= kFloorDb ? db : 0.65f * d + 0.35f * db;
            avg[static_cast<size_t>(k)] += static_cast<double>(mag) * mag;
        }
    }

    static juce::Colour heat(float t)
    {
        t = juce::jlimit(0.0f, 1.0f, t);
        if (t < 0.25f) return juce::Colour::fromFloatRGBA(0.04f, 0.05f, 0.10f + t * 1.2f, 1.0f);
        if (t < 0.55f) { const float u = (t - 0.25f) / 0.30f; return juce::Colour::fromFloatRGBA(0.04f + 0.3f * u, 0.05f + 0.55f * u, 0.40f + 0.45f * u, 1.0f); }
        if (t < 0.85f) { const float u = (t - 0.55f) / 0.30f; return juce::Colour::fromFloatRGBA(0.34f + 0.60f * u, 0.60f + 0.30f * u, 0.85f - 0.55f * u, 1.0f); }
        const float u = (t - 0.85f) / 0.15f;
        return juce::Colour::fromFloatRGBA(0.94f + 0.06f * u, 0.90f + 0.10f * u, 0.30f + 0.65f * u, 1.0f);
    }

    void pushSpectrogramColumn()
    {
        // v3: one memmove instead of 160k get/setPixelColour calls per column.
        spectrogram.moveImageSection(0, 0, 1, 0, kSpecCols - 1, kSpecRows);
        juce::Image::BitmapData bd(spectrogram, juce::Image::BitmapData::readWrite);
        const double binHz = sampleRate / kFftSize;
        for (int y = 0; y < kSpecRows; ++y)
        {
            const double frac = 1.0 - static_cast<double>(y) / (kSpecRows - 1);
            const double f = 20.0 * std::pow(1000.0, frac);
            const int k = juce::jlimit(1, kNumBins - 1, static_cast<int>(f / binHz));
            const float db = dispOut[static_cast<size_t>(k)];
            bd.setPixelColour(kSpecCols - 1, y, heat((db + 100.0f) / 100.0f));
        }
    }

    mutable juce::SpinLock lock;
    SideMeter inMeter, outMeter;
    AnalysisSnapshot snap;
    float cpuAvg = 0, cpuMax = 0;
    juce::uint64 blocksDone = 0, samplesDone = 0;
    double sampleRate = 44100.0; int blockSize = 512; std::atomic<int> latency { 0 };

    std::vector<float> ringIn, ringOut, ringOutL, ringOutR;
    juce::int64 ringPos = 0; std::atomic<juce::int64> ringWrite { 0 };   // v3: 64-bit, no wrap after ~12 h

    SimpleFft fft;
    std::vector<float> fftData, readBuf, dispIn, dispOut;
    std::vector<double> avgPowIn, avgPowOut;
    int avgCount = 0;
    juce::Image spectrogram;
};

//==============================================================================
inline juce::String formatDb(float v)
{
    return v <= kFloorDb + 0.5f ? juce::String("-inf") : juce::String(v, 1);
}

inline juce::var sideToVar(const SideStats& s)
{
    auto* o = new juce::DynamicObject();
    auto num = [](float v) { return juce::String(v, 2).getDoubleValue(); };
    o->setProperty("peak_db", num(s.maxPeakDb));
    o->setProperty("true_peak_db", num(s.maxTruePeakDb));
    o->setProperty("rms_db", num(s.sessionRmsDb));
    o->setProperty("crest_db", num(s.crestDb));
    o->setProperty("loudness_range_lu", num(s.lra));
    o->setProperty("plr_db", num(s.lufsI > kFloorDb ? s.maxTruePeakDb - s.lufsI : 0.0f));
    o->setProperty("stereo_side_ratio_pct", num(s.widthPct));
    o->setProperty("lufs_integrated", num(s.lufsI));
    o->setProperty("lufs_short_term_last", num(s.lufsS));
    o->setProperty("lufs_momentary_last", num(s.lufsM));
    o->setProperty("dc_offset", static_cast<double>(s.dcOffset));
    o->setProperty("stereo_correlation", num(s.correlation));
    o->setProperty("clipped_samples", static_cast<juce::int64>(s.clipSamples));
    o->setProperty("non_finite_samples", static_cast<juce::int64>(s.nonFinite));
    return juce::var(o);
}

struct RunInfo
{
    juce::String pluginName, pluginPath, viewerVersion, source, signal, fileName;
    double seconds = 0, sampleRate = 48000.0, signalFreq = 1000.0;
    int blockSize = 512;
    float inputGainDb = -18, outputGainDb = -6;
    bool midiPattern = false, sidechainFeed = true, hostBypass = false, offline = false;
    int midiPatternKind = 0;
    int xruns = 0; bool safetyTripped = false, processorThrew = false;
};

inline juce::var buildPlaybackReport(const AnalysisEngine& eng, const RunInfo& run)
{
    const auto s = eng.getSnapshot();
    auto* root = new juce::DynamicObject();
    root->setProperty("schema", "zoro-viewer-playback-report/1");
    root->setProperty("viewer_version", run.viewerVersion);
    root->setProperty("generated", juce::Time::getCurrentTime().toISO8601(true));

    auto* plugin = new juce::DynamicObject();
    plugin->setProperty("name", run.pluginName); plugin->setProperty("path", run.pluginPath);
    root->setProperty("plugin", juce::var(plugin));

    auto* r = new juce::DynamicObject();
    r->setProperty("source", run.source); r->setProperty("signal", run.signal);
    r->setProperty("file", run.fileName);
    r->setProperty("signal_freq_hz", run.signalFreq);
    r->setProperty("input_gain_db", static_cast<double>(run.inputGainDb));
    r->setProperty("output_gain_db", static_cast<double>(run.outputGainDb));
    r->setProperty("seconds_processed", s.elapsedSec);
    r->setProperty("sample_rate", run.sampleRate); r->setProperty("block_size", run.blockSize);
    r->setProperty("midi_pattern", run.midiPattern);
    r->setProperty("midi_pattern_kind", run.midiPatternKind == 1 ? "urban-drums" : "arpeggio");
    r->setProperty("sidechain_fed", run.sidechainFeed);
    r->setProperty("host_bypass", run.hostBypass); r->setProperty("offline", run.offline);
    root->setProperty("run", juce::var(r));

    auto* t = new juce::DynamicObject();
    t->setProperty("cpu_avg_pct", juce::String(s.cpuAvgPct, 2).getDoubleValue());
    t->setProperty("cpu_max_pct", juce::String(s.cpuMaxPct, 2).getDoubleValue());
    t->setProperty("blocks", static_cast<juce::int64>(s.blocks));
    t->setProperty("xruns", run.xruns);
    t->setProperty("latency_samples", s.latencySamples);
    t->setProperty("latency_ms", juce::String(1000.0 * s.latencySamples / juce::jmax(1.0, s.sampleRate), 2).getDoubleValue());
    t->setProperty("safety_mute_tripped", run.safetyTripped);
    t->setProperty("processor_threw", run.processorThrew);
    root->setProperty("timing", juce::var(t));

    root->setProperty("input", sideToVar(s.in));
    root->setProperty("output", sideToVar(s.out));

    auto* d = new juce::DynamicObject();
    d->setProperty("rms_gain_db", juce::String(s.out.sessionRmsDb - s.in.sessionRmsDb, 2).getDoubleValue());
    d->setProperty("peak_gain_db", juce::String(s.out.maxPeakDb - s.in.maxPeakDb, 2).getDoubleValue());
    d->setProperty("lufs_gain", juce::String(s.out.lufsI - s.in.lufsI, 2).getDoubleValue());
    d->setProperty("crest_change_db", juce::String(s.out.crestDb - s.in.crestDb, 2).getDoubleValue());
    root->setProperty("delta", juce::var(d));

    const auto bi = eng.bandLevels(false), bo = eng.bandLevels(true);
    juce::Array<juce::var> centres, vin, vout, vdelta;
    for (size_t i = 0; i < 31; ++i)
    {
        centres.add(AnalysisEngine::bandCentres()[i]);
        vin.add(juce::String(bi[i], 1).getDoubleValue());
        vout.add(juce::String(bo[i], 1).getDoubleValue());
        vdelta.add(juce::String(bo[i] - bi[i], 1).getDoubleValue());
    }
    auto* sp = new juce::DynamicObject();
    sp->setProperty("band_centres_hz", centres); sp->setProperty("input_db", vin);
    sp->setProperty("output_db", vout); sp->setProperty("delta_db", vdelta);
    auto balanceVar = [&eng](bool outp)
    {
        const auto b = eng.balance(outp);
        auto* o = new juce::DynamicObject();
        o->setProperty("low_20_250_pct", juce::String(b[0], 1).getDoubleValue());
        o->setProperty("mid_250_4k_pct", juce::String(b[1], 1).getDoubleValue());
        o->setProperty("high_4k_20k_pct", juce::String(b[2], 1).getDoubleValue());
        return juce::var(o);
    };
    sp->setProperty("balance_in", balanceVar(false));
    sp->setProperty("balance_out", balanceVar(true));
    sp->setProperty("centroid_in_hz", std::round(eng.spectralCentroid(false)));
    sp->setProperty("centroid_out_hz", std::round(eng.spectralCentroid(true)));
    root->setProperty("spectrum_third_octave", juce::var(sp));

    juce::Array<juce::var> transfer;
    for (int i = 0; i < AnalysisSnapshot::kTransferBins; ++i)
    {
        const auto b = static_cast<size_t>(i);
        if (s.tCount[b] == 0) continue;
        auto* p = new juce::DynamicObject();
        p->setProperty("in_db", -80 + i);
        p->setProperty("out_mean_db", juce::String(s.tMeanOut[b], 2).getDoubleValue());
        p->setProperty("out_min_db", juce::String(s.tMinOut[b], 2).getDoubleValue());
        p->setProperty("out_max_db", juce::String(s.tMaxOut[b], 2).getDoubleValue());
        p->setProperty("blocks", static_cast<juce::int64>(s.tCount[b]));
        transfer.add(juce::var(p));
    }
    root->setProperty("transfer_curve", transfer);

    // ---- automated findings ----------------------------------------------------------------
    juce::StringArray findings;
    const bool inActive = s.in.sessionRmsDb > -60.0f;
    if (s.out.nonFinite > 0) findings.add("FAIL: output contained NaN/Inf samples (" + juce::String(static_cast<juce::int64>(s.out.nonFinite)) + ")");
    if (run.processorThrew) findings.add("FAIL: processBlock threw an exception");
    if (run.safetyTripped) findings.add("FAIL: output exceeded +12 dBFS (safety mute tripped)");
    if (s.out.clipSamples > 0) findings.add("WARN: output clipped " + juce::String(static_cast<juce::int64>(s.out.clipSamples)) + " samples (peak " + formatDb(s.out.maxPeakDb) + " dBFS)");
    if (s.out.maxTruePeakDb > -1.0f && s.out.maxTruePeakDb > kFloorDb) findings.add("WARN: output true peak " + formatDb(s.out.maxTruePeakDb) + " dBTP exceeds -1 dBTP");
    if (inActive && s.out.sessionRmsDb < -90.0f) findings.add("FAIL: output is silent while input is active");
    if (std::fabs(s.out.dcOffset) > 0.01f) findings.add("WARN: DC offset " + juce::String(s.out.dcOffset, 4));
    if (s.out.correlation < -0.3f && inActive) findings.add("WARN: output stereo correlation " + juce::String(s.out.correlation, 2) + " (phase problem risk)");
    if (s.cpuMaxPct > 80.0f) findings.add("WARN: peak CPU " + juce::String(s.cpuMaxPct, 1) + "% of the block budget");
    if (run.xruns > 0) findings.add("WARN: " + juce::String(run.xruns) + " audio-device xruns");
    if (inActive && std::fabs(s.out.sessionRmsDb - s.in.sessionRmsDb) > 12.0f)
        findings.add("INFO: level changed by " + juce::String(s.out.sessionRmsDb - s.in.sessionRmsDb, 1) + " dB through the plugin");
    if (inActive && ! run.hostBypass)
    {
        float maxAbs = 0; for (size_t i = 0; i < 31; ++i) if (bi[i] > -80.0f) maxAbs = juce::jmax(maxAbs, std::fabs(bo[i] - bi[i]));
        if (maxAbs < 0.1f && std::fabs(s.out.sessionRmsDb - s.in.sessionRmsDb) < 0.1f)
            findings.add("INFO: output is spectrally identical to input - plugin may be at neutral/default settings or bypassed");
    }
    if (findings.isEmpty()) findings.add("PASS: no automated issues detected");
    juce::Array<juce::var> fv; for (auto& f : findings) fv.add(f);
    root->setProperty("findings", fv);

    return juce::var(root);
}

inline bool writeJsonFile(const juce::File& f, const juce::var& v)
{
    f.getParentDirectory().createDirectory();
    f.deleteFile();
    return f.replaceWithText(juce::JSON::toString(v, false));
}

} // namespace zoro
