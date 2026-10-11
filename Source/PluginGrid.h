#pragma once

// Zoro VST Viewer 3 - the GRID section: every plugin in the library as a card with its editor preview.
//
// Filter (all / favourites / recently opened / effects / instruments / JSFX / your own Zoro plugins),
// vendor, search and sort (name, vendor, recently opened, most opened); a size slider sets the card
// width. Click a card to open the plugin in the Studio (in the focused chain node); right-click for
// "add to chain", favourite, regenerate preview and show in folder. Only visible cards are painted
// and previews load in the background, so it stays fast with hundreds of plugins.

#include "PluginLibrary.h"
#include "Theme.h"
#include <juce_gui_basics/juce_gui_basics.h>

namespace zoro::ui
{
class PluginGrid final : public juce::Component, private juce::Timer
{
public:
    PluginGrid(PluginLibrary& lib, ThumbnailCache& cache) : library(lib), thumbs(cache)
    {
        addAndMakeVisible(search);
        search.setTextToShowWhenEmpty("Search name, vendor, category, tag...", col::faint);
        search.setFont(uiFont(13.0f));
        search.onTextChange = [this] { refilter(); };
        search.onEscapeKey = [this] { search.clear(); refilter(); };

        addAndMakeVisible(filterBox);
        for (auto& [id, name] : std::vector<std::pair<int, juce::String>> { { 1, "All plugins" }, { 2, "Favourites" }, { 3, "Recently opened" },
                                                                          { 4, "Effects" }, { 5, "Instruments" }, { 6, "JSFX" }, { 7, "Zoro / OurPlugins" } })
            filterBox.addItem(name, id);
        filterBox.setSelectedId(1, juce::dontSendNotification);
        filterBox.onChange = [this] { refilter(); };

        addAndMakeVisible(vendorBox);
        vendorBox.onChange = [this] { refilter(); };

        addAndMakeVisible(sortBox);
        sortBox.addItem("Sort: name", 1); sortBox.addItem("Sort: vendor", 2);
        sortBox.addItem("Sort: recently opened", 3); sortBox.addItem("Sort: most opened", 4);
        sortBox.setSelectedId(1, juce::dontSendNotification);
        sortBox.onChange = [this] { refilter(); };

        addAndMakeVisible(sizeSlider);
        sizeSlider.setSliderStyle(juce::Slider::LinearHorizontal);
        sizeSlider.setTextBoxStyle(juce::Slider::NoTextBox, true, 0, 0);
        sizeSlider.setRange(170.0, 420.0, 1.0);
        sizeSlider.setValue(250.0, juce::dontSendNotification);
        sizeSlider.onValueChange = [this] { body.layout(); };
        sizeSlider.setTooltip("Card size");

        viewport.setViewedComponent(&body, false);
        viewport.setScrollBarsShown(true, false);
        viewport.setScrollBarThickness(10);
        addAndMakeVisible(viewport);

        rebuildVendors();
        refilter();
        startTimerHz(4);
    }

    std::function<void(const PluginEntry&)> onOpen;
    std::function<void(const PluginEntry&, bool parallel)> onAddToChain;

    void setCurrentPlugin(const juce::String& path) { currentPath = path; body.repaint(); }
    void thumbsChanged() { body.repaint(); }
    void libraryChanged() { rebuildVendors(); refilter(); }
    void focusSearch() { search.grabKeyboardFocus(); }

    void resized() override
    {
        auto r = getLocalBounds().reduced(14, 10);
        auto bar = r.removeFromTop(30);
        search.setBounds(bar.removeFromLeft(juce::jmin(340, bar.getWidth() / 3))); bar.removeFromLeft(8);
        filterBox.setBounds(bar.removeFromLeft(170)); bar.removeFromLeft(6);
        vendorBox.setBounds(bar.removeFromLeft(170)); bar.removeFromLeft(6);
        sortBox.setBounds(bar.removeFromLeft(190)); bar.removeFromLeft(10);
        sizeSlider.setBounds(bar.removeFromRight(130));
        countArea = bar;
        r.removeFromTop(10);
        viewport.setBounds(r);
        body.layout();
    }

