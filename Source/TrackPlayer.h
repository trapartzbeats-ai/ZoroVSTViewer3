#pragma once

// Zoro VST Viewer 3 - test tracks.
//
// TrackData        : one audio file decoded into memory once (stereo), with a waveform overview,
//                    integrated loudness and true peak. Immutable after decoding, shared freely.
// PlayableTrack    : TrackData plus a copy resampled to the audio device rate (the same buffer
//                    when the rates already match).
// TrackPlayer      : sample-accurate player for a PlayableTrack: play / pause with short fades,
//                    seek, loop region with a crossfade at the loop point. It lives in the app-level
//                    PlaybackEngine, so the song keeps playing when the plugin under test changes.
// TestTrackLibrary : songs saved for reuse. Each one is copied into %APPDATA%\ZoroVSTViewer3\TestTracks
//                    so it survives the original being moved or deleted.
// SessionState     : what was playing last time (track, position, loop, source and levels).

#include "Analysis.h"
#include "AppPaths.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_events/juce_events.h>
#include <limits>

namespace zoro
{
//==============================================================================
struct TrackData
{
    static constexpr int kPeakStep = 256;     // source samples per overview point

    juce::String name;
    juce::File file;
    double sourceRate = 44100.0;
    int sourceChannels = 2;
    juce::AudioBuffer<float> source;          // always 2 channels (mono is duplicated)
    std::vector<float> peakMin, peakMax;      // mid-channel overview, one pair per kPeakStep samples
    float lufsI = kFloorDb, truePeakDb = kFloorDb, peakDb = kFloorDb;

    double lengthSeconds() const { return sourceRate > 0 ? source.getNumSamples() / sourceRate : 0.0; }
};

struct PlayableTrack
{
    std::shared_ptr<const TrackData> data;
    std::shared_ptr<const juce::AudioBuffer<float>> audio;   // at `rate`
    double rate = 44100.0;

    juce::int64 length() const { return audio != nullptr ? audio->getNumSamples() : 0; }
};

namespace trackio
{
    inline juce::AudioFormatManager& formats()
    {
        static juce::AudioFormatManager fm;
        static bool init = [] { fm.registerBasicFormats(); return true; }();
        juce::ignoreUnused(init);
        return fm;
    }

    // Every extension JUCE can decode here (wav, aiff, flac, ogg, and mp3/m4a/wma through Windows Media).
    inline juce::String wildcard()
    {
        auto w = formats().getWildcardForAllFormats();
        return w.isEmpty() ? juce::String("*.wav;*.aif;*.aiff;*.flac;*.ogg;*.mp3;*.m4a;*.wma") : w;
    }

    constexpr double kMaxMinutes = 30.0;

