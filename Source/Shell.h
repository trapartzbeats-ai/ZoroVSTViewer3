#pragma once

// Zoro VST Viewer 3 - the main window shell.
//
//   +-------------------------------------------------------------------------------------------+
//   | top bar: library | ZORO VIEWER 3 | STUDIO CHAIN GRID PRESETS SHOOTOUT DNA | expand full detach |
//   +---------+---------------------------------------------------------------------------------+
//   | library | the current section                                                               |
//   | drawer  |                                                                                   |
//   +---------+---------------------------------------------------------------------------------+
//   | transport: audio | rewind play loop | source | test track | waveform | A/B MATCH NORM | out |
//   +-------------------------------------------------------------------------------------------+
//
// Every section lives in a SectionHost. A host sits in the main window, or is DETACHED into its own
// resizable window (a second monitor for the Grid, a big Chain canvas, a plugin editor on its own...).
// Detached windows can go full screen; the main window can EXPAND (library and transport hidden) or
// go full screen. The layout (which sections are detached, where, how big) is remembered.
// Future sections - a mixer console, an arrange view - get all of this by being a SectionHost.
//
// Keys: Ctrl+1..6 sections, Ctrl+P / Ctrl+K library, Space play / pause, F11 full screen,
// Ctrl+Shift+E expand, Ctrl+Shift+D detach / dock the current section, Esc leaves full screen.

#include "ShellUI.h"
#include "ChainCanvas.h"
#include "PluginGrid.h"
#include "PresetBuilder.h"
#include "ShootoutView.h"
#include "DnaView.h"
#include "PluginLibrary.h"

namespace zoro::ui
{
struct ShellActions
{
    std::function<void(const PluginEntry&)> openPlugin;                   // load into the focused node, show the Studio
    std::function<void(const PluginEntry&, bool parallel)> addToChain;     // new node after / beside the focused one
    std::function<void()> beforeAudioStart;                                // stop legacy timers
    std::function<void(const juce::String&)> onTrackSelected;              // test track id or file path
    ChainActions chain;
    ShootoutActions shootout;
    DnaActions dna;
};

inline const char* sectionName(Section s)
{
    static const char* names[] = { "Studio", "Chain", "Plugin Library Grid", "Presets", "Shootout", "Plugin DNA" };
    return names[juce::jlimit(0, kNumSections - 1, static_cast<int>(s))];
}

//==============================================================================
// Holds one section's page. It is the unit that moves between the main window and its own window.
class SectionHost final : public juce::Component
{
public:
    explicit SectionHost(juce::Component* p = nullptr) { setPage(p); }

    void setPage(juce::Component* p)
    {
        if (page != nullptr && page->getParentComponent() == this) removeChildComponent(page);
        page = p;
        if (page != nullptr) { addAndMakeVisible(page); page->setBounds(getLocalBounds()); }
    }

    juce::Component* getPage() const { return page; }
    void resized() override { if (page != nullptr) page->setBounds(getLocalBounds()); }
    void paint(juce::Graphics& g) override { g.fillAll(col::bg); }

private:
    juce::Component* page = nullptr;
};

//==============================================================================
// A detached section: its own resizable window with a slim header (name, full screen, dock back).
class DetachedSectionWindow final : public juce::DocumentWindow
{
public:
    DetachedSectionWindow(Section s, SectionHost& host, std::function<void()> dock)
        : juce::DocumentWindow(juce::String("Zoro Viewer 3 - ") + sectionName(s), col::bg, juce::DocumentWindow::allButtons),
          frame(s, host, *this, std::move(dock))
    {
        setUsingNativeTitleBar(true);
        setContentNonOwned(&frame, false);
        setResizable(true, false);
        setResizeLimits(480, 320, 10000, 10000);
    }

    ~DetachedSectionWindow() override { clearContentComponent(); }

    void closeButtonPressed() override { frame.requestDock(); }

