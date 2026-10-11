#pragma once

// Zoro VST Viewer 3 - the chain graph (node system engine).
//
// PluginSlot : one node on the canvas. It wraps a hosted plugin (VST3 or JSFX) as a fixed
//              stereo-in + stereo-sidechain-in / stereo-out processor, so loading another plugin
//              into it never changes the graph's wiring. On top of the plugin it adds:
//                * a crash / NaN / blow-up guard,
//                * a crossfaded bypass whose dry path is delayed by the plugin's latency (no comb
//                  filtering or timing jump when you toggle it),
//                * wet/dry, output gain and mute (all ramped),
//                * CPU timing and peak metering,
//                * an RMT Node core (LUFS / true-peak meters, trim, mono, and the optional RMT link,
//                  so the node shows up in an RMT Master like any linked Zoro plugin).
//              While a legacy tool (diagnosis, audits, runtime proof) drives the plugin directly
//              on the message thread, the slot is put into "external use" and passes audio through.
// ChainHost  : the juce::AudioProcessorGraph (automatic delay compensation, parallel paths are
//              summed) plus helpers for the canvas: add / remove / wire nodes, focus, and save /
//              load the whole chain (plugins + their state) as .zchain JSON.

#include "Analysis.h"
#include <juce_audio_processors/juce_audio_processors.h>
#include <functional>
#include <map>

#ifndef ZORO_VIEWER_RMT
 #define ZORO_VIEWER_RMT 0
#endif
#if ZORO_VIEWER_RMT
 #include <RMTNode/NodeCore.h>
 #include <RMTNode/link/NodeLinkService.h>
#endif

namespace zoro
{
//==============================================================================
class PluginSlot final : public juce::AudioProcessor
{
public:
    PluginSlot()
        : juce::AudioProcessor(BusesProperties()
                                   .withInput("Input", juce::AudioChannelSet::stereo(), true)
                                   .withInput("Sidechain", juce::AudioChannelSet::stereo(), true)
                                   .withOutput("Output", juce::AudioChannelSet::stereo(), true))
    {
        dryDelay.setSize(2, kMaxDelay + 1);
        dryDelay.clear();
       #if ZORO_VIEWER_RMT
        rmt.setName("Viewer node");
        rmt.setHostName("Zoro VST Viewer");
       #endif
    }

    ~PluginSlot() override
    {
       #if ZORO_VIEWER_RMT
        setLinked(false);
       #endif
    }

    static constexpr int kMaxDelay = 1 << 16;   // dry-path latency alignment limit (~1.4 s at 48 kHz)

    //---------------------------------------------------------------------------- message thread
    // Installs a plugin (or nullptr to empty the slot). Returns the previous plugin so the caller can
    // release it after its editor is gone. The new plugin is prepared before it goes live.
    std::shared_ptr<juce::AudioProcessor> setPlugin(std::shared_ptr<juce::AudioProcessor> p, const juce::String& name, const juce::String& path, int descIndex = 0)
    {
        if (p != nullptr && prepared)
        {
            p->setRateAndBufferSizeDetails(sampleRate, blockSize);
            p->prepareToPlay(sampleRate, blockSize);
        }
        std::shared_ptr<juce::AudioProcessor> old;
        {
            const juce::ScopedLock sl(pluginLock);
            old = std::move(plugin);
            plugin = std::move(p);
            pluginName = plugin != nullptr ? name : juce::String();
            pluginPath = plugin != nullptr ? path : juce::String();
            descriptionIndex = descIndex;
            externalDepth = 0;
            sizeScratch();
            latency = plugin != nullptr ? juce::jlimit(0, kMaxDelay, plugin->getLatencySamples()) : 0;
            dryDelay.clear(); delayWrite = 0;
            threw = false; nonFinite = 0; blowups = 0;
        }
        setLatencySamples(latency);
       #if ZORO_VIEWER_RMT
        rmt.setName((pluginName.isNotEmpty() ? pluginName : juce::String("Empty node")).toStdString());
       #endif
        return old;
    }