    // Decodes the whole file. Runs on any thread. `cancel` may be null.
    inline std::shared_ptr<TrackData> decode(const juce::File& f, juce::String& error, const std::atomic<bool>* cancel = nullptr)
    {
        // The format manager is not documented as thread-safe for concurrent reader creation.
        static juce::CriticalSection createLock;
        std::unique_ptr<juce::AudioFormatReader> reader;
        {
            const juce::ScopedLock sl(createLock);
            reader.reset(formats().createReaderFor(f));
        }
        if (reader == nullptr) { error = "Cannot decode " + f.getFileName(); return {}; }
        if (reader->sampleRate <= 0 || reader->lengthInSamples <= 0) { error = f.getFileName() + " is empty"; return {}; }
        if (static_cast<double>(reader->lengthInSamples) / reader->sampleRate > kMaxMinutes * 60.0)
        {
            error = f.getFileName() + " is longer than " + juce::String((int) kMaxMinutes) + " minutes";
            return {};
        }

        auto t = std::make_shared<TrackData>();
        t->name = f.getFileNameWithoutExtension();
        t->file = f;
        t->sourceRate = reader->sampleRate;
        t->sourceChannels = static_cast<int>(reader->numChannels);
        const int total = static_cast<int>(reader->lengthInSamples);
        t->source.setSize(2, total, false, true, false);

        constexpr int chunk = 1 << 16;
        for (int pos = 0; pos < total; pos += chunk)
        {
            if (cancel != nullptr && cancel->load()) { error = "cancelled"; return {}; }
            const int n = juce::jmin(chunk, total - pos);
            reader->read(&t->source, pos, n, pos, true, true);
        }
        if (reader->numChannels == 1) t->source.copyFrom(1, 0, t->source, 0, 0, total);

        // waveform overview + loudness / peaks
        const int points = (total + TrackData::kPeakStep - 1) / TrackData::kPeakStep;
        t->peakMin.assign(static_cast<size_t>(points), 0.0f);
        t->peakMax.assign(static_cast<size_t>(points), 0.0f);
        const float* l = t->source.getReadPointer(0);
        const float* r = t->source.getReadPointer(1);
        float pk = 0.0f;
        for (int p = 0; p < points; ++p)
        {
            float lo = 0.0f, hi = 0.0f;
            const int s0 = p * TrackData::kPeakStep, s1 = juce::jmin(total, s0 + TrackData::kPeakStep);
            for (int i = s0; i < s1; ++i)
            {
                const float m = 0.5f * (l[i] + r[i]);
                lo = juce::jmin(lo, m); hi = juce::jmax(hi, m);
                pk = juce::jmax(pk, std::abs(l[i]), std::abs(r[i]));
            }
            t->peakMin[static_cast<size_t>(p)] = lo;
            t->peakMax[static_cast<size_t>(p)] = hi;
        }
        t->peakDb = toDb(pk);

        SideMeter meter;
        meter.prepare(t->sourceRate);
        for (int pos = 0; pos < total; pos += 4096)
        {
            if (cancel != nullptr && cancel->load()) { error = "cancelled"; return {}; }
            const int n = juce::jmin(4096, total - pos);
            float* ptrs[2] = { t->source.getWritePointer(0) + pos, t->source.getWritePointer(1) + pos };
            juce::AudioBuffer<float> view(ptrs, 2, n);
            meter.process(view, n);
        }
        t->lufsI = meter.get().lufsI;
        t->truePeakDb = meter.get().maxTruePeakDb;
        return t;
    }

    // Resamples `src` (at fromRate) to toRate with JUCE's windowed-sinc interpolator.
    inline std::shared_ptr<juce::AudioBuffer<float>> resample(const juce::AudioBuffer<float>& src, double fromRate, double toRate,
                                                              const std::atomic<bool>* cancel = nullptr)
    {
        const double ratio = fromRate / toRate;   // input samples consumed per output sample
        const int inLen = src.getNumSamples();
        const int outLen = static_cast<int>(std::ceil(inLen / ratio));
        const int lat = static_cast<int>(std::ceil(juce::WindowedSincInterpolator::getBaseLatency() / ratio));
        auto out = std::make_shared<juce::AudioBuffer<float>>(2, outLen);
        std::vector<float> tmp(static_cast<size_t>(outLen + lat));
        for (int ch = 0; ch < 2; ++ch)
        {
            if (cancel != nullptr && cancel->load()) return {};
            juce::WindowedSincInterpolator interp;
            interp.process(ratio, src.getReadPointer(ch), tmp.data(), outLen + lat, inLen, 0);
            out->copyFrom(ch, 0, tmp.data() + lat, outLen);
        }
        return out;
    }

    inline std::shared_ptr<PlayableTrack> makePlayable(std::shared_ptr<const TrackData> data, double deviceRate,
                                                       const std::atomic<bool>* cancel = nullptr)
    {
        if (data == nullptr) return {};
        auto p = std::make_shared<PlayableTrack>();
        p->data = data;
        if (deviceRate <= 0 || std::abs(deviceRate - data->sourceRate) < 0.5)
        {
            // Same rate: refer to the decoded buffer instead of copying it.
            auto alias = std::shared_ptr<const juce::AudioBuffer<float>>(data, &data->source);
            p->audio = alias;
            p->rate = data->sourceRate;
            return p;
        }
        auto r = resample(data->source, data->sourceRate, deviceRate, cancel);
        if (r == nullptr) return {};
        p->audio = std::move(r);
        p->rate = deviceRate;
        return p;
    }
}

//==============================================================================
class TrackPlayer
{
public:
    static constexpr int kFade = 256;    // samples: play / pause / seek fades and the loop crossfade

