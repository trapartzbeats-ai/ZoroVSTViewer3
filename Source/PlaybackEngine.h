#pragma once

// Zoro VST Viewer 3 - the session audio engine.
//
// v2.5 built one PlaybackEngine (and one audio device) per plugin window, so loading another plugin
// threw away the device, the transport and the song. In v3 there is ONE PlaybackEngine for the whole
// app. It owns:
//   * the audio device (its settings are saved and restored between launches),
//   * the source: test signals, a test track (TrackPlayer, decoded into memory), live input, MIDI,
//   * the chain graph (ChainHost) the plugins live in,
//   * the output stage: latency-compensated, crossfaded A/B against the dry signal, optional
//     loudness match for that A/B, monitor modes (stereo / mono / side / L / R / swap), output trim,
//     a 0 dBFS monitor safety limiter and the +12 dBFS / NaN safety mute,
//   * the analysis taps (input = source, output = chain) and the recorder tap.
// Changing the plugin only swaps what is inside a chain slot, so the song keeps playing.

#include "Analysis.h"
#include "TrackPlayer.h"
#include "ChainEngine.h"
#include "Shootout.h"
#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_utils/juce_audio_utils.h>
#include <fstream>

namespace zoro
{
enum class InputMode { testSignal = 1, file, liveInput, silence };
enum class MonitorMode { stereo = 0, mono, side, left, right, swap };

inline juce::StringArray monitorModeNames() { return { "Stereo", "Mono", "Side", "Left", "Right", "Swap L/R" }; }

//==============================================================================
class HostSource
{
public:
    HostSource(ChainHost& c, AnalysisEngine& a) : chain(c), analysis(a)
    {
        dryLine.setSize(2, kMaxDryDelay + 1);
        dryLine.clear();
    }

    static constexpr int kMaxDryDelay = 1 << 17;

    // ---- control (message thread) -------------------------------------------
    std::atomic<int>   inputMode { static_cast<int>(InputMode::testSignal) };
    std::atomic<int>   signalType { static_cast<int>(TestSignalType::pink) };
    std::atomic<float> signalFreq { 1000.0f };
    std::atomic<float> inputGainDb { -18.0f };
    std::atomic<float> outputGainDb { -6.0f };
    std::atomic<bool>  sidechainFeed { true };
    std::atomic<bool>  midiPattern { false };
    std::atomic<int>   midiPatternKind { 0 }; // 0: arpeggio; 1: urban drum groove
    std::atomic<bool>  hostBypass { false };       // A/B: hear the dry input (latency aligned)
    std::atomic<bool>  matchLoudness { false };    // A/B: trim the wet path to the input's loudness
    std::atomic<float> matchGainDb { 0.0f };       // set by PlaybackEngine's timer
    std::atomic<bool>  normalizeTrack { false };   // test track: play at normalizeTarget LUFS
    std::atomic<float> normalizeTargetLufs { -18.0f };
    std::atomic<int>   monitorMode { 0 };
    std::atomic<bool>  limiter { true };
    std::atomic<bool>  deviceOutput { true };      // false = analysis only (offline)
    std::atomic<bool>  safetyTripped { false };
    std::atomic<bool>  processorThrew { false };
    std::atomic<bool>  filePlaying { false };      // mirrors player.isPlaying() for the UI
    std::atomic<int>   chainLatency { 0 };

    juce::MidiKeyboardState keyboardState;
    juce::MidiMessageCollector midiCollector;
    TrackPlayer player;

    // Recorder tap (post-gain stereo output). Set / cleared on the message thread.
    void setOutputTap(std::function<void(const juce::AudioBuffer<float>&, int)> fn)
    {
        const juce::SpinLock::ScopedLockType sl(tapLock);
        onOutputBlock = std::move(fn);
    }

    // ---- test track (message thread) -----------------------------------------------------------
    // Synchronous load (CLI and remote control). The GUI uses PlaybackEngine::loadTrackAsync.
    bool loadFile(const juce::File& f, bool /*threaded*/, juce::String& error)
    {
        auto data = trackio::decode(f, error);
        if (data == nullptr) return false;
        auto playable = trackio::makePlayable(data, sampleRate);
        if (playable == nullptr) { error = "resampling failed"; return false; }
        player.setTrack(playable);
        return true;
    }