    std::shared_ptr<juce::AudioProcessor> getPlugin() const { const juce::ScopedLock sl(pluginLock); return plugin; }
    juce::String getPluginName() const { return pluginName; }
    juce::String getPluginPath() const { return pluginPath; }
    int getDescriptionIndex() const { return descriptionIndex; }
    bool isEmpty() const { return getPlugin() == nullptr; }

    // A legacy tool is about to call prepareToPlay / processBlock on the plugin from the message thread.
    // Blocks until the audio thread has left the plugin; afterwards the slot passes audio through.
    void beginExternalUse()
    {
        const juce::ScopedLock sl(pluginLock);
        ++externalDepth;
    }

    // The tool is done: re-prepare the plugin at the live rate and hand it back to the audio thread.
    void endExternalUse()
    {
        const juce::ScopedLock sl(pluginLock);
        if (externalDepth <= 0) return;
        if (--externalDepth == 0 && plugin != nullptr && prepared)
        {
            plugin->setRateAndBufferSizeDetails(sampleRate, blockSize);
            plugin->prepareToPlay(sampleRate, blockSize);
            sizeScratch();
        }
    }

    bool isInExternalUse() const { const juce::ScopedLock sl(pluginLock); return externalDepth > 0; }

    // Re-reads the plugin's latency (plugins may change it at runtime). True if it changed; the owner
    // then rebuilds the graph so delay compensation follows.
    bool refreshLatency()
    {
        int now = 0;
        {
            const juce::ScopedLock sl(pluginLock);
            now = plugin != nullptr && externalDepth == 0 ? juce::jlimit(0, kMaxDelay, plugin->getLatencySamples()) : latency;
            if (now == latency) return false;
            latency = now;
            dryDelay.clear(); delayWrite = 0;
        }
        setLatencySamples(now);
        return true;
    }

    // Live controls (any thread).
    std::atomic<bool> bypass { false }, mute { false }, probe { false };
    std::atomic<float> wet { 1.0f }, gainDb { 0.0f };

    // Live readings (any thread).
    float takePeakDb() { return toDb(peakHold.exchange(0.0f)); }
    float cpuPercent() const { return cpuPct.load(); }
    bool hasThrown() const { return threw.load(); }
    juce::uint64 nonFiniteCount() const { return nonFinite.load(); }
    int blowupCount() const { return blowups.load(); }
    int getPluginLatency() const { return latency; }

    // Copy of the slot's last output block (for "listen to this node"). Audio thread writes, the
    // engine's audio thread reads after the graph has run; same thread, so no locking needed.
    const juce::AudioBuffer<float>& getProbeTap() const { return tap; }
    int getProbeTapSamples() const { return tapSamples; }

   #if ZORO_VIEWER_RMT
    rmt::node::NodeCore& rmtCore() { return rmt; }
    void setLinked(bool on)
    {
        if (on == linked) return;
        linked = on;
        if (on) rmt::link::NodeLinkService::add(&rmt);
        else    rmt::link::NodeLinkService::remove(&rmt);
    }
    bool isLinked() const { return linked; }
   #endif

    //---------------------------------------------------------------------------- AudioProcessor
    const juce::String getName() const override { return "Viewer slot"; }

    bool isBusesLayoutSupported(const BusesLayout& layouts) const override
    {
        return layouts.getMainInputChannelSet() == juce::AudioChannelSet::stereo()
            && layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
    }

    void prepareToPlay(double sr, int block) override
    {
        const juce::ScopedLock sl(pluginLock);
        sampleRate = sr; blockSize = juce::jmax(1, block);
        prepared = true;
        if (plugin != nullptr && externalDepth == 0)
        {
            plugin->setRateAndBufferSizeDetails(sampleRate, blockSize);
            plugin->prepareToPlay(sampleRate, blockSize);
        }
        sizeScratch();
        tap.setSize(2, blockSize, false, true, false);
        dry.setSize(2, blockSize, false, true, false);
        dryDelay.clear(); delayWrite = 0;
        rampLen = juce::jmax(16, (int) (sampleRate * 0.012));
       #if ZORO_VIEWER_RMT
        rmt.prepare(sampleRate, blockSize, 2);
       #endif
    }