    // ---- message thread ----------------------------------------------------------------------------
    // Swaps the track. The position is kept (in seconds, clamped) so a resampled copy of the same song
    // continues where it was.
    void setTrack(std::shared_ptr<const PlayableTrack> t)
    {
        const double keepSec = positionSeconds();
        const bool sameSong = t != nullptr && current != nullptr && t->data == current->data;
        std::shared_ptr<const PlayableTrack> old;
        {
            const juce::SpinLock::ScopedLockType sl(lock);
            old = std::move(current);
            current = std::move(t);
            const double len = current != nullptr ? static_cast<double>(current->length()) : 0.0;
            pos = current != nullptr ? juce::jlimit<juce::int64>(0, (juce::int64) len, sameSong ? (juce::int64) (keepSec * current->rate) : 0) : 0;
            fadeIn = kFade;
            playPos.store(current != nullptr ? (double) pos / current->rate : 0.0);
            lufs.store(current != nullptr ? current->data->lufsI : kFloorDb);
        }
        // `old` is released here, on the message thread, never on the audio thread.
    }

    std::shared_ptr<const PlayableTrack> getTrack() const
    {
        const juce::SpinLock::ScopedLockType sl(lock);
        return current;
    }

    bool hasTrack() const { return getTrack() != nullptr; }
    void play()  { pauseRequested = false; playing = true; fadeIn = kFade; }
    void pause() { if (playing.load()) pauseRequested = true; }
    void togglePlay() { if (isPlaying()) pause(); else play(); }
    bool isPlaying() const { return playing.load() && ! pauseRequested.load(); }
    // Takes effect on the next audio block; the reported position updates at once, so a restored
    // position is right even before audio starts (and is saved back correctly if it never does).
    void seek(double seconds)
    {
        const double sec = juce::jmax(0.0, seconds);
        seekRequest.store(sec);
        const double len = lengthSeconds();
        playPos.store(len > 0.0 ? juce::jmin(sec, len) : sec);
    }
    void rewind() { seek(loopOn.load() && loopEndSec.load() > loopStartSec.load() ? loopStartSec.load() : 0.0); }

    void setLoop(bool on) { loopOn = on; }
    bool isLooping() const { return loopOn.load(); }
    // end <= start means "the whole track".
    void setLoopRegion(double startSec, double endSec) { loopStartSec = juce::jmax(0.0, startSec); loopEndSec = juce::jmax(0.0, endSec); }
    double getLoopStart() const { return loopStartSec.load(); }
    double getLoopEnd() const { return loopEndSec.load(); }

    double positionSeconds() const { return playPos.load(); }
    // Integrated loudness of the current track (any thread, lock-free; kFloorDb when none).
    float trackLufs() const noexcept { return lufs.load(); }
    double lengthSeconds() const
    {
        auto t = getTrack();
        return t != nullptr && t->rate > 0 ? (double) t->length() / t->rate : 0.0;
    }

