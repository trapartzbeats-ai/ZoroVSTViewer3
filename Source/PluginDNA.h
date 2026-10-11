#pragma once

// Zoro VST Viewer 3 - Plugin DNA (unique feature #2).
//
// A fingerprint of what a plugin does to sound, measured offline on its own instance (the live chain
// is never touched), at 48 kHz:
//   * frequency response  : stepped sines, 1/6 octave, 20 Hz - 20 kHz, at -18 dBFS (Goertzel)
//   * transfer curve      : 1 kHz at -60..0 dBFS in 3 dB steps, settled -> static dynamics,
//                           estimated threshold and ratio
//   * harmonics           : a bin-centred ~1 kHz sine at -12 dBFS -> H2..H10, THD, even vs odd
//   * latency + tail      : an impulse -> measured latency (vs the reported one) and decay to -60 dB
//   * stereo              : mono pink noise -> output correlation and side share; L-only -> crosstalk
//   * noise floor, CPU    : silence in -> output level; processing time vs real time
// From those it writes plain-language traits ("compresses ~4:1 above -22 dBFS", "adds even-order
// harmonics (warm)", "1.8 s tail"...). DNA cards are saved (%APPDATA%\ZoroVSTViewer3\dna), overlaid to
// compare plugins, and scored for similarity ("find similar").

#include "Analysis.h"
#include "AppPaths.h"
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include "Theme.h"

namespace zoro
{
struct DnaResult
{
    juce::String pluginName, pluginPath, settings, created, note;
    double sampleRate = 48000.0;
    std::vector<float> freqHz, respDb;          // gain (dB) vs frequency at -18 dBFS
    std::vector<float> levelIn, levelOut;        // transfer curve (dBFS peak-equivalent)
    std::array<float, 10> harmonicsDb {};        // H1..H10 relative to H1 (H1 = 0)
    float thdPct = 0, evenOddDb = 0;             // > 0: even harmonics dominate
    int latencyMeasured = -1, latencyReported = 0;
    float tailSec = 0, correlation = 1, sidePct = 0, crosstalkDb = kFloorDb, noiseFloorDb = kFloorDb, cpuPct = 0;
    float gain1kDb = 0, thresholdDb = 0, ratio = 1;
    bool hasAudioInput = true;
    bool adaptiveGain = false;                   // gain drifts over time on a steady tone (auto-gain, LUFS target)
    juce::StringArray traits;
    juce::File file;

    juce::var toVar() const
    {
        auto arr = [](const std::vector<float>& v) { juce::Array<juce::var> a; for (auto x : v) a.add(juce::String(x, 2).getDoubleValue()); return a; };
        auto* o = new juce::DynamicObject();
        o->setProperty("schema", "zoro-viewer-dna/1");
        o->setProperty("plugin", pluginName); o->setProperty("path", pluginPath); o->setProperty("settings", settings);
        o->setProperty("created", created); o->setProperty("note", note); o->setProperty("sample_rate", sampleRate);
        o->setProperty("freq_hz", arr(freqHz)); o->setProperty("response_db", arr(respDb));
        o->setProperty("level_in", arr(levelIn)); o->setProperty("level_out", arr(levelOut));
        o->setProperty("harmonics_db", arr(std::vector<float>(harmonicsDb.begin(), harmonicsDb.end())));
        o->setProperty("thd_pct", thdPct); o->setProperty("even_odd_db", evenOddDb);
        o->setProperty("latency_measured", latencyMeasured); o->setProperty("latency_reported", latencyReported);
        o->setProperty("tail_sec", tailSec); o->setProperty("correlation", correlation); o->setProperty("side_pct", sidePct);
        o->setProperty("crosstalk_db", crosstalkDb); o->setProperty("noise_floor_db", noiseFloorDb); o->setProperty("cpu_pct", cpuPct);
        o->setProperty("gain_1k_db", gain1kDb); o->setProperty("threshold_db", thresholdDb); o->setProperty("ratio", ratio);
        o->setProperty("has_audio_input", hasAudioInput);
        o->setProperty("adaptive_gain", adaptiveGain);
        juce::Array<juce::var> t; for (auto& s : traits) t.add(s);
        o->setProperty("traits", t);
        return juce::var(o);
    }

    static bool fromVar(const juce::var& v, DnaResult& r)
    {
        if (v["schema"].toString() != "zoro-viewer-dna/1") return false;
        auto vec = [](const juce::var& a) { std::vector<float> out; if (auto* arr = a.getArray()) for (auto& x : *arr) out.push_back((float) (double) x); return out; };
        r = {};
        r.pluginName = v["plugin"].toString(); r.pluginPath = v["path"].toString(); r.settings = v["settings"].toString();
        r.created = v["created"].toString(); r.note = v["note"].toString(); r.sampleRate = (double) v["sample_rate"];
        r.freqHz = vec(v["freq_hz"]); r.respDb = vec(v["response_db"]);
        r.levelIn = vec(v["level_in"]); r.levelOut = vec(v["level_out"]);
        const auto h = vec(v["harmonics_db"]);
        for (size_t i = 0; i < r.harmonicsDb.size() && i < h.size(); ++i) r.harmonicsDb[i] = h[i];
        r.thdPct = (float) (double) v["thd_pct"]; r.evenOddDb = (float) (double) v["even_odd_db"];
        r.latencyMeasured = (int) v["latency_measured"]; r.latencyReported = (int) v["latency_reported"];
        r.tailSec = (float) (double) v["tail_sec"]; r.correlation = (float) (double) v["correlation"]; r.sidePct = (float) (double) v["side_pct"];
        r.crosstalkDb = (float) (double) v["crosstalk_db"]; r.noiseFloorDb = (float) (double) v["noise_floor_db"]; r.cpuPct = (float) (double) v["cpu_pct"];
        r.gain1kDb = (float) (double) v["gain_1k_db"]; r.thresholdDb = (float) (double) v["threshold_db"]; r.ratio = (float) (double) v["ratio"];
        r.hasAudioInput = v.hasProperty("has_audio_input") ? (bool) v["has_audio_input"] : true;
        r.adaptiveGain = (bool) v["adaptive_gain"];
        if (auto* t = v["traits"].getArray()) for (auto& s : *t) r.traits.add(s.toString());
        return true;
    }
};

//==============================================================================
namespace dna
{
    inline juce::File dir() { auto d = appDataDir().getChildFile("dna"); d.createDirectory(); return d; }