    bool keyPressed(const juce::KeyPress& k) override
    {
        if (k == juce::KeyPress(juce::KeyPress::F11Key)) { setFullScreen(! isFullScreen()); frame.repaint(); return true; }
        if (k == juce::KeyPress::escapeKey && isFullScreen()) { setFullScreen(false); return true; }
        return juce::DocumentWindow::keyPressed(k);
    }

private:
    struct Frame final : juce::Component
    {
        Frame(Section s, SectionHost& h, DetachedSectionWindow& w, std::function<void()> d)
            : section(s), host(h), window(w), dock(std::move(d))
        {
            addAndMakeVisible(host);
            for (auto* b : { &fullButton, &dockButton }) addAndMakeVisible(b);
            fullButton.onClick = [this] { window.setFullScreen(! window.isFullScreen()); repaint(); };
            dockButton.onClick = [this] { requestDock(); };
        }
        ~Frame() override { removeChildComponent(&host); }

        void requestDock()
        {
            // never destroy the window from inside its own callback
            auto d = dock;
            juce::MessageManager::callAsync([d] { if (d) d(); });
        }

        void resized() override
        {
            auto r = getLocalBounds();
            auto head = r.removeFromTop(kHeader).reduced(8, 4);
            dockButton.setBounds(head.removeFromRight(110)); head.removeFromRight(6);
            fullButton.setBounds(head.removeFromRight(122));
            host.setBounds(r);
        }

        void paint(juce::Graphics& g) override
        {
            auto head = getLocalBounds().removeFromTop(kHeader);
            g.setColour(col::panel); g.fillRect(head);
            g.setColour(col::border); g.fillRect(0, head.getBottom() - 1, getWidth(), 1);
            g.setColour(col::text); g.setFont(uiFont(13.0f, true));
            g.drawText(juce::String(sectionName(section)).toUpperCase(), head.reduced(14, 0), juce::Justification::centredLeft);
            fullButton.setLabel(window.isFullScreen() ? "EXIT FULL" : "FULL SCREEN");
        }

        static constexpr int kHeader = 36;
        Section section;
        SectionHost& host;
        DetachedSectionWindow& window;
        std::function<void()> dock;
        IconButton fullButton { Icon::fullscreen, "Full screen (F11, Esc to leave)", "FULL SCREEN" };
        IconButton dockButton { Icon::dock, "Put this section back in the main window", "DOCK BACK" };
    };

    Frame frame;
};

//==============================================================================
class Shell final : public juce::Component, public juce::DragAndDropContainer
{
public:
    static constexpr int kDrawerW = 330;
    static constexpr int kStripW = 30;
    static constexpr int kDetachedHeaderH = 36;   // the header strip of a detached section window

