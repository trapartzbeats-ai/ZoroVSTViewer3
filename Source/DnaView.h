#pragma once

// Zoro VST Viewer 3 - the DNA page (Plugin DNA UI).
//
// ANALYSE STUDIO PLUGIN measures a copy of the focused plugin with its current settings; ANALYSE FROM
// LIBRARY measures any plugin at its defaults. Both run on a background thread on their own instance,
// so playback and the chain are untouched. Saved DNA is listed on the left: click one to show it,
// Ctrl/Shift-click up to three more to overlay them, FIND SIMILAR ranks every saved DNA against the
// one shown, EXPORT PNG saves the card.

#include "PluginDNA.h"
#include "PluginLibrary.h"
#include "Theme.h"
#include <juce_gui_basics/juce_gui_basics.h>
#include <map>

namespace zoro::ui
{
struct DnaActions
{
    std::function<std::shared_ptr<juce::AudioProcessor>(const juce::String& path, juce::String& name, juce::String& error)> createPlugin;
    std::function<juce::AudioProcessor*()> focusedProcessor;
    std::function<juce::String()> focusedName, focusedPath;
};

class DnaView final : public juce::Component, private juce::Timer
{
public:
    DnaView(PluginLibrary& lib, DnaActions a) : library(lib), actions(std::move(a))
    {
        for (auto* b : { &analyseStudio, &analyseLibrary, &cancelButton, &similarButton, &exportButton, &deleteButton })
            addAndMakeVisible(b);
        analyseStudio.onClick = [this] { analyseFocused(); };
        analyseLibrary.onClick = [this] { showLibraryMenu(); };
        cancelButton.onClick = [this] { if (worker != nullptr) worker->probe->cancel = true; };
        similarButton.onClick = [this] { findSimilar(); };
        exportButton.onClick = [this] { exportPng(); };
        deleteButton.onClick = [this] { deleteShown(); };
        listModel.owner = this;
        list.setModel(&listModel);
        list.setRowHeight(40);
        list.setColour(juce::ListBox::backgroundColourId, col::panel);
        list.setMultipleSelectionEnabled(false);
        addAndMakeVisible(list);
        reload();
        startTimerHz(10);
    }

    ~DnaView() override
    {
        stopTimer();
        if (worker != nullptr) { worker->probe->cancel = true; worker->stopThread(60000); }
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced(16, 12);
        header = r.removeFromTop(46);
        r.removeFromTop(6);
        auto left = r.removeFromLeft(320);
        r.removeFromLeft(16);
        cardArea = r;
        auto row = [&left](int h) { auto x = left.removeFromTop(h); left.removeFromTop(6); return x; };
        analyseStudio.setBounds(row(32));
        analyseLibrary.setBounds(row(32));
        progressArea = row(34);
        cancelButton.setBounds(progressArea.withLeft(progressArea.getRight() - 80).reduced(0, 6));
        left.removeFromTop(6);
        auto bottom = left.removeFromBottom(32);
        similarButton.setBounds(bottom.removeFromLeft(bottom.getWidth() / 3 - 4)); bottom.removeFromLeft(6);
        exportButton.setBounds(bottom.removeFromLeft(bottom.getWidth() / 2 - 3)); bottom.removeFromLeft(6);
        deleteButton.setBounds(bottom);
        left.removeFromBottom(6);
        listTitle = left.removeFromTop(18);
        list.setBounds(left);
    }

    void paint(juce::Graphics& g) override
    {
        g.fillAll(col::bg);
        auto head = header;
        g.setColour(col::text); g.setFont(uiFont(17.0f, true));
        g.drawText("PLUGIN DNA", head.removeFromTop(24), juce::Justification::centredLeft);
        g.setColour(col::dim); g.setFont(uiFont(12.0f));
        g.drawText("A measured fingerprint of what a plugin does to sound: response, dynamics, harmonics, time and stereo. Ctrl-click saved DNA to overlay up to four.",
                   head, juce::Justification::centredLeft, true);

        // progress / status
        auto p = progressArea.toFloat().reduced(0, 6);
        g.setColour(col::panel); g.fillRoundedRectangle(p, 5.0f);
        if (worker != nullptr)
        {
            g.setColour(col::accent.withAlpha(0.5f)); g.fillRoundedRectangle(p.withWidth(p.getWidth() * progress.load()), 5.0f);
        }
        g.setColour(col::text); g.setFont(uiFont(11.5f));
        g.drawText(status, p.reduced(8, 0), juce::Justification::centredLeft, true);

        g.setColour(col::dim); g.setFont(uiFont(11.0f, true));
        g.drawText("SAVED DNA  (" + juce::String((int) saved.size()) + ")" + (similarTo.isNotEmpty() ? "  -  ranked by similarity" : ""), listTitle, juce::Justification::centredLeft);

        std::vector<const DnaResult*> set;
        for (int i : shown) if (i >= 0 && i < (int) saved.size()) set.push_back(&saved[(size_t) i]);
        dna::paintCard(g, cardArea, set);
    }