    void releaseResources() override {}

    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override
    {
        const int n = buffer.getNumSamples();
        if (n <= 0 || buffer.getNumChannels() < 2) return;
        if (n > dry.getNumSamples()) { buffer.clear(); return; }   // never allocate on the audio thread

        const auto t0 = juce::Time::getHighResolutionTicks();
        dry.copyFrom(0, 0, buffer, 0, 0, n);
        dry.copyFrom(1, 0, buffer, 1, 0, n);

        const juce::ScopedTryLock sl(pluginLock);
        const bool live = sl.isLocked() && plugin != nullptr && externalDepth == 0;
        if (sl.isLocked()) delayDry(n);   // dry -> latency-aligned dry

        if (live)
        {
            auto& p = *plugin;
            const int mainIn = p.getMainBusNumInputChannels(), totalIn = p.getTotalNumInputChannels();
            const int mainOut = p.getMainBusNumOutputChannels();
            const int pch = juce::jmax(totalIn, p.getTotalNumOutputChannels(), 1);
            if (pch > scratch.getNumChannels() || n > scratch.getNumSamples()) { passthrough(buffer, n); return; }

            scratch.clear(0, n);
            if (mainIn == 1)
            {
                scratch.addFrom(0, 0, buffer, 0, 0, n, 0.5f);   // scratch was cleared above
                scratch.addFrom(0, 0, buffer, 1, 0, n, 0.5f);
            }
            else
                for (int c = 0; c < mainIn; ++c) scratch.copyFrom(c, 0, buffer, c % 2, 0, n);
            for (int c = mainIn; c < totalIn; ++c) scratch.copyFrom(c, 0, buffer, 2 + ((c - mainIn) % 2), 0, n);

            try
            {
                juce::AudioBuffer<float> view(scratch.getArrayOfWritePointers(), pch, n);
                p.processBlock(view, midi);
            }
            catch (...) { threw = true; scratch.clear(0, n); }

            if (mainOut <= 0)
            {   // analyser-style plugin with no audio output: let the signal through
                buffer.copyFrom(0, 0, dry, 0, 0, n); buffer.copyFrom(1, 0, dry, 1, 0, n);
            }
            else
            {
                buffer.copyFrom(0, 0, scratch, 0, 0, n);
                buffer.copyFrom(1, 0, scratch, mainOut > 1 ? 1 : 0, 0, n);
            }

            // guard: non-finite samples are zeroed; a blow-up (> +36 dBFS) silences the block
            bool blown = false;
            for (int c = 0; c < 2; ++c)
            {
                auto* d = buffer.getWritePointer(c);
                for (int i = 0; i < n; ++i)
                {
                    if (! std::isfinite(d[i])) { d[i] = 0.0f; ++nonFinite; }
                    else if (std::abs(d[i]) > 64.0f) blown = true;
                }
            }
            if (blown) { ++blowups; buffer.clear(0, 0, n); buffer.clear(1, 0, n); }
        }
        else if (sl.isLocked())
        {
            buffer.copyFrom(0, 0, dry, 0, 0, n); buffer.copyFrom(1, 0, dry, 1, 0, n);
        }
        // else: the slot is being swapped this instant; the input passes through untouched.

        // wet/dry + bypass crossfade, gain, mute (per-sample ramps)
        const float wetTarget = bypass.load() ? 0.0f : juce::jlimit(0.0f, 1.0f, wet.load());
        const float gainTarget = mute.load() ? 0.0f : juce::Decibels::decibelsToGain(juce::jlimit(-60.0f, 24.0f, gainDb.load()), -60.0f);
        const float wStep = (wetTarget - wetNow) / (float) rampLen, gStep = (gainTarget - gainNow) / (float) rampLen;
        auto* l = buffer.getWritePointer(0); auto* r = buffer.getWritePointer(1);
        const auto* dl = dry.getReadPointer(0); const auto* dr = dry.getReadPointer(1);
        float pk = 0.0f;
        for (int i = 0; i < n; ++i)
        {
            if (wetNow != wetTarget) { wetNow += wStep; if ((wStep > 0 && wetNow > wetTarget) || (wStep < 0 && wetNow < wetTarget)) wetNow = wetTarget; }
            if (gainNow != gainTarget) { gainNow += gStep; if ((gStep > 0 && gainNow > gainTarget) || (gStep < 0 && gainNow < gainTarget)) gainNow = gainTarget; }
            l[i] = (l[i] * wetNow + dl[i] * (1.0f - wetNow)) * gainNow;
            r[i] = (r[i] * wetNow + dr[i] * (1.0f - wetNow)) * gainNow;
            pk = juce::jmax(pk, std::abs(l[i]), std::abs(r[i]));
        }

       #if ZORO_VIEWER_RMT
        rmt.processInPlace(buffer.getArrayOfWritePointers(), 2, n);
       #endif

        for (int c = 2; c < buffer.getNumChannels(); ++c) buffer.clear(c, 0, n);
        if (probe.load() && n <= tap.getNumSamples())
        {
            tap.copyFrom(0, 0, buffer, 0, 0, n); tap.copyFrom(1, 0, buffer, 1, 0, n);
            tapSamples = n;
        }

        float prev = peakHold.load();
        while (pk > prev && ! peakHold.compare_exchange_weak(prev, pk)) {}
        const double sec = juce::Time::highResolutionTicksToSeconds(juce::Time::getHighResolutionTicks() - t0);
        const float pct = (float) (100.0 * sec * sampleRate / juce::jmax(1, n));
        cpuPct.store(cpuPct.load() * 0.9f + pct * 0.1f);
    }

