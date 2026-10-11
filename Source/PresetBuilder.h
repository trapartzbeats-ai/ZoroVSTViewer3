#pragma once

// Zoro VST Viewer 3 - the PRESETS section (Preset Builder) for the plugin in the focused chain node.
//
//  left   : your presets for this plugin (+ the plugin's own programs): load, save new, update,
//           delete (to the Recycle Bin), export / import VST3 .vstpreset.
//  middle : save form (name, tags, author, notes, rating), A/B snapshots, a morph slider between
//           A and B, randomize (amount, respects locks) and a history you can step back through.
//  right  : every parameter: lock it, drag its value, double-click for default; parameters that
//           differ from snapshot A are marked.
// Everything plays live through the test track, so you hear each change as you build the preset.

#include "PresetStore.h"
#include "Theme.h"
#include <juce_gui_basics/juce_gui_basics.h>
#include <set>

namespace zoro::ui
{
class PresetBuilder final : public juce::Component, private juce::Timer
{
public:
    PresetBuilder()
    {
        presetModel.owner = this; historyModel.owner = this; paramModel.owner = this;   // before any setModel()
        for (auto* l : { &title, &sub, &formTitle, &abTitle, &morphTitle, &randTitle, &histTitle, &paramTitle })
        {
            addAndMakeVisible(l);
            l->setColour(juce::Label::textColourId, col::dim);
            l->setFont(uiFont(11.0f, true));
        }
        title.setFont(uiFont(15.0f, true)); title.setColour(juce::Label::textColourId, col::text);
        sub.setFont(monoFont(10.5f));
        formTitle.setText("SAVE PRESET", juce::dontSendNotification);
        abTitle.setText("A / B SNAPSHOTS", juce::dontSendNotification);
        morphTitle.setText("MORPH  A  >  B", juce::dontSendNotification);
        randTitle.setText("RANDOMIZE", juce::dontSendNotification);
        histTitle.setText("HISTORY", juce::dontSendNotification);
        paramTitle.setText("PARAMETERS", juce::dontSendNotification);

        addAndMakeVisible(search);
        search.setTextToShowWhenEmpty("Search presets / tags...", col::faint);
        search.onTextChange = [this] { rebuildPresetRows(); };

        presetList.setModel(&presetModel);
        presetList.setRowHeight(34);
        presetList.setColour(juce::ListBox::backgroundColourId, col::panel);
        addAndMakeVisible(presetList);

        for (auto* b : { &newButton, &updateButton, &deleteButton, &exportButton, &importButton,
                         &storeA, &storeB, &recallA, &recallB, &randButton, &undoButton, &lockAll, &unlockAll })
            addAndMakeVisible(b);
        newButton.onClick = [this] { saveNew(); };
        updateButton.onClick = [this] { updateSelected(); };
        deleteButton.onClick = [this] { deleteSelected(); };
        exportButton.onClick = [this] { exportVst(); };
        importButton.onClick = [this] { importVst(); };
        storeA.onClick = [this] { if (proc) { snapA = presetops::capture(*proc); flash("Stored A"); } };
        storeB.onClick = [this] { if (proc) { snapB = presetops::capture(*proc); flash("Stored B"); } };
        recallA.onClick = [this] { recall(snapA, "Recall A"); };
        recallB.onClick = [this] { recall(snapB, "Recall B"); };
        randButton.onClick = [this] { randomize(); };
        undoButton.onClick = [this] { undo(); };
        lockAll.onClick = [this] { if (proc) for (int i = 0; i < proc->getParameters().size(); ++i) locked.insert(i); paramList.repaint(); };
        unlockAll.onClick = [this] { locked.clear(); paramList.repaint(); };

        for (auto* e : { &nameEdit, &tagsEdit, &authorEdit, &notesEdit, &paramSearch })
        {
            addAndMakeVisible(e);
            e->setFont(uiFont(12.5f));
        }
        nameEdit.setTextToShowWhenEmpty("Preset name", col::faint);
        tagsEdit.setTextToShowWhenEmpty("Tags (comma separated): vocal, warm, loud", col::faint);
        authorEdit.setTextToShowWhenEmpty("Author", col::faint);
        notesEdit.setTextToShowWhenEmpty("Notes", col::faint);
        notesEdit.setMultiLine(true, true);
        notesEdit.setReturnKeyStartsNewLine(true);
        paramSearch.setTextToShowWhenEmpty("Filter parameters...", col::faint);
        paramSearch.onTextChange = [this] { rebuildParamRows(); };

        addAndMakeVisible(changedOnly);
        changedOnly.setButtonText("Changed vs A only");
        changedOnly.onClick = [this] { rebuildParamRows(); };

        addAndMakeVisible(morph);
        morph.setSliderStyle(juce::Slider::LinearHorizontal);
        morph.setTextBoxStyle(juce::Slider::TextBoxRight, false, 52, 20);
        morph.setRange(0.0, 1.0, 0.001);
        morph.textFromValueFunction = [](double v) { return juce::String(juce::roundToInt(v * 100.0)) + "%"; };
        morph.updateText();
        morph.onDragStart = [this] { if (proc) pushHistory("Before morph"); };
        morph.onValueChange = [this] { morphPending = true; };

        addAndMakeVisible(amount);
        amount.setSliderStyle(juce::Slider::LinearHorizontal);
        amount.setTextBoxStyle(juce::Slider::TextBoxRight, false, 52, 20);
        amount.setRange(0.0, 1.0, 0.01);
        amount.setValue(0.25, juce::dontSendNotification);
        amount.textFromValueFunction = [](double v) { return juce::String(juce::roundToInt(v * 100.0)) + "%"; };
        amount.updateText();

        historyList.setModel(&historyModel);
        historyList.setRowHeight(22);
        historyList.setColour(juce::ListBox::backgroundColourId, col::bg);
        addAndMakeVisible(historyList);

        paramList.setModel(&paramModel);
        paramList.setRowHeight(30);
        paramList.setColour(juce::ListBox::backgroundColourId, col::panel);
        addAndMakeVisible(paramList);

        setTarget(nullptr, {}, {});
        startTimerHz(15);
    }