    inline juce::File save(DnaResult& r)
    {
        const auto key = juce::File::createLegalFileName(r.pluginName).replaceCharacter(' ', '-');
        r.file = dir().getChildFile(key + "-" + juce::Time::getCurrentTime().formatted("%Y%m%d-%H%M%S") + ".json");
        r.file.replaceWithText(juce::JSON::toString(r.toVar(), false));
        return r.file;
    }

    inline std::vector<DnaResult> listAll()
    {
        std::vector<DnaResult> out;
        for (const auto& e : juce::RangedDirectoryIterator(dir(), false, "*.json", juce::File::findFiles))
        {
            DnaResult r;
            if (DnaResult::fromVar(juce::JSON::parse(e.getFile()), r)) { r.file = e.getFile(); out.push_back(std::move(r)); }
        }
        std::sort(out.begin(), out.end(), [](const DnaResult& a, const DnaResult& b) { return a.created > b.created; });
        return out;
    }

    // 0..100: how alike two plugins treat sound (response, dynamics, harmonics, time).
    inline float similarity(const DnaResult& a, const DnaResult& b)
    {
        auto rmsDiff = [](const std::vector<float>& x, const std::vector<float>& y)
        {
            const size_t n = juce::jmin(x.size(), y.size());
            if (n == 0) return 0.0;
            double s = 0; for (size_t i = 0; i < n; ++i) { const double d = x[i] - y[i]; s += d * d; }
            return std::sqrt(s / (double) n);
        };
        auto deltaCurve = [](const DnaResult& r) { std::vector<float> d; for (size_t i = 0; i < r.levelIn.size() && i < r.levelOut.size(); ++i) d.push_back(r.levelOut[i] - r.levelIn[i]); return d; };
        std::vector<float> ha(a.harmonicsDb.begin() + 1, a.harmonicsDb.end()), hb(b.harmonicsDb.begin() + 1, b.harmonicsDb.end());
        for (auto& v : ha) v = juce::jmax(v, -120.0f);
        for (auto& v : hb) v = juce::jmax(v, -120.0f);
        const double dResp = rmsDiff(a.respDb, b.respDb) / 6.0;
        const double dDyn = rmsDiff(deltaCurve(a), deltaCurve(b)) / 6.0;
        const double dHarm = rmsDiff(ha, hb) / 30.0;
        const double dTail = std::abs(std::log10(a.tailSec + 0.05) - std::log10(b.tailSec + 0.05));
        const double dWide = std::abs(a.sidePct - b.sidePct) / 50.0;
        const double d = 0.35 * dResp + 0.3 * dDyn + 0.15 * dHarm + 0.12 * dTail + 0.08 * dWide;
        return (float) (100.0 * std::exp(-2.0 * d));
    }

    //==========================================================================
    // The measurement run. Owns the plugin instance it is given; call from any one thread.
    class Probe
    {
    public:
        Probe(std::shared_ptr<juce::AudioProcessor> p, juce::String name, juce::String path, juce::String settings)
            : plugin(std::move(p))
        {
            result.pluginName = std::move(name); result.pluginPath = std::move(path); result.settings = std::move(settings);
        }

        std::function<void(float, const juce::String&)> onProgress;   // called on the probing thread
        std::atomic<bool> cancel { false };

        bool run(juce::String& error)
        {
            if (plugin == nullptr) { error = "no plugin"; return false; }
            auto& p = *plugin;
            p.setRateAndBufferSizeDetails(sr, block);
            p.prepareToPlay(sr, block);
            p.setNonRealtime(true);
            result.sampleRate = sr;
            result.created = juce::Time::getCurrentTime().toISO8601(true);
            result.latencyReported = p.getLatencySamples();
            result.hasAudioInput = p.getMainBusNumInputChannels() > 0;
            channels = juce::jmax(2, p.getTotalNumInputChannels(), p.getTotalNumOutputChannels());
            buf.setSize(channels, block);
            mainIn = p.getMainBusNumInputChannels(); mainOut = p.getMainBusNumOutputChannels(); totalIn = p.getTotalNumInputChannels();
            if (mainOut <= 0) { error = "the plugin has no audio output"; return false; }

            if (result.hasAudioInput)
            {
                step(0.02f, "frequency response"); if (! frequencyResponse()) return cancelled(error);
                step(0.40f, "dynamics");           if (! transferCurve()) return cancelled(error);
                step(0.62f, "harmonics");          if (! harmonics()) return cancelled(error);
                step(0.72f, "latency and tail");   if (! impulse()) return cancelled(error);
                step(0.84f, "stereo");             if (! stereo()) return cancelled(error);
            }
            else result.note = "Instrument / generator: no audio input, so only noise floor and CPU are measured.";
            step(0.93f, "noise floor");           if (! noiseFloor()) return cancelled(error);
            p.setNonRealtime(false);
            // some plugins only settle their reported latency after processing starts: use the larger reading
            result.latencyReported = juce::jmax(result.latencyReported, p.getLatencySamples());
            result.cpuPct = audioSeconds > 0.0 ? (float) (100.0 * procSeconds / audioSeconds) : 0.0f;
            makeTraits();
            step(1.0f, "done");
            return true;
        }