    double getTailLengthSeconds() const override { auto p = getPlugin(); return p != nullptr ? p->getTailLengthSeconds() : 0.0; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}
    void getStateInformation(juce::MemoryBlock&) override {}
    void setStateInformation(const void*, int) override {}

private:
    // Called with pluginLock held: sizes the plugin work buffer (message thread only).
    void sizeScratch()
    {
        int ch = 4;
        if (plugin != nullptr) ch = juce::jmax(ch, plugin->getTotalNumInputChannels(), plugin->getTotalNumOutputChannels());
        scratch.setSize(ch, juce::jmax(blockSize, 64), false, true, false);
    }

    // Pushes the dry block through a delay of `latency` samples (in place in `dry`).
    void delayDry(int n) noexcept
    {
        if (latency <= 0) return;
        const int size = dryDelay.getNumSamples();
        for (int c = 0; c < 2; ++c)
        {
            auto* line = dryDelay.getWritePointer(c);
            auto* d = dry.getWritePointer(c);
            int w = delayWrite;
            for (int i = 0; i < n; ++i)
            {
                line[w] = d[i];
                int rd = w - latency; if (rd < 0) rd += size;
                d[i] = line[rd];
                if (++w >= size) w = 0;
            }
        }
        delayWrite = (delayWrite + n) % size;
    }

    void passthrough(juce::AudioBuffer<float>& buffer, int n)
    {
        buffer.copyFrom(0, 0, dry, 0, 0, n); buffer.copyFrom(1, 0, dry, 1, 0, n);
    }