    void setLooping(bool l) { player.setLoop(l); }
    bool isLooping() const { return player.isLooping(); }
    void startFile() { player.play(); filePlaying = true; }
    void stopFile()  { player.pause(); filePlaying = false; }
    void rewindFile(){ player.rewind(); }
    void seekFile(double sec) { player.seek(sec); }
    double fileTime() const { return player.positionSeconds(); }
    double fileLength() const { return player.lengthSeconds(); }
    bool hasFile() const { return player.hasTrack(); }
    juce::String getFileName() const { auto t = player.getTrack(); return t != nullptr ? t->data->file.getFileName() : juce::String(); }
    float trackLufs() const { return player.trackLufs(); }

    // ---- engine ----------------------------------------------------------------------------------
    void prepare(int samplesPerBlock, double sr)
    {
        sampleRate = sr;
        cap = juce::jmax(64, samplesPerBlock);
        inCopy.setSize(2, cap, false, true, false);
        work.setSize(4, cap, false, true, false);
        outTap.setSize(2, cap, false, true, false);
        dryOut.setSize(2, cap, false, true, false);
        generator.prepare(sr);
        midiCollector.reset(sr);
        patternCounter = 0; patternNote = -1;
        midi.ensureSize(4096);
        chain.prepare(sr, cap);
        {
            const juce::SpinLock::ScopedLockType sl(rackLock);
            if (rack != nullptr) rack->prepare(sr, cap);
        }
        chainLatency = currentLatency();
        analysis.prepare(sr, cap);
        analysis.setLatency(chainLatency.load());
        dryLine.clear(); dryWrite = 0;
        abNow = hostBypass.load() ? 1.0f : 0.0f;
        limGain = 1.0f;
        safetyTripped = false; processorThrew = false;
    }

    void release() { chain.release(); }

    // ---- Blind Shootout: route the source through a rack of contenders instead of the chain ----------
    // Message thread. The rack must outlive its use: call setShootout(nullptr) before destroying it.
    void setShootout(ShootoutRack* r)
    {
        if (r != nullptr) r->prepare(sampleRate, cap);
        {
            const juce::SpinLock::ScopedLockType sl(rackLock);
            rack = r;
        }
        chainLatency = currentLatency();
        analysis.setLatency(chainLatency.load());
    }
    bool hasShootout() const { return rack != nullptr; }
    int currentLatency() const { return rack != nullptr ? rack->getLatency() : chain.totalLatency(); }

    double getSampleRate() const { return sampleRate; }

