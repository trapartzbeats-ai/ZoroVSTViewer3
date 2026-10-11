#pragma once

// Zoro VST Viewer 3 - the SHOOTOUT page (Blind Shootout UI).
//
// 1. Add 2-4 contenders: the Studio plugin with its current settings, one of your presets for it, or any
//    plugin from the library (default settings).
// 2. START: every contender plays your test track at once; the chain is bypassed meanwhile.
//    Pads A-D (keys 1-4) switch instantly, DRY (key 0) plays the untouched signal. With "Blind" on the
//    letters are shuffled and the names hidden; "Match loudness" trims each one to the input's loudness,
//    so the louder one does not win by default.
// 3. Rate each letter with stars, or run ABX trials (A vs B: is X the A or the B?). The p-value says how
//    likely your score is from guessing alone.
// 4. REVEAL shows which plugin was which; SAVE RESULT stores it in the history.

#include "PlaybackEngine.h"
#include "PluginLibrary.h"
#include "PresetStore.h"
#include "Shootout.h"
#include "Theme.h"
#include <juce_gui_basics/juce_gui_basics.h>
#include <map>

namespace zoro::ui
{
struct ShootoutActions
{
    std::function<std::shared_ptr<juce::AudioProcessor>(const juce::String& path, juce::String& name, juce::String& error)> createPlugin;
    std::function<juce::AudioProcessor*()> focusedProcessor;
    std::function<juce::String()> focusedName, focusedPath;
};

class ShootoutView final : public juce::Component, private juce::Timer
{
public:
    ShootoutView(PlaybackEngine& e, PluginLibrary& lib, ShootoutActions a) : engine(e), library(lib), actions(std::move(a))
    {
        setWantsKeyboardFocus(true);
        for (auto* b : { &addStudio, &addLibrary, &addPreset, &startButton, &revealButton, &saveButton, &newTrial, &guessA, &guessB, &playX })
            addAndMakeVisible(b);
        addStudio.onClick = [this] { addFromStudio(); };
        addLibrary.onClick = [this] { showLibraryMenu(); };
        addPreset.onClick = [this] { showPresetMenu(); };
        startButton.setOnColour(col::ok);
        startButton.onClick = [this] { if (running) stop(); else start(); };
        revealButton.onClick = [this] { session.revealed = true; repaint(); };
        saveButton.onClick = [this] { saveResult(); };
        newTrial.onClick = [this] { if (! running || count() < 2) return; session.newAbxTrial(rng); select(-2); flash("New trial: listen to X, compare with A and B"); };
        playX.onClick = [this] { if (session.abxX >= 0) select(-2); };
        guessA.onClick = [this] { guess(0); };
        guessB.onClick = [this] { guess(1); };

        for (auto* t : { &blindToggle, &matchToggle }) { addAndMakeVisible(t); t->setToggleState(true, juce::dontSendNotification); }
        blindToggle.setButtonText("Blind (shuffle + hide names)");
        matchToggle.setButtonText("Match loudness to the input");
        matchToggle.onClick = [this] { if (rack != nullptr) rack->matchLoudness = matchToggle.getToggleState(); };

        historyModel.owner = this;   // before setModel(): the list asks for rows straight away
        history.setModel(&historyModel);
        history.setRowHeight(24);
        history.setColour(juce::ListBox::backgroundColourId, col::bg);
        addAndMakeVisible(history);
        reloadHistory();
        updateButtons();
        startTimerHz(15);
    }

    ~ShootoutView() override { stopTimer(); stop(); }