    juce::CriticalSection pluginLock;
    std::shared_ptr<juce::AudioProcessor> plugin;
    juce::String pluginName, pluginPath;
    int descriptionIndex = 0;
    int externalDepth = 0;
    bool prepared = false;
    double sampleRate = 44100.0;
    int blockSize = 512, latency = 0, rampLen = 512;
    juce::AudioBuffer<float> scratch, dry, dryDelay, tap;
    int delayWrite = 0, tapSamples = 0;
    float wetNow = 1.0f, gainNow = 1.0f;
    std::atomic<float> peakHold { 0.0f }, cpuPct { 0.0f };
    std::atomic<bool> threw { false };
    std::atomic<juce::uint64> nonFinite { 0 };
    std::atomic<int> blowups { 0 };
   #if ZORO_VIEWER_RMT
    rmt::node::NodeCore rmt;
    bool linked = false;
   #endif
};

//==============================================================================
class ChainHost final : private juce::Timer
{
public:
    using Graph = juce::AudioProcessorGraph;
    using NodeID = Graph::NodeID;
    using PluginFactory = std::function<std::shared_ptr<juce::AudioProcessor>(const juce::String& path, int descIndex, juce::String& nameOut, juce::String& error)>;

    struct Wire { NodeID from, to; bool sidechain = false; };

    ChainHost()
    {
        graph.setPlayConfigDetails(4, 2, 44100.0, 512);
        audioIn = graph.addNode(std::make_unique<Graph::AudioGraphIOProcessor>(Graph::AudioGraphIOProcessor::audioInputNode))->nodeID;
        audioOut = graph.addNode(std::make_unique<Graph::AudioGraphIOProcessor>(Graph::AudioGraphIOProcessor::audioOutputNode))->nodeID;
        midiIn = graph.addNode(std::make_unique<Graph::AudioGraphIOProcessor>(Graph::AudioGraphIOProcessor::midiInputNode))->nodeID;
        setPosition(audioIn, { 60.0f, 200.0f });
        setPosition(audioOut, { 600.0f, 200.0f });
        setPosition(midiIn, { 60.0f, 320.0f });
        resetToSingleSlot();
        startTimerHz(4);
    }

    ~ChainHost() override { stopTimer(); }

    Graph graph;
    NodeID audioIn, audioOut, midiIn;

    std::function<void()> onChanged;   // topology / focus changed (message thread)

    //---------------------------------------------------------------------------- audio thread
    void prepare(double sr, int block)
    {
        graph.setPlayConfigDetails(4, 2, sr, block);
        graph.prepareToPlay(sr, block);
        preparedRate = sr; preparedBlock = block;
    }

    void release() { graph.releaseResources(); }

    void process(juce::AudioBuffer<float>& buffer4, juce::MidiBuffer& midi) { graph.processBlock(buffer4, midi); }

    // The slot whose output should replace the chain output ("listen here"), or null.
    PluginSlot* probedSlot() const noexcept { return probe.load(); }

    //---------------------------------------------------------------------------- message thread
    void resetToSingleSlot()
    {
        clearSlots();
        setPosition(audioOut, { 600.0f, 200.0f });
        const auto id = addSlot({ 300.0f, 182.0f });
        connect(audioIn, id, false);
        connectSidechainFeed(id);
        connect(id, audioOut, false);
        focused = id;
        changed();
    }

    NodeID addSlot(juce::Point<float> pos)
    {
        auto node = graph.addNode(std::make_unique<PluginSlot>(), std::nullopt, Graph::UpdateKind::sync);
        setPosition(node->nodeID, pos);
        graph.addConnection({ { midiIn, Graph::midiChannelIndex }, { node->nodeID, Graph::midiChannelIndex } });
        if (focused == NodeID()) focused = node->nodeID;
        changed();
        return node->nodeID;
    }