    // Renders one device block. `dev` holds the device inputs on entry (live input mode) and the
    // outputs on exit.
    void render(juce::AudioBuffer<float>& dev, int start, int numSamples)
    {
        for (int off = 0; off < numSamples; off += cap)
            processChunk(dev, start + off, juce::jmin(cap, numSamples - off));
        filePlaying = player.isPlaying();
    }

private:
    void processChunk(juce::AudioBuffer<float>& dev, int start, int m)
    {
        const auto mode = static_cast<InputMode>(inputMode.load());
        float inGainDb = inputGainDb.load();

        // ---- source -> inCopy ---------------------------------------------------------------------
        inCopy.clear(0, m);
        auto* l = inCopy.getWritePointer(0); auto* r = inCopy.getWritePointer(1);
        if (mode == InputMode::testSignal)
        {
            generator.setType(static_cast<TestSignalType>(signalType.load()));
            generator.setFrequency(signalFreq.load());
            for (int i = 0; i < m; ++i) { const float s = generator.next(); l[i] = s; r[i] = s; }
        }
        else if (mode == InputMode::file)
        {
            player.render(l, r, m);
            const float lufs = player.trackLufs();
            if (normalizeTrack.load() && lufs > -70.0f)
                inGainDb = juce::jlimit(-30.0f, 30.0f, normalizeTargetLufs.load() - lufs);
        }
        else if (mode == InputMode::liveInput)
        {
            const int chans = dev.getNumChannels();
            if (chans > 0)
            {
                inCopy.copyFrom(0, 0, dev, 0, start, m);
                inCopy.copyFrom(1, 0, dev, chans > 1 ? 1 : 0, start, m);
            }
        }
        inCopy.applyGain(0, m, juce::Decibels::decibelsToGain(inGainDb, -100.0f));

        // ---- chain input: main + sidechain feed --------------------------------------------------
        work.clear(0, m);
        work.copyFrom(0, 0, inCopy, 0, 0, m);
        work.copyFrom(1, 0, inCopy, 1, 0, m);
        if (sidechainFeed.load()) { work.copyFrom(2, 0, inCopy, 0, 0, m); work.copyFrom(3, 0, inCopy, 1, 0, m); }

        // ---- midi ----------------------------------------------------------------------------------
        midi.clear();
        midiCollector.removeNextBlockOfMessages(midi, m);
        keyboardState.processNextMidiBuffer(midi, 0, m, true);
        if (midiPattern.load()) addPatternNotes(m);

        // ---- chain ---------------------------------------------------------------------------------
        const auto tp0 = juce::Time::getHighResolutionTicks();
        try
        {
            juce::AudioBuffer<float> view(work.getArrayOfWritePointers(), 4, m);
            bool viaRack = false;
            {
                const juce::SpinLock::ScopedTryLockType sl(rackLock);
                if (sl.isLocked() && rack != nullptr) { rack->process(view, midi); viaRack = true; }
            }
            if (! viaRack) chain.process(view, midi);
        }
        catch (...) { processorThrew = true; work.clear(0, m); }
        const double procSec = juce::Time::highResolutionTicksToSeconds(juce::Time::getHighResolutionTicks() - tp0);

        if (auto* p = chain.probedSlot(); p != nullptr && rack == nullptr && p->getProbeTapSamples() == m)
        {
            work.copyFrom(0, 0, p->getProbeTap(), 0, 0, m);
            work.copyFrom(1, 0, p->getProbeTap(), 1, 0, m);
        }

        // ---- A/B against the latency-aligned dry signal ----------------------------------------------
        delayDry(m);   // inCopy -> dryOut (delayed by the chain latency)
        const float abTarget = hostBypass.load() ? 1.0f : 0.0f;
        const float wetMatch = matchLoudness.load() ? juce::Decibels::decibelsToGain(matchGainDb.load()) : 1.0f;
        const float abStep = 1.0f / juce::jmax(16.0f, (float) (sampleRate * 0.015));
        auto* wl = work.getWritePointer(0); auto* wr = work.getWritePointer(1);
        const auto* dl = dryOut.getReadPointer(0); const auto* dr = dryOut.getReadPointer(1);
        for (int i = 0; i < m; ++i)
        {
            if (abNow < abTarget) abNow = juce::jmin(abTarget, abNow + abStep);
            else if (abNow > abTarget) abNow = juce::jmax(abTarget, abNow - abStep);
            wl[i] = wl[i] * (1.0f - abNow) * wetMatch + dl[i] * abNow;
            wr[i] = wr[i] * (1.0f - abNow) * wetMatch + dr[i] * abNow;
        }

        // ---- analysis tap: what goes in vs what comes out (before monitoring and output trim) -------
        {
            juce::AudioBuffer<float> inView(inCopy.getArrayOfWritePointers(), 2, m);
            juce::AudioBuffer<float> outView(work.getArrayOfWritePointers(), 2, m);
            analysis.pushBlock(inView, outView, m, procSec, static_cast<double>(m) / sampleRate);
        }

        // ---- monitor stage ----------------------------------------------------------------------------
        const float outGain = juce::Decibels::decibelsToGain(outputGainDb.load(), -100.0f);
        outTap.copyFrom(0, 0, work, 0, 0, m);
        outTap.copyFrom(1, 0, work, 1, 0, m);
        applyMonitorMode(m);
        outTap.applyGain(0, m, outGain);

        bool bad = false;
        for (int c = 0; c < 2 && ! bad; ++c)
        {
            auto* p = outTap.getReadPointer(c);
            for (int i = 0; i < m; ++i)
                if (! std::isfinite(p[i]) || std::fabs(p[i]) > 4.0f) { bad = true; break; }
        }
        if (bad) { outTap.clear(0, m); safetyTripped = true; }
        else if (limiter.load()) applyLimiter(m);

        {
            const juce::SpinLock::ScopedTryLockType sl(tapLock);
            if (sl.isLocked() && onOutputBlock) onOutputBlock(outTap, m);
        }

        if (deviceOutput.load())
        {
            for (int c = 0; c < dev.getNumChannels(); ++c)
            {
                if (c < 2) dev.copyFrom(c, start, outTap, c, 0, m);
                else dev.clear(c, start, m);
            }
        }
    }