        DnaResult result;

    private:
        bool cancelled(juce::String& e) { e = "cancelled"; return false; }
        void step(float f, const juce::String& what) { if (onProgress) onProgress(f, what); }

        // Feeds `gen(sampleIndex)` (mono, or per-channel via genLR) through the plugin; collects output.
        bool render(juce::int64 total, const std::function<std::pair<float, float>(juce::int64)>& gen, std::vector<float>* outL, std::vector<float>* outR)
        {
            if (outL) outL->clear();
            if (outR) outR->clear();
            juce::MidiBuffer midi;
            for (juce::int64 pos = 0; pos < total; pos += block)
            {
                if (cancel.load()) return false;
                const int n = (int) juce::jmin<juce::int64>(block, total - pos);
                buf.clear();
                for (int i = 0; i < n; ++i)
                {
                    const auto [l, r] = gen(pos + i);   // called exactly once per sample (generators keep state)
                    if (mainIn == 1) buf.setSample(0, i, 0.5f * (l + r));
                    else for (int c = 0; c < mainIn; ++c) buf.setSample(c, i, c % 2 == 0 ? l : r);
                    for (int c = mainIn; c < totalIn; ++c) buf.setSample(c, i, (c - mainIn) % 2 == 0 ? l : r);   // sidechain: same signal
                }
                juce::AudioBuffer<float> view(buf.getArrayOfWritePointers(), channels, n);
                const auto t0 = juce::Time::getHighResolutionTicks();
                try { plugin->processBlock(view, midi); } catch (...) { return false; }
                procSeconds += juce::Time::highResolutionTicksToSeconds(juce::Time::getHighResolutionTicks() - t0);
                audioSeconds += (double) n / sr;
                for (int i = 0; i < n; ++i)
                {
                    const float l = buf.getSample(0, i), r = buf.getSample(mainOut > 1 ? 1 : 0, i);
                    if (outL) outL->push_back(std::isfinite(l) ? l : 0.0f);
                    if (outR) outR->push_back(std::isfinite(r) ? r : 0.0f);
                }
            }
            return true;
        }

        bool flush(double seconds = 0.4)
        {
            plugin->reset();
            return render((juce::int64) (seconds * sr), [](juce::int64) { return std::pair<float, float>(0.0f, 0.0f); }, nullptr, nullptr);
        }

        static double goertzel(const std::vector<float>& x, size_t from, size_t count, double f, double sr)
        {
            const double w = 2.0 * juce::MathConstants<double>::pi * f / sr, cw = 2.0 * std::cos(w);
            double s1 = 0, s2 = 0;
            for (size_t i = from; i < from + count && i < x.size(); ++i) { const double s0 = x[i] + cw * s1 - s2; s2 = s1; s1 = s0; }
            const double pw = s1 * s1 + s2 * s2 - cw * s1 * s2;
            return 2.0 * std::sqrt(juce::jmax(0.0, pw)) / (double) count;   // amplitude
        }

        static double rms(const std::vector<float>& x, size_t from, size_t count)
        {
            double s = 0; size_t n = 0;
            for (size_t i = from; i < from + count && i < x.size(); ++i) { s += (double) x[i] * x[i]; ++n; }
            return n > 0 ? std::sqrt(s / (double) n) : 0.0;
        }

        bool frequencyResponse()
        {
            if (! flush()) return false;
            const double amp = std::pow(10.0, -18.0 / 20.0);
            std::vector<float> L, R;
            int k = 0;
            for (double f = 20.0; f <= juce::jmin(20000.0, sr * 0.45); f *= std::pow(2.0, 1.0 / 6.0), ++k)
            {
                if (cancel.load()) return false;
                // whole cycles only (at least 8, at least 80 ms) so the Goertzel estimate does not scallop at low f
                const double cycles = std::ceil(juce::jmax(8.0, 0.08 * f));
                const int meas = juce::roundToInt(cycles * sr / f);
                const int settle = juce::jmax((int) (0.06 * sr), juce::roundToInt(4.0 * sr / f));
                double phase = 0.0;
                const double inc = 2.0 * juce::MathConstants<double>::pi * f / sr;
                if (! render(settle + meas, [&](juce::int64) { const float v = (float) (amp * std::sin(phase)); phase += inc; return std::pair<float, float>(v, v); }, &L, &R))
                    return false;
                const double outAmp = 0.5 * (goertzel(L, (size_t) settle, (size_t) meas, f, sr) + goertzel(R, (size_t) settle, (size_t) meas, f, sr));
                result.freqHz.push_back((float) f);
                result.respDb.push_back(juce::jlimit(-60.0f, 40.0f, (float) (20.0 * std::log10(juce::jmax(1.0e-9, outAmp / amp)))));
                if (onProgress && k % 6 == 0) onProgress(0.02f + 0.38f * (float) (std::log(f / 20.0) / std::log(1000.0)), "frequency response");
            }
            for (size_t i = 0; i < result.freqHz.size(); ++i)
                if (std::abs(result.freqHz[i] - 1000.0f) < 60.0f) result.gain1kDb = result.respDb[i];
            return true;
        }