    Shell(PluginLibrary& lib, PlaybackEngine& e, TestTrackLibrary& tracks, ShellActions a, juce::Image logoImage, bool drawerStartsOpen)
        : engine(e), actions(std::move(a)),
          top(e, logoImage),
          drawer(lib, thumbs, [this](const PluginEntry& entry) { if (actions.openPlugin) actions.openPlugin(entry); }, logoImage),
          canvas(e, lib, actions.chain),
          grid(lib, thumbs),
          shootout(e, lib, actions.shootout),
          dnaView(lib, actions.dna),
          transport(e, tracks),
          open(drawerStartsOpen)
    {
        thumbs.onChanged = [this] { drawer.thumbsChanged(); grid.thumbsChanged(); };
        engine.onChainChanged = [this] { canvas.refresh(); };

        addAndMakeVisible(top);
        top.onSection = [this](Section s) { setSection(s); };
        top.onToggleLibrary = [this] { setDrawerOpen(! open, false); };
        top.onToggleAudio = [this] { toggleAudio(); };
        top.onDevice = [this] { showDeviceSettings(); };
        top.onExpand = [this] { setExpanded(! expanded); };
        top.onFullScreen = [this] { toggleFullScreen(); };
        top.onDetach = [this] { if (isDetached(section)) dockSection(section); else detachSection(section); };

        addAndMakeVisible(drawer);
        drawer.setVisible(open);
        drawer.onHover = [this](const HoverPreview& p)
        {
            if (! open || expanded) return;
            auto hp = p;
            hp.rowY = drawer.localPointToGlobal(juce::Point<int>(0, p.rowY)).y;
            popup.show(hp, getScreenBounds().withTrimmedLeft(kDrawerW));
        };
        drawer.onHoverEnd = [this] { popup.hide(); };
        addAndMakeVisible(toggle);
        toggle.setTooltip("Plugin library (Ctrl+P)");
        toggle.onClick = [this] { setDrawerOpen(! open, false); };
        updateToggle();

        placeholder.setJustificationType(juce::Justification::centred);
        placeholder.setColour(juce::Label::textColourId, col::dim);
        placeholder.setFont(uiFont(14.0f));
        placeholder.setText("STUDIO\n\nNo plugin in the focused node.\n\nPick one in the library drawer or the GRID,\n"
                            "or build a chain on the CHAIN page (drag plugins from the drawer onto it).\n\n"
                            "Your test track keeps playing while you switch plugins.", juce::dontSendNotification);

        hosts[(size_t) Section::studio].setPage(&placeholder);
        hosts[(size_t) Section::chain].setPage(&canvas);
        hosts[(size_t) Section::grid].setPage(&grid);
        hosts[(size_t) Section::presets].setPage(&presets);
        hosts[(size_t) Section::shootout].setPage(&shootout);
        hosts[(size_t) Section::dna].setPage(&dnaView);
        for (auto& h : hosts) addChildComponent(h);

        grid.onOpen = [this](const PluginEntry& entry) { if (actions.openPlugin) actions.openPlugin(entry); };
        grid.onAddToChain = [this](const PluginEntry& entry, bool parallel) { if (actions.addToChain) actions.addToChain(entry, parallel); setSection(Section::chain); };

        // shown in the main window for a section that is in its own window
        addChildComponent(detachedNotice);
        detachedNotice.onShow = [this] { if (auto* w = windowFor(section)) { w->setVisible(true); w->toFront(true); } };
        detachedNotice.onDock = [this] { dockSection(section); };

        addAndMakeVisible(transport);
        transport.onToggleAudio = [this] { toggleAudio(); };
        transport.onTrackSelected = [this](const juce::String& k) { if (actions.onTrackSelected) actions.onTrackSelected(k); };

        setWantsKeyboardFocus(true);
        setSection(Section::studio);
        top.setLibraryOpen(open);
    }

    ~Shell() override
    {
        saveLayout();
        // detached windows show hosts that belong to this component: close them first
        for (auto& w : windows) w = nullptr;
        thumbs.onChanged = nullptr;
        engine.onChainChanged = nullptr;
        presets.setTarget(nullptr, {}, {});
        hosts[(size_t) Section::studio].setPage(nullptr);
    }

    //------------------------------------------------------------------------------ API used by the app
    PluginDrawer& getDrawer() { return drawer; }
    PluginGrid& getGrid() { return grid; }
    ChainCanvas& getCanvas() { return canvas; }
    TransportBar& getTransport() { return transport; }
    ShootoutView& getShootout() { return shootout; }
    DnaView& getDna() { return dnaView; }
    ThumbnailCache& getThumbnails() { return thumbs; }
    bool isDrawerOpen() const { return open && ! expanded; }
    void toggleDrawer() { setDrawerOpen(! open, false); }
    Section getSection() const { return section; }

    void setDrawerOpen(bool shouldOpen, bool /*resizeWindow*/)
    {
        if (expanded && shouldOpen) setExpanded(false);
        if (shouldOpen == open) { if (open) drawer.focusSearch(); return; }
        open = shouldOpen;
        drawer.setVisible(open && ! expanded);
        if (! open) popup.hide();
        updateToggle();
        top.setLibraryOpen(open);
        resized();
        if (open) drawer.focusSearch();
    }