    // ---- audio thread ------------------------------------------------------------------------------
    // Writes n samples of the track (or silence) to l / r. Never blocks.
    void render(float* l, float* r, int n) noexcept
    {
        juce::FloatVectorOperations::clear(l, n);
        juce::FloatVectorOperations::clear(r, n);
        const juce::SpinLock::ScopedTryLockType sl(lock);
        if (! sl.isLocked() || current == nullptr || current->audio == nullptr) return;

        const auto& a = *current->audio;
        const juce::int64 len = a.getNumSamples();
        if (len <= 0) return;

        const double seekTo = seekRequest.exchange(-1.0);
        if (seekTo >= 0.0) { pos = juce::jlimit<juce::int64>(0, len - 1, (juce::int64) (seekTo * current->rate)); fadeIn = kFade; }

        if (! playing.load()) { playPos.store((double) pos / current->rate); return; }

        juce::int64 ls = 0, le = len;
        const bool loop = loopOn.load();
        if (loop)
        {
            const auto s = (juce::int64) (loopStartSec.load() * current->rate), e = (juce::int64) (loopEndSec.load() * current->rate);
            if (e > s + 2 * kFade && s >= 0) { ls = juce::jmin(s, len - 1); le = juce::jmin(e, len); }
            if (pos >= le || pos < ls) pos = ls;
        }

        const float* srcL = a.getReadPointer(0);
        const float* srcR = a.getReadPointer(1);
        for (int i = 0; i < n; ++i)
        {
            if (pos >= le)
            {
                if (! loop) { playing = false; pauseRequested = false; pos = 0; break; }
                pos = ls;
            }
            float xl = srcL[pos], xr = srcR[pos];

            // Loop crossfade: the last kFade samples before the loop end blend into the samples just
            // before the loop start, so the wrap is seamless.
            if (loop && le - pos <= kFade)
            {
                const auto back = ls - (le - pos);
                const float g = (float) (le - pos) / (float) kFade;   // 1 -> 0 towards the end
                const float yl = back >= 0 ? srcL[back] : 0.0f, yr = back >= 0 ? srcR[back] : 0.0f;
                xl = xl * g + yl * (1.0f - g);
                xr = xr * g + yr * (1.0f - g);
            }

            float gain = 1.0f;
            if (fadeIn > 0) { gain = 1.0f - (float) fadeIn / (float) kFade; --fadeIn; }
            if (pauseRequested.load())
            {
                if (fadeOut <= 0) fadeOut = kFade;
                gain *= (float) fadeOut / (float) kFade;
                if (--fadeOut <= 0) { playing = false; pauseRequested = false; fadeOut = 0; ++pos; break; }
            }
            l[i] = xl * gain;
            r[i] = xr * gain;
            ++pos;
        }
        playPos.store((double) pos / current->rate);
    }

private:
    mutable juce::SpinLock lock;
    std::shared_ptr<const PlayableTrack> current;
    juce::int64 pos = 0;
    int fadeIn = 0, fadeOut = 0;
    std::atomic<bool> playing { false }, pauseRequested { false }, loopOn { true };
    std::atomic<double> loopStartSec { 0.0 }, loopEndSec { 0.0 }, seekRequest { -1.0 }, playPos { 0.0 };
    std::atomic<float> lufs { kFloorDb };
};

//==============================================================================
// A named part of a test track (e.g. "808 drive" or "sparse vocal intro") with what it is good for.
struct TrackSection
{
    juce::String name, purpose;
    double start = 0.0, end = 0.0;
};

struct TestTrack
{
    juce::String id, name, file, originalPath, added;
    double seconds = 0.0, sampleRate = 0.0;
    int channels = 2;
    float lufsI = kFloorDb, truePeakDb = kFloorDb;
    double loopStart = 0.0, loopEnd = 0.0;
    bool loopOn = true, favorite = false;
    double lastPosition = 0.0;
    std::vector<TrackSection> sections;   // optional: named loop regions inside the song

    juce::File getFile() const { return juce::File(file); }
};

class TestTrackLibrary
{
public:
    static juce::File dir() { auto d = appDataDir().getChildFile("TestTracks"); d.createDirectory(); return d; }
    static juce::File indexFile() { return appDataDir().getChildFile("tracks.json"); }

    const std::vector<TestTrack>& tracks() const { return list; }

    const TestTrack* find(const juce::String& id) const
    {
        for (auto& t : list) if (t.id == id) return &t;
        return nullptr;
    }

    TestTrack* find(const juce::String& id)
    {
        for (auto& t : list) if (t.id == id) return &t;
        return nullptr;
    }

    // A saved track that is (a copy of) this file, matched by its original path or its stored copy.
    const TestTrack* findByFile(const juce::File& f) const
    {
        for (auto& t : list)
            if (t.originalPath.equalsIgnoreCase(f.getFullPathName()) || t.file.equalsIgnoreCase(f.getFullPathName())) return &t;
        return nullptr;
    }