    void resized() override
    {
        auto r = getLocalBounds().reduced(16, 12);
        header = r.removeFromTop(46);
        r.removeFromTop(6);
        auto left = r.removeFromLeft(330);
        r.removeFromLeft(16);

        contendersArea = left.removeFromTop(4 * 52 + 26);
        left.removeFromTop(8);
        auto row = [&left](int h) { auto x = left.removeFromTop(h); left.removeFromTop(6); return x; };
        addStudio.setBounds(row(30));
        { auto x = row(30); addLibrary.setBounds(x.removeFromLeft(x.getWidth() / 2 - 3)); x.removeFromLeft(6); addPreset.setBounds(x); }
        left.removeFromTop(6);
        blindToggle.setBounds(row(24));
        matchToggle.setBounds(row(24));
        left.removeFromTop(6);
        startButton.setBounds(row(40));
        left.removeFromTop(10);
        historyTitle = left.removeFromTop(18);
        history.setBounds(left);

        auto abx = r.removeFromBottom(150);
        r.removeFromBottom(12);
        padsArea = r;
        abxArea = abx;
        auto ab = abx.reduced(14, 10);
        ab.removeFromTop(22);
        auto br = ab.removeFromTop(34);
        newTrial.setBounds(br.removeFromLeft(130)); br.removeFromLeft(8);
        playX.setBounds(br.removeFromLeft(90)); br.removeFromLeft(8);
        guessA.setBounds(br.removeFromLeft(110)); br.removeFromLeft(8);
        guessB.setBounds(br.removeFromLeft(110)); br.removeFromLeft(16);
        revealButton.setBounds(br.removeFromRight(110)); br.removeFromRight(8);
        saveButton.setBounds(br.removeFromRight(130));
        abxText = ab.withTrimmedTop(8);
    }

    void paint(juce::Graphics& g) override
    {
        g.fillAll(col::bg);
        auto head = header;
        g.setColour(col::text); g.setFont(uiFont(17.0f, true));
        g.drawText("BLIND SHOOTOUT", head.removeFromTop(24), juce::Justification::centredLeft);
        g.setColour(col::dim); g.setFont(uiFont(12.0f));
        g.drawText("Every contender plays your test track at the same time - switch instantly, matched in loudness and time, then rate them before you see the names.",
                   head, juce::Justification::centredLeft, true);

        paintContenders(g);
        paintPads(g);
        drawCard(g, abxArea, "ABX  -  can you really hear A vs B?");
        paintAbx(g);
        g.setColour(col::dim); g.setFont(uiFont(11.0f, true));
        g.drawText("HISTORY", historyTitle, juce::Justification::centredLeft);
        if (flashText.isNotEmpty() && juce::Time::getMillisecondCounter() - flashTime < 4000)
        {
            g.setColour(flashColour); g.setFont(uiFont(12.5f, true));
            g.drawText(flashText, getLocalBounds().reduced(16, 14).removeFromTop(22), juce::Justification::centredRight);
        }
    }

    void mouseDown(const juce::MouseEvent& e) override
    {
        grabKeyboardFocus();
        const auto p = e.getPosition();
        // pads + their rating stars
        for (int l = -1; l < count(); ++l)
        {
            if (padRect(l).contains(p)) { if (running) select(l); return; }
            if (l >= 0)
                for (int s = 0; s < 5; ++s)
                    if (starRect(l, s).contains(p))
                    {
                        const int ci = running || session.revealed ? session.contenderForLetter(l) : l;
                        if (ci >= 0) { auto& c = session.contenders[(size_t) ci]; c.rating = c.rating == s + 1 ? 0 : s + 1; repaint(); }
                        return;
                    }
        }
        // remove buttons on contender rows
        for (int i = 0; i < count(); ++i)
            if (! running && removeRect(i).contains(p)) { removeContender(i); return; }
    }

    bool keyPressed(const juce::KeyPress& k) override
    {
        const auto c = k.getTextCharacter();
        if (running && c >= '1' && c <= '4' && (int) (c - '1') < count()) { select((int) (c - '1')); return true; }
        if (running && c == '0') { select(-1); return true; }
        if (running && (c == 'x' || c == 'X') && session.abxX >= 0) { select(-2); return true; }
        return false;
    }

    bool isRunning() const { return running; }