        bool transferCurve()
        {
            if (! flush()) return false;
            const int each = (int) (0.4 * sr), meas = (int) (0.15 * sr);
            std::vector<float> L, R;
            for (int db = -60; db <= 0; db += 3)
            {
                const double amp = std::pow(10.0, db / 20.0), inc = 2.0 * juce::MathConstants<double>::pi * 1000.0 / sr;
                double phase = 0.0;
                if (! render(each, [&](juce::int64) { const float v = (float) (amp * std::sin(phase)); phase += inc; return std::pair<float, float>(v, v); }, &L, &R))
                    return false;
                const double o = 0.5 * (rms(L, (size_t) (each - meas), (size_t) meas) + rms(R, (size_t) (each - meas), (size_t) meas)) * std::sqrt(2.0);
                // steady tone: does the gain keep moving between 100-250 ms and 250-400 ms?
                const size_t w = (size_t) (0.15 * sr), a0 = (size_t) (0.1 * sr);
                const double early = 0.5 * (rms(L, a0, w) + rms(R, a0, w)), late = 0.5 * (rms(L, a0 + w, w) + rms(R, a0 + w, w));
                if (db >= -40 && early > 1.0e-5 && late > 1.0e-5) { driftSum += std::abs(20.0 * std::log10(late / early)); ++driftCount; }
                result.levelIn.push_back((float) db);
                result.levelOut.push_back(juce::jlimit(-120.0f, 24.0f, (float) (20.0 * std::log10(juce::jmax(1.0e-9, o)))));
            }
            result.adaptiveGain = driftCount > 0 && driftSum / driftCount > 1.5;
            // threshold / ratio: where the slope first drops clearly below 1, and the mean slope above it
            const auto& x = result.levelIn; const auto& y = result.levelOut;
            int knee = -1;
            for (size_t i = 1; i < x.size(); ++i)
            {
                const float slope = (y[i] - y[i - 1]) / (x[i] - x[i - 1]);
                if (y[i] > -100.0f && slope < 0.85f) { knee = (int) i - 1; break; }
            }
            if (knee >= 0 && knee < (int) x.size() - 1)
            {
                // ratio from the top ~9 dB (past any soft knee), threshold where the bend starts
                const size_t from = (size_t) juce::jmax(knee, (int) x.size() - 4);
                const float slope = (y.back() - y[from]) / juce::jmax(1.0f, x.back() - x[from]);
                result.thresholdDb = x[(size_t) knee];
                result.ratio = slope > 0.02f ? 1.0f / slope : 50.0f;
            }
            else
            {
                const float slope = x.size() > 1 ? (y.back() - y.front()) / (x.back() - x.front()) : 1.0f;
                result.ratio = slope > 0.02f ? 1.0f / slope : 50.0f;   // < 1: expansion
                result.thresholdDb = 0.0f;
            }
            return true;
        }

        bool harmonics()
        {
            if (! flush()) return false;
            constexpr int order = 14, N = 1 << order;
            const int k0 = juce::roundToInt(1000.0 * N / sr);
            const double f0 = k0 * sr / N, amp = std::pow(10.0, -12.0 / 20.0), inc = 2.0 * juce::MathConstants<double>::pi * f0 / sr;
            double phase = 0.0;
            std::vector<float> L, R;
            const int settle = (int) (0.5 * sr);
            if (! render(settle + N, [&](juce::int64) { const float v = (float) (amp * std::sin(phase)); phase += inc; return std::pair<float, float>(v, v); }, &L, &R))
                return false;
            std::vector<float> data((size_t) N * 2, 0.0f);
            for (int i = 0; i < N; ++i) data[(size_t) i] = 0.5f * (L[(size_t) (settle + i)] + R[(size_t) (settle + i)]);
            SimpleFft fft(order);
            fft.magnitudes(data.data());
            auto peakNear = [&](int bin) { float m = 0; for (int b = bin - 2; b <= bin + 2; ++b) if (b > 0 && b <= N / 2) m = juce::jmax(m, data[(size_t) b]); return m; };
            const float h1 = juce::jmax(1.0e-12f, peakNear(k0));
            double harmPow = 0, evenPow = 0, oddPow = 0;
            for (int h = 1; h <= 10; ++h)
            {
                const int bin = k0 * h;
                const float m = bin <= N / 2 ? peakNear(bin) : 0.0f;
                result.harmonicsDb[(size_t) (h - 1)] = h == 1 ? 0.0f : juce::jmax(-140.0f, (float) (20.0 * std::log10(juce::jmax(1.0e-12f, m) / h1)));
                if (h > 1) { const double pw = (double) (m / h1) * (m / h1); harmPow += pw; (h % 2 == 0 ? evenPow : oddPow) += pw; }
            }
            result.thdPct = (float) (100.0 * std::sqrt(harmPow));
            result.evenOddDb = (float) (10.0 * std::log10((evenPow + 1.0e-14) / (oddPow + 1.0e-14)));
            return true;
        }

        bool impulse()
        {
            if (! flush(0.6)) return false;
            const int pre = 1000, total = (int) (6.0 * sr);
            std::vector<float> L, R;
            if (! render(total, [&](juce::int64 i) { const float v = i == pre ? 0.5f : 0.0f; return std::pair<float, float>(v, v); }, &L, &R)) return false;
            std::vector<float> m(L.size());
            for (size_t i = 0; i < L.size(); ++i) m[i] = std::abs(L[i]) + std::abs(R[i]);
            size_t peakAt = 0; float peak = 0;
            for (size_t i = (size_t) pre; i < m.size(); ++i) if (m[i] > peak) { peak = m[i]; peakAt = i; }
            if (peak > 1.0e-4f) result.latencyMeasured = (int) peakAt - pre;
            if (! refineLatency()) return false;
            // tail: last 10 ms window whose energy is within 60 dB of the peak window
            const int win = (int) (0.01 * sr);
            double peakE = 0; std::vector<double> e;
            for (size_t i = (size_t) pre; i + (size_t) win <= m.size(); i += (size_t) win)
            {
                double s = 0; for (int j = 0; j < win; ++j) s += (double) m[i + (size_t) j] * m[i + (size_t) j];
                e.push_back(s); peakE = juce::jmax(peakE, s);
            }
            int last = 0;
            for (int i = 0; i < (int) e.size(); ++i) if (e[(size_t) i] > peakE * 1.0e-6) last = i;
            result.tailSec = (float) ((last + 1) * win / sr);
            return true;
        }