    void paint(juce::Graphics& g) override
    {
        g.fillAll(col::bg);
        g.setColour(col::dim); g.setFont(monoFont(11.0f));
        g.drawText(juce::String((int) shown.size()) + " of " + juce::String(library.entries().size()) + " plugins",
                   countArea, juce::Justification::centredLeft);
    }

private:
    //------------------------------------------------------------------------------ the scrolling body
    struct Body final : juce::Component
    {
        explicit Body(PluginGrid& o) : owner(o) {}

        int cardW() const { return (int) owner.sizeSlider.getValue(); }
        int cardH() const { return juce::roundToInt(cardW() * 0.62f) + 58; }
        static constexpr int gap = 14;

        int columns() const { return juce::jmax(1, (getWidth() + gap) / (cardW() + gap)); }

        void layout()
        {
            const int w = owner.viewport.getMaximumVisibleWidth();
            const int cols = juce::jmax(1, (w + gap) / (cardW() + gap));
            const int rows = ((int) owner.shown.size() + cols - 1) / cols;
            setSize(w, juce::jmax(owner.viewport.getMaximumVisibleHeight(), rows * (cardH() + gap) + gap));
            repaint();
        }

        juce::Rectangle<int> cardRect(int index) const
        {
            const int cols = columns();
            const int extra = (getWidth() - (cols * cardW() + (cols - 1) * gap)) / 2;   // centre the grid
            return { juce::jmax(0, extra) + (index % cols) * (cardW() + gap), gap / 2 + (index / cols) * (cardH() + gap), cardW(), cardH() };
        }

        int indexAt(juce::Point<int> p) const
        {
            for (int i = firstVisible(); i < lastVisible(); ++i) if (cardRect(i).contains(p)) return i;
            return -1;
        }

        int firstVisible() const
        {
            const int top = owner.viewport.getViewPositionY();
            return juce::jmax(0, (top / (cardH() + gap)) * columns());
        }

        int lastVisible() const
        {
            const int bottom = owner.viewport.getViewPositionY() + owner.viewport.getMaximumVisibleHeight();
            return juce::jmin((int) owner.shown.size(), ((bottom / (cardH() + gap)) + 1) * columns());
        }

        void paint(juce::Graphics& g) override
        {
            g.fillAll(col::bg);
            if (owner.shown.empty())
            {
                g.setColour(col::faint); g.setFont(uiFont(14.0f));
                g.drawText(owner.library.entries().isEmpty() ? "The library is empty - add folders in the drawer (+ Folder / Find VST3 folders)"
                                                            : "No plugins match", getLocalBounds().removeFromTop(120), juce::Justification::centred);
                return;
            }
            std::vector<PluginEntry> wanted;
            for (int i = firstVisible(); i < lastVisible(); ++i)
            {
                const auto* e = owner.shown[(size_t) i];
                paintCard(g, *e, cardRect(i), i == hover);
                if (! owner.thumbs.hasThumbnail(*e) && ! owner.thumbs.hasFailed(*e)) wanted.push_back(*e);
            }
            if (! wanted.empty() && owner.thumbs.isEnabled()) owner.thumbs.enqueue(wanted, false);
        }

