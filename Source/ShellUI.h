#pragma once

// Zoro VST Viewer 3 - shell chrome: the top bar (brand, sections, live chips, audio power) and the
// transport bar (test track picker, waveform with seek and loop region, A/B, loudness match,
// normalize, monitor mode, output level, meters). Both are views of the app-level PlaybackEngine.

#include "PlaybackEngine.h"
#include "Theme.h"
#include <juce_gui_basics/juce_gui_basics.h>

namespace zoro::ui
{
enum class Section { studio = 0, chain, grid, presets, shootout, dna };
constexpr int kNumSections = 6;

//==============================================================================
class TopBar final : public juce::Component, private juce::Timer
{
public:
    static constexpr int kHeight = 50;

    TopBar(PlaybackEngine& e, juce::Image logoImage) : engine(e), logo(logoImage)
    {
        const std::pair<Icon, const char*> secs[] = { { Icon::studio, "STUDIO" }, { Icon::chain, "CHAIN" }, { Icon::grid, "GRID" }, { Icon::presets, "PRESETS" },
                                                      { Icon::ab, "SHOOTOUT" }, { Icon::waveform, "DNA" } };
        int i = 0;
        for (auto& [icon, label] : secs)
        {
            auto* b = sections.add(new IconButton(icon, juce::String(label).toLowerCase() + juce::String(" (Ctrl+") + juce::String(i + 1) + ")", label));
            b->setClickingTogglesState(false);
            b->setFramed(false);
            const int idx = i++;
            b->onClick = [this, idx] { if (onSection) onSection(static_cast<Section>(idx)); };
            addAndMakeVisible(b);
        }
        addAndMakeVisible(libButton); libButton.setFramed(false);
        libButton.onClick = [this] { if (onToggleLibrary) onToggleLibrary(); };
        addAndMakeVisible(powerButton);
        powerButton.setOnColour(col::ok);
        powerButton.onClick = [this] { if (onToggleAudio) onToggleAudio(); };
        addAndMakeVisible(deviceButton);
        deviceButton.onClick = [this] { if (onDevice) onDevice(); };
        for (auto* b : { &expandButton, &fullButton, &detachButton }) { addAndMakeVisible(b); b->setFramed(false); }
        expandButton.onClick = [this] { if (onExpand) onExpand(); };
        fullButton.onClick = [this] { if (onFullScreen) onFullScreen(); };
        detachButton.onClick = [this] { if (onDetach) onDetach(); };
        setSection(Section::studio);
        startTimerHz(10);
    }

    std::function<void(Section)> onSection;
    std::function<void()> onToggleAudio, onDevice, onToggleLibrary;
    std::function<void()> onExpand, onFullScreen, onDetach;   // act on the current section

    // Reflects the window state: expanded (drawer + transport hidden), full screen, and which
    // sections live in their own window (bit i = Section i).
    void setWindowState(bool expanded, bool fullScreen, int detachedMask, bool currentDetached)
    {
        expandButton.setIcon(expanded ? Icon::collapse : Icon::expand);
        expandButton.setToggleState(expanded, juce::dontSendNotification);
        expandButton.setTooltip(expanded ? "Show the library and transport again (Ctrl+Shift+E)" : "Expand: give this section the whole window (Ctrl+Shift+E)");
        fullButton.setToggleState(fullScreen, juce::dontSendNotification);
        detachButton.setIcon(currentDetached ? Icon::dock : Icon::detach);
        detachButton.setTooltip(currentDetached ? "Dock this section back into the main window (Ctrl+Shift+D)"
                                                : "Detach this section into its own resizable window (Ctrl+Shift+D)");
        detached = detachedMask;
        repaint();
    }

    void setSection(Section s)
    {
        for (int i = 0; i < sections.size(); ++i) sections[i]->setToggleState(i == static_cast<int>(s), juce::dontSendNotification);
    }

    void setLibraryOpen(bool open) { libButton.setToggleState(open, juce::dontSendNotification); }

    void resized() override
    {
        auto r = getLocalBounds().reduced(10, 8);
        libButton.setBounds(r.removeFromLeft(34));
        r.removeFromLeft(brandWidth);
        for (auto* b : sections) { b->setBounds(r.removeFromLeft(textWidth(uiFont(12.0f, true), b->getLabel()) + 52)); r.removeFromLeft(2); }
        deviceButton.setBounds(r.removeFromRight(34)); r.removeFromRight(6);
        powerButton.setBounds(r.removeFromRight(104)); r.removeFromRight(12);
        detachButton.setBounds(r.removeFromRight(30)); r.removeFromRight(2);
        fullButton.setBounds(r.removeFromRight(30)); r.removeFromRight(2);
        expandButton.setBounds(r.removeFromRight(30)); r.removeFromRight(10);
        chipsArea = r;
    }