        // Spectral processors smear an impulse, so its loudest sample can sit away from the true delay
        // (Zoro Denoise read 1664 against a real 1536). Confirm with noise cross-correlation around both
        // the impulse estimate and the reported latency.
        bool refineLatency()
        {
            if (! flush(0.6)) return false;
            TestSignalGenerator g; g.prepare(sr); g.setType(TestSignalType::white);
            const int total = (int) (1.5 * sr);
            std::vector<float> in((size_t) total), L, R;
            const float amp = (float) std::pow(10.0, -18.0 / 20.0);
            for (auto& v : in) v = g.next() * amp;
            if (! render(total, [&](juce::int64 i) { const float v = in[(size_t) i]; return std::pair<float, float>(v, v); }, &L, &R)) return false;
            std::vector<int> candidates;
            auto addRange = [&](int centre, int radius) { for (int l = juce::jmax(0, centre - radius); l <= centre + radius; ++l) candidates.push_back(l); };
            if (result.latencyMeasured >= 0) addRange(result.latencyMeasured, 300);
            addRange(plugin->getLatencySamples(), 24);
            int bestLag = -1; double best = 0.0;
            const int start = (int) (0.4 * sr);
            for (int lag : candidates)
            {
                double acc = 0.0;
                for (int i = start; i + lag < total; i += 2) acc += (double) in[(size_t) i] * (L[(size_t) (i + lag)] + R[(size_t) (i + lag)]);
                if (std::abs(acc) > best) { best = std::abs(acc); bestLag = lag; }
            }
            if (bestLag >= 0 && best > 1.0e-6) result.latencyMeasured = bestLag;
            return true;
        }

        bool stereo()
        {
            if (! flush()) return false;
            TestSignalGenerator g; g.prepare(sr); g.setType(TestSignalType::pink);
            const float amp = (float) std::pow(10.0, -12.0 / 20.0);
            std::vector<float> L, R;
            const int total = (int) (2.0 * sr), skip = (int) (0.5 * sr);
            if (! render(total, [&](juce::int64) { const float v = g.next() * amp; return std::pair<float, float>(v, v); }, &L, &R)) return false;
            double lr = 0, ll = 0, rr = 0, mm = 0, ss = 0;
            for (size_t i = (size_t) skip; i < L.size(); ++i)
            {
                lr += (double) L[i] * R[i]; ll += (double) L[i] * L[i]; rr += (double) R[i] * R[i];
                const double mid = 0.5 * (L[i] + R[i]), side = 0.5 * (L[i] - R[i]);
                mm += mid * mid; ss += side * side;
            }
            result.correlation = (float) (lr / std::sqrt(ll * rr + 1.0e-20));
            result.sidePct = (float) (100.0 * std::sqrt(ss) / (std::sqrt(mm) + std::sqrt(ss) + 1.0e-12));
            if (! flush()) return false;
            g.reset();
            if (! render(total, [&](juce::int64) { return std::pair<float, float>(g.next() * amp, 0.0f); }, &L, &R)) return false;
            const double el = rms(L, (size_t) skip, L.size() - (size_t) skip), er = rms(R, (size_t) skip, R.size() - (size_t) skip);
            result.crosstalkDb = el > 1.0e-9 ? juce::jmax(-120.0f, (float) (20.0 * std::log10(juce::jmax(1.0e-9, er) / el))) : kFloorDb;
            return true;
        }

        bool noiseFloor()
        {
            if (! flush(0.8)) return false;
            std::vector<float> L, R;
            const int total = (int) (1.0 * sr), skip = (int) (0.2 * sr);
            if (! render(total, [](juce::int64) { return std::pair<float, float>(0.0f, 0.0f); }, &L, &R)) return false;
            const double r = 0.5 * (rms(L, (size_t) skip, L.size() - (size_t) skip) + rms(R, (size_t) skip, R.size() - (size_t) skip));
            result.noiseFloorDb = r > 1.0e-9 ? (float) (20.0 * std::log10(r)) : kFloorDb;
            return true;
        }