    // Removes a slot; its upstream and downstream are joined so the signal keeps flowing.
    // Returns the plugin it held (release it after its editor is gone).
    std::shared_ptr<juce::AudioProcessor> removeSlot(NodeID id)
    {
        auto* s = slot(id);
        if (s == nullptr) return {};
        if (probe.load() == s) setProbe(NodeID());
        auto old = s->setPlugin(nullptr, {}, {});
        std::vector<NodeID> ups, downs;
        for (auto& w : wires())
        {
            if (w.to == id && ! w.sidechain) ups.push_back(w.from);
            if (w.from == id && ! w.sidechain) downs.push_back(w.to);
        }
        graph.removeNode(id, Graph::UpdateKind::sync);
        for (auto u : ups) for (auto d : downs) connect(u, d, false);
        if (focused == id) { auto all = slotIds(); focused = all.empty() ? NodeID() : all.front(); }
        changed();
        return old;
    }

    // New empty slot wired in series right after `after` (or before the output when invalid).
    NodeID insertAfter(NodeID after)
    {
        if (after == NodeID()) after = audioIn;
        std::vector<NodeID> downs;
        for (auto& w : wires()) if (w.from == after && ! w.sidechain) downs.push_back(w.to);
        // place it right of `after` and push everything further right out of the way
        const auto p = getPosition(after);
        const float newX = p.x + (after == audioIn ? 120.0f : 214.0f) + 56.0f;
        std::vector<NodeID> movers;
        for (auto sid : slotIds()) if (getPosition(sid).x >= newX - 20.0f) movers.push_back(sid);
        if (getPosition(audioOut).x >= newX - 20.0f) movers.push_back(audioOut);
        const auto id = addSlot({ newX, p.y });
        for (auto m : movers) setPosition(m, getPosition(m) + juce::Point<float>(270.0f, 0.0f));
        for (auto d : downs) { disconnect(after, d, false); connect(id, d, false); }
        if (downs.empty()) connect(id, audioOut, false);
        connect(after, id, false);
        connectSidechainFeed(id);
        changed();
        return id;
    }

    // New empty slot in parallel with `sibling` (same inputs, same outputs; the graph sums them).
    NodeID addParallel(NodeID sibling)
    {
        std::vector<Wire> in, out;
        for (auto& w : wires()) { if (w.to == sibling) in.push_back(w); if (w.from == sibling && ! w.sidechain) out.push_back(w); }
        // below the sibling, skipping down past anything already there
        const auto p = getPosition(sibling);
        juce::Point<float> pos { p.x, p.y + 140.0f };
        for (bool clash = true; clash;)
        {
            clash = false;
            for (auto sid : slotIds())
                if (juce::Rectangle<float>(pos.x, pos.y, 214.0f, 106.0f).intersects(juce::Rectangle<float>(getPosition(sid).x, getPosition(sid).y, 214.0f, 106.0f)))
                    { pos.y += 140.0f; clash = true; break; }
        }
        const auto id = addSlot(pos);
        for (auto& w : in) connect(w.from, id, w.sidechain);
        for (auto& w : out) connect(id, w.to, false);
        if (out.empty()) connect(id, audioOut, false);
        changed();
        return id;
    }

    bool connect(NodeID from, NodeID to, bool sidechain)
    {
        if (from == to) return false;
        bool ok = false;
        for (int ch = 0; ch < 2; ++ch)
            ok |= graph.addConnection({ { from, ch }, { to, sidechain ? ch + 2 : ch } }, Graph::UpdateKind::sync);
        changed();
        return ok;
    }

    bool disconnect(NodeID from, NodeID to, bool sidechain)
    {
        bool ok = false;
        for (int ch = 0; ch < 2; ++ch)
        {
            ok |= graph.removeConnection({ { from, ch }, { to, sidechain ? ch + 2 : ch } }, Graph::UpdateKind::sync);
            if (from == audioIn && sidechain) ok |= graph.removeConnection({ { from, ch + 2 }, { to, ch + 2 } }, Graph::UpdateKind::sync);
        }
        changed();
        return ok;
    }

    // The viewer feeds the input signal to every sidechain by default (graph input channels 2-3).
    void connectSidechainFeed(NodeID id)
    {
        for (int ch = 0; ch < 2; ++ch) graph.addConnection({ { audioIn, ch + 2 }, { id, ch + 2 } }, Graph::UpdateKind::sync);
    }