    void paint(juce::Graphics& g) override
    {
        auto b = getLocalBounds().toFloat();
        g.setGradientFill(juce::ColourGradient(col::panelTop.darker(0.25f), 0, 0, col::panel, 0, b.getHeight(), false));
        g.fillRect(b);
        g.setColour(col::border); g.fillRect(0.0f, b.getHeight() - 1.0f, b.getWidth(), 1.0f);

        // brand
        auto brand = juce::Rectangle<int>(libButton.getRight() + 10, 0, brandWidth - 10, getHeight());
        if (logo.isValid())
        {
            g.drawImage(logo, brand.removeFromLeft(28).withSizeKeepingCentre(26, 26).toFloat(), juce::RectanglePlacement::centred);
            brand.removeFromLeft(8);
        }
        g.setColour(col::text); g.setFont(uiFont(14.5f, true));
        g.drawText("ZORO VIEWER", brand.removeFromLeft(108), juce::Justification::centredLeft);
        auto badge = brand.removeFromLeft(22).withSizeKeepingCentre(20, 18).toFloat();
        g.setColour(col::accent); g.fillRoundedRectangle(badge, 4.0f);
        g.setColour(col::bg); g.setFont(uiFont(12.0f, true)); g.drawText("3", badge, juce::Justification::centred);

        // live chips (right-aligned in the free area)
        const auto s = engine.analysis.getSnapshot();
        const bool run = engine.isRunning();
        int x = chipsArea.getRight();
        auto chip = [&](const juce::String& l, const juce::String& v, juce::Colour c)
        {
            g.setFont(monoFont(11.0f));
            const int w = textWidth(g.getCurrentFont(), l + " " + v) + 18;
            if (x - w - 6 < chipsArea.getX()) return;
            x -= w + 6;
            auto r = juce::Rectangle<float>((float) x, (float) (getHeight() / 2 - 11), (float) w, 22.0f);
            g.setColour(c.withAlpha(0.12f)); g.fillRoundedRectangle(r, 11.0f);
            g.setColour(c.withAlpha(0.55f)); g.drawRoundedRectangle(r.reduced(0.5f), 11.0f, 1.0f);
            const int lw = textWidth(g.getCurrentFont(), l + " ");
            g.setColour(col::dim); g.drawText(l, r.withTrimmedLeft(9).toNearestInt(), juce::Justification::centredLeft);
            g.setColour(c); g.drawText(v, r.withTrimmedLeft(9.0f + (float) lw).toNearestInt(), juce::Justification::centredLeft);
        };
        const double latMs = 1000.0 * engine.source.chainLatency.load() / juce::jmax(1.0, s.sampleRate);
        chip("LAT", juce::String(latMs, 1) + "ms", col::dim.brighter(0.3f));
        chip("CPU", juce::String(s.cpuAvgPct, 1) + "%", ! run ? col::faint : s.cpuAvgPct > 70 ? col::bad : s.cpuAvgPct > 40 ? col::warn : col::ok);
        chip("PK", formatDb(s.out.maxPeakDb), s.out.maxPeakDb > -0.1f ? col::bad : col::accent2);
        chip("LUFS-S", formatDb(s.out.lufsS), col::accent2);
        if (engine.source.hasShootout()) chip("SHOOTOUT", "LIVE", col::warn);
    }

private:
    void timerCallback() override
    {
        const bool run = engine.isRunning();
        powerButton.setToggleState(run, juce::dontSendNotification);
        powerButton.setLabel(run ? "AUDIO ON" : "AUDIO OFF");
        if (isShowing()) repaint(chipsArea);
    }

    PlaybackEngine& engine;
    juce::Image logo;
    juce::OwnedArray<IconButton> sections;
    IconButton libButton { Icon::folder, "Plugin library (Ctrl+P)" };
    IconButton powerButton { Icon::power, "Start / stop the audio device", "AUDIO OFF" };
    IconButton deviceButton { Icon::gear, "Audio / MIDI device settings" };
    IconButton expandButton { Icon::expand, "Expand: give this section the whole window (Ctrl+Shift+E)" };
    IconButton fullButton { Icon::fullscreen, "Full screen (F11)" };
    IconButton detachButton { Icon::detach, "Detach this section into its own resizable window (Ctrl+Shift+D)" };
    int detached = 0;

    // a small badge on the tabs whose section is in its own window
    void paintOverChildren(juce::Graphics& g) override
    {
        for (int i = 0; i < sections.size(); ++i)
            if (detached & (1 << i))
            {
                auto b = sections[i]->getBounds().toFloat();
                auto badge = juce::Rectangle<float>(b.getRight() - 12.0f, b.getY() + 2.0f, 10.0f, 10.0f);
                g.setColour(col::bg); g.fillEllipse(badge.expanded(1.5f));
                drawIcon(g, Icon::detach, badge, col::warn);
            }
    }
    juce::Rectangle<int> chipsArea;
    static constexpr int brandWidth = 186;
};

//==============================================================================
// Waveform overview of the test track: click to seek, drag to scrub, shift-drag to set a loop
// region, drag a loop edge to move it, double-click to clear the region. Audio files can be dropped on it.
class WaveformView final : public juce::Component, public juce::FileDragAndDropTarget
{
public:
    explicit WaveformView(PlaybackEngine& e) : engine(e) {}

    std::function<void(const juce::File&)> onFileDropped;
    std::function<std::vector<TrackSection>()> sectionsProvider;   // sections of the song now loaded