        void paintCard(juce::Graphics& g, const PluginEntry& e, juce::Rectangle<int> rc, bool isHover)
        {
            auto r = rc.toFloat();
            const bool loaded = e.path.equalsIgnoreCase(owner.currentPath);
            if (isHover) r = r.translated(0, -2.0f);
            g.setColour(juce::Colours::black.withAlpha(isHover ? 0.5f : 0.3f)); g.fillRoundedRectangle(r.translated(0, 4.0f), 9.0f);
            g.setColour(isHover ? col::panelHi : col::panel); g.fillRoundedRectangle(r, 9.0f);
            g.setColour(loaded ? col::accent : isHover ? col::text.withAlpha(0.4f) : col::border);
            g.drawRoundedRectangle(r.reduced(0.5f), 9.0f, loaded ? 2.0f : 1.0f);

            auto img = r.reduced(8.0f).removeFromTop(r.getHeight() - 66.0f);
            g.setColour(col::bg); g.fillRoundedRectangle(img, 6.0f);
            const auto card = owner.thumbs.card(e);
            if (card.isValid())
            {
                juce::Graphics::ScopedSaveState ss(g);
                juce::Path clip; clip.addRoundedRectangle(img, 6.0f);
                g.reduceClipRegion(clip);
                g.drawImage(card, img, juce::RectanglePlacement::centred | juce::RectanglePlacement::fillDestination);
            }
            else
            {
                g.setColour(col::faint); g.setFont(monoFont(10.5f));
                const auto state = owner.thumbs.hasFailed(e) ? "no preview" : owner.thumbs.isCapturing(e) ? "capturing..."
                                 : owner.thumbs.hasThumbnail(e) ? "loading..." : owner.thumbs.isEnabled() ? "queued" : "previews off";
                drawIcon(g, Icon::studio, img.withSizeKeepingCentre(36.0f, 36.0f).translated(0, -10.0f), col::faint.withAlpha(0.6f));
                g.drawText(state, img.withTrimmedTop(img.getHeight() * 0.6f).toNearestInt(), juce::Justification::centred);
            }

            auto txt = r.reduced(12.0f, 0).withTrimmedTop(r.getHeight() - 58.0f);
            g.setColour(loaded ? col::accent : col::text); g.setFont(uiFont(13.5f, true));
            g.drawText(e.name, txt.removeFromTop(20.0f).withTrimmedRight(22.0f), juce::Justification::centredLeft, true);
            g.setColour(col::dim); g.setFont(uiFont(11.5f));
            g.drawText(e.vendor.isNotEmpty() ? e.vendor : e.category, txt.removeFromTop(15.0f), juce::Justification::centredLeft, true);
            g.setColour(col::faint); g.setFont(monoFont(9.5f));
            juce::String meta = e.subCategories.joinIntoString(" ");
            if (e.openCount > 0) meta << (meta.isEmpty() ? "" : "  |  ") << "opened " << e.openCount << "x";
            g.drawText(meta, txt.removeFromTop(14.0f), juce::Justification::centredLeft, true);

            auto star = juce::Rectangle<float>(r.getRight() - 30.0f, r.getBottom() - 56.0f, 18.0f, 18.0f);
            drawIcon(g, e.favorite ? Icon::star : Icon::starOutline, star, e.favorite ? col::warn : col::faint);
        }

        void mouseMove(const juce::MouseEvent& e) override
        {
            const int i = indexAt(e.getPosition());
            if (i != hover) { hover = i; repaint(); }
            setMouseCursor(i >= 0 ? juce::MouseCursor::PointingHandCursor : juce::MouseCursor::NormalCursor);
        }

        void mouseExit(const juce::MouseEvent&) override { hover = -1; repaint(); }

        void mouseUp(const juce::MouseEvent& e) override
        {
            const int i = indexAt(e.getPosition());
            if (i < 0 || e.mouseWasDraggedSinceMouseDown()) return;
            const PluginEntry entry = *owner.shown[(size_t) i];
            const auto rc = cardRect(i);
            const bool onStar = juce::Rectangle<int>(rc.getRight() - 34, rc.getBottom() - 60, 26, 26).contains(e.getPosition());
            if (e.mods.isPopupMenu()) { owner.showCardMenu(entry); return; }
            if (onStar) { owner.library.setFavorite(entry.path, ! entry.favorite); owner.library.save(); owner.refilter(); return; }
            if (owner.onOpen) owner.onOpen(entry);
        }

        PluginGrid& owner;
        int hover = -1;
    };