    // inCopy -> dryOut, delayed by the chain latency so A/B compares time-aligned signals.
    void delayDry(int m)
    {
        const int lat = juce::jlimit(0, kMaxDryDelay - 1, chainLatency.load());
        const int size = dryLine.getNumSamples();
        for (int c = 0; c < 2; ++c)
        {
            auto* line = dryLine.getWritePointer(c);
            const auto* in = inCopy.getReadPointer(c);
            auto* out = dryOut.getWritePointer(c);
            int w = dryWrite;
            for (int i = 0; i < m; ++i)
            {
                line[w] = in[i];
                int rd = w - lat; if (rd < 0) rd += size;
                out[i] = line[rd];
                if (++w >= size) w = 0;
            }
        }
        dryWrite = (dryWrite + m) % size;
    }

    void applyMonitorMode(int m)
    {
        auto* l = outTap.getWritePointer(0); auto* r = outTap.getWritePointer(1);
        switch (static_cast<MonitorMode>(monitorMode.load()))
        {
            case MonitorMode::stereo: break;
            case MonitorMode::mono:  for (int i = 0; i < m; ++i) { const float v = 0.5f * (l[i] + r[i]); l[i] = r[i] = v; } break;
            case MonitorMode::side:  for (int i = 0; i < m; ++i) { const float v = 0.5f * (l[i] - r[i]); l[i] = v; r[i] = -v; } break;
            case MonitorMode::left:  for (int i = 0; i < m; ++i) r[i] = l[i]; break;
            case MonitorMode::right: for (int i = 0; i < m; ++i) l[i] = r[i]; break;
            case MonitorMode::swap:  for (int i = 0; i < m; ++i) std::swap(l[i], r[i]); break;
        }
    }

    // Monitor-only safety limiter: instant attack at 0 dBFS, ~80 ms release. The analysis taps are
    // upstream of it, so meters and reports still show the plugin's real output.
    void applyLimiter(int m)
    {
        auto* l = outTap.getWritePointer(0); auto* r = outTap.getWritePointer(1);
        const float rel = 1.0f - std::exp(-1.0f / (float) (0.08 * sampleRate));
        for (int i = 0; i < m; ++i)
        {
            const float pk = juce::jmax(std::abs(l[i]), std::abs(r[i]));
            const float need = pk > 0.999f ? 0.999f / pk : 1.0f;
            limGain = need < limGain ? need : limGain + (1.0f - limGain) * rel;
            l[i] *= limGain; r[i] *= limGain;
        }
    }

    void addPatternNotes(int m)
    {
        if (midiPatternKind.load() == 1)
        {
            const auto step = static_cast<juce::int64>(sampleRate * 0.125); // 16ths @ 120 BPM
            for (int i = 0; i < m; ++i, ++patternCounter)
                if (patternCounter % step == 0)
                {
                    const int beat = static_cast<int>((patternCounter / step) % 16);
                    auto hit = [&](int note, int velocity) { midi.addEvent(juce::MidiMessage::noteOn(1, note, static_cast<juce::uint8>(velocity)), i); };
                    if (beat % 4 == 0) hit(36, 127); // kick
                    if (beat == 4 || beat == 12) { hit(38, 115); hit(39, 105); } // snare / clap
                    if (beat % 2 == 0) hit(40, beat % 4 == 0 ? 100 : 82); // closed hat
                    if (beat == 3 || beat == 11) hit(42, 105); // percussion
                    if (beat == 0 || beat == 8) hit(37, 110); // 808
                }
            return;
        }
        static constexpr int notes[] = { 48, 52, 55, 60, 55, 52 };
        const auto step = static_cast<juce::int64>(sampleRate * 0.25); // 8ths @ 120 BPM
        for (int i = 0; i < m; ++i, ++patternCounter)
        {
            const auto inStep = patternCounter % step;
            if (inStep == 0)
            {
                if (patternNote >= 0) midi.addEvent(juce::MidiMessage::noteOff(1, patternNote), i);
                patternNote = notes[(patternCounter / step) % 6];
                midi.addEvent(juce::MidiMessage::noteOn(1, patternNote, 0.8f), i);
            }
            else if (inStep == step * 3 / 4 && patternNote >= 0)
            {
                midi.addEvent(juce::MidiMessage::noteOff(1, patternNote), i);
                patternNote = -1;
            }
        }
    }