    void update()
    {
        auto d = engine.getLoadedTrackData();
        if (d != data) { data = d; mask = {}; }
        repaint();
    }

    void paint(juce::Graphics& g) override
    {
        auto r = getLocalBounds().toFloat();
        g.setColour(col::bg); g.fillRoundedRectangle(r, 5.0f);
        g.setColour(dropHover ? col::accent : col::border); g.drawRoundedRectangle(r.reduced(0.5f), 5.0f, 1.0f);
        auto w = getLocalBounds().reduced(2, 3);
        if (data == nullptr)
        {
            g.setColour(col::faint); g.setFont(uiFont(12.0f));
            const juce::String msg = engine.isLoadingTrack() ? "Loading " + engine.getLoadingName() + "..."
                                   : static_cast<InputMode>(engine.source.inputMode.load()) == InputMode::file
                                       ? "Drop an audio file here, or pick a test track"
                                       : "Source: " + sourceText() + "   (pick a test track to see its waveform)";
            g.drawText(msg, w, juce::Justification::centred, true);
            return;
        }
        if (! mask.isValid() || mask.getWidth() != w.getWidth() || mask.getHeight() != w.getHeight()) buildMask(w.getWidth(), w.getHeight());

        const double len = juce::jmax(0.001, data->lengthSeconds());
        auto xOf = [&](double sec) { return (float) w.getX() + (float) (sec / len) * (float) w.getWidth(); };

        // loop region
        const double ls = engine.source.player.getLoopStart(), le = engine.source.player.getLoopEnd();
        const bool region = le > ls + 0.01;
        if (region || dragMode == DragMode::select)
        {
            const double a = dragMode == DragMode::select ? juce::jmin(selA, selB) : ls;
            const double b = dragMode == DragMode::select ? juce::jmax(selA, selB) : le;
            auto lr = juce::Rectangle<float>(xOf(a), (float) w.getY(), juce::jmax(1.0f, xOf(b) - xOf(a)), (float) w.getHeight());
            const bool active = engine.source.isLooping();
            g.setColour(col::accent.withAlpha(active ? 0.16f : 0.07f)); g.fillRect(lr);
            g.setColour(col::accent.withAlpha(active ? 0.9f : 0.4f));
            g.fillRect(lr.getX(), lr.getY(), 2.0f, lr.getHeight());
            g.fillRect(lr.getRight() - 2.0f, lr.getY(), 2.0f, lr.getHeight());
        }

        // section markers + names
        if (sectionsProvider)
        {
            g.setFont(uiFont(9.5f, true));
            for (auto& sc : sectionsProvider())
            {
                const float sx = xOf(sc.start);
                g.setColour(col::warn.withAlpha(0.55f));
                g.fillRect(sx, (float) w.getY(), 1.0f, (float) w.getHeight());
                g.setColour(col::warn.withAlpha(0.9f));
                g.drawText(sc.name, juce::Rectangle<float>(sx + 3.0f, (float) w.getY(), juce::jmax(10.0f, xOf(sc.end) - sx - 6.0f), 11.0f),
                           juce::Justification::centredLeft, true);
            }
        }

        const float playX = xOf(engine.source.fileTime());
        g.setColour(col::faint.brighter(0.15f));
        g.drawImageAt(mask, w.getX(), w.getY(), true);
        {
            juce::Graphics::ScopedSaveState ss(g);
            g.reduceClipRegion(juce::Rectangle<int>(w.getX(), w.getY(), juce::roundToInt(playX) - w.getX(), w.getHeight()));
            g.setColour(col::accent2.withAlpha(0.9f));
            g.drawImageAt(mask, w.getX(), w.getY(), true);
        }
        g.setColour(col::text); g.fillRect(playX - 0.75f, (float) w.getY() - 1.0f, 1.5f, (float) w.getHeight() + 2.0f);

        if (hoverX >= 0)
        {
            const double t = timeAt(hoverX);
            g.setColour(col::text.withAlpha(0.25f)); g.fillRect((float) hoverX, (float) w.getY(), 1.0f, (float) w.getHeight());
            g.setFont(monoFont(10.0f)); g.setColour(col::text);
            const auto txt = timeText(t);
            const int tw = textWidth(g.getCurrentFont(), txt) + 8;
            auto tr = juce::Rectangle<int>(juce::jlimit(w.getX(), w.getRight() - tw, hoverX + 4), w.getY() + 1, tw, 13);
            g.setColour(col::panelTop.withAlpha(0.9f)); g.fillRect(tr);
            g.setColour(col::text); g.drawText(txt, tr, juce::Justification::centred);
        }
    }

    static juce::String timeText(double s)
    {
        if (s < 0) s = 0;
        const int m = (int) (s / 60.0); const double sec = s - m * 60.0;
        return juce::String(m) + ":" + juce::String(sec, 1).paddedLeft('0', 4);
    }

    void mouseMove(const juce::MouseEvent& e) override { hoverX = data != nullptr ? e.x : -1; repaint(); }
    void mouseExit(const juce::MouseEvent&) override { hoverX = -1; repaint(); }