    ~PresetBuilder() override { stopTimer(); }

    // The plugin to build presets for (nullptr when none). Call with nullptr BEFORE the plugin is destroyed.
    void setTarget(juce::AudioProcessor* p, const juce::String& name, const juce::String& path)
    {
        proc = p; pluginName = name; pluginPath = path;
        snapA = {}; snapB = {}; history.clear(); locked.clear(); selectedPreset = -1;
        morph.setValue(0.0, juce::dontSendNotification);
        title.setText(p != nullptr ? "Preset Builder  -  " + name : juce::String("Preset Builder"), juce::dontSendNotification);
        sub.setText(p != nullptr ? PresetStore::dirFor(name).getFullPathName() : juce::String("Open a plugin (Studio, Grid or the drawer) to build presets for it."), juce::dontSendNotification);
        const bool on = p != nullptr;
        for (auto* c : std::initializer_list<juce::Component*> { &newButton, &updateButton, &deleteButton, &exportButton, &importButton, &storeA, &storeB,
                                                               &recallA, &recallB, &randButton, &undoButton, &morph, &amount, &lockAll, &unlockAll, &nameEdit,
                                                               &tagsEdit, &authorEdit, &notesEdit })
            c->setEnabled(on);
        if (on) snapA = presetops::capture(*p);   // A starts as the sound you opened with
        reloadPresets();
        rebuildParamRows();
        historyList.updateContent();
        repaint();
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced(14, 10);
        auto head = r.removeFromTop(40);
        title.setBounds(head.removeFromTop(22));
        sub.setBounds(head);
        r.removeFromTop(8);

        auto left = r.removeFromLeft(juce::jmin(300, r.getWidth() / 4));
        r.removeFromLeft(12);
        auto right = r.removeFromRight(juce::jmin(420, r.getWidth() / 2));
        r.removeFromRight(12);
        auto mid = r;

        // left: presets
        search.setBounds(left.removeFromTop(28)); left.removeFromTop(6);
        auto lb = left.removeFromBottom(64);
        auto row1 = lb.removeFromTop(28); lb.removeFromTop(6);
        const int w3 = row1.getWidth() / 3;
        newButton.setBounds(row1.removeFromLeft(w3 - 3)); row1.removeFromLeft(4);
        updateButton.setBounds(row1.removeFromLeft(w3 - 3)); row1.removeFromLeft(4);
        deleteButton.setBounds(row1);
        exportButton.setBounds(lb.removeFromLeft(lb.getWidth() / 2 - 2)); lb.removeFromLeft(4);
        importButton.setBounds(lb);
        left.removeFromBottom(6);
        presetList.setBounds(left);

        // middle: form, A/B, morph, randomize, history
        cards.clear();
        auto card = [&](int h) { auto c = mid.removeFromTop(h); mid.removeFromTop(10); cards.add(c); return c.reduced(12, 8); };
        auto f = card(196);
        formTitle.setBounds(f.removeFromTop(18)); f.removeFromTop(4);
        nameEdit.setBounds(f.removeFromTop(28)); f.removeFromTop(6);
        tagsEdit.setBounds(f.removeFromTop(28)); f.removeFromTop(6);
        auto ar = f.removeFromTop(28);
        ratingArea = ar.removeFromRight(120); ar.removeFromRight(8);
        authorEdit.setBounds(ar); f.removeFromTop(6);
        notesEdit.setBounds(f);

        auto ab = card(78);
        abTitle.setBounds(ab.removeFromTop(18)); ab.removeFromTop(6);
        const int w4 = (ab.getWidth() - 18) / 4;
        storeA.setBounds(ab.removeFromLeft(w4)); ab.removeFromLeft(6);
        storeB.setBounds(ab.removeFromLeft(w4)); ab.removeFromLeft(6);
        recallA.setBounds(ab.removeFromLeft(w4)); ab.removeFromLeft(6);
        recallB.setBounds(ab);

        auto mo = card(66);
        morphTitle.setBounds(mo.removeFromTop(18)); mo.removeFromTop(4);
        morph.setBounds(mo.removeFromTop(28));

        auto ra = card(70);
        randTitle.setBounds(ra.removeFromTop(18)); ra.removeFromTop(4);
        auto rr = ra.removeFromTop(30);
        undoButton.setBounds(rr.removeFromRight(86)); rr.removeFromRight(6);
        randButton.setBounds(rr.removeFromRight(124)); rr.removeFromRight(8);
        amount.setBounds(rr);

        auto hi = card(juce::jmax(80, mid.getHeight()));
        histTitle.setBounds(hi.removeFromTop(18)); hi.removeFromTop(4);
        historyList.setBounds(hi);

        // right: parameters
        auto pt = right.removeFromTop(18);
        paramTitle.setBounds(pt);
        right.removeFromTop(4);
        auto pr = right.removeFromTop(28);
        unlockAll.setBounds(pr.removeFromRight(70)); pr.removeFromRight(4);
        lockAll.setBounds(pr.removeFromRight(70)); pr.removeFromRight(6);
        paramSearch.setBounds(pr);
        right.removeFromTop(4);
        changedOnly.setBounds(right.removeFromTop(24));
        right.removeFromTop(4);
        paramList.setBounds(right);
    }