        void makeTraits()
        {
            auto& t = result.traits;
            auto& r = result;
            if (! r.hasAudioInput) { t.add("Instrument / generator"); }
            if (! r.respDb.empty())
            {
                auto bandAvg = [&](float lo, float hi)
                {
                    double s = 0; int n = 0;
                    for (size_t i = 0; i < r.freqHz.size(); ++i) if (r.freqHz[i] >= lo && r.freqHz[i] <= hi) { s += r.respDb[i]; ++n; }
                    return n > 0 ? (float) (s / n) : 0.0f;
                };
                const float lows = bandAvg(20, 150) - r.gain1kDb, mids = bandAvg(300, 3000) - r.gain1kDb, highs = bandAvg(6000, 20000) - r.gain1kDb;
                const auto [mn, mx] = std::minmax_element(r.respDb.begin(), r.respDb.end());
                if (r.adaptiveGain) t.add("Adaptive gain (auto-gain / loudness target): EQ curve not reliable");
                else if (*mx - *mn < 0.5f) t.add("Flat frequency response");
                else
                {
                    if (std::abs(lows) >= 1.0f) t.add(juce::String(lows > 0 ? "+" : "") + juce::String(lows, 1) + " dB lows");
                    if (std::abs(mids) >= 1.0f) t.add(juce::String(mids > 0 ? "+" : "") + juce::String(mids, 1) + " dB mids");
                    if (std::abs(highs) >= 1.0f) t.add(juce::String(highs > 0 ? "+" : "") + juce::String(highs, 1) + " dB highs");
                    if (r.respDb.front() - r.gain1kDb < -12.0f) t.add("High-pass below ~" + juce::String(juce::roundToInt(cornerFrom(true))) + " Hz");
                    if (r.respDb.back() - r.gain1kDb < -12.0f) t.add("Low-pass above ~" + juce::String(juce::roundToInt(cornerFrom(false))) + " Hz");
                }
                if (std::abs(r.gain1kDb) >= 0.5f) t.add(juce::String(r.gain1kDb > 0 ? "+" : "") + juce::String(r.gain1kDb, 1) + " dB at -18 dBFS");
            }
            if (! r.levelIn.empty())
            {
                if (r.ratio >= 1.25f && r.ratio < 20.0f) t.add("Compresses ~" + juce::String(r.ratio, 1) + ":1 above " + juce::String(juce::roundToInt(r.thresholdDb)) + " dBFS");
                else if (r.ratio >= 20.0f) t.add("Limits at ~" + juce::String(r.levelOut.back(), 1) + " dBFS");
                else if (r.ratio < 0.85f) t.add("Expands (~1:" + juce::String(1.0f / juce::jmax(0.05f, r.ratio), 1) + ")");
                else t.add("Linear dynamics");
            }
            if (r.thdPct >= 0.05f)
                t.add("THD " + juce::String(r.thdPct, r.thdPct < 1.0f ? 2 : 1) + "% (" + (r.evenOddDb > 3.0f ? "even-order, warm" : r.evenOddDb < -3.0f ? "odd-order, edgy" : "mixed") + ")");
            else if (r.hasAudioInput) t.add("Clean (THD < 0.05%)");
            if (r.tailSec >= 0.3f) t.add(juce::String(r.tailSec, 1) + " s tail (reverb / delay)");
            if (r.latencyMeasured > 0) t.add("Latency " + juce::String(r.latencyMeasured) + " smp (" + juce::String(1000.0 * r.latencyMeasured / r.sampleRate, 1) + " ms)");
            if (r.latencyMeasured >= 0 && std::abs(r.latencyMeasured - r.latencyReported) > 2)
                t.add("Reports " + juce::String(r.latencyReported) + " smp latency but measures " + juce::String(r.latencyMeasured));
            if (r.hasAudioInput && r.sidePct > 8.0f) t.add("Widens a mono source (side " + juce::String(juce::roundToInt(r.sidePct)) + "%)");
            if (r.hasAudioInput && r.crosstalkDb > -40.0f) t.add("Mixes channels (crosstalk " + juce::String(juce::roundToInt(r.crosstalkDb)) + " dB)");
            if (r.noiseFloorDb > -90.0f) t.add("Noise floor " + juce::String(juce::roundToInt(r.noiseFloorDb)) + " dBFS");
            t.add("CPU " + juce::String(r.cpuPct, 1) + "% of real time");
        }

        float cornerFrom(bool low) const
        {
            const auto& r = result;
            const float target = r.gain1kDb - 3.0f;
            if (low) { for (size_t i = 0; i < r.respDb.size(); ++i) if (r.respDb[i] >= target) return r.freqHz[i]; }
            else     { for (size_t i = r.respDb.size(); i-- > 0;) if (r.respDb[i] >= target) return r.freqHz[i]; }
            return low ? r.freqHz.front() : r.freqHz.back();
        }

        std::shared_ptr<juce::AudioProcessor> plugin;
        double sr = 48000.0;
        int block = 512, channels = 2, mainIn = 2, mainOut = 2, totalIn = 2;
        juce::AudioBuffer<float> buf;
        double procSeconds = 0.0, audioSeconds = 0.0, driftSum = 0.0;
        int driftCount = 0;
    };

    //==========================================================================
    // The DNA card (also rendered to PNG). `others` are overlaid for comparison.
    inline juce::Colour overlayColour(int i)
    {
        static const juce::Colour c[] = { ui::col::accent2, ui::col::warn, ui::col::accent, ui::col::ok };
        return c[i % 4];
    }

    inline void paintPlot(juce::Graphics& g, juce::Rectangle<float> r, const juce::String& title)
    {
        g.setColour(ui::col::bg); g.fillRoundedRectangle(r, 6.0f);
        g.setColour(ui::col::border); g.drawRoundedRectangle(r, 6.0f, 1.0f);
        g.setColour(ui::col::dim); g.setFont(ui::uiFont(11.0f, true));
        g.drawText(title, r.reduced(10.0f, 6.0f).removeFromTop(16.0f), juce::Justification::centredLeft);
    }