    void mouseDown(const juce::MouseEvent& e) override
    {
        if (data == nullptr) return;
        if (e.mods.isPopupMenu()) { showMenu(); return; }
        const double t = timeAt(e.x);
        const double ls = engine.source.player.getLoopStart(), le = engine.source.player.getLoopEnd();
        const bool region = le > ls + 0.01;
        if (e.mods.isShiftDown()) { dragMode = DragMode::select; selA = selB = t; }
        else if (region && std::abs(e.x - xFor(ls)) <= 5) { dragMode = DragMode::loopStart; }
        else if (region && std::abs(e.x - xFor(le)) <= 5) { dragMode = DragMode::loopEnd; }
        else { dragMode = DragMode::scrub; engine.source.seekFile(t); }
        repaint();
    }

    void mouseDrag(const juce::MouseEvent& e) override
    {
        if (data == nullptr) return;
        hoverX = e.x;
        const double t = timeAt(e.x);
        auto& pl = engine.source.player;
        switch (dragMode)
        {
            case DragMode::select:    selB = t; break;
            case DragMode::loopStart: pl.setLoopRegion(juce::jmin(t, pl.getLoopEnd() - 0.05), pl.getLoopEnd()); break;
            case DragMode::loopEnd:   pl.setLoopRegion(pl.getLoopStart(), juce::jmax(t, pl.getLoopStart() + 0.05)); break;
            case DragMode::scrub:     engine.source.seekFile(t); break;
            case DragMode::none:      break;
        }
        repaint();
    }

    void mouseUp(const juce::MouseEvent&) override
    {
        if (dragMode == DragMode::select)
        {
            const double a = juce::jmin(selA, selB), b = juce::jmax(selA, selB);
            if (b - a > 0.05)
            {
                engine.source.player.setLoopRegion(a, b);
                engine.source.setLooping(true);
                engine.source.seekFile(a);
            }
        }
        dragMode = DragMode::none;
        repaint();
    }

    void mouseDoubleClick(const juce::MouseEvent&) override { engine.source.player.setLoopRegion(0.0, 0.0); repaint(); }

    bool isInterestedInFileDrag(const juce::StringArray& files) override
    {
        for (auto& f : files) if (trackio::wildcard().containsIgnoreCase(juce::File(f).getFileExtension())) return true;
        return false;
    }
    void fileDragEnter(const juce::StringArray&, int, int) override { dropHover = true; repaint(); }
    void fileDragExit(const juce::StringArray&) override { dropHover = false; repaint(); }
    void filesDropped(const juce::StringArray& files, int, int) override
    {
        dropHover = false; repaint();
        if (! files.isEmpty() && onFileDropped) onFileDropped(juce::File(files[0]));
    }

private:
    enum class DragMode { none, scrub, select, loopStart, loopEnd };

    juce::Rectangle<int> waveArea() const { return getLocalBounds().reduced(2, 3); }

    double timeAt(int x) const
    {
        if (data == nullptr) return 0.0;
        auto w = waveArea();
        return juce::jlimit(0.0, data->lengthSeconds(), (double) (x - w.getX()) / juce::jmax(1, w.getWidth()) * data->lengthSeconds());
    }

    int xFor(double sec) const
    {
        auto w = waveArea();
        return w.getX() + juce::roundToInt(sec / juce::jmax(0.001, data->lengthSeconds()) * w.getWidth());
    }

    juce::String sourceText() const
    {
        switch (static_cast<InputMode>(engine.source.inputMode.load()))
        {
            case InputMode::testSignal: return "test signal (" + testSignalNames()[engine.source.signalType.load() - 1] + ")";
            case InputMode::liveInput:  return "live input";
            case InputMode::silence:    return "silence / MIDI only";
            case InputMode::file:       break;
        }
        return "test track";
    }

    void buildMask(int w, int h)
    {
        mask = juce::Image(juce::Image::SingleChannel, juce::jmax(1, w), juce::jmax(1, h), true);
        if (data == nullptr || data->peakMax.empty()) return;
        juce::Graphics g(mask);
        g.setColour(juce::Colours::white);
        const auto points = data->peakMax.size();
        float peak = 0.001f;
        for (size_t i = 0; i < points; ++i) peak = juce::jmax(peak, std::abs(data->peakMin[i]), std::abs(data->peakMax[i]));
        const float scale = 0.95f / peak;   // fill the height: this is an overview, not a meter
        const float mid = h * 0.5f;
        for (int x = 0; x < w; ++x)
        {
            const size_t a = (size_t) ((double) x / w * (double) points), b = juce::jmax(a + 1, (size_t) ((double) (x + 1) / w * (double) points));
            float lo = 0.0f, hi = 0.0f;
            for (size_t i = a; i < b && i < points; ++i) { lo = juce::jmin(lo, data->peakMin[i]); hi = juce::jmax(hi, data->peakMax[i]); }
            const float y0 = mid - hi * scale * mid, y1 = mid - lo * scale * mid;
            g.fillRect((float) x, y0, 1.0f, juce::jmax(1.0f, y1 - y0));
        }
    }