    // Control port: run synchronously (blocks the message thread for the measurement).
    juce::var analyseSync(const juce::String& pathOrFocused, juce::String& error)
    {
        juce::String name, path = pathOrFocused, settings = "default";
        std::shared_ptr<juce::AudioProcessor> p;
        if (pathOrFocused.isEmpty() || pathOrFocused == "focused")
        {
            auto* f = actions.focusedProcessor ? actions.focusedProcessor() : nullptr;
            if (f == nullptr) { error = "no plugin in the Studio"; return {}; }
            path = actions.focusedPath();
            p = actions.createPlugin(path, name, error);
            if (p == nullptr) return {};
            juce::MemoryBlock st; f->getStateInformation(st);
            if (st.getSize() > 0) p->setStateInformation(st.getData(), (int) st.getSize());
            name = actions.focusedName(); settings = "current settings";
        }
        else
        {
            p = actions.createPlugin(path, name, error);
            if (p == nullptr) return {};
        }
        dna::Probe probe(p, name, path, settings);
        if (! probe.run(error)) return {};
        dna::save(probe.result);
        reload();
        showFile(probe.result.file);
        return probe.result.toVar();
    }

    juce::File exportShownTo(const juce::File& f)
    {
        std::vector<const DnaResult*> set;
        for (int i : shown) if (i >= 0 && i < (int) saved.size()) set.push_back(&saved[(size_t) i]);
        if (set.empty()) return {};
        const auto img = dna::renderCard(set);
        f.deleteFile();
        juce::FileOutputStream os(f);
        if (os.openedOk()) juce::PNGImageFormat().writeImageToStream(img, os);
        return f;
    }

    juce::var similarRemote()
    {
        findSimilar();
        juce::Array<juce::var> out;
        for (int i : order)
            if (i >= 0 && i < (int) saved.size() && ! shown.empty())
            {
                auto* o = new juce::DynamicObject();
                o->setProperty("plugin", saved[(size_t) i].pluginName); o->setProperty("settings", saved[(size_t) i].settings);
                o->setProperty("similarity", (double) dna::similarity(saved[(size_t) shown.front()], saved[(size_t) i]));
                out.add(juce::var(o));
            }
        return out;
    }

    void overlayRemote(int count) { shown.clear(); for (int i = 0; i < count && i < (int) order.size(); ++i) shown.push_back(order[(size_t) i]); repaint(); }

private:
    //------------------------------------------------------------------------------ background run
    struct Worker final : juce::Thread
    {
        Worker(std::unique_ptr<dna::Probe> p) : juce::Thread("Plugin DNA"), probe(std::move(p)) {}
        void run() override { ok = probe->run(error); done = true; }
        std::unique_ptr<dna::Probe> probe;
        juce::String error;
        std::atomic<bool> done { false };
        bool ok = false;
    };

    void startProbe(std::shared_ptr<juce::AudioProcessor> p, const juce::String& name, const juce::String& path, const juce::String& settings)
    {
        if (worker != nullptr) { status = "A measurement is already running"; repaint(); return; }
        auto probe = std::make_unique<dna::Probe>(std::move(p), name, path, settings);
        probe->onProgress = [this](float f, const juce::String& what)
        {
            progress = f;
            const juce::ScopedLock sl(statusLock);
            liveStatus = "Measuring " + what + "...";
        };
        progress = 0.0f;
        status = "Measuring " + name + "...";
        worker = std::make_unique<Worker>(std::move(probe));
        worker->startThread();
        updateButtons();
        repaint();
    }

    void analyseFocused()
    {
        auto* f = actions.focusedProcessor ? actions.focusedProcessor() : nullptr;
        if (f == nullptr) { status = "Open a plugin in the Studio first"; repaint(); return; }
        juce::String name, err;
        auto p = actions.createPlugin(actions.focusedPath(), name, err);
        if (p == nullptr) { status = err; repaint(); return; }
        juce::MemoryBlock st; f->getStateInformation(st);
        if (st.getSize() > 0) p->setStateInformation(st.getData(), (int) st.getSize());
        startProbe(std::move(p), actions.focusedName(), actions.focusedPath(), "current settings");
    }

