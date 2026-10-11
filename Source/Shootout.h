#pragma once

// Zoro VST Viewer 3 - Blind Shootout (unique feature #1).
//
// ShootoutRack    : audio side. 2-4 contenders (each a PluginSlot holding its own plugin instance) all
//                   process the same input at once, so switching between them is instant and every
//                   contender keeps its state and tails. Each output is delayed to the slowest
//                   contender's latency (time-aligned), measured (BS.1770 short-term loudness) and,
//                   when matching is on, trimmed to the input's loudness. A 15 ms crossfade moves
//                   between the selected contender and the latency-aligned dry reference.
// ShootoutSession : message side. The contenders' names and sources, blind lettering (a shuffle the
//                   listener cannot see), star ratings, ABX trials with a binomial confidence, and
//                   saved results (%APPDATA%\ZoroVSTViewer3\shootouts).
// While a shootout runs, the engine routes the source through the rack instead of the chain.

#include "Analysis.h"
#include "AppPaths.h"
#include "ChainEngine.h"

namespace zoro
{
//==============================================================================
class ShootoutRack
{
public:
    static constexpr int kMax = 4;
    static constexpr int kMaxAlign = 1 << 15;   // latency alignment limit per contender (~0.7 s at 48 kHz)

    // ---- message thread (before the rack goes live) -------------------------------------------------
    // Takes a prepared-or-not plugin; returns false when the rack is full.
    bool add(std::shared_ptr<juce::AudioProcessor> plugin, const juce::String& name, const juce::String& path)
    {
        if (count >= kMax || plugin == nullptr) return false;
        auto& c = cands[(size_t) count];
        c.slot = std::make_unique<PluginSlot>();
        c.slot->setPlugin(std::move(plugin), name, path);
        ++count;
        return true;
    }

    int size() const { return count; }
    PluginSlot* slotAt(int i) const { return i >= 0 && i < count ? cands[(size_t) i].slot.get() : nullptr; }

    // Called by the engine when the rack goes live, and again whenever the device restarts.
    void prepare(double sr, int block)
    {
        sampleRate = sr; blockSize = juce::jmax(1, block);
        maxLatency = 0;
        for (int i = 0; i < count; ++i)
        {
            auto& c = cands[(size_t) i];
            c.slot->setRateAndBufferSizeDetails(sr, blockSize);
            c.slot->prepareToPlay(sr, blockSize);
            maxLatency = juce::jmax(maxLatency, juce::jmin(kMaxAlign - 1, c.slot->getPluginLatency()));
        }
        for (int i = 0; i < count; ++i)
        {
            auto& c = cands[(size_t) i];
            c.buf.setSize(4, blockSize, false, true, false);
            c.align.setSize(2, kMaxAlign, false, true, false); c.align.clear(); c.alignW = 0;
            c.extraDelay = maxLatency - juce::jmin(kMaxAlign - 1, c.slot->getPluginLatency());
            c.meter.prepare(sr);
            c.midi.ensureSize(2048);
        }
        input.setSize(4, blockSize, false, true, false);
        dry.setSize(2, blockSize, false, true, false);
        dryLine.setSize(2, kMaxAlign, false, true, false); dryLine.clear(); dryW = 0;
        inMeter.prepare(sr);
        xfade = 1.0f; current = selected.load(); previous = current;
        prepared = true;
    }

    int getLatency() const { return maxLatency; }

    // ---- live controls (any thread) -------------------------------------------------------------------
    std::atomic<int> selected { 0 };          // -1 = dry reference, 0..3 = contender
    std::atomic<bool> matchLoudness { true };
    std::array<std::atomic<float>, kMax> matchGainDb {};
    std::array<std::atomic<float>, kMax> lufsS {}, peakDb {};
    std::atomic<float> inLufsS { kFloorDb };