    // Copies `source` into the library folder and records it. Returns the new (or existing) id.
    juce::String add(const juce::File& source, const TrackData* decoded, juce::String& error)
    {
        if (auto* existing = findByFile(source)) return existing->id;
        if (! source.existsAsFile()) { error = "file not found: " + source.getFullPathName(); return {}; }
        TestTrack t;
        t.id = juce::Uuid().toString().substring(0, 12);
        t.name = source.getFileNameWithoutExtension();
        auto dst = dir().getChildFile(juce::File::createLegalFileName(t.name).substring(0, 60) + "-" + t.id + source.getFileExtension());
        if (! source.copyFileTo(dst)) { error = "could not copy " + source.getFileName() + " into " + dir().getFullPathName(); return {}; }
        t.file = dst.getFullPathName();
        t.originalPath = source.getFullPathName();
        t.added = juce::Time::getCurrentTime().toISO8601(true);
        if (decoded != nullptr) updateFromDecoded(t, *decoded);
        list.push_back(t);
        save();
        return t.id;
    }

    static void updateFromDecoded(TestTrack& t, const TrackData& d)
    {
        t.seconds = d.lengthSeconds(); t.sampleRate = d.sourceRate; t.channels = d.sourceChannels;
        t.lufsI = d.lufsI; t.truePeakDb = d.truePeakDb;
    }

    // Removes a track; the library's own copy goes to the recycle bin (the original is never touched).
    void remove(const juce::String& id)
    {
        for (size_t i = 0; i < list.size(); ++i)
            if (list[i].id == id)
            {
                const juce::File f(list[i].file);
                if (f.isAChildOf(dir())) f.moveToTrash();
                list.erase(list.begin() + (long) i);
                save();
                return;
            }
    }

    void rename(const juce::String& id, const juce::String& name)
    {
        if (auto* t = find(id)) { t->name = name.trim().isEmpty() ? t->name : name.trim(); save(); }
    }

    void update(const TestTrack& changed)
    {
        if (auto* t = find(changed.id)) { *t = changed; save(); }
    }

    void load()
    {
        list.clear();
        const auto parsed = juce::JSON::parse(indexFile());
        if (auto* arr = parsed.getProperty("tracks", {}).getArray())
            for (auto& v : *arr)
            {
                TestTrack t;
                t.id = v["id"].toString(); t.name = v["name"].toString(); t.file = v["file"].toString();
                t.originalPath = v["original"].toString(); t.added = v["added"].toString();
                t.seconds = (double) v["seconds"]; t.sampleRate = (double) v["sampleRate"]; t.channels = (int) v["channels"];
                t.lufsI = v.hasProperty("lufsI") ? (float) (double) v["lufsI"] : kFloorDb;
                t.truePeakDb = v.hasProperty("truePeakDb") ? (float) (double) v["truePeakDb"] : kFloorDb;
                t.loopStart = (double) v["loopStart"]; t.loopEnd = (double) v["loopEnd"];
                t.loopOn = v.hasProperty("loopOn") ? (bool) v["loopOn"] : true;
                t.favorite = (bool) v["favorite"]; t.lastPosition = (double) v["lastPosition"];
                if (auto* secs = v["sections"].getArray())
                    for (auto& sv : *secs)
                        t.sections.push_back({ sv["name"].toString(), sv["purpose"].toString(), (double) sv["start"], (double) sv["end"] });
                if (t.id.isNotEmpty() && t.file.isNotEmpty()) list.push_back(t);
            }
    }