    void paint(juce::Graphics& g) override
    {
        g.fillAll(col::bg);
        for (auto& c : cards) drawCard(g, c, {});
        // rating stars
        for (int i = 0; i < 5; ++i)
        {
            auto s = juce::Rectangle<float>((float) ratingArea.getX() + (float) i * 24.0f, (float) ratingArea.getY() + 4.0f, 20.0f, 20.0f);
            drawIcon(g, i < rating ? Icon::star : Icon::starOutline, s, i < rating ? col::warn : col::faint);
        }
        if (flashText.isNotEmpty() && juce::Time::getMillisecondCounter() - flashTime < 3500)
        {
            g.setColour(flashColour); g.setFont(uiFont(12.0f, true));
            g.drawText(flashText, getLocalBounds().reduced(14, 12).removeFromTop(22), juce::Justification::centredRight);
        }
        if (proc != nullptr && ! snapA.isEmpty())
        {
            const auto now = presetops::capture(*proc);
            const int diffA = (int) presetops::differences(snapA, now).size();
            const int diffB = snapB.isEmpty() ? -1 : (int) presetops::differences(snapB, now).size();
            g.setColour(col::dim); g.setFont(monoFont(10.5f));
            juce::String t = juce::String(diffA) + " changed vs A";
            if (diffB >= 0) t << "  |  " << diffB << " vs B";
            t << "  |  " << (int) locked.size() << " locked";
            if (cards.size() > 1) g.drawText(t, cards[1].reduced(12, 8).removeFromTop(18), juce::Justification::centredRight);
        }
    }