    ChainHost& chain;
    AnalysisEngine& analysis;
    TestSignalGenerator generator;
    juce::AudioBuffer<float> inCopy, work, outTap, dryLine, dryOut;
    int dryWrite = 0;
    juce::MidiBuffer midi;
    double sampleRate = 44100.0;
    int cap = 512;
    float abNow = 0.0f, limGain = 1.0f;
    juce::int64 patternCounter = 0; int patternNote = -1;
    juce::SpinLock tapLock, rackLock;
    ShootoutRack* rack = nullptr;
    std::function<void(const juce::AudioBuffer<float>&, int)> onOutputBlock;

    friend class PlaybackEngine;
};

//==============================================================================
// The app-level engine: one device, one source, one chain.
class PlaybackEngine final : public juce::AudioIODeviceCallback,
                             private juce::ChangeListener,
                             private juce::Timer
{
public:
    PlaybackEngine() : source(chain, analysis)
    {
        chain.onChanged = [this]
        {
            source.chainLatency = source.currentLatency();
            analysis.setLatency(source.currentLatency());
            if (onChainChanged) onChainChanged();
        };
        startTimerHz(30);
    }

    ~PlaybackEngine() override
    {
        *aliveFlag = false;
        stopTimer();
        stop();
        loaderPool.removeAllJobs(true, 4000);
        deviceManager.removeChangeListener(this);
    }

    AnalysisEngine analysis;
    ChainHost chain;
    HostSource source;
    juce::AudioDeviceManager deviceManager;

    std::function<void()> onChainChanged;                  // message thread
    std::function<void(const juce::String&)> onTrackLoaded; // message thread; error text or empty

    bool isRunning() const { return running; }

    // Opens the audio device (restoring the last device settings) without starting playback.
    juce::String initialiseDevice()
    {
        if (deviceInitialised) return {};
        deviceInitialised = true;
        std::unique_ptr<juce::XmlElement> saved = juce::XmlDocument::parse(deviceStateFile());
        auto err = deviceManager.initialise(2, 2, saved.get(), true);
        if (err.isNotEmpty() && deviceManager.getCurrentAudioDevice() == nullptr)
            err = deviceManager.initialiseWithDefaultDevices(2, 2);
        deviceManager.addChangeListener(this);
        if (deviceManager.getCurrentAudioDevice() == nullptr) return err.isNotEmpty() ? err : juce::String("No audio output device available");
        return {};
    }

    juce::String start()
    {
        if (running) return {};
        const auto err = initialiseDevice();
        if (deviceManager.getCurrentAudioDevice() == nullptr) return err.isNotEmpty() ? err : juce::String("No audio output device available");
        for (auto& m : juce::MidiInput::getAvailableDevices())
        {
            deviceManager.setMidiInputDeviceEnabled(m.identifier, true);
            deviceManager.addMidiInputDeviceCallback(m.identifier, &source.midiCollector);
        }
        deviceManager.addAudioCallback(this);
        running = true;
        return {};
    }

    void stop()
    {
        if (! running) return;
        deviceManager.removeAudioCallback(this);
        for (auto& m : juce::MidiInput::getAvailableDevices())
            deviceManager.removeMidiInputDeviceCallback(m.identifier, &source.midiCollector);
        running = false;
    }

    int getXRuns() const { return deviceManager.getXRunCount(); }
    double getDeviceRate() const { return currentRate; }

    // Decodes a file on a background thread and installs it as the test track (keeping the transport).
    void loadTrackAsync(const juce::File& f, double startAtSeconds = 0.0, bool autoPlay = false)
    {
        auto alive = aliveFlag;
        const double rate = currentRate > 0 ? currentRate : 0.0;
        ++loadsPending;
        loadingName = f.getFileNameWithoutExtension();
        loaderPool.addJob([this, alive, f, rate, startAtSeconds, autoPlay]
        {
            juce::String err;
            auto data = trackio::decode(f, err);
            std::shared_ptr<PlayableTrack> playable = data != nullptr ? trackio::makePlayable(data, rate) : nullptr;
            juce::MessageManager::callAsync([this, alive, playable, data, err, startAtSeconds, autoPlay]
            {
                if (! *alive) return;
                loadsPending = juce::jmax(0, loadsPending - 1);
                lastTrackError = playable != nullptr ? juce::String() : (err.isNotEmpty() ? err : juce::String("could not load track"));
                if (playable != nullptr)
                {
                    lastDecoded = data;
                    source.player.setTrack(playable);
                    if (startAtSeconds > 0.0) source.player.seek(startAtSeconds);
                    source.inputMode = static_cast<int>(InputMode::file);
                    if (autoPlay) source.startFile();
                }
                if (onTrackLoaded) onTrackLoaded(playable != nullptr ? juce::String() : (err.isNotEmpty() ? err : juce::String("could not load track")));
            });
        });
    }

    std::shared_ptr<const TrackData> getLoadedTrackData() const { auto t = source.player.getTrack(); return t != nullptr ? t->data : nullptr; }
    // For views that poll (transport bar): is a track decoding, which one, and what went wrong last.
    bool isLoadingTrack() const { return loadsPending > 0; }
    juce::String getLoadingName() const { return loadingName; }
    juce::String getLastTrackError() const { return lastTrackError; }
    void clearLastTrackError() { lastTrackError = {}; }

    RunInfo describe(const juce::String& name, const juce::String& path, const juce::String& ver) const
    {
        RunInfo r;
        r.pluginName = name; r.pluginPath = path; r.viewerVersion = ver;
        const auto mode = static_cast<InputMode>(source.inputMode.load());
        r.source = mode == InputMode::testSignal ? "test-signal" : mode == InputMode::file ? "file"
                 : mode == InputMode::liveInput ? "live-input" : "silence";
        r.signal = testSignalId(static_cast<TestSignalType>(source.signalType.load()));
        r.fileName = source.getFileName();
        r.signalFreq = source.signalFreq.load();
        r.inputGainDb = source.inputGainDb.load(); r.outputGainDb = source.outputGainDb.load();
        r.midiPattern = source.midiPattern.load(); r.midiPatternKind = source.midiPatternKind.load(); r.sidechainFeed = source.sidechainFeed.load();
        r.hostBypass = source.hostBypass.load();
        r.sampleRate = analysis.getSampleRate();
        r.blockSize = analysis.getSnapshot().blockSize;
        r.xruns = running ? getXRuns() : 0;
        r.safetyTripped = source.safetyTripped.load(); r.processorThrew = source.processorThrew.load();
        return r;
    }

    // Synchronous, device-free render: used by --play-render and tests.
    void renderOffline(double seconds, double sr, int block)
    {
        const bool wasRunning = running;
        stop();
        source.deviceOutput = false;
        source.prepare(block, sr);
        if (static_cast<InputMode>(source.inputMode.load()) == InputMode::file && source.hasFile())
        {
            // the device rate is the render rate: make sure the track matches it
            if (auto t = source.player.getTrack(); t != nullptr && std::abs(t->rate - sr) > 0.5)
                source.player.setTrack(trackio::makePlayable(t->data, sr));
            source.player.seek(0.0);
            source.startFile();
        }
        juce::AudioBuffer<float> dev(2, block);
        const juce::int64 total = static_cast<juce::int64>(seconds * sr);
        juce::int64 done = 0, sinceSpec = 0;
        while (done < total)
        {
            const int n = static_cast<int>(juce::jmin<juce::int64>(block, total - done));
            dev.clear();
            source.render(dev, 0, n);
            done += n; sinceSpec += n;
            if (sinceSpec >= 2048) { analysis.updateSpectrum(); sinceSpec = 0; }
        }
        analysis.updateSpectrum();
        source.deviceOutput = true;
        if (wasRunning) start();
    }

    //---------------------------------------------------------------------------- AudioIODeviceCallback
    void audioDeviceAboutToStart(juce::AudioIODevice* device) override
    {
        currentRate = device->getCurrentSampleRate();
        const int block = device->getCurrentBufferSizeSamples();
        source.prepare(block, currentRate);
        devBuffer.setSize(juce::jmax(2, device->getActiveOutputChannels().countNumberOfSetBits(),
                                     device->getActiveInputChannels().countNumberOfSetBits()), juce::jmax(block, 64), false, true, false);
        // A test track decoded for another rate is resampled in the background.
        if (auto t = source.player.getTrack(); t != nullptr && std::abs(t->rate - currentRate) > 0.5)
        {
            auto alive = aliveFlag; auto data = t->data; const double rate = currentRate;
            loaderPool.addJob([this, alive, data, rate]
            {
                auto p = trackio::makePlayable(data, rate);
                juce::MessageManager::callAsync([this, alive, p] { if (*alive && p != nullptr) source.player.setTrack(p); });
            });
        }
    }

    void audioDeviceStopped() override {}

    void audioDeviceIOCallbackWithContext(const float* const* inputs, int numIn, float* const* outputs, int numOut,
                                          int numSamples, const juce::AudioIODeviceCallbackContext&) override
    {
        if (numSamples > devBuffer.getNumSamples() || juce::jmax(numIn, numOut) > devBuffer.getNumChannels())
        {
            for (int c = 0; c < numOut; ++c) if (outputs[c] != nullptr) juce::FloatVectorOperations::clear(outputs[c], numSamples);
            return;
        }
        const int ch = juce::jmax(2, numIn, numOut);
        juce::AudioBuffer<float> io(devBuffer.getArrayOfWritePointers(), ch, numSamples);
        io.clear();
        for (int c = 0; c < numIn && c < ch; ++c) if (inputs[c] != nullptr) io.copyFrom(c, 0, inputs[c], numSamples);
        source.render(io, 0, numSamples);
        for (int c = 0; c < numOut; ++c)
            if (outputs[c] != nullptr) juce::FloatVectorOperations::copy(outputs[c], io.getReadPointer(c < ch ? c : 0), numSamples);
    }

private:
    static juce::File deviceStateFile() { return appDataDir().getChildFile("audio-device.xml"); }

    void changeListenerCallback(juce::ChangeBroadcaster*) override
    {
        if (auto xml = deviceManager.createStateXml()) xml->writeTo(deviceStateFile());
    }

    // 30 Hz: the one place the spectrum / spectrogram advance; the loudness-match estimate.
    void timerCallback() override
    {
        if (! running) return;
        analysis.updateSpectrum();
        if (source.matchLoudness.load())
        {
            const auto s = analysis.getSnapshot();
            // measured output is pre-match, so the correction is input minus output loudness
            if (s.in.lufsS > -60.0f && s.out.lufsS > -60.0f && source.hostBypass.load() == false)
            {
                const float want = juce::jlimit(-24.0f, 24.0f, s.in.lufsS - s.out.lufsS);
                const float now = source.matchGainDb.load();
                source.matchGainDb = now + (want - now) * 0.05f;
            }
        }
    }

    juce::ThreadPool loaderPool { juce::ThreadPoolOptions{}.withThreadName("Viewer track loader").withNumberOfThreads(1) };
    std::shared_ptr<bool> aliveFlag = std::make_shared<bool>(true);
    std::shared_ptr<const TrackData> lastDecoded;
    int loadsPending = 0;
    juce::String loadingName, lastTrackError;
    juce::AudioBuffer<float> devBuffer;
    double currentRate = 0.0;
    bool running = false, deviceInitialised = false;
};
} // namespace zoro