    // ---- audio thread ---------------------------------------------------------------------------------
    // io: 4 channels (main L/R + sidechain L/R) in, stereo out in channels 0-1.
    void process(juce::AudioBuffer<float>& io, juce::MidiBuffer& midi) noexcept
    {
        const int n = io.getNumSamples();
        if (! prepared || n > blockSize || io.getNumChannels() < 4) { return; }
        for (int c = 0; c < 4; ++c) input.copyFrom(c, 0, io, c, 0, n);

        // dry reference, delayed to the rack latency
        alignInto(dryLine, dryW, input, dry, maxLatency, n);
        { juce::AudioBuffer<float> v(input.getArrayOfWritePointers(), 2, n); inMeter.process(v, n); }
        inLufsS.store(inMeter.get().lufsS);

        for (int i = 0; i < count; ++i)
        {
            auto& c = cands[(size_t) i];
            for (int ch = 0; ch < 4; ++ch) c.buf.copyFrom(ch, 0, input, ch, 0, n);
            c.midi.clear();
            for (const auto m : midi) c.midi.addEvent(m.data, m.numBytes, m.samplePosition);
            juce::AudioBuffer<float> view(c.buf.getArrayOfWritePointers(), 4, n);
            c.slot->processBlock(view, c.midi);
            if (c.extraDelay > 0) alignInPlace(c, n);
            juce::AudioBuffer<float> out2(c.buf.getArrayOfWritePointers(), 2, n);
            c.meter.process(out2, n);
            lufsS[(size_t) i].store(c.meter.get().lufsS);
            peakDb[(size_t) i].store(c.meter.get().peakDb);
        }

        // crossfade previous -> selected
        const int want = juce::jlimit(-1, count - 1, selected.load());
        if (want != current && xfade >= 1.0f) { previous = current; current = want; xfade = 0.0f; }
        const float step = 1.0f / juce::jmax(16.0f, (float) (sampleRate * 0.015));
        auto src = [this](int which, int ch) -> const float* { return which < 0 ? dry.getReadPointer(ch) : cands[(size_t) which].buf.getReadPointer(ch); };
        auto gainOf = [this](int which) { return which < 0 || ! matchLoudness.load() ? 1.0f : juce::Decibels::decibelsToGain(matchGainDb[(size_t) which].load()); };
        const float gA = gainOf(previous), gB = gainOf(current);
        for (int ch = 0; ch < 2; ++ch)
        {
            const float* a = src(previous, ch); const float* b = src(current, ch);
            auto* d = io.getWritePointer(ch);
            float x = xfade;
            for (int s = 0; s < n; ++s)
            {
                if (x < 1.0f) x = juce::jmin(1.0f, x + step);
                d[s] = a[s] * gA * (1.0f - x) + b[s] * gB * x;
            }
            if (ch == 1) xfade = x;
        }
        io.clear(2, 0, n); io.clear(3, 0, n);
    }

private:
    struct Cand
    {
        std::unique_ptr<PluginSlot> slot;
        juce::AudioBuffer<float> buf, align;
        int alignW = 0, extraDelay = 0;
        SideMeter meter;
        juce::MidiBuffer midi;
    };

    static void alignInto(juce::AudioBuffer<float>& line, int& w, const juce::AudioBuffer<float>& in, juce::AudioBuffer<float>& out, int delay, int n)
    {
        const int size = line.getNumSamples();
        for (int ch = 0; ch < 2; ++ch)
        {
            auto* l = line.getWritePointer(ch); const auto* x = in.getReadPointer(ch); auto* y = out.getWritePointer(ch);
            int wp = w;
            for (int s = 0; s < n; ++s)
            {
                l[wp] = x[s];
                int rd = wp - delay; if (rd < 0) rd += size;
                y[s] = l[rd];
                if (++wp >= size) wp = 0;
            }
        }
        w = (w + n) % size;
    }

    void alignInPlace(Cand& c, int n)
    {
        const int size = c.align.getNumSamples();
        for (int ch = 0; ch < 2; ++ch)
        {
            auto* l = c.align.getWritePointer(ch); auto* y = c.buf.getWritePointer(ch);
            int wp = c.alignW;
            for (int s = 0; s < n; ++s)
            {
                l[wp] = y[s];
                int rd = wp - c.extraDelay; if (rd < 0) rd += size;
                y[s] = l[rd];
                if (++wp >= size) wp = 0;
            }
        }
        c.alignW = (c.alignW + n) % size;
    }