    void mouseDown(const juce::MouseEvent& e) override
    {
        if (ratingArea.contains(e.getPosition()) && proc != nullptr)
        {
            const int r = juce::jlimit(0, 5, (e.x - ratingArea.getX()) / 24 + 1);
            rating = (r == rating) ? 0 : r;
            repaint(ratingArea);
        }
    }

private:
    //------------------------------------------------------------------------------ presets list
    struct PresetRow { bool factory = false; int index = 0; };   // user preset index or program index

    struct PresetModel final : juce::ListBoxModel
    {
        PresetBuilder* owner = nullptr;
        int getNumRows() override { return (int) owner->presetRows.size(); }
        void paintListBoxItem(int row, juce::Graphics& g, int w, int h, bool selected) override
        {
            if (row < 0 || row >= getNumRows()) return;
            const auto pr = owner->presetRows[(size_t) row];
            if (selected) { g.setColour(col::accent.withAlpha(0.18f)); g.fillRoundedRectangle(4.0f, 1.0f, (float) w - 8.0f, (float) h - 2.0f, 4.0f); }
            if (pr.factory)
            {
                g.setColour(col::dim); g.setFont(uiFont(12.5f));
                g.drawText(owner->proc != nullptr ? owner->proc->getProgramName(pr.index) : juce::String(), 14, 0, w - 70, h, juce::Justification::centredLeft, true);
                g.setColour(col::faint); g.setFont(monoFont(9.5f));
                g.drawText("factory", w - 60, 0, 52, h, juce::Justification::centredRight);
                return;
            }
            const auto& u = owner->presets[(size_t) pr.index];
            g.setColour(col::text); g.setFont(uiFont(13.0f, true));
            g.drawText(u.name, 14, 2, w - 90, 17, juce::Justification::centredLeft, true);
            g.setColour(col::dim); g.setFont(monoFont(9.5f));
            g.drawText(u.tags.joinIntoString(", "), 14, 18, w - 90, 13, juce::Justification::centredLeft, true);
            for (int i = 0; i < u.rating; ++i)
                drawIcon(g, Icon::star, juce::Rectangle<float>((float) (w - 74 + i * 13), (float) h / 2 - 6.0f, 12.0f, 12.0f), col::warn);
        }
        void listBoxItemClicked(int row, const juce::MouseEvent&) override { owner->presetClicked(row); }
        void listBoxItemDoubleClicked(int row, const juce::MouseEvent&) override { owner->presetClicked(row); }
    };

    void reloadPresets()
    {
        presets = proc != nullptr ? PresetStore::list(pluginName) : std::vector<UserPreset>();
        rebuildPresetRows();
    }

    void rebuildPresetRows()
    {
        presetRows.clear();
        const auto q = search.getText().toLowerCase().trim();
        for (int i = 0; i < (int) presets.size(); ++i)
        {
            const auto& u = presets[(size_t) i];
            if (q.isEmpty() || (u.name + " " + u.tags.joinIntoString(" ") + " " + u.notes).toLowerCase().contains(q)) presetRows.push_back({ false, i });
        }
        if (proc != nullptr)
            for (int i = 0; i < proc->getNumPrograms(); ++i)
                if (q.isEmpty() || proc->getProgramName(i).toLowerCase().contains(q)) presetRows.push_back({ true, i });
        presetList.updateContent();
        presetList.repaint();
    }