    // Control-port helpers ---------------------------------------------------------------------------
    juce::String addPath(const juce::String& path)
    {
        juce::String name, err;
        auto p = actions.createPlugin ? actions.createPlugin(path, name, err) : nullptr;
        if (p == nullptr) return err.isNotEmpty() ? err : juce::String("could not create the plugin");
        return addContender(std::move(p), name, path, "default");
    }
    juce::String addStudioCurrent() { return addFromStudio(); }
    juce::String startRemote() { return start(); }
    void stopRemote() { stop(); }
    void selectLetter(int l) { if (running) select(l); }
    juce::var describe() const
    {
        juce::Array<juce::var> cs;
        for (int l = 0; l < count(); ++l)
        {
            const int ci = running || session.revealed ? session.contenderForLetter(l) : l;
            auto* o = new juce::DynamicObject();
            o->setProperty("letter", ShootoutSession::letter(l));
            const auto& c = session.contenders[(size_t) juce::jmax(0, ci)];
            o->setProperty("name", session.blind && running && ! session.revealed ? juce::String("?") : c.name);
            o->setProperty("rating", c.rating);
            if (rack != nullptr && ci >= 0)
            {
                o->setProperty("lufsS", (double) rack->lufsS[(size_t) ci].load());
                o->setProperty("matchGainDb", (double) rack->matchGainDb[(size_t) ci].load());
            }
            cs.add(juce::var(o));
        }
        auto* r = new juce::DynamicObject();
        r->setProperty("running", running); r->setProperty("blind", session.blind); r->setProperty("revealed", session.revealed);
        r->setProperty("selected", selectedLetter);
        r->setProperty("inLufsS", rack != nullptr ? (double) rack->inLufsS.load() : -120.0);
        r->setProperty("latency", rack != nullptr ? rack->getLatency() : 0);
        r->setProperty("contenders", cs);
        r->setProperty("abx_trials", session.abxTrials); r->setProperty("abx_correct", session.abxCorrect);
        return juce::var(r);
    }

private:
    int count() const { return (int) session.contenders.size(); }

    //------------------------------------------------------------------------------ contenders
    juce::String addContender(std::shared_ptr<juce::AudioProcessor> p, const juce::String& name, const juce::String& path, const juce::String& source)
    {
        if (running) return "Stop the shootout to change contenders";
        if (count() >= ShootoutRack::kMax) return "Four contenders at most";
        plugins.push_back(std::move(p));
        session.contenders.push_back({ name, path, source, 0 });
        updateButtons(); repaint();
        flash("Added " + name + " (" + source + ")");
        return {};
    }

    void removeContender(int i)
    {
        if (running || i < 0 || i >= count()) return;
        session.contenders.erase(session.contenders.begin() + i);
        plugins.erase(plugins.begin() + i);
        updateButtons(); repaint();
    }

    juce::String addFromStudio()
    {
        auto* focused = actions.focusedProcessor ? actions.focusedProcessor() : nullptr;
        if (focused == nullptr) { flash("Open a plugin in the Studio first", col::warn); return "no plugin in the Studio"; }
        const auto path = actions.focusedPath(), shownName = actions.focusedName();
        juce::String name, err;
        auto p = actions.createPlugin(path, name, err);
        if (p == nullptr) { flash(err, col::bad); return err; }
        juce::MemoryBlock state; focused->getStateInformation(state);
        if (state.getSize() > 0) p->setStateInformation(state.getData(), (int) state.getSize());
        const auto e = addContender(std::move(p), shownName.isNotEmpty() ? shownName : name, path, "current settings");
        if (e.isNotEmpty()) flash(e, col::warn);
        return e;
    }