    // The Studio page: the app's MainComponent for the focused plugin (or nullptr). Goes wherever the
    // Studio host is (the main window or its own window).
    void setReviewComponent(std::unique_ptr<juce::Component> comp)
    {
        auto& host = hosts[(size_t) Section::studio];
        host.setPage(nullptr);
        studio = std::move(comp);
        host.setPage(studio != nullptr ? studio.get() : static_cast<juce::Component*>(&placeholder));
        updateVisibility();
    }

    void setCurrentPlugin(const juce::String& path) { drawer.setCurrentPlugin(path); grid.setCurrentPlugin(path); }

    // Call with nullptr BEFORE the plugin is destroyed.
    void setPresetTarget(juce::AudioProcessor* p, const juce::String& name, const juce::String& path) { presets.setTarget(p, name, path); }

    void setSection(Section s)
    {
        section = s;
        top.setSection(s);
        updateVisibility();
        resized();
        if (auto* w = windowFor(s)) { w->toFront(true); return; }
        if (s == Section::grid) grid.focusSearch();
        else if (s == Section::chain) canvas.grabKeyboardFocus();
        else if (s == Section::shootout) shootout.grabKeyboardFocus();
    }

    void refreshTracks() { transport.refreshTracks(); }

    //------------------------------------------------------------------------------ windows
    bool isDetached(Section s) const { return windows[(size_t) s] != nullptr; }
    juce::DocumentWindow* windowFor(Section s) const { return windows[(size_t) s].get(); }

    // Moves a section into its own resizable window (bounds remembered per section).
    void detachSection(Section s, juce::Rectangle<int> bounds = {}, bool fullScreen = false)
    {
        auto& slot = windows[(size_t) s];
        if (slot != nullptr) { slot->toFront(true); return; }
        auto& host = hosts[(size_t) s];
        removeChildComponent(&host);
        slot = std::make_unique<DetachedSectionWindow>(s, host, [this, s] { dockSection(s); });
        host.setVisible(true);
        if (bounds.isEmpty()) bounds = lastBounds[(size_t) s];
        if (bounds.isEmpty() || ! onSomeScreen(bounds))
        {
            const auto area = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()->userArea;
            bounds = juce::Rectangle<int>(juce::jmin(1280, area.getWidth() - 80), juce::jmin(820, area.getHeight() - 80))
                         .withCentre(area.getCentre().translated(40, 30));
        }
        slot->setBounds(bounds);
        slot->setVisible(true);
        if (fullScreen) slot->setFullScreen(true);
        slot->toFront(true);
        updateVisibility();
        resized();
        saveLayout();
    }

    // Puts a detached section back into the main window.
    void dockSection(Section s)
    {
        auto& slot = windows[(size_t) s];
        if (slot == nullptr) return;
        if (! slot->isFullScreen()) lastBounds[(size_t) s] = slot->getBounds();
        slot = nullptr;                                   // the frame releases the host
        addChildComponent(hosts[(size_t) s]);
        updateVisibility();
        resized();
        saveLayout();
    }

    // Expanded: the section gets the whole window (library and transport hidden; top bar stays).
    void setExpanded(bool on)
    {
        expanded = on;
        drawer.setVisible(open && ! expanded);
        toggle.setVisible(! expanded);
        transport.setVisible(! expanded);
        if (expanded) popup.hide();
        updateVisibility();
        resized();
        repaint();
    }
    bool isExpanded() const { return expanded; }

    void toggleFullScreen()
    {
        if (auto* w = findParentComponentOfClass<juce::DocumentWindow>())
        {
            w->setFullScreen(! w->isFullScreen());
            updateWindowState();
        }
    }