    void showMenu()
    {
        juce::PopupMenu m;
        const bool looping = engine.source.isLooping();
        m.addItem(1, "Loop", true, looping);
        m.addItem(2, "Clear loop region (whole track)");
        m.addSeparator();
        m.addItem(3, "Rewind");
        juce::Component::SafePointer<WaveformView> self(this);
        m.showMenuAsync(juce::PopupMenu::Options(), [self](int id)
        {
            if (self == nullptr) return;
            auto& src = self->engine.source;
            if (id == 1) src.setLooping(! src.isLooping());
            else if (id == 2) src.player.setLoopRegion(0.0, 0.0);
            else if (id == 3) src.rewindFile();
            self->repaint();
        });
    }

    PlaybackEngine& engine;
    std::shared_ptr<const TrackData> data;
    juce::Image mask;
    int hoverX = -1;
    DragMode dragMode = DragMode::none;
    double selA = 0.0, selB = 0.0;
    bool dropHover = false;
};

//==============================================================================
class TransportBar final : public juce::Component, private juce::Timer
{
public:
    static constexpr int kHeight = 88;

    TransportBar(PlaybackEngine& e, TestTrackLibrary& t) : engine(e), tracks(t), wave(e)
    {
        for (auto* b : { &powerButton, &rewindButton, &playButton, &loopButton, &saveButton })
            addAndMakeVisible(b);
        powerButton.setOnColour(col::ok);
        powerButton.onClick = [this] { if (onToggleAudio) onToggleAudio(); };
        rewindButton.onClick = [this] { engine.source.rewindFile(); };
        playButton.onClick = [this] { togglePlay(); };
        loopButton.setClickingTogglesState(true);
        loopButton.onClick = [this] { engine.source.setLooping(loopButton.getToggleState()); };
        saveButton.setOnColour(col::warn);
        saveButton.onClick = [this] { saveCurrent(); };
        addAndMakeVisible(abButton);
        abButton.setButtonText("A/B");
        abButton.setTooltip("A/B: hear the dry input, delay-matched to the chain (the plugin keeps running)");
        abButton.setClickingTogglesState(true);
        abButton.setColour(juce::TextButton::buttonOnColourId, col::warn.withAlpha(0.3f));
        abButton.setColour(juce::TextButton::textColourOnId, col::warn);
        abButton.onClick = [this] { engine.source.hostBypass = abButton.getToggleState(); };

        for (auto* tb : { &matchButton, &normButton })
        {
            addAndMakeVisible(tb);
            tb->setClickingTogglesState(true);
        }
        matchButton.setButtonText("MATCH");
        matchButton.setTooltip("Loudness-match the plugin output to the dry input, so A/B compares sound, not level");
        matchButton.onClick = [this] { engine.source.matchLoudness = matchButton.getToggleState(); if (! matchButton.getToggleState()) engine.source.matchGainDb = 0.0f; };
        normButton.setButtonText("NORM");
        normButton.setTooltip("Play every test track at " + juce::String(juce::roundToInt(engine.source.normalizeTargetLufs.load())) + " LUFS");
        normButton.onClick = [this] { engine.source.normalizeTrack = normButton.getToggleState(); };

        addAndMakeVisible(sourceBox);
        sourceBox.addItem("Test track", 2); sourceBox.addItem("Test signal", 1);
        sourceBox.addItem("Live input", 3); sourceBox.addItem("MIDI only", 4);
        sourceBox.onChange = [this] { engine.source.inputMode = sourceBox.getSelectedId(); };
        sourceBox.setTooltip("What feeds the chain");

        addAndMakeVisible(trackBox);
        trackBox.setTextWhenNothingSelected("Choose a test track...");
        trackBox.onChange = [this] { trackChosen(); };

        addAndMakeVisible(monitorBox);
        const auto mons = monitorModeNames();
        for (int i = 0; i < mons.size(); ++i) monitorBox.addItem(mons[i], i + 1);
        monitorBox.onChange = [this] { engine.source.monitorMode = monitorBox.getSelectedId() - 1; };
        monitorBox.setTooltip("Monitor mode (what you hear; meters are unaffected)");

        addAndMakeVisible(outLevel);
        outLevel.setSliderStyle(juce::Slider::LinearHorizontal);
        outLevel.setTextBoxStyle(juce::Slider::NoTextBox, true, 0, 0);
        outLevel.setRange(-60.0, 6.0, 0.1);
        outLevel.setDoubleClickReturnValue(true, -6.0);
        outLevel.onValueChange = [this] { engine.source.outputGainDb = (float) outLevel.getValue(); };
        outLevel.setTooltip("Output level (double-click: -6 dB)");

        addAndMakeVisible(wave);
        wave.onFileDropped = [this](const juce::File& f) { loadFile(f, {}); };
        wave.sectionsProvider = [this]
        {
            const auto id = savedIdForCurrent();
            if (auto* t = tracks.find(id)) return t->sections;
            return std::vector<TrackSection>();
        };

        rebuildTrackBox();
        syncFromEngine();
        startTimerHz(30);
    }