    inline void paintCard(juce::Graphics& g, juce::Rectangle<int> area, const std::vector<const DnaResult*>& set)
    {
        using namespace ui;
        g.setColour(col::panel); g.fillRoundedRectangle(area.toFloat(), 10.0f);
        g.setColour(col::border); g.drawRoundedRectangle(area.toFloat().reduced(0.5f), 10.0f, 1.0f);
        if (set.empty() || set.front() == nullptr)
        {
            g.setColour(col::faint); g.setFont(uiFont(14.0f));
            g.drawText("Analyse a plugin to see its DNA", area, juce::Justification::centred);
            return;
        }
        auto r = area.reduced(16).toFloat();
        const auto& a = *set.front();

        // header (one line per plugin in the set, coloured like its curves)
        for (int i = 0; i < (int) set.size(); ++i)
        {
            auto line = r.removeFromTop(i == 0 ? 24.0f : 18.0f);
            g.setColour(overlayColour(i)); g.fillRoundedRectangle(line.removeFromLeft(6.0f).reduced(0, 3.0f), 2.0f);
            line.removeFromLeft(8.0f);
            g.setColour(i == 0 ? col::text : col::dim); g.setFont(uiFont(i == 0 ? 17.0f : 12.5f, true));
            g.drawText(set[(size_t) i]->pluginName + "  -  " + set[(size_t) i]->settings, line, juce::Justification::centredLeft, true);
            if (i > 0)
            {
                g.setFont(monoFont(11.0f));
                g.drawText("similarity " + juce::String(juce::roundToInt(similarity(a, *set[(size_t) i]))) + "%", line, juce::Justification::centredRight);
            }
        }
        g.setColour(col::faint); g.setFont(monoFont(10.0f));
        g.drawText(a.created.substring(0, 19).replace("T", " ") + "   " + juce::String(a.sampleRate / 1000.0, 1) + " kHz", r.removeFromTop(16.0f), juce::Justification::centredLeft);
        r.removeFromTop(8.0f);

        auto bottom = r.removeFromBottom(juce::jmin(150.0f, r.getHeight() * 0.32f));
        auto plots = r;
        auto respR = plots.removeFromLeft(plots.getWidth() * 0.46f); plots.removeFromLeft(10.0f);
        auto dynR = plots.removeFromLeft(plots.getWidth() * 0.5f); plots.removeFromLeft(10.0f);
        auto harmR = plots;

        // --- frequency response
        paintPlot(g, respR, "FREQUENCY RESPONSE  (-18 dBFS)");
        {
            auto p = respR.reduced(36.0f, 26.0f).withTrimmedBottom(-6.0f);
            float lo = -12.0f, hi = 12.0f;
            for (auto* d : set) for (auto v : d->respDb) { lo = juce::jmin(lo, v - 3.0f); hi = juce::jmax(hi, v + 3.0f); }
            lo = juce::jmax(lo, -60.0f); hi = juce::jmin(hi, 40.0f);
            auto xOf = [&](float f) { return p.getX() + p.getWidth() * (float) (std::log(f / 20.0) / std::log(1000.0)); };
            auto yOf = [&](float db) { return p.getBottom() - p.getHeight() * (db - lo) / (hi - lo); };
            g.setFont(monoFont(9.0f));
            for (float f : { 50.0f, 100.0f, 200.0f, 500.0f, 1000.0f, 2000.0f, 5000.0f, 10000.0f })
            {
                g.setColour(col::grid); g.drawVerticalLine(juce::roundToInt(xOf(f)), p.getY(), p.getBottom());
                g.setColour(col::faint); g.drawText(f >= 1000 ? juce::String(juce::roundToInt(f / 1000.0f)) + "k" : juce::String((int) f), juce::Rectangle<float>(xOf(f) - 14, p.getBottom() + 2, 28, 12), juce::Justification::centred);
            }
            for (float db = std::ceil(lo / 6.0f) * 6.0f; db <= hi; db += 6.0f)
            {
                g.setColour(db == 0.0f ? col::faint : col::grid); g.drawHorizontalLine(juce::roundToInt(yOf(db)), p.getX(), p.getRight());
                g.setColour(col::faint); g.drawText(juce::String((int) db), juce::Rectangle<float>(p.getX() - 34, yOf(db) - 6, 30, 12), juce::Justification::centredRight);
            }
            for (int i = (int) set.size(); --i >= 0;)
            {
                const auto& d = *set[(size_t) i];
                juce::Path path;
                for (size_t k = 0; k < d.freqHz.size(); ++k)
                {
                    const juce::Point<float> pt(xOf(d.freqHz[k]), yOf(juce::jlimit(lo, hi, d.respDb[k])));
                    if (k == 0) path.startNewSubPath(pt); else path.lineTo(pt);
                }
                g.setColour(overlayColour(i)); g.strokePath(path, juce::PathStrokeType(i == 0 ? 2.4f : 1.6f));
            }
        }

        // --- transfer curve
        paintPlot(g, dynR, "DYNAMICS  (1 kHz in > out)");
        {
            auto p = dynR.reduced(34.0f, 26.0f).withTrimmedBottom(-6.0f);
            const float lo = -66.0f, hi = 6.0f;
            auto xOf = [&](float db) { return p.getX() + p.getWidth() * (db - lo) / (hi - lo); };
            auto yOf = [&](float db) { return p.getBottom() - p.getHeight() * (juce::jlimit(lo, hi, db) - lo) / (hi - lo); };
            g.setFont(monoFont(9.0f));
            for (float db = -60.0f; db <= 0.0f; db += 12.0f)
            {
                g.setColour(col::grid); g.drawVerticalLine(juce::roundToInt(xOf(db)), p.getY(), p.getBottom()); g.drawHorizontalLine(juce::roundToInt(yOf(db)), p.getX(), p.getRight());
                g.setColour(col::faint);
                g.drawText(juce::String((int) db), juce::Rectangle<float>(xOf(db) - 14, p.getBottom() + 2, 28, 12), juce::Justification::centred);
                g.drawText(juce::String((int) db), juce::Rectangle<float>(p.getX() - 32, yOf(db) - 6, 28, 12), juce::Justification::centredRight);
            }
            g.setColour(col::faint.withAlpha(0.6f));
            g.drawLine(xOf(lo), yOf(lo), xOf(hi), yOf(hi), 1.0f);   // unity
            for (int i = (int) set.size(); --i >= 0;)
            {
                const auto& d = *set[(size_t) i];
                juce::Path path;
                for (size_t k = 0; k < d.levelIn.size() && k < d.levelOut.size(); ++k)
                {
                    const juce::Point<float> pt(xOf(d.levelIn[k]), yOf(d.levelOut[k]));
                    if (k == 0) path.startNewSubPath(pt); else path.lineTo(pt);
                }
                g.setColour(overlayColour(i)); g.strokePath(path, juce::PathStrokeType(i == 0 ? 2.4f : 1.6f));
            }
        }

        // --- harmonics
        paintPlot(g, harmR, "HARMONICS  (1 kHz, -12 dBFS)");
        {
            auto p = harmR.reduced(30.0f, 26.0f).withTrimmedBottom(-6.0f);
            const float floorDb = -120.0f;
            auto yOf = [&](float db) { return p.getBottom() - p.getHeight() * (juce::jlimit(floorDb, 0.0f, db) - floorDb) / -floorDb; };
            g.setFont(monoFont(9.0f));
            for (float db = -120.0f; db <= 0.0f; db += 30.0f)
            {
                g.setColour(col::grid); g.drawHorizontalLine(juce::roundToInt(yOf(db)), p.getX(), p.getRight());
                g.setColour(col::faint); g.drawText(juce::String((int) db), juce::Rectangle<float>(p.getX() - 30, yOf(db) - 6, 26, 12), juce::Justification::centredRight);
            }
            const int bars = 9;
            const float groupW = p.getWidth() / bars;
            const float barW = juce::jmax(2.0f, (groupW - 6.0f) / (float) set.size());
            for (int h = 2; h <= 10; ++h)
            {
                const float gx = p.getX() + (h - 2) * groupW + 3.0f;
                for (int i = 0; i < (int) set.size(); ++i)
                {
                    const float v = set[(size_t) i]->harmonicsDb[(size_t) (h - 1)];
                    const float y = yOf(v);
                    g.setColour(overlayColour(i).withAlpha(h % 2 == 0 ? 0.95f : 0.7f));
                    g.fillRect(gx + i * barW, y, barW - 1.0f, p.getBottom() - y);
                }
                g.setColour(col::faint);
                g.drawText("H" + juce::String(h), juce::Rectangle<float>(gx, p.getBottom() + 2, groupW - 6.0f, 12), juce::Justification::centred);
            }
        }

        // --- metrics + traits
        bottom.removeFromTop(10.0f);
        auto metrics = bottom.removeFromLeft(bottom.getWidth() * 0.42f);
        const std::pair<juce::String, juce::String> rows[] = {
            { "THD", juce::String(a.thdPct, 3) + " %" },
            { "Even / odd", juce::String(a.evenOddDb, 1) + " dB" },
            { "Latency", a.latencyMeasured >= 0 ? juce::String(a.latencyMeasured) + " smp (reports " + juce::String(a.latencyReported) + ")" : juce::String("-") },
            { "Tail", juce::String(a.tailSec, 2) + " s" },
            { "Stereo (mono in)", "corr " + juce::String(a.correlation, 2) + ", side " + juce::String(juce::roundToInt(a.sidePct)) + "%" },
            { "Noise floor", formatDb(a.noiseFloorDb) + " dBFS" },
            { "CPU", juce::String(a.cpuPct, 1) + " % RT" },
        };
        g.setFont(monoFont(10.5f));
        auto mr = metrics;
        for (auto& [k, v] : rows)
        {
            auto line = mr.removeFromTop(18.0f);
            g.setColour(col::dim); g.drawText(k, line.removeFromLeft(130.0f), juce::Justification::centredLeft);
            g.setColour(col::text); g.drawText(v, line, juce::Justification::centredLeft, true);
        }
        // trait chips
        bottom.removeFromLeft(12.0f);
        float x = bottom.getX(), y = bottom.getY();
        g.setFont(uiFont(12.0f, true));
        for (auto& t : a.traits)
        {
            const float w = (float) textWidth(g.getCurrentFont(), t) + 22.0f;
            if (x + w > bottom.getRight()) { x = bottom.getX(); y += 30.0f; }
            if (y + 24.0f > bottom.getBottom()) break;
            auto chip = juce::Rectangle<float>(x, y, w, 24.0f);
            g.setColour(col::accent.withAlpha(0.13f)); g.fillRoundedRectangle(chip, 12.0f);
            g.setColour(col::accent.withAlpha(0.6f)); g.drawRoundedRectangle(chip.reduced(0.5f), 12.0f, 1.0f);
            g.setColour(col::text); g.drawText(t, chip, juce::Justification::centred);
            x += w + 8.0f;
        }
        if (a.note.isNotEmpty()) { g.setColour(col::warn); g.setFont(uiFont(11.5f)); g.drawText(a.note, bottom.removeFromBottom(16.0f), juce::Justification::centredLeft, true); }
    }

    inline juce::Image renderCard(const std::vector<const DnaResult*>& set, int w = 1600, int h = 980)
    {
        juce::Image img(juce::Image::RGB, w, h, true);
        juce::Graphics g(img);
        g.fillAll(ui::col::bg);
        paintCard(g, { 0, 0, w, h }, set);
        return img;
    }
}
} // namespace zoro