    std::vector<Wire> wires() const
    {
        std::vector<Wire> out;
        for (auto& c : graph.getConnections())
        {
            if (c.source.isMIDI() || c.destination.isMIDI()) continue;
            const bool sc = c.destination.channelIndex >= 2;
            if (c.destination.channelIndex != 0 && c.destination.channelIndex != 2) continue;   // one entry per stereo wire
            out.push_back({ c.source.nodeID, c.destination.nodeID, sc });
        }
        return out;
    }

    PluginSlot* slot(NodeID id) const
    {
        if (auto* n = graph.getNodeForId(id)) return dynamic_cast<PluginSlot*>(n->getProcessor());
        return nullptr;
    }

    std::vector<NodeID> slotIds() const
    {
        std::vector<NodeID> ids;
        for (auto* n : graph.getNodes()) if (dynamic_cast<PluginSlot*>(n->getProcessor()) != nullptr) ids.push_back(n->nodeID);
        return ids;
    }

    NodeID getFocused() const { return focused; }
    PluginSlot* focusedSlot() const { return slot(focused); }
    void setFocused(NodeID id) { if (slot(id) != nullptr && id != focused) { focused = id; changed(); } }

    void setProbe(NodeID id)
    {
        for (auto sid : slotIds()) if (auto* s = slot(sid)) s->probe = (sid == id);
        probe.store(slot(id));
        changed();
    }

    juce::Point<float> getPosition(NodeID id) const
    {
        if (auto* n = graph.getNodeForId(id)) return { (float) (double) n->properties["x"], (float) (double) n->properties["y"] };
        return {};
    }

    void setPosition(NodeID id, juce::Point<float> p)
    {
        if (auto* n = graph.getNodeForId(id)) { n->properties.set("x", p.x); n->properties.set("y", p.y); }
    }

    int totalLatency() const { return graph.getLatencySamples(); }

    // Rebuilds the render sequence (after a plugin swap: delay compensation follows its latency).
    void refresh() { graph.rebuild(); changed(); }

    // Puts every slot into / out of "external use" (legacy tools that drive a plugin directly).
    void beginExternalUse(PluginSlot* s) { if (s != nullptr) s->beginExternalUse(); }
    void endExternalUse(PluginSlot* s) { if (s != nullptr) s->endExternalUse(); }

    //---------------------------------------------------------------------------- save / load (.zchain)
    juce::var toVar() const
    {
        auto idText = [this](NodeID id) -> juce::String
        {
            if (id == audioIn) return "in";
            if (id == audioOut) return "out";
            return juce::String((int) id.uid);
        };
        juce::Array<juce::var> nodes, ws;
        for (auto id : slotIds())
        {
            auto* s = slot(id);
            auto* o = new juce::DynamicObject();
            o->setProperty("id", idText(id));
            const auto p = getPosition(id);
            o->setProperty("x", p.x); o->setProperty("y", p.y);
            o->setProperty("bypass", s->bypass.load()); o->setProperty("mute", s->mute.load());
            o->setProperty("wet", (double) s->wet.load()); o->setProperty("gainDb", (double) s->gainDb.load());
            if (auto plug = s->getPlugin())
            {
                auto* pl = new juce::DynamicObject();
                pl->setProperty("name", s->getPluginName());
                pl->setProperty("path", s->getPluginPath());
                pl->setProperty("descIndex", s->getDescriptionIndex());
                juce::MemoryBlock mb; plug->getStateInformation(mb);
                pl->setProperty("state", mb.toBase64Encoding());
                o->setProperty("plugin", juce::var(pl));
            }
           #if ZORO_VIEWER_RMT
            o->setProperty("rmtLink", s->isLinked());
            o->setProperty("rmtTrimDb", (double) s->rmtCore().trimDb());
            o->setProperty("rmtMono", s->rmtCore().mono());
           #endif
            nodes.add(juce::var(o));
        }
        for (auto& w : wires())
        {
            auto* o = new juce::DynamicObject();
            o->setProperty("from", idText(w.from)); o->setProperty("to", idText(w.to)); o->setProperty("sidechain", w.sidechain);
            ws.add(juce::var(o));
        }
        auto* root = new juce::DynamicObject();
        root->setProperty("schema", "zoro-viewer-chain/1");
        root->setProperty("focused", idText(focused));
        root->setProperty("nodes", nodes);
        root->setProperty("wires", ws);
        return juce::var(root);
    }