    std::function<void()> onToggleAudio;
    std::function<void(const juce::String&)> onTrackSelected;   // test track id or file path

    void refreshTracks() { rebuildTrackBox(); }

    void resized() override
    {
        auto r = getLocalBounds().reduced(10, 0).withTrimmedTop(1);
        auto top = r.removeFromTop(38).reduced(0, 4);
        auto bottom = r.withTrimmedBottom(8);

        powerButton.setBounds(top.removeFromLeft(30)); top.removeFromLeft(8);
        rewindButton.setBounds(top.removeFromLeft(30)); top.removeFromLeft(4);
        playButton.setBounds(top.removeFromLeft(40)); top.removeFromLeft(4);
        loopButton.setBounds(top.removeFromLeft(30)); top.removeFromLeft(10);
        sourceBox.setBounds(top.removeFromLeft(112)); top.removeFromLeft(6);
        trackBox.setBounds(top.removeFromLeft(230)); top.removeFromLeft(4);
        saveButton.setBounds(top.removeFromLeft(30)); top.removeFromLeft(12);

        auto right = top.removeFromRight(juce::jmin(520, juce::jmax(0, top.getWidth() - 120)));
        meterArea = right.removeFromRight(44); right.removeFromRight(6);
        outLevel.setBounds(right.removeFromRight(110)); right.removeFromRight(4);
        outLabelArea = right.removeFromRight(56); right.removeFromRight(6);
        monitorBox.setBounds(right.removeFromRight(92)); right.removeFromRight(8);
        normButton.setBounds(right.removeFromRight(58)); right.removeFromRight(4);
        matchButton.setBounds(right.removeFromRight(64)); right.removeFromRight(4);
        abButton.setBounds(right.removeFromRight(52));
        infoArea = top;

        timeArea = bottom.removeFromLeft(150);
        bottom.removeFromLeft(6);
        wave.setBounds(bottom);
    }

    void paint(juce::Graphics& g) override
    {
        g.setColour(col::panel); g.fillAll();
        g.setColour(col::border); g.fillRect(0, 0, getWidth(), 1);

        // time + track loudness
        g.setFont(monoFont(13.0f)); g.setColour(col::text);
        const bool file = static_cast<InputMode>(engine.source.inputMode.load()) == InputMode::file && engine.source.hasFile();
        g.drawText(file ? WaveformView::timeText(engine.source.fileTime()) + " / " + WaveformView::timeText(engine.source.fileLength()) : juce::String("--:-- / --:--"),
                   timeArea.withHeight(22), juce::Justification::centredLeft);
        g.setFont(monoFont(10.0f)); g.setColour(col::dim);
        juce::String sub;
        if (file)
        {
            const float lufs = engine.source.trackLufs();
            sub << (lufs > -70.0f ? juce::String(lufs, 1) + " LUFS" : juce::String("- LUFS"));
            if (engine.source.normalizeTrack.load() && lufs > -70.0f)
                sub << "  > " << juce::String(juce::roundToInt(engine.source.normalizeTargetLufs.load()));
        }
        g.drawText(sub, timeArea.withTrimmedTop(22).withHeight(14), juce::Justification::centredLeft);

        // status line next to the track picker
        g.setFont(uiFont(11.5f));
        juce::String info; juce::Colour ic = col::dim;
        if (engine.source.safetyTripped.load()) { info = "SAFETY MUTE: output over +12 dBFS / NaN"; ic = col::bad; }
        else if (engine.getLastTrackError().isNotEmpty()) { info = engine.getLastTrackError(); ic = col::bad; }
        else if (! message.isEmpty() && juce::Time::getMillisecondCounter() - messageTime < 4000) { info = message; ic = col::ok; }
        else if (engine.source.hostBypass.load()) { info = "A/B: hearing the dry input"; ic = col::warn; }
        else if (engine.source.matchLoudness.load()) { info = "Loudness match " + juce::String(engine.source.matchGainDb.load(), 1) + " dB"; }
        g.setColour(ic); g.drawText(info, infoArea, juce::Justification::centredLeft, true);

        g.setColour(col::dim); g.setFont(monoFont(10.5f));
        g.drawText("OUT " + juce::String(engine.source.outputGainDb.load(), 1), outLabelArea, juce::Justification::centredRight);

        // output meters (L / R), peak-hold
        auto m = meterArea.reduced(0, 3).toFloat();
        const float w = (m.getWidth() - 4.0f) / 2.0f;
        for (int c = 0; c < 2; ++c)
        {
            auto bar = juce::Rectangle<float>(m.getX() + (float) c * (w + 4.0f), m.getY(), w, m.getHeight());
            g.setColour(col::bg); g.fillRoundedRectangle(bar, 2.0f);
            const float db = meterDb[c];
            const float frac = juce::jlimit(0.0f, 1.0f, (db + 60.0f) / 60.0f);
            auto fill = bar.withTrimmedTop(bar.getHeight() * (1.0f - frac));
            g.setColour(db > -0.5f ? col::bad : db > -6.0f ? col::warn : col::accent2); g.fillRoundedRectangle(fill, 2.0f);
        }
    }

private:
    void timerCallback() override
    {
        syncFromEngine();
        wave.update();
        const auto s = engine.analysis.getSnapshot();
        const float pk[2] = { s.out.peakLDb, s.out.peakRDb };
        for (int c = 0; c < 2; ++c) meterDb[c] = juce::jmax(pk[c], meterDb[c] - 1.2f);
        if (isShowing()) repaint();
        // the track list can change from elsewhere (Play tab, control port)
        if ((int) tracks.tracks().size() != lastTrackCount) rebuildTrackBox();
    }