    void showLibraryMenu()
    {
        menuPaths.clear();
        std::map<juce::String, std::vector<const PluginEntry*>> byVendor;
        for (auto* e : library.entries()) if (! e->isInstrument()) byVendor[e->vendor.isNotEmpty() ? e->vendor : juce::String("Other")].push_back(e);
        juce::PopupMenu m;
        for (auto& [vendor, list] : byVendor)
        {
            juce::PopupMenu sub;
            auto sorted = list;
            std::sort(sorted.begin(), sorted.end(), [](auto* x, auto* y) { return x->name.compareIgnoreCase(y->name) < 0; });
            for (auto* e : sorted) { sub.addItem(1 + menuPaths.size(), e->name); menuPaths.add(e->path); }
            m.addSubMenu(vendor, sub);
        }
        juce::Component::SafePointer<ShootoutView> self(this);
        m.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&addLibrary), [self](int r)
        {
            if (self == nullptr || r <= 0 || r > self->menuPaths.size()) return;
            const auto err = self->addPath(self->menuPaths[r - 1]);
            if (err.isNotEmpty()) self->flash(err, col::bad);
        });
    }

    void showPresetMenu()
    {
        auto* focused = actions.focusedProcessor ? actions.focusedProcessor() : nullptr;
        if (focused == nullptr) { flash("Open a plugin in the Studio first", col::warn); return; }
        const auto name = actions.focusedName();
        presetChoices = PresetStore::list(name);
        juce::PopupMenu m, factory;
        m.addSectionHeader(name);
        for (int i = 0; i < (int) presetChoices.size(); ++i) m.addItem(1 + i, presetChoices[(size_t) i].name);
        if (presetChoices.empty()) m.addItem(-1, "(no saved presets - make some on the PRESETS page)", false);
        for (int i = 0; i < focused->getNumPrograms(); ++i) factory.addItem(1000 + i, focused->getProgramName(i));
        if (factory.getNumItems() > 0) m.addSubMenu("Factory programs", factory);
        juce::Component::SafePointer<ShootoutView> self(this);
        m.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&addPreset), [self](int r)
        {
            if (self == nullptr || r <= 0) return;
            juce::String nm, err;
            auto p = self->actions.createPlugin(self->actions.focusedPath(), nm, err);
            if (p == nullptr) { self->flash(err, col::bad); return; }
            juce::String label;
            if (r >= 1000) { p->setCurrentProgram(r - 1000); label = "program: " + p->getProgramName(r - 1000); }
            else if (r - 1 < (int) self->presetChoices.size()) { const auto& u = self->presetChoices[(size_t) (r - 1)]; PresetStore::applyTo(*p, u); label = "preset: " + u.name; }
            const auto e = self->addContender(std::move(p), self->actions.focusedName(), self->actions.focusedPath(), label);
            if (e.isNotEmpty()) self->flash(e, col::warn);
        });
    }

    //------------------------------------------------------------------------------ running
    juce::String start()
    {
        if (running) return {};
        if (count() < 2) { flash("Add at least two contenders", col::warn); return "need at least two contenders"; }
        session.blind = blindToggle.getToggleState();
        session.shuffle(rng);
        rack = std::make_unique<ShootoutRack>();
        for (int i = 0; i < count(); ++i) rack->add(plugins[(size_t) i], session.contenders[(size_t) i].name, session.contenders[(size_t) i].path);
        rack->matchLoudness = matchToggle.getToggleState();
        selectedLetter = 0;
        rack->selected = session.contenderForLetter(0);
        engine.source.setShootout(rack.get());
        running = true;
        if (! engine.isRunning()) engine.start();
        if (engine.source.hasFile() && ! engine.source.player.isPlaying()) { engine.source.inputMode = static_cast<int>(InputMode::file); engine.source.startFile(); }
        updateButtons(); repaint();
        flash("Shootout running - press 1-" + juce::String(count()) + " to switch, 0 for dry");
        grabKeyboardFocus();
        return {};
    }

    void stop()
    {
        if (! running) return;
        engine.source.setShootout(nullptr);
        rack = nullptr;   // the plugins stay in `plugins` for the next round
        running = false;
        updateButtons(); repaint();
    }

    // -1 = dry, -2 = the ABX "X", 0..3 = letter
    void select(int letterOrSpecial)
    {
        if (rack == nullptr) return;
        selectedLetter = letterOrSpecial;
        const int letter = letterOrSpecial == -2 ? session.abxX : letterOrSpecial;
        rack->selected = letter < 0 ? -1 : session.contenderForLetter(letter);
        repaint();
    }

    void guess(int letter)
    {
        if (! running || session.abxX < 0) { flash("Press NEW TRIAL first", col::warn); return; }
        const bool ok = session.answerAbx(letter);
        flash(ok ? "Correct" : "Wrong", ok ? col::ok : col::bad);
        if (selectedLetter == -2) select(0);
        repaint();
    }

    void saveResult()
    {
        if (count() < 2) return;
        std::vector<float> gains;
        for (int i = 0; i < count(); ++i) gains.push_back(rack != nullptr ? rack->matchGainDb[(size_t) i].load() : 0.0f);
        const auto f = session.save(engine.source.getFileName(), gains);
        reloadHistory();
        flash("Saved " + f.getFileName());
    }

    void updateButtons()
    {
        startButton.setLabel(running ? "STOP SHOOTOUT" : "START SHOOTOUT");
        startButton.setIcon(running ? Icon::stop : Icon::play);
        startButton.setToggleState(running, juce::dontSendNotification);
        for (auto* b : { &addStudio, &addLibrary, &addPreset }) b->setEnabled(! running && count() < ShootoutRack::kMax);
        blindToggle.setEnabled(! running);
        for (auto* b : { &newTrial, &guessA, &guessB, &playX }) b->setEnabled(running && count() >= 2);
        saveButton.setEnabled(count() >= 2);
        revealButton.setEnabled(running && session.blind);
    }

    void timerCallback() override
    {
        if (rack != nullptr)
        {
            const float in = rack->inLufsS.load();
            for (int i = 0; i < rack->size(); ++i)
            {
                const float out = rack->lufsS[(size_t) i].load();
                if (in > -60.0f && out > -60.0f)
                {
                    const float want = juce::jlimit(-24.0f, 24.0f, in - out);
                    auto& gdb = rack->matchGainDb[(size_t) i];
                    gdb = gdb.load() + (want - gdb.load()) * 0.08f;
                }
            }
        }
        if (isShowing()) repaint(padsArea);
    }

    //------------------------------------------------------------------------------ painting
    juce::Rectangle<int> contenderRow(int i) const { return contendersArea.withTrimmedTop(26).withHeight(46).translated(0, i * 52); }
    juce::Rectangle<int> removeRect(int i) const { auto r = contenderRow(i); return r.withLeft(r.getRight() - 34).reduced(4, 10); }

    void paintContenders(juce::Graphics& g)
    {
        g.setColour(col::dim); g.setFont(uiFont(11.0f, true));
        g.drawText("CONTENDERS  (" + juce::String(count()) + " / 4)", contendersArea.withHeight(20), juce::Justification::centredLeft);
        for (int i = 0; i < ShootoutRack::kMax; ++i)
        {
            auto r = contenderRow(i).toFloat();
            g.setColour(i < count() ? col::panel : col::panel.withAlpha(0.4f)); g.fillRoundedRectangle(r, 7.0f);
            g.setColour(col::border); g.drawRoundedRectangle(r.reduced(0.5f), 7.0f, 1.0f);
            if (i >= count())
            {
                g.setColour(col::faint); g.setFont(uiFont(12.0f));
                g.drawText("empty", r.reduced(14, 0), juce::Justification::centredLeft);
                continue;
            }
            const auto& c = session.contenders[(size_t) i];
            const bool hide = running && session.blind && ! session.revealed;
            g.setColour(col::text); g.setFont(uiFont(13.0f, true));
            g.drawText(hide ? "Contender " + juce::String(i + 1) + "  (hidden)" : c.name, r.reduced(14, 6).removeFromTop(18), juce::Justification::centredLeft, true);
            g.setColour(col::dim); g.setFont(monoFont(10.0f));
            g.drawText(hide ? juce::String("?") : c.source, r.reduced(14, 6).withTrimmedTop(20), juce::Justification::centredLeft, true);
            if (! running) drawIcon(g, Icon::close, removeRect(i).toFloat(), col::faint);
        }
    }

    juce::Rectangle<int> padRect(int letter) const
    {
        // DRY pad on the left, then A-D
        const int n = juce::jmax(2, count()) + 1;
        auto area = padsArea.withTrimmedBottom(64);
        const int w = juce::jmin(220, (area.getWidth() - (n - 1) * 14) / n), h = juce::jmin(area.getHeight(), 220);
        const int total = n * w + (n - 1) * 14;
        const int x0 = area.getX() + (area.getWidth() - total) / 2, y0 = area.getY() + (area.getHeight() - h) / 2;
        const int idx = letter + 1;
        return { x0 + idx * (w + 14), y0, w, h };
    }

    juce::Rectangle<int> starRect(int letter, int s) const
    {
        const auto p = padRect(letter);
        return { p.getCentreX() - 60 + s * 24, p.getBottom() + 10, 22, 22 };
    }

    void paintPads(juce::Graphics& g)
    {
        if (count() < 2)
        {
            g.setColour(col::faint); g.setFont(uiFont(14.0f));
            g.drawText("Add two to four contenders on the left, then START.", padsArea, juce::Justification::centred);
            return;
        }
        const int active = selectedLetter == -2 ? -3 : selectedLetter;
        for (int l = -1; l < count(); ++l)
        {
            auto r = padRect(l).toFloat();
            const bool on = running && active == l;
            const auto c = l < 0 ? col::dim : overlay(l);
            g.setColour(juce::Colours::black.withAlpha(0.35f)); g.fillRoundedRectangle(r.translated(0, 4), 14.0f);
            g.setColour(on ? c.withAlpha(0.28f) : col::panel); g.fillRoundedRectangle(r, 14.0f);
            g.setColour(on ? c : col::border); g.drawRoundedRectangle(r.reduced(1.0f), 14.0f, on ? 3.0f : 1.0f);
            g.setColour(on ? col::text : (running ? c : col::faint)); g.setFont(uiFont(r.getHeight() * 0.36f, true));
            g.drawText(l < 0 ? juce::String("DRY") : ShootoutSession::letter(l), r.withTrimmedBottom(r.getHeight() * 0.25f), juce::Justification::centred);
            g.setFont(monoFont(10.5f)); g.setColour(col::dim);
            auto subArea = r.withTrimmedTop(r.getHeight() * 0.68f).withTrimmedBottom(8);
            g.drawText(l < 0 ? juce::String("key 0") : "key " + juce::String(l + 1), subArea.removeFromTop(16), juce::Justification::centred);
            if (rack != nullptr && l >= 0)
            {
                const int ci = session.contenderForLetter(l);
                juce::String sub = formatDb(rack->lufsS[(size_t) ci].load()) + " LUFS";
                if (rack->matchLoudness.load()) sub << "  " << (rack->matchGainDb[(size_t) ci].load() >= 0 ? "+" : "") << juce::String(rack->matchGainDb[(size_t) ci].load(), 1) << " dB";
                g.drawText(sub, subArea.removeFromTop(16), juce::Justification::centred, true);
            }
            if (l >= 0 && (session.revealed || ! session.blind) && running)
            {
                g.setColour(col::text); g.setFont(uiFont(12.0f, true));
                g.drawText(session.contenders[(size_t) session.contenderForLetter(l)].name, r.withTrimmedTop(10).withHeight(18), juce::Justification::centred, true);
            }
            if (l >= 0)
            {
                const int ci = running || session.revealed ? session.contenderForLetter(l) : l;
                const int rating = ci >= 0 ? session.contenders[(size_t) ci].rating : 0;
                for (int s = 0; s < 5; ++s)
                    drawIcon(g, s < rating ? Icon::star : Icon::starOutline, starRect(l, s).toFloat(), s < rating ? col::warn : col::faint);
            }
        }
        if (running)
        {
            g.setColour(col::warn); g.setFont(uiFont(12.0f, true));
            g.drawText("LIVE - the chain is bypassed while the shootout runs  |  delay-aligned to " + juce::String(rack != nullptr ? rack->getLatency() : 0) + " smp",
                       padsArea.withTrimmedTop(padsArea.getHeight() - 20), juce::Justification::centred);
        }
    }

    void paintAbx(juce::Graphics& g)
    {
        g.setFont(uiFont(13.0f)); g.setColour(col::text);
        juce::String t;
        if (session.abxTrials == 0) t = "NEW TRIAL picks X at random (A or B). Listen to A, B and X (key x), then answer.";
        else
        {
            const double p = ShootoutSession::binomialP(session.abxCorrect, session.abxTrials);
            t << session.abxCorrect << " / " << session.abxTrials << " correct   |   p = " << juce::String(p, 3) << "   -   "
              << (p < 0.05 ? "you can hear a real difference" : session.abxTrials < 8 ? "keep going (8+ trials make it meaningful)" : "could be guessing");
            g.setColour(p < 0.05 ? col::ok : col::text);
        }
        if (session.abxX >= 0) t << "     [trial in progress - X is playing when selected]";
        g.drawText(t, abxText, juce::Justification::topLeft, true);
        if (session.revealed && count() >= 2)
        {
            g.setColour(col::dim); g.setFont(monoFont(11.0f));
            juce::String map;
            for (int l = 0; l < count(); ++l) map << ShootoutSession::letter(l) << " = " << session.contenders[(size_t) session.contenderForLetter(l)].name << "   ";
            const auto w = session.winnerName();
            if (w.isNotEmpty()) map << "|  your favourite: " << w;
            g.drawText(map, abxText.withTrimmedTop(26), juce::Justification::topLeft, true);
        }
    }

    static juce::Colour overlay(int i)
    {
        static const juce::Colour c[] = { col::accent2, col::warn, col::accent, col::ok };
        return c[i % 4];
    }

    void flash(const juce::String& t, juce::Colour c = col::ok) { flashText = t; flashColour = c; flashTime = juce::Time::getMillisecondCounter(); repaint(); }

    //------------------------------------------------------------------------------ history
    struct HistoryModel final : juce::ListBoxModel
    {
        ShootoutView* owner = nullptr;
        int getNumRows() override { return owner->historyFiles.size(); }
        void paintListBoxItem(int row, juce::Graphics& g, int w, int h, bool selected) override
        {
            if (row < 0 || row >= getNumRows()) return;
            const auto v = juce::JSON::parse(owner->historyFiles[row]);
            if (selected) { g.setColour(col::panelHi); g.fillRect(0, 0, w, h); }
            g.setColour(col::faint); g.setFont(monoFont(10.0f));
            g.drawText(v["date"].toString().substring(5, 16).replace("T", " "), 6, 0, 80, h, juce::Justification::centredLeft);
            g.setColour(col::text); g.setFont(uiFont(11.5f));
            juce::String t = v["winner"].toString();
            if (t.isEmpty()) t = "(no rating)";
            const auto abx = v["abx"];
            if ((int) abx["trials"] > 0) t << "  |  ABX " << (int) abx["correct"] << "/" << (int) abx["trials"];
            g.drawText(t, 88, 0, w - 92, h, juce::Justification::centredLeft, true);
        }
        void listBoxItemDoubleClicked(int row, const juce::MouseEvent&) override { if (row >= 0 && row < getNumRows()) owner->historyFiles[row].startAsProcess(); }
    };

    void reloadHistory()
    {
        historyFiles.clear();
        for (const auto& e : juce::RangedDirectoryIterator(ShootoutSession::dir(), false, "*.json", juce::File::findFiles)) historyFiles.add(e.getFile());
        historyFiles.sort();
        std::reverse(historyFiles.begin(), historyFiles.end());
        history.updateContent(); history.repaint();
    }

    PlaybackEngine& engine;
    PluginLibrary& library;
    ShootoutActions actions;
    ShootoutSession session;
    std::vector<std::shared_ptr<juce::AudioProcessor>> plugins;
    std::unique_ptr<ShootoutRack> rack;
    bool running = false;
    int selectedLetter = 0;
    juce::Random rng;
    juce::StringArray menuPaths;
    std::vector<UserPreset> presetChoices;
    juce::Array<juce::File> historyFiles;
    HistoryModel historyModel;
    juce::ListBox history { "shootouts", nullptr };
    juce::String flashText; juce::Colour flashColour = col::ok; juce::uint32 flashTime = 0;
    juce::Rectangle<int> header, contendersArea, padsArea, abxArea, abxText, historyTitle;

    IconButton addStudio { Icon::studio, "Add the Studio plugin with its current settings", "+ STUDIO PLUGIN (CURRENT SETTINGS)" };
    IconButton addLibrary { Icon::folder, "Add any plugin from the library (default settings)", "+ LIBRARY" };
    IconButton addPreset { Icon::presets, "Add the Studio plugin with one of its presets", "+ PRESET" };
    IconButton startButton { Icon::play, "Start / stop the shootout", "START SHOOTOUT" };
    IconButton revealButton { Icon::studio, "Show which plugin is which", "REVEAL" };
    IconButton saveButton { Icon::save, "Save ratings and ABX score to the history", "SAVE RESULT" };
    IconButton newTrial { Icon::dice, "Pick a new hidden X (A or B)", "NEW TRIAL" };
    IconButton playX { Icon::headphones, "Listen to X (key x)", "PLAY X" };
    IconButton guessA { Icon::ab, "X sounds like A", "X IS A" };
    IconButton guessB { Icon::ab, "X sounds like B", "X IS B" };
    juce::ToggleButton blindToggle, matchToggle;
};
} // namespace zoro::ui