    // Rebuilds the chain from a .zchain document. Plugins are created through `factory`.
    // Returns a list of problems (empty = everything loaded).
    juce::StringArray fromVar(const juce::var& v, const PluginFactory& factory)
    {
        juce::StringArray problems;
        if (v["schema"].toString() != "zoro-viewer-chain/1") { problems.add("not a Zoro chain file"); return problems; }
        clearSlots();
        std::map<juce::String, NodeID> ids { { "in", audioIn }, { "out", audioOut } };
        if (auto* arr = v["nodes"].getArray())
            for (auto& n : *arr)
            {
                const auto id = addSlot({ (float) (double) n["x"], (float) (double) n["y"] });
                ids[n["id"].toString()] = id;
                auto* s = slot(id);
                s->bypass = (bool) n["bypass"]; s->mute = (bool) n["mute"];
                s->wet = n.hasProperty("wet") ? (float) (double) n["wet"] : 1.0f;
                s->gainDb = (float) (double) n["gainDb"];
                const auto pl = n["plugin"];
                if (pl.isObject() && factory)
                {
                    juce::String name, err;
                    auto p = factory(pl["path"].toString(), (int) pl["descIndex"], name, err);
                    if (p == nullptr) { problems.add(pl["name"].toString() + ": " + err); continue; }
                    juce::MemoryBlock mb;
                    if (mb.fromBase64Encoding(pl["state"].toString()) && mb.getSize() > 0)
                        p->setStateInformation(mb.getData(), (int) mb.getSize());
                    s->setPlugin(std::move(p), name.isNotEmpty() ? name : pl["name"].toString(), pl["path"].toString(), (int) pl["descIndex"]);
                }
               #if ZORO_VIEWER_RMT
                s->rmtCore().setTrimDb((float) (double) n["rmtTrimDb"]);
                s->rmtCore().setMono((bool) n["rmtMono"]);
                s->setLinked((bool) n["rmtLink"]);
               #endif
            }
        if (auto* arr = v["wires"].getArray())
            for (auto& w : *arr)
            {
                const auto a = ids.find(w["from"].toString()), b = ids.find(w["to"].toString());
                if (a == ids.end() || b == ids.end()) continue;
                if ((bool) w["sidechain"] && a->second == audioIn) connectSidechainFeed(b->second);
                else connect(a->second, b->second, (bool) w["sidechain"]);
            }
        const auto f = ids.find(v["focused"].toString());
        auto all = slotIds();
        focused = f != ids.end() && slot(f->second) != nullptr ? f->second : (all.empty() ? NodeID() : all.front());
        graph.rebuild();
        changed();
        return problems;
    }

private:
    void clearSlots()
    {
        setProbe(NodeID());
        for (auto id : slotIds())
        {
            if (auto* s = slot(id)) s->setPlugin(nullptr, {}, {});
            graph.removeNode(id, Graph::UpdateKind::sync);
        }
        focused = NodeID();
    }

    void changed() { if (onChanged) onChanged(); }

    void timerCallback() override
    {
        bool any = false;
        for (auto id : slotIds()) if (auto* s = slot(id)) any |= s->refreshLatency();
        if (any) { graph.rebuild(); changed(); }
    }

    NodeID focused;
    std::atomic<PluginSlot*> probe { nullptr };
    double preparedRate = 0.0; int preparedBlock = 0;
};
} // namespace zoro