    void showLibraryMenu()
    {
        menuPaths.clear();
        std::map<juce::String, std::vector<const PluginEntry*>> byVendor;
        for (auto* e : library.entries()) byVendor[e->vendor.isNotEmpty() ? e->vendor : juce::String("Other")].push_back(e);
        juce::PopupMenu m;
        for (auto& [vendor, l] : byVendor)
        {
            juce::PopupMenu sub;
            auto sorted = l;
            std::sort(sorted.begin(), sorted.end(), [](auto* x, auto* y) { return x->name.compareIgnoreCase(y->name) < 0; });
            for (auto* e : sorted) { sub.addItem(1 + menuPaths.size(), e->name); menuPaths.add(e->path); }
            m.addSubMenu(vendor, sub);
        }
        juce::Component::SafePointer<DnaView> self(this);
        m.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&analyseLibrary), [self](int r)
        {
            if (self == nullptr || r <= 0 || r > self->menuPaths.size()) return;
            juce::String name, err;
            const auto path = self->menuPaths[r - 1];
            auto p = self->actions.createPlugin(path, name, err);
            if (p == nullptr) { self->status = err; self->repaint(); return; }
            self->startProbe(std::move(p), name, path, "default");
        });
    }

    void timerCallback() override
    {
        if (worker != nullptr)
        {
            { const juce::ScopedLock sl(statusLock); if (liveStatus.isNotEmpty()) status = liveStatus; }
            if (worker->done.load())
            {
                worker->stopThread(2000);
                if (worker->ok)
                {
                    auto& r = worker->probe->result;
                    dna::save(r);
                    status = "Done: " + r.pluginName + " (" + juce::String(r.traits.size()) + " traits)";
                    const auto file = r.file;
                    worker = nullptr;
                    reload();
                    showFile(file);
                }
                else { status = "Stopped: " + worker->error; worker = nullptr; }
                updateButtons();
            }
            repaint();
        }
    }

    void updateButtons()
    {
        const bool busy = worker != nullptr;
        analyseStudio.setEnabled(! busy); analyseLibrary.setEnabled(! busy);
        cancelButton.setVisible(busy);
        similarButton.setEnabled(! shown.empty()); exportButton.setEnabled(! shown.empty()); deleteButton.setEnabled(! shown.empty());
    }

    //------------------------------------------------------------------------------ saved list
    void reload()
    {
        juce::Array<juce::File> keepShown;
        for (int i : shown) if (i >= 0 && i < (int) saved.size()) keepShown.add(saved[(size_t) i].file);
        saved = dna::listAll();
        order.clear();
        for (int i = 0; i < (int) saved.size(); ++i) order.push_back(i);
        similarTo = {};
        shown.clear();
        for (auto& f : keepShown) for (int i = 0; i < (int) saved.size(); ++i) if (saved[(size_t) i].file == f) shown.push_back(i);
        list.updateContent(); list.repaint();
        updateButtons();
        repaint();
    }

    void showFile(const juce::File& f)
    {
        for (int i = 0; i < (int) saved.size(); ++i) if (saved[(size_t) i].file == f) { shown = { i }; break; }
        updateButtons(); list.repaint(); repaint();
    }

    void findSimilar()
    {
        if (shown.empty()) return;
        const auto& ref = saved[(size_t) shown.front()];
        similarTo = ref.pluginName;
        std::sort(order.begin(), order.end(), [&](int a, int b)
        {
            if (a == shown.front()) return true;
            if (b == shown.front()) return false;
            return dna::similarity(ref, saved[(size_t) a]) > dna::similarity(ref, saved[(size_t) b]);
        });
        list.updateContent(); list.repaint(); repaint();
    }

    void exportPng()
    {
        if (shown.empty()) return;
        const auto base = juce::File::createLegalFileName(saved[(size_t) shown.front()].pluginName + " DNA");
        chooser = std::make_unique<juce::FileChooser>("Export DNA card",
            juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile(base + ".png"), "*.png");
        chooser->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::warnAboutOverwriting,
            [this](const juce::FileChooser& fc)
            {
                const auto f = fc.getResult();
                if (f == juce::File()) return;
                exportShownTo(f.withFileExtension(".png"));
                status = "Exported " + f.getFileName(); repaint();
            });
    }

    void deleteShown()
    {
        if (shown.empty()) return;
        const auto r = saved[(size_t) shown.front()];
        juce::Component::SafePointer<DnaView> self(this);
        juce::AlertWindow::showOkCancelBox(juce::MessageBoxIconType::QuestionIcon, "Delete DNA",
            "Move the DNA of \"" + r.pluginName + "\" (" + r.created.substring(0, 16).replace("T", " ") + ") to the Recycle Bin?", "Delete", "Cancel", this,
            juce::ModalCallbackFunction::create([self, r](int ok)
            {
                if (self == nullptr || ok == 0) return;
                r.file.moveToTrash();
                self->shown.clear();
                self->reload();
            }));
    }

    struct ListModel final : juce::ListBoxModel
    {
        DnaView* owner = nullptr;
        int getNumRows() override { return (int) owner->order.size(); }
        void paintListBoxItem(int row, juce::Graphics& g, int w, int h, bool) override
        {
            if (row < 0 || row >= getNumRows()) return;
            const int idx = owner->order[(size_t) row];
            const auto& r = owner->saved[(size_t) idx];
            const auto pos = std::find(owner->shown.begin(), owner->shown.end(), idx);
            if (pos != owner->shown.end())
            {
                const int k = (int) (pos - owner->shown.begin());
                g.setColour(dna::overlayColour(k).withAlpha(0.16f)); g.fillRoundedRectangle(3.0f, 2.0f, (float) w - 6.0f, (float) h - 4.0f, 5.0f);
                g.setColour(dna::overlayColour(k)); g.fillRoundedRectangle(3.0f, 6.0f, 3.0f, (float) h - 12.0f, 1.5f);
            }
            g.setColour(col::text); g.setFont(uiFont(12.5f, true));
            g.drawText(r.pluginName, 12, 3, w - 70, 18, juce::Justification::centredLeft, true);
            g.setColour(col::dim); g.setFont(monoFont(9.5f));
            g.drawText(r.settings + "  |  " + r.created.substring(0, 16).replace("T", " "), 12, 21, w - 20, 14, juce::Justification::centredLeft, true);
            if (owner->similarTo.isNotEmpty() && ! owner->shown.empty() && idx != owner->shown.front())
            {
                const float s = dna::similarity(owner->saved[(size_t) owner->shown.front()], r);
                g.setColour(s > 80 ? col::ok : s > 55 ? col::warn : col::dim); g.setFont(monoFont(11.0f));
                g.drawText(juce::String(juce::roundToInt(s)) + "%", w - 60, 3, 52, 18, juce::Justification::centredRight);
            }
        }
        void listBoxItemClicked(int row, const juce::MouseEvent& e) override
        {
            if (row < 0 || row >= getNumRows()) return;
            const int idx = owner->order[(size_t) row];
            auto& s = owner->shown;
            if (e.mods.isCtrlDown() || e.mods.isShiftDown() || e.mods.isCommandDown())
            {
                auto it = std::find(s.begin(), s.end(), idx);
                if (it != s.end()) { if (s.size() > 1) s.erase(it); }
                else if (s.size() < 4) s.push_back(idx);
            }
            else s = { idx };
            owner->updateButtons(); owner->list.repaint(); owner->repaint();
        }
    };

    PluginLibrary& library;
    DnaActions actions;
    std::vector<DnaResult> saved;
    std::vector<int> order, shown;
    juce::String similarTo, status { "Pick a plugin to measure. A run takes a few seconds and never touches playback." }, liveStatus;
    juce::CriticalSection statusLock;
    std::atomic<float> progress { 0.0f };
    std::unique_ptr<Worker> worker;
    std::unique_ptr<juce::FileChooser> chooser;
    juce::StringArray menuPaths;
    ListModel listModel;
    juce::ListBox list { "dna", nullptr };
    juce::Rectangle<int> header, cardArea, progressArea, listTitle;
    IconButton analyseStudio { Icon::studio, "Measure a copy of the Studio plugin with its current settings", "ANALYSE STUDIO PLUGIN" };
    IconButton analyseLibrary { Icon::folder, "Measure any plugin from the library (default settings)", "ANALYSE FROM LIBRARY" };
    IconButton cancelButton { Icon::stop, "Stop the measurement", "STOP" };
    IconButton similarButton { Icon::waveform, "Rank every saved DNA by how alike it is to the one shown", "SIMILAR" };
    IconButton exportButton { Icon::save, "Save the card as a PNG", "PNG" };
    IconButton deleteButton { Icon::trash, "Move the shown DNA to the Recycle Bin", "DELETE" };
};
} // namespace zoro::ui