    // Remote / test helpers
    juce::var describeLayout() const
    {
        juce::Array<juce::var> det;
        for (int i = 0; i < kNumSections; ++i)
            if (auto* w = windows[(size_t) i].get())
            {
                auto* o = new juce::DynamicObject();
                o->setProperty("section", sectionName(static_cast<Section>(i)));
                o->setProperty("index", i);
                o->setProperty("x", w->getX()); o->setProperty("y", w->getY());
                o->setProperty("width", w->getWidth()); o->setProperty("height", w->getHeight());
                o->setProperty("fullScreen", w->isFullScreen());
                det.add(juce::var(o));
            }
        auto* r = new juce::DynamicObject();
        r->setProperty("section", sectionName(section));
        r->setProperty("expanded", expanded);
        if (auto* w = findParentComponentOfClass<juce::DocumentWindow>()) r->setProperty("mainFullScreen", w->isFullScreen());
        r->setProperty("detached", det);
        return juce::var(r);
    }

    void setDetachedFullScreen(Section s, bool on) { if (auto* w = windowFor(s)) w->setFullScreen(on); }

    // Restores the detached windows from the last session (call after the shell is on screen).
    void restoreLayout()
    {
        const auto v = juce::JSON::parse(layoutFile());
        if (! v.isObject()) return;
        if (auto* arr = v["lastBounds"].getArray())
            for (int i = 0; i < arr->size() && i < kNumSections; ++i)
            {
                const auto b = (*arr)[i];
                lastBounds[(size_t) i] = { (int) b["x"], (int) b["y"], (int) b["width"], (int) b["height"] };
            }
        if (auto* arr = v["detached"].getArray())
            for (auto& d : *arr)
            {
                const int i = (int) d["index"];
                if (i < 0 || i >= kNumSections) continue;
                detachSection(static_cast<Section>(i), { (int) d["x"], (int) d["y"], (int) d["width"], (int) d["height"] }, (bool) d["fullScreen"]);
            }
        if ((bool) v["expanded"]) setExpanded(true);
    }

    //------------------------------------------------------------------------------ Component
    bool keyPressed(const juce::KeyPress& k) override
    {
        const auto mods = k.getModifiers();
        if (k == juce::KeyPress(juce::KeyPress::F11Key)) { toggleFullScreen(); return true; }
        if (k == juce::KeyPress::escapeKey)
        {
            if (auto* w = findParentComponentOfClass<juce::DocumentWindow>(); w != nullptr && w->isFullScreen()) { toggleFullScreen(); return true; }
            if (expanded) { setExpanded(false); return true; }
        }
        if (mods.isCommandDown())
        {
            const int c = k.getKeyCode();
            if (mods.isShiftDown() && (c == 'E' || c == 'e')) { setExpanded(! expanded); return true; }
            if (mods.isShiftDown() && (c == 'D' || c == 'd')) { if (isDetached(section)) dockSection(section); else detachSection(section); return true; }
            if (c >= '1' && c < '1' + kNumSections) { setSection(static_cast<Section>(c - '1')); return true; }
            if (c == 'P' || c == 'K' || c == 'p' || c == 'k') { setDrawerOpen(true, false); drawer.focusSearch(); return true; }
        }
        if (k == juce::KeyPress::spaceKey && dynamic_cast<juce::TextEditor*>(getCurrentlyFocusedComponent()) == nullptr)
        {
            auto& src = engine.source;
            if (src.hasFile())
            {
                if (! engine.isRunning()) toggleAudio();
                if (src.player.isPlaying()) src.stopFile(); else src.startFile();
                return true;
            }
        }
        return false;
    }