    std::array<Cand, kMax> cands;
    int count = 0;
    double sampleRate = 48000.0;
    int blockSize = 512, maxLatency = 0;
    bool prepared = false;
    juce::AudioBuffer<float> input, dry, dryLine;
    int dryW = 0;
    SideMeter inMeter;
    int current = 0, previous = 0;
    float xfade = 1.0f;
};

//==============================================================================
struct ShootoutContender
{
    juce::String name, path, source;   // source: "current settings", "default", "preset: Name"
    int rating = 0;                    // 0..5 stars (given while blind)
};

class ShootoutSession
{
public:
    std::vector<ShootoutContender> contenders;
    std::vector<int> letterToContender;    // blind lettering: letter i plays contender letterToContender[i]
    bool blind = true, revealed = false;

    // ABX between letters A and B
    int abxX = -1, abxTrials = 0, abxCorrect = 0;

    void shuffle(juce::Random& rng)
    {
        letterToContender.clear();
        for (int i = 0; i < (int) contenders.size(); ++i) letterToContender.push_back(i);
        if (blind)
            for (int i = (int) letterToContender.size() - 1; i > 0; --i) std::swap(letterToContender[(size_t) i], letterToContender[(size_t) rng.nextInt(i + 1)]);
        revealed = false;
        abxX = -1; abxTrials = 0; abxCorrect = 0;
    }

    int contenderForLetter(int letter) const
    {
        return letter >= 0 && letter < (int) letterToContender.size() ? letterToContender[(size_t) letter] : -1;
    }

    static juce::String letter(int i) { return juce::String::charToString((juce::juce_wchar) ('A' + i)); }

    void newAbxTrial(juce::Random& rng) { abxX = rng.nextInt(2); }
    // Returns true if the guess was right. `guessLetter` is 0 (A) or 1 (B).
    bool answerAbx(int guessLetter)
    {
        if (abxX < 0) return false;
        ++abxTrials;
        const bool ok = guessLetter == abxX;
        if (ok) ++abxCorrect;
        abxX = -1;
        return ok;
    }

    // One-sided binomial p-value: the chance of getting at least `correct` right out of `trials` by guessing.
    static double binomialP(int correct, int trials)
    {
        if (trials <= 0) return 1.0;
        double p = 0.0;
        for (int k = correct; k <= trials; ++k)
        {
            double c = 1.0;   // C(trials, k)
            for (int i = 1; i <= k; ++i) c = c * (trials - k + i) / i;
            p += c * std::pow(0.5, trials);
        }
        return juce::jlimit(0.0, 1.0, p);
    }

    static juce::File dir() { auto d = appDataDir().getChildFile("shootouts"); d.createDirectory(); return d; }

    juce::File save(const juce::String& trackName, const std::vector<float>& matchGains) const
    {
        juce::Array<juce::var> cs;
        for (int l = 0; l < (int) letterToContender.size(); ++l)
        {
            const int i = letterToContender[(size_t) l];
            const auto& c = contenders[(size_t) i];
            auto* o = new juce::DynamicObject();
            o->setProperty("letter", letter(l)); o->setProperty("name", c.name); o->setProperty("path", c.path);
            o->setProperty("source", c.source); o->setProperty("rating", c.rating);
            o->setProperty("match_gain_db", i < (int) matchGains.size() ? (double) matchGains[(size_t) i] : 0.0);
            cs.add(juce::var(o));
        }
        auto* root = new juce::DynamicObject();
        root->setProperty("schema", "zoro-viewer-shootout/1");
        root->setProperty("date", juce::Time::getCurrentTime().toISO8601(true));
        root->setProperty("track", trackName);
        root->setProperty("blind", blind);
        root->setProperty("contenders", cs);
        root->setProperty("winner", winnerName());
        auto* abx = new juce::DynamicObject();
        abx->setProperty("trials", abxTrials); abx->setProperty("correct", abxCorrect);
        abx->setProperty("p_value", binomialP(abxCorrect, abxTrials));
        root->setProperty("abx", juce::var(abx));
        const auto f = dir().getChildFile("shootout-" + juce::Time::getCurrentTime().formatted("%Y%m%d-%H%M%S") + ".json");
        f.replaceWithText(juce::JSON::toString(juce::var(root), false));
        return f;
    }

    juce::String winnerName() const
    {
        int best = -1, bestRating = 0;
        for (int i = 0; i < (int) contenders.size(); ++i)
            if (contenders[(size_t) i].rating > bestRating) { bestRating = contenders[(size_t) i].rating; best = i; }
        return best >= 0 ? contenders[(size_t) best].name + " (" + contenders[(size_t) best].source + ")" : juce::String();
    }
};
} // namespace zoro