    // Keeps every control in step with the engine (other panels and the control port change it too).
    void syncFromEngine()
    {
        auto& src = engine.source;
        const bool running = engine.isRunning();
        powerButton.setToggleState(running, juce::dontSendNotification);
        playButton.setIcon(src.player.isPlaying() ? Icon::pause : Icon::play);
        playButton.setToggleState(src.player.isPlaying(), juce::dontSendNotification);
        loopButton.setToggleState(src.isLooping(), juce::dontSendNotification);
        abButton.setToggleState(src.hostBypass.load(), juce::dontSendNotification);
        matchButton.setToggleState(src.matchLoudness.load(), juce::dontSendNotification);
        normButton.setToggleState(src.normalizeTrack.load(), juce::dontSendNotification);
        if (sourceBox.getSelectedId() != src.inputMode.load()) sourceBox.setSelectedId(src.inputMode.load(), juce::dontSendNotification);
        if (monitorBox.getSelectedId() != src.monitorMode.load() + 1) monitorBox.setSelectedId(src.monitorMode.load() + 1, juce::dontSendNotification);
        if (! outLevel.isMouseButtonDown() && std::abs(outLevel.getValue() - src.outputGainDb.load()) > 0.05)
            outLevel.setValue(juce::jlimit(-60.0, 6.0, (double) src.outputGainDb.load()), juce::dontSendNotification);
        const auto name = src.getFileName();
        if (name != shownTrack) { shownTrack = name; selectCurrentInBox(); }
        const bool saved = name.isNotEmpty() && savedIdForCurrent().isNotEmpty();
        saveButton.setIcon(saved ? Icon::star : Icon::starOutline);
        saveButton.setToggleState(saved, juce::dontSendNotification);
        saveButton.setTooltip(saved ? "Saved in Test Tracks" : "Save this song as a test track");
    }

    void togglePlay()
    {
        auto& src = engine.source;
        if (! src.hasFile()) { chooseFile(); return; }
        if (static_cast<InputMode>(src.inputMode.load()) != InputMode::file) src.inputMode = static_cast<int>(InputMode::file);
        if (! engine.isRunning() && onToggleAudio) onToggleAudio();
        if (src.player.isPlaying()) src.stopFile(); else src.startFile();
    }

    juce::String savedIdForCurrent() const
    {
        const auto name = engine.source.getFileName();
        for (auto& t : tracks.tracks()) if (juce::File(t.file).getFileName() == name) return t.id;
        if (auto d = engine.getLoadedTrackData()) if (auto* t = tracks.findByFile(d->file)) return t->id;
        return {};
    }

    // ids: 1 load file, 2 save current, 3 remove current from library, 100+ saved tracks
    void rebuildTrackBox()
    {
        lastTrackCount = (int) tracks.tracks().size();
        trackBox.clear(juce::dontSendNotification);
        trackBox.addItem("Load audio file...", 1);
        trackBox.addItem("Save current as test track", 2);
        trackBox.addItem("Remove current from test tracks", 3);
        if (! tracks.tracks().empty())
        {
            trackBox.addSeparator();
            trackBox.addSectionHeading("TEST TRACKS");
            int id = 100, ti = 0;
            for (auto& t : tracks.tracks())
            {
                juce::String label = t.name;
                if (t.lufsI > -70.0f) label << "   " << juce::String(t.lufsI, 1) << " LUFS";
                trackBox.addItem(label, id++);
                // sections: ids 10000 + track * 100 + section
                for (int si = 0; si < (int) t.sections.size() && si < 99; ++si)
                {
                    const auto& sc = t.sections[(size_t) si];
                    trackBox.addItem(juce::String::fromUTF8("      \xe2\x80\xba ") + sc.name + "   " + WaveformView::timeText(sc.start).upToFirstOccurrenceOf(".", false, false)
                                         + "-" + WaveformView::timeText(sc.end).upToFirstOccurrenceOf(".", false, false),
                                     10000 + ti * 100 + si);
                }
                ++ti;
            }
        }
        selectCurrentInBox();
    }

    void selectCurrentInBox()
    {
        const auto id = savedIdForCurrent();
        int i = 100;
        for (auto& t : tracks.tracks()) { if (t.id == id) { trackBox.setSelectedId(i, juce::dontSendNotification); return; } ++i; }
        const auto name = engine.source.getFileName();
        trackBox.setSelectedId(0, juce::dontSendNotification);
        trackBox.setText(name.isNotEmpty() ? juce::File(name).getFileNameWithoutExtension() + "  (not saved)" : juce::String(), juce::dontSendNotification);
    }