    void showCardMenu(const PluginEntry& entry)
    {
        juce::PopupMenu m;
        m.addSectionHeader(entry.name);
        m.addItem(1, "Open in Studio");
        m.addItem(2, "Add to chain (after the focused node)");
        m.addItem(3, "Add to chain (in parallel)");
        m.addSeparator();
        m.addItem(4, entry.favorite ? "Remove from favourites" : "Add to favourites");
        m.addItem(5, "Regenerate preview");
        m.addItem(6, "Show in folder");
        juce::Component::SafePointer<PluginGrid> self(this);
        m.showMenuAsync(juce::PopupMenu::Options(), [self, entry](int r)
        {
            if (self == nullptr || r == 0) return;
            if (r == 1 && self->onOpen) self->onOpen(entry);
            else if (r == 2 && self->onAddToChain) self->onAddToChain(entry, false);
            else if (r == 3 && self->onAddToChain) self->onAddToChain(entry, true);
            else if (r == 4) { self->library.setFavorite(entry.path, ! entry.favorite); self->library.save(); self->refilter(); }
            else if (r == 5) { self->thumbs.regenerate(entry); self->body.repaint(); }
            else if (r == 6) juce::File(entry.path).revealToUser();
        });
    }

    void rebuildVendors()
    {
        const auto prev = vendorBox.getText();
        juce::StringArray vendors;
        for (auto* e : library.entries()) if (e->vendor.isNotEmpty()) vendors.addIfNotAlreadyThere(e->vendor);
        vendors.sortNatural();
        vendorBox.clear(juce::dontSendNotification);
        vendorBox.addItem("All vendors", 1);
        for (int i = 0; i < vendors.size(); ++i) vendorBox.addItem(vendors[i], i + 2);
        int sel = 1;
        for (int i = 0; i < vendorBox.getNumItems(); ++i) if (vendorBox.getItemText(i) == prev) sel = vendorBox.getItemId(i);
        vendorBox.setSelectedId(sel, juce::dontSendNotification);
        lastRevision = library.revision();
    }

    void refilter()
    {
        shown.clear();
        const auto tokens = juce::StringArray::fromTokens(search.getText().toLowerCase(), " ", "\"");
        const int f = filterBox.getSelectedId();
        const auto vendor = vendorBox.getSelectedId() > 1 ? vendorBox.getText() : juce::String();
        for (auto* e : library.entries())
        {
            if (f == 2 && ! e->favorite) continue;
            if (f == 3 && e->lastOpened.isEmpty()) continue;
            if (f == 4 && (e->isInstrument() || e->isJsfx())) continue;
            if (f == 5 && ! e->isInstrument()) continue;
            if (f == 6 && ! e->isJsfx()) continue;
            if (f == 7 && e->category == "ThirdParty") continue;
            if (vendor.isNotEmpty() && e->vendor != vendor) continue;
            if (! tokens.isEmpty())
            {
                const auto hay = e->searchText();
                bool ok = true;
                for (auto& t : tokens) if (t.isNotEmpty() && ! hay.contains(t)) { ok = false; break; }
                if (! ok) continue;
            }
            shown.push_back(e);
        }
        const int sort = f == 3 ? 3 : sortBox.getSelectedId();
        std::sort(shown.begin(), shown.end(), [sort](const PluginEntry* a, const PluginEntry* b)
        {
            if (sort == 2 && a->vendor != b->vendor) return a->vendor.compareIgnoreCase(b->vendor) < 0;
            if (sort == 3 && a->lastOpened != b->lastOpened) return a->lastOpened > b->lastOpened;
            if (sort == 4 && a->openCount != b->openCount) return a->openCount > b->openCount;
            return a->name.compareIgnoreCase(b->name) < 0;
        });
        body.layout();
        repaint();
    }

    void timerCallback() override
    {
        if (library.revision() != lastRevision) { rebuildVendors(); refilter(); }
    }

    PluginLibrary& library;
    ThumbnailCache& thumbs;
    juce::TextEditor search;
    juce::ComboBox filterBox, vendorBox, sortBox;
    juce::Slider sizeSlider;
    juce::Viewport viewport;
    Body body { *this };
    std::vector<const PluginEntry*> shown;
    juce::String currentPath;
    juce::Rectangle<int> countArea;
    int lastRevision = -1;
};
} // namespace zoro::ui