    void save() const
    {
        juce::Array<juce::var> arr;
        for (auto& t : list)
        {
            auto* o = new juce::DynamicObject();
            o->setProperty("id", t.id); o->setProperty("name", t.name); o->setProperty("file", t.file);
            o->setProperty("original", t.originalPath); o->setProperty("added", t.added);
            o->setProperty("seconds", t.seconds); o->setProperty("sampleRate", t.sampleRate); o->setProperty("channels", t.channels);
            o->setProperty("lufsI", (double) t.lufsI); o->setProperty("truePeakDb", (double) t.truePeakDb);
            o->setProperty("loopStart", t.loopStart); o->setProperty("loopEnd", t.loopEnd); o->setProperty("loopOn", t.loopOn);
            o->setProperty("favorite", t.favorite); o->setProperty("lastPosition", t.lastPosition);
            if (! t.sections.empty())
            {
                juce::Array<juce::var> secs;
                for (auto& sc : t.sections)
                {
                    auto* so = new juce::DynamicObject();
                    so->setProperty("name", sc.name); so->setProperty("purpose", sc.purpose);
                    so->setProperty("start", sc.start); so->setProperty("end", sc.end);
                    secs.add(juce::var(so));
                }
                o->setProperty("sections", secs);
            }
            arr.add(juce::var(o));
        }
        auto* root = new juce::DynamicObject();
        root->setProperty("schema", "zoro-viewer-test-tracks/1");
        root->setProperty("tracks", arr);
        const auto f = indexFile();
        const auto tmp = f.getSiblingFile(f.getFileName() + ".tmp");
        if (tmp.replaceWithText(juce::JSON::toString(juce::var(root), false))) tmp.moveFileTo(f);
    }

private:
    std::vector<TestTrack> list;
};

//==============================================================================
// What the transport was doing when the viewer closed; restored on the next launch.
struct SessionState
{
    juce::String trackId, trackFile;
    double position = 0.0, loopStart = 0.0, loopEnd = 0.0;
    bool loopOn = true, normalize = false, matchLoudness = false, limiter = true;
    int inputMode = 1, signalType = 3, monitorMode = 0;
    float signalFreq = 1000.0f, inputDb = -18.0f, outputDb = -6.0f, normalizeTarget = -18.0f;
    bool sidechainFeed = true;

    static juce::File file() { return appDataDir().getChildFile("session.json"); }

    void save() const
    {
        auto* o = new juce::DynamicObject();
        o->setProperty("schema", "zoro-viewer-session/1");
        o->setProperty("trackId", trackId); o->setProperty("trackFile", trackFile);
        o->setProperty("position", position); o->setProperty("loopStart", loopStart); o->setProperty("loopEnd", loopEnd);
        o->setProperty("loopOn", loopOn); o->setProperty("normalize", normalize); o->setProperty("normalizeTarget", (double) normalizeTarget);
        o->setProperty("matchLoudness", matchLoudness); o->setProperty("limiter", limiter);
        o->setProperty("inputMode", inputMode); o->setProperty("signalType", signalType); o->setProperty("monitorMode", monitorMode);
        o->setProperty("signalFreq", (double) signalFreq); o->setProperty("inputDb", (double) inputDb); o->setProperty("outputDb", (double) outputDb);
        o->setProperty("sidechainFeed", sidechainFeed);
        file().replaceWithText(juce::JSON::toString(juce::var(o), false));
    }

    bool load()
    {
        const auto v = juce::JSON::parse(file());
        if (! v.isObject()) return false;
        trackId = v["trackId"].toString(); trackFile = v["trackFile"].toString();
        position = (double) v["position"]; loopStart = (double) v["loopStart"]; loopEnd = (double) v["loopEnd"];
        loopOn = v.hasProperty("loopOn") ? (bool) v["loopOn"] : true;
        normalize = (bool) v["normalize"];
        if (v.hasProperty("normalizeTarget")) normalizeTarget = (float) (double) v["normalizeTarget"];
        matchLoudness = (bool) v["matchLoudness"];
        limiter = v.hasProperty("limiter") ? (bool) v["limiter"] : true;
        if (v.hasProperty("inputMode")) inputMode = juce::jlimit(1, 4, (int) v["inputMode"]);
        if (v.hasProperty("signalType")) signalType = juce::jlimit(1, 7, (int) v["signalType"]);
        monitorMode = juce::jlimit(0, 5, (int) v["monitorMode"]);
        if (v.hasProperty("signalFreq")) signalFreq = (float) (double) v["signalFreq"];
        if (v.hasProperty("inputDb")) inputDb = (float) (double) v["inputDb"];
        if (v.hasProperty("outputDb")) outputDb = (float) (double) v["outputDb"];
        sidechainFeed = v.hasProperty("sidechainFeed") ? (bool) v["sidechainFeed"] : true;
        return true;
    }
};
} // namespace zoro