    void paint(juce::Graphics& g) override
    {
        g.fillAll(col::bg);
        if (! open && ! expanded)
        {
            auto strip = contentArea.withX(0).withWidth(kStripW);
            g.setColour(col::panel); g.fillRect(strip);
            g.setColour(col::border); g.fillRect(strip.getRight() - 1, strip.getY(), 1, strip.getHeight());
            juce::Graphics::ScopedSaveState ss(g);
            g.addTransform(juce::AffineTransform::rotation(-juce::MathConstants<float>::halfPi, 15.0f, (float) strip.getY() + 60.0f));
            g.setColour(col::dim); g.setFont(uiFont(11.0f, true));
            g.drawText("PLUGIN LIBRARY", juce::Rectangle<int>(-85, strip.getY() + 50, 200, 20), juce::Justification::centredLeft);
        }
    }

    void resized() override
    {
        auto b = getLocalBounds();
        top.setBounds(b.removeFromTop(TopBar::kHeight));
        if (! expanded)
        {
            transport.setBounds(b.removeFromBottom(TransportBar::kHeight));
            if (open)
            {
                drawer.setBounds(b.removeFromLeft(kDrawerW));
                toggle.setBounds(kDrawerW - 40, b.getY() + 9, 28, 26);
            }
            else
            {
                b.removeFromLeft(kStripW);
                toggle.setBounds(1, b.getY() + 9, 28, 26);
            }
        }
        contentArea = b;
        for (int i = 0; i < kNumSections; ++i)
            if (! isDetached(static_cast<Section>(i))) hosts[(size_t) i].setBounds(b);
        detachedNotice.setBounds(b);
        updateWindowState();
    }

private:
    //------------------------------------------------------------------------------ notice for a detached section
    struct DetachedNotice final : juce::Component
    {
        DetachedNotice()
        {
            for (auto* b : { &showButton, &dockButton }) addAndMakeVisible(b);
            showButton.onClick = [this] { if (onShow) onShow(); };
            dockButton.onClick = [this] { if (onDock) onDock(); };
        }
        std::function<void()> onShow, onDock;
        juce::String name;
        void paint(juce::Graphics& g) override
        {
            g.fillAll(col::bg);
            auto r = getLocalBounds().withSizeKeepingCentre(520, 200);
            drawIcon(g, Icon::detach, r.removeFromTop(56).withSizeKeepingCentre(40, 40).toFloat(), col::warn);
            g.setColour(col::text); g.setFont(uiFont(16.0f, true));
            g.drawText(name.toUpperCase() + " is in its own window", r.removeFromTop(30), juce::Justification::centred);
            g.setColour(col::dim); g.setFont(uiFont(12.5f));
            g.drawText("Move it to any screen and resize it freely. Docking brings it back here.", r.removeFromTop(24), juce::Justification::centred);
        }
        void resized() override
        {
            auto r = getLocalBounds().withSizeKeepingCentre(520, 200).withTrimmedTop(126).removeFromTop(34);
            auto row = r.withSizeKeepingCentre(300, 34);
            showButton.setBounds(row.removeFromLeft(145)); row.removeFromLeft(10);
            dockButton.setBounds(row);
        }
        IconButton showButton { Icon::detach, "Bring the window to the front", "SHOW WINDOW" };
        IconButton dockButton { Icon::dock, "Put it back in the main window", "DOCK BACK" };
    };

    void updateVisibility()
    {
        for (int i = 0; i < kNumSections; ++i)
        {
            const auto s = static_cast<Section>(i);
            // detached hosts are always visible in their own window; docked ones only when current.
            // (A plugin editor is a native child window: it must be hidden, not just covered.)
            hosts[(size_t) i].setVisible(isDetached(s) || s == section);
        }
        const bool currentDetached = isDetached(section);
        detachedNotice.name = sectionName(section);
        detachedNotice.setVisible(currentDetached);
        if (currentDetached) detachedNotice.repaint();
        if (section != Section::studio || isDetached(Section::studio)) popup.hide();
        updateWindowState();
    }

    void updateWindowState()
    {
        int mask = 0;
        for (int i = 0; i < kNumSections; ++i) if (isDetached(static_cast<Section>(i))) mask |= (1 << i);
        bool full = false;
        if (auto* w = findParentComponentOfClass<juce::DocumentWindow>()) full = w->isFullScreen();
        top.setWindowState(expanded, full, mask, isDetached(section));
    }