    void trackChosen()
    {
        const int id = trackBox.getSelectedId();
        if (id == 1) { selectCurrentInBox(); chooseFile(); return; }
        if (id == 2) { selectCurrentInBox(); saveCurrent(); return; }
        if (id == 3)
        {
            const auto cur = savedIdForCurrent();
            selectCurrentInBox();
            if (cur.isEmpty()) { flash("This song is not in Test Tracks"); return; }
            // the engine keeps playing its in-memory copy; only the library entry (and its stored copy) go
            tracks.remove(cur);
            rebuildTrackBox();
            flash("Removed from Test Tracks (the stored copy went to the Recycle Bin)");
            return;
        }
        if (id >= 10000)
        {
            const auto ti = (size_t) ((id - 10000) / 100), si = (size_t) ((id - 10000) % 100);
            if (ti >= tracks.tracks().size() || si >= tracks.tracks()[ti].sections.size()) return;
            const auto t = tracks.tracks()[ti];
            playSection(t, t.sections[si]);
            return;
        }
        if (id >= 100)
        {
            const auto idx = (size_t) (id - 100);
            if (idx >= tracks.tracks().size()) return;
            const auto t = tracks.tracks()[idx];
            if (! t.getFile().existsAsFile()) { flash("The stored copy of \"" + t.name + "\" is missing"); return; }
            engine.source.player.setLoopRegion(t.loopStart, t.loopEnd);
            engine.source.setLooping(t.loopOn);
            loadFile(t.getFile(), t.id, t.lastPosition);
        }
    }

    // Loops one section of a saved test track (loading the song first if another one is playing).
    void playSection(const TestTrack& t, const TrackSection& sc)
    {
        engine.source.player.setLoopRegion(sc.start, sc.end);
        engine.source.setLooping(true);
        if (savedIdForCurrent() == t.id) engine.source.seekFile(sc.start);
        else loadFile(t.getFile(), t.id, sc.start);
        selectCurrentInBox();
        flash(sc.name + (sc.purpose.isNotEmpty() ? "  -  " + sc.purpose : juce::String()));
    }

  public:
    // Control port / other views: loop a section by name (case-insensitive prefix match).
    bool playSectionNamed(const juce::String& trackId, const juce::String& name)
    {
        for (auto& t : tracks.tracks())
            if (t.id == trackId)
                for (auto& sc : t.sections)
                    if (sc.name.startsWithIgnoreCase(name)) { playSection(t, sc); return true; }
        return false;
    }
  private:

    void loadFile(const juce::File& f, const juce::String& trackId, double startAt = 0.0)
    {
        engine.clearLastTrackError();
        engine.loadTrackAsync(f, startAt, engine.isRunning() && engine.source.player.isPlaying());
        if (onTrackSelected) onTrackSelected(trackId.isNotEmpty() ? trackId : f.getFullPathName());
    }

    void chooseFile()
    {
        chooser = std::make_unique<juce::FileChooser>("Choose an audio file", juce::File(), trackio::wildcard());
        chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                             [this](const juce::FileChooser& fc)
                             {
                                 const auto f = fc.getResult();
                                 if (f.existsAsFile()) loadFile(f, {});
                             });
    }

    void saveCurrent()
    {
        auto data = engine.getLoadedTrackData();
        if (data == nullptr) { flash("Load a song first"); return; }
        if (savedIdForCurrent().isNotEmpty()) { flash("Already in Test Tracks"); return; }
        juce::String err;
        const auto id = tracks.add(data->file, data.get(), err);
        if (id.isEmpty()) { flash(err); return; }
        if (auto* t = tracks.find(id))
        {
            t->loopOn = engine.source.isLooping();
            t->loopStart = engine.source.player.getLoopStart(); t->loopEnd = engine.source.player.getLoopEnd();
            tracks.save();
        }
        if (onTrackSelected) onTrackSelected(id);
        rebuildTrackBox();
        flash("Saved \"" + data->name + "\" to Test Tracks");
    }

    void flash(const juce::String& m) { message = m; messageTime = juce::Time::getMillisecondCounter(); repaint(); }

    PlaybackEngine& engine;
    TestTrackLibrary& tracks;
    WaveformView wave;
    IconButton powerButton { Icon::power, "Start / stop the audio device" };
    IconButton rewindButton { Icon::rewind, "Rewind (to the loop start)" };
    IconButton playButton { Icon::play, "Play / pause the test track (Space)" };
    IconButton loopButton { Icon::loop, "Loop (shift-drag on the waveform to set a region)" };
    IconButton saveButton { Icon::starOutline, "Save this song as a test track" };
    juce::TextButton abButton, matchButton, normButton;
    juce::ComboBox sourceBox, trackBox, monitorBox;
    juce::Slider outLevel;
    std::unique_ptr<juce::FileChooser> chooser;
    juce::Rectangle<int> timeArea, infoArea, meterArea, outLabelArea;
    float meterDb[2] = { kFloorDb, kFloorDb };
    juce::String shownTrack, message;
    juce::uint32 messageTime = 0;
    int lastTrackCount = -1;
};
} // namespace zoro::ui
