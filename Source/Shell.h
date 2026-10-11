#pragma once

// Zoro VST Viewer 3 - the main window shell.
//
//   +-------------------------------------------------------------------------------------------+
//   | top bar: library | ZORO VIEWER 3 | STUDIO  CHAIN  GRID  PRESETS |  chips  | AUDIO | device |
//   +---------+---------------------------------------------------------------------------------+
//   | library | STUDIO : the plugin editor + Info / Parameters / Diagnose / State / Audit / Play  |
//   | drawer  | CHAIN  : node canvas (the chain graph)                                             |
//   | (kept   | GRID   : every plugin as a preview card                                            |
//   | from    | PRESETS: Preset Builder for the focused plugin                                    |
//   |  2.5)   |                                                                                   |
//   +---------+---------------------------------------------------------------------------------+
//   | transport: audio | rewind play loop | source | test track | waveform | A/B MATCH NORM | out |
//   +-------------------------------------------------------------------------------------------+
//
// Ctrl+1..6 switch sections (5 = SHOOTOUT, 6 = DNA), Ctrl+P / Ctrl+K open the library, Space plays / pauses the test track.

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

class Shell final : public juce::Component, public juce::DragAndDropContainer
{
public:
    static constexpr int kDrawerW = 330;
    static constexpr int kStripW = 30;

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

        addAndMakeVisible(drawer);
        drawer.setVisible(open);
        drawer.onHover = [this](const HoverPreview& p)
        {
            if (! open) return;
            auto hp = p;
            hp.rowY = drawer.localPointToGlobal(juce::Point<int>(0, p.rowY)).y;
            popup.show(hp, getScreenBounds().withTrimmedLeft(kDrawerW));
        };
        drawer.onHoverEnd = [this] { popup.hide(); };
        addAndMakeVisible(toggle);
        toggle.setTooltip("Plugin library (Ctrl+P)");
        toggle.onClick = [this] { setDrawerOpen(! open, false); };
        updateToggle();

        addChildComponent(canvas);
        addChildComponent(grid);
        addChildComponent(presets);
        addChildComponent(shootout);
        addChildComponent(dnaView);
        grid.onOpen = [this](const PluginEntry& entry) { if (actions.openPlugin) actions.openPlugin(entry); };
        grid.onAddToChain = [this](const PluginEntry& entry, bool parallel) { if (actions.addToChain) actions.addToChain(entry, parallel); setSection(Section::chain); };

        addAndMakeVisible(placeholder);
        placeholder.setJustificationType(juce::Justification::centred);
        placeholder.setColour(juce::Label::textColourId, col::dim);
        placeholder.setFont(uiFont(14.0f));
        placeholder.setText("STUDIO\n\nNo plugin in the focused node.\n\nPick one in the library drawer or the GRID,\n"
                            "or build a chain on the CHAIN page (drag plugins from the drawer onto it).\n\n"
                            "Your test track keeps playing while you switch plugins.", juce::dontSendNotification);

        addAndMakeVisible(transport);
        transport.onToggleAudio = [this] { toggleAudio(); };
        transport.onTrackSelected = [this](const juce::String& k) { if (actions.onTrackSelected) actions.onTrackSelected(k); };

        setWantsKeyboardFocus(true);
        setSection(Section::studio);
        top.setLibraryOpen(open);
    }

    ~Shell() override
    {
        thumbs.onChanged = nullptr;
        engine.onChainChanged = nullptr;
        presets.setTarget(nullptr, {}, {});
    }

    //------------------------------------------------------------------------------ API used by the app
    PluginDrawer& getDrawer() { return drawer; }
    PluginGrid& getGrid() { return grid; }
    ChainCanvas& getCanvas() { return canvas; }
    TransportBar& getTransport() { return transport; }
    ShootoutView& getShootout() { return shootout; }
    DnaView& getDna() { return dnaView; }
    ThumbnailCache& getThumbnails() { return thumbs; }
    bool isDrawerOpen() const { return open; }
    void toggleDrawer() { setDrawerOpen(! open, false); }
    Section getSection() const { return section; }

    void setDrawerOpen(bool shouldOpen, bool /*resizeWindow*/)
    {
        if (shouldOpen == open) { if (open) drawer.focusSearch(); return; }
        open = shouldOpen;
        drawer.setVisible(open);
        if (! open) popup.hide();
        updateToggle();
        top.setLibraryOpen(open);
        resized();
        if (open) drawer.focusSearch();
    }

    // The Studio page: the app's MainComponent for the focused plugin (or nullptr).
    void setReviewComponent(std::unique_ptr<juce::Component> comp)
    {
        studio = std::move(comp);
        if (studio != nullptr) addChildComponent(studio.get());
        updateVisibility();
        resized();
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
        if (s == Section::grid) grid.focusSearch();
        else if (s == Section::chain) canvas.grabKeyboardFocus();
        else if (s == Section::shootout) shootout.grabKeyboardFocus();
    }

    void refreshTracks() { transport.refreshTracks(); }

    //------------------------------------------------------------------------------ Component
    bool keyPressed(const juce::KeyPress& k) override
    {
        const auto mods = k.getModifiers();
        if (mods.isCommandDown())
        {
            const int c = k.getKeyCode();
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
        if (! open)
        {
            auto strip = content().withX(0).withWidth(kStripW);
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
        contentArea = b;
        placeholder.setBounds(b);
        if (studio != nullptr) studio->setBounds(b);
        canvas.setBounds(b);
        grid.setBounds(b);
        presets.setBounds(b);
        shootout.setBounds(b);
        dnaView.setBounds(b);
    }

private:
    juce::Rectangle<int> content() const { return contentArea; }

    void updateVisibility()
    {
        const bool st = section == Section::studio;
        // a plugin editor is a native child window: it must be hidden, not just covered
        if (studio != nullptr) studio->setVisible(st);
        placeholder.setVisible(st && studio == nullptr);
        canvas.setVisible(section == Section::chain);
        grid.setVisible(section == Section::grid);
        presets.setVisible(section == Section::presets);
        shootout.setVisible(section == Section::shootout);
        dnaView.setVisible(section == Section::dna);
        if (! st) popup.hide();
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
    juce::Rectangle<int> contentArea;
    Section section = Section::studio;
    bool open = true;
};
} // namespace zoro::ui