    static bool onSomeScreen(juce::Rectangle<int> r)
    {
        for (auto& d : juce::Desktop::getInstance().getDisplays().displays)
            if (d.userArea.intersects(r.withHeight(40))) return true;   // the title bar must be reachable
        return false;
    }

    static juce::File layoutFile() { return appDataDir().getChildFile("ui-layout.json"); }

    void saveLayout() const
    {
        juce::Array<juce::var> det, last;
        for (int i = 0; i < kNumSections; ++i)
        {
            auto b = lastBounds[(size_t) i];
            if (auto* w = windows[(size_t) i].get())
            {
                if (! w->isFullScreen()) b = w->getBounds();
                auto* o = new juce::DynamicObject();
                o->setProperty("index", i); o->setProperty("section", sectionName(static_cast<Section>(i)));
                o->setProperty("x", b.getX()); o->setProperty("y", b.getY());
                o->setProperty("width", b.getWidth()); o->setProperty("height", b.getHeight());
                o->setProperty("fullScreen", w->isFullScreen());
                det.add(juce::var(o));
            }
            auto* lb = new juce::DynamicObject();
            lb->setProperty("x", b.getX()); lb->setProperty("y", b.getY()); lb->setProperty("width", b.getWidth()); lb->setProperty("height", b.getHeight());
            last.add(juce::var(lb));
        }
        auto* root = new juce::DynamicObject();
        root->setProperty("schema", "zoro-viewer-ui-layout/1");
        root->setProperty("expanded", expanded);
        root->setProperty("detached", det);
        root->setProperty("lastBounds", last);
        layoutFile().replaceWithText(juce::JSON::toString(juce::var(root), false));
    }

    void updateToggle() { toggle.setButtonText(open ? juce::String::fromUTF8("\xc2\xab") : juce::String::fromUTF8("\xc2\xbb")); }

    void toggleAudio()
    {
        if (engine.isRunning()) { engine.stop(); return; }
        if (actions.beforeAudioStart) actions.beforeAudioStart();
        engine.analysis.reset();
        const auto err = engine.start();
        if (err.isNotEmpty())
            juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, "Audio device", err);
    }

    void showDeviceSettings()
    {
        const auto err = engine.initialiseDevice();
        juce::ignoreUnused(err);
        auto* sel = new juce::AudioDeviceSelectorComponent(engine.deviceManager, 0, 2, 0, 2, true, false, true, false);
        sel->setSize(500, 440);
        juce::DialogWindow::LaunchOptions o;
        o.content.setOwned(sel); o.dialogTitle = "Audio / MIDI devices";
        o.componentToCentreAround = this; o.dialogBackgroundColour = col::panel;
        o.escapeKeyTriggersCloseButton = true; o.useNativeTitleBar = true; o.resizable = false;
        o.launchAsync();
    }

    PlaybackEngine& engine;
    ShellActions actions;
    ThumbnailCache thumbs;            // shared by the drawer and the grid (declared first: destroyed last)
    TopBar top;
    PluginDrawer drawer;
    PreviewPopup popup;
    juce::TextButton toggle;
    juce::Label placeholder;
    std::unique_ptr<juce::Component> studio;
    ChainCanvas canvas;
    PluginGrid grid;
    PresetBuilder presets;
    ShootoutView shootout;
    DnaView dnaView;
    TransportBar transport;
    std::array<SectionHost, kNumSections> hosts;   // after the pages: destroyed before them
    DetachedNotice detachedNotice;
    std::array<std::unique_ptr<DetachedSectionWindow>, kNumSections> windows;   // last: destroyed first
    std::array<juce::Rectangle<int>, kNumSections> lastBounds {};
    juce::Rectangle<int> contentArea;
    Section section = Section::studio;
    bool open = true, expanded = false;
};
} // namespace zoro::ui