    void presetClicked(int row)
    {
        if (proc == nullptr || row < 0 || row >= (int) presetRows.size()) return;
        const auto pr = presetRows[(size_t) row];
        pushHistory("Before loading a preset");
        if (pr.factory)
        {
            proc->setCurrentProgram(pr.index);
            selectedPreset = -1;
            flash("Program: " + proc->getProgramName(pr.index));
        }
        else
        {
            const auto& u = presets[(size_t) pr.index];
            PresetStore::applyTo(*proc, u);
            selectedPreset = pr.index;
            nameEdit.setText(u.name, false); tagsEdit.setText(u.tags.joinIntoString(", "), false);
            authorEdit.setText(u.author, false); notesEdit.setText(u.notes, false);
            rating = u.rating;
            flash("Loaded " + u.name);
        }
        repaint();
    }

    UserPreset formPreset()
    {
        auto u = PresetStore::captureFrom(*proc, pluginName, pluginPath, nameEdit.getText());
        u.tags = juce::StringArray::fromTokens(tagsEdit.getText(), ",", {}); u.tags.trim(); u.tags.removeEmptyStrings();
        u.author = authorEdit.getText().trim(); u.notes = notesEdit.getText(); u.rating = rating;
        return u;
    }

    void saveNew()
    {
        if (proc == nullptr) return;
        if (nameEdit.getText().trim().isEmpty()) { flash("Give the preset a name first", col::warn); nameEdit.grabKeyboardFocus(); return; }
        auto u = formPreset();
        PresetStore::save(u);
        reloadPresets();
        for (int i = 0; i < (int) presets.size(); ++i) if (presets[(size_t) i].file == u.file) selectedPreset = i;
        flash("Saved " + u.name);
    }

    void updateSelected()
    {
        if (proc == nullptr) return;
        if (selectedPreset < 0 || selectedPreset >= (int) presets.size()) { flash("Select one of your presets to update", col::warn); return; }
        auto u = formPreset();
        u.file = presets[(size_t) selectedPreset].file;
        u.created = presets[(size_t) selectedPreset].created;
        if (u.name.isEmpty()) u.name = presets[(size_t) selectedPreset].name;
        PresetStore::save(u);
        reloadPresets();
        flash("Updated " + u.name);
    }

    void deleteSelected()
    {
        if (selectedPreset < 0 || selectedPreset >= (int) presets.size()) { flash("Select one of your presets to delete", col::warn); return; }
        const auto u = presets[(size_t) selectedPreset];
        juce::Component::SafePointer<PresetBuilder> self(this);
        juce::AlertWindow::showOkCancelBox(juce::MessageBoxIconType::QuestionIcon, "Delete preset",
            "Move \"" + u.name + "\" to the Recycle Bin?", "Delete", "Cancel", this,
            juce::ModalCallbackFunction::create([self, u](int r)
            {
                if (self == nullptr || r == 0) return;
                PresetStore::remove(u);
                self->selectedPreset = -1;
                self->reloadPresets();
                self->flash("Moved " + u.name + " to the Recycle Bin");
            }));
    }

    void exportVst()
    {
        if (proc == nullptr) return;
        const auto base = nameEdit.getText().trim().isNotEmpty() ? nameEdit.getText().trim() : pluginName;
        chooser = std::make_unique<juce::FileChooser>("Export VST3 preset",
            juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile(juce::File::createLegalFileName(base) + ".vstpreset"), "*.vstpreset");
        chooser->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::warnAboutOverwriting,
            [this](const juce::FileChooser& fc)
            {
                const auto f = fc.getResult();
                if (f == juce::File() || proc == nullptr) return;
                juce::String err;
                if (PresetStore::exportVstPreset(*proc, f.withFileExtension(".vstpreset"), err)) flash("Exported " + f.getFileName());
                else flash(err, col::bad);
            });
    }

    void importVst()
    {
        if (proc == nullptr) return;
        chooser = std::make_unique<juce::FileChooser>("Import VST3 preset", juce::File(), "*.vstpreset");
        chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
            [this](const juce::FileChooser& fc)
            {
                const auto f = fc.getResult();
                if (! f.existsAsFile() || proc == nullptr) return;
                pushHistory("Before import");
                juce::String err;
                if (PresetStore::importVstPreset(*proc, f, err)) { flash("Imported " + f.getFileName()); nameEdit.setText(f.getFileNameWithoutExtension(), false); }
                else flash(err, col::bad);
            });
    }

    //------------------------------------------------------------------------------ A/B, morph, randomize, history
    struct HistoryItem { juce::String label, time; ParamSnapshot snap; };

    void pushHistory(const juce::String& label)
    {
        if (proc == nullptr) return;
        history.insert(history.begin(), { label, juce::Time::getCurrentTime().formatted("%H:%M:%S"), presetops::capture(*proc) });
        if (history.size() > 60) history.pop_back();
        historyList.updateContent(); historyList.repaint();
    }

    void recall(const ParamSnapshot& s, const juce::String& what)
    {
        if (proc == nullptr) return;
        if (s.isEmpty()) { flash("Store it first", col::warn); return; }
        pushHistory("Before " + what.toLowerCase());
        presetops::apply(*proc, s, locked);
        flash(what);
    }

    void randomize()
    {
        if (proc == nullptr) return;
        pushHistory("Before randomize");
        const auto base = presetops::capture(*proc);
        const auto r = presetops::randomize(*proc, base, (float) amount.getValue(), locked, rng);
        const int n = presetops::apply(*proc, r, locked);
        flash("Randomized " + juce::String(n) + " parameters");
    }

    void undo()
    {
        if (proc == nullptr || history.empty()) { flash("Nothing to undo", col::warn); return; }
        const auto h = history.front();
        history.erase(history.begin());
        presetops::apply(*proc, h.snap);
        historyList.updateContent(); historyList.repaint();
        flash("Undo: " + h.label.fromFirstOccurrenceOf("Before ", false, true));
    }

    struct HistoryModel final : juce::ListBoxModel
    {
        PresetBuilder* owner = nullptr;
        int getNumRows() override { return (int) owner->history.size(); }
        void paintListBoxItem(int row, juce::Graphics& g, int w, int h, bool selected) override
        {
            if (row < 0 || row >= getNumRows()) return;
            const auto& it = owner->history[(size_t) row];
            if (selected) { g.setColour(col::panelHi); g.fillRect(0, 0, w, h); }
            g.setColour(col::faint); g.setFont(monoFont(10.0f)); g.drawText(it.time, 8, 0, 64, h, juce::Justification::centredLeft);
            g.setColour(col::text); g.setFont(uiFont(12.0f)); g.drawText(it.label, 76, 0, w - 84, h, juce::Justification::centredLeft, true);
        }
        void listBoxItemDoubleClicked(int row, const juce::MouseEvent&) override
        {
            if (owner->proc == nullptr || row < 0 || row >= getNumRows()) return;
            const auto snap = owner->history[(size_t) row].snap;
            owner->pushHistory("Before history recall");
            presetops::apply(*owner->proc, snap);
            owner->flash("Recalled a history step");
        }
    };

    //------------------------------------------------------------------------------ parameters
    struct ParamRowComp final : juce::Component, juce::SettableTooltipClient
    {
        PresetBuilder* owner = nullptr;
        int param = -1;

        void paint(juce::Graphics& g) override
        {
            auto* p = owner->paramAt(param);
            if (p == nullptr) return;
            auto r = getLocalBounds().reduced(4, 2).toFloat();
            const bool isLocked = owner->locked.count(param) > 0;
            const float v = p->getValue();
            const bool diff = ! owner->snapA.isEmpty() && param < (int) owner->snapA.values.size() && std::abs(owner->snapA.values[(size_t) param] - v) > 1.0e-4f;
            drawIcon(g, isLocked ? Icon::lock : Icon::unlock, r.removeFromLeft(18.0f).withSizeKeepingCentre(14.0f, 14.0f), isLocked ? col::warn : col::faint);
            r.removeFromLeft(6.0f);
            if (diff) { g.setColour(col::accent); g.fillEllipse(r.getX(), r.getCentreY() - 3.0f, 6.0f, 6.0f); }
            r.removeFromLeft(10.0f);
            auto nameArea = r.removeFromLeft(r.getWidth() * 0.42f);
            g.setColour(isLocked ? col::dim : col::text); g.setFont(uiFont(12.0f));
            g.drawText(p->getName(64), nameArea, juce::Justification::centredLeft, true);
            auto valueText = r.removeFromRight(78.0f);
            g.setColour(col::dim); g.setFont(monoFont(10.5f));
            g.drawText(p->getCurrentValueAsText(), valueText, juce::Justification::centredRight, true);
            bar = r.reduced(6.0f, 8.0f);
            g.setColour(col::bg); g.fillRoundedRectangle(bar, 3.0f);
            g.setColour(isLocked ? col::faint : col::accent);
            g.fillRoundedRectangle(bar.withWidth(juce::jmax(2.0f, bar.getWidth() * v)), 3.0f);
            if (! owner->snapA.isEmpty() && param < (int) owner->snapA.values.size())
            {
                const float ax = bar.getX() + bar.getWidth() * owner->snapA.values[(size_t) param];
                g.setColour(col::text.withAlpha(0.5f)); g.fillRect(ax - 0.5f, bar.getY() - 2.0f, 1.0f, bar.getHeight() + 4.0f);
            }
        }

        void mouseDown(const juce::MouseEvent& e) override
        {
            auto* p = owner->paramAt(param);
            if (p == nullptr) return;
            if (e.x < 26) { if (! owner->locked.erase(param)) owner->locked.insert(param); repaint(); return; }
            if (bar.expanded(0, 8).contains(e.position) && owner->locked.count(param) == 0)
            {
                dragging = true;
                p->beginChangeGesture();
                setFromX(e.position.x);
            }
        }
        void mouseDrag(const juce::MouseEvent& e) override { if (dragging) setFromX(e.position.x); }
        void mouseUp(const juce::MouseEvent&) override
        {
            if (! dragging) return;
            dragging = false;
            if (auto* p = owner->paramAt(param)) p->endChangeGesture();
        }
        void mouseDoubleClick(const juce::MouseEvent& e) override
        {
            auto* p = owner->paramAt(param);
            if (p == nullptr || e.x < 26 || owner->locked.count(param) > 0) return;
            p->beginChangeGesture(); p->setValueNotifyingHost(p->getDefaultValue()); p->endChangeGesture();
            repaint();
        }
        void setFromX(float x)
        {
            if (auto* p = owner->paramAt(param))
            {
                p->setValueNotifyingHost(juce::jlimit(0.0f, 1.0f, (x - bar.getX()) / juce::jmax(1.0f, bar.getWidth())));
                repaint();
            }
        }
        juce::Rectangle<float> bar;
        bool dragging = false;
    };

    struct ParamModel final : juce::ListBoxModel
    {
        PresetBuilder* owner = nullptr;
        int getNumRows() override { return (int) owner->paramRows.size(); }
        void paintListBoxItem(int, juce::Graphics&, int, int, bool) override {}
        juce::Component* refreshComponentForRow(int row, bool, juce::Component* existing) override
        {
            auto* c = dynamic_cast<ParamRowComp*>(existing);
            if (row < 0 || row >= getNumRows()) { delete existing; return nullptr; }
            if (c == nullptr) { delete existing; c = new ParamRowComp(); c->owner = owner; }
            c->param = owner->paramRows[(size_t) row];
            if (auto* p = owner->paramAt(c->param)) c->setTooltip(p->getName(256) + "  (double-click: default)");
            c->repaint();
            return c;
        }
    };

    juce::AudioProcessorParameter* paramAt(int index) const
    {
        if (proc == nullptr || index < 0 || index >= proc->getParameters().size()) return nullptr;
        return proc->getParameters()[index];
    }

    void rebuildParamRows()
    {
        paramRows.clear();
        if (proc != nullptr)
        {
            const auto q = paramSearch.getText().toLowerCase().trim();
            const auto now = changedOnly.getToggleState() ? presetops::capture(*proc) : ParamSnapshot();
            const auto& params = proc->getParameters();
            for (int i = 0; i < params.size(); ++i)
            {
                if (q.isNotEmpty() && ! params[i]->getName(128).toLowerCase().contains(q)) continue;
                if (changedOnly.getToggleState() && (snapA.isEmpty() || i >= (int) snapA.values.size()
                                                     || std::abs(snapA.values[(size_t) i] - now.values[(size_t) i]) <= 1.0e-4f)) continue;
                paramRows.push_back(i);
            }
        }
        paramList.updateContent();
        paramList.repaint();
    }

    void timerCallback() override
    {
        if (! isShowing() || proc == nullptr) return;
        if (morphPending)
        {
            morphPending = false;
            if (! snapA.isEmpty() && ! snapB.isEmpty())
                presetops::apply(*proc, presetops::morph(*proc, snapA, snapB, (float) morph.getValue()), locked);
            else if (morph.isMouseButtonDown()) flash("Store A and B first", col::warn);
        }
        if (changedOnly.getToggleState() && ++changedTick % 8 == 0) rebuildParamRows();
        paramList.repaint();
        repaint(cards.size() > 1 ? cards[1] : juce::Rectangle<int>());
    }

    void flash(const juce::String& t, juce::Colour c = col::ok)
    {
        flashText = t; flashColour = c; flashTime = juce::Time::getMillisecondCounter();
        repaint();
    }

    juce::AudioProcessor* proc = nullptr;
    juce::String pluginName, pluginPath;
    std::vector<UserPreset> presets;
    std::vector<PresetRow> presetRows;
    std::vector<int> paramRows;
    std::vector<HistoryItem> history;
    std::set<int> locked;
    ParamSnapshot snapA, snapB;
    int selectedPreset = -1, rating = 0, changedTick = 0;
    bool morphPending = false;
    juce::Random rng;
    std::unique_ptr<juce::FileChooser> chooser;
    juce::String flashText; juce::Colour flashColour = col::ok; juce::uint32 flashTime = 0;
    juce::Array<juce::Rectangle<int>> cards;
    juce::Rectangle<int> ratingArea;

    juce::Label title, sub, formTitle, abTitle, morphTitle, randTitle, histTitle, paramTitle;
    juce::TextEditor search, nameEdit, tagsEdit, authorEdit, notesEdit, paramSearch;
    PresetModel presetModel; HistoryModel historyModel; ParamModel paramModel;
    juce::ListBox presetList { "presets", nullptr }, historyList { "history", nullptr }, paramList { "params", nullptr };
    IconButton newButton { Icon::plus, "Save the current sound as a new preset", "NEW" };
    IconButton updateButton { Icon::save, "Overwrite the selected preset with the current sound", "UPDATE" };
    IconButton deleteButton { Icon::trash, "Move the selected preset to the Recycle Bin", "DELETE" };
    IconButton exportButton { Icon::save, "Export the current sound as a VST3 .vstpreset", "EXPORT .vstpreset" };
    IconButton importButton { Icon::folder, "Load a VST3 .vstpreset", "IMPORT" };
    IconButton storeA { Icon::save, "Store the current sound as A", "STORE A" };
    IconButton storeB { Icon::save, "Store the current sound as B", "STORE B" };
    IconButton recallA { Icon::play, "Go to A", "A" };
    IconButton recallB { Icon::play, "Go to B", "B" };
    IconButton randButton { Icon::dice, "Randomize unlocked parameters around the current sound", "RANDOMIZE" };
    IconButton undoButton { Icon::undo, "Undo the last change made here", "UNDO" };
    IconButton lockAll { Icon::lock, "Lock every parameter", "ALL" };
    IconButton unlockAll { Icon::unlock, "Unlock every parameter", "NONE" };
    juce::ToggleButton changedOnly;
    juce::Slider morph, amount;
};
} // namespace zoro::ui
