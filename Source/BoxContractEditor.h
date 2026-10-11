#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <array>
#include <set>
#include "BoxAudit.h"

namespace zoro
{
class BoxContractCanvas final : public juce::Component
{
public:
    BoxContractCanvas(BoxContract& model, const juce::Image& screenshot,
                      int& selected, std::array<bool, 5>& visibility)
        : contract(model), background(screenshot), selectedIndex(selected), visibleLayers(visibility)
    {
        setMouseCursor(juce::MouseCursor::CrosshairCursor);
        setWantsKeyboardFocus(true);
    }

    std::function<void()> onSelectionChanged, onGeometryChanged;

    void paint(juce::Graphics& g) override
    {
        g.fillAll(juce::Colour(0xff07110d));
        const auto canvas = canvasRect();
        if (background.isValid()) g.drawImage(background, canvas);
        else { g.setColour(juce::Colour(0xff102219)); g.fillRect(canvas); }
        g.setColour(juce::Colours::white); g.drawRect(canvas, 2.0f);
        g.setFont(10.0f);
        for (int i = 0; i < contract.boxes.size(); ++i)
        {
            const auto& box = contract.boxes.getReference(i);
            const int layer = BoxAudit::levels().indexOf(box.level);
            if (layer < 0 || !visibleLayers[static_cast<size_t>(layer)]) continue;
            const auto r = toScreen(box.bounds);
            const auto colour = layerColours()[static_cast<size_t>(layer)];
            g.setColour(colour); g.drawRect(r, i == selectedIndex ? 3.0f : 1.5f);
            auto label = r.withHeight(15.0f).withWidth(juce::jmin(r.getWidth(), juce::jmax(48.0f, static_cast<float>(box.id.length() * 5 + 8))));
            g.setColour(juce::Colours::black.withAlpha(0.78f)); g.fillRect(label);
            g.setColour(colour); g.drawFittedText(box.id, label.toNearestInt().reduced(2, 0), juce::Justification::centredLeft, 1);
            if (i == selectedIndex)
            {
                g.fillRect(r.getRight() - 7.0f, r.getBottom() - 7.0f, 7.0f, 7.0f);
                g.setColour(juce::Colours::white); g.drawRect(r.expanded(2.0f), 1.0f);
            }
        }
    }

    void mouseDown(const juce::MouseEvent& event) override
    {
        const auto point = toContract(event.position);
        selectedIndex = -1;
        int bestArea = std::numeric_limits<int>::max();
        for (int i = 0; i < contract.boxes.size(); ++i)
        {
            const auto& box = contract.boxes.getReference(i);
            const int layer = BoxAudit::levels().indexOf(box.level);
            if (layer >= 0 && visibleLayers[static_cast<size_t>(layer)] && box.bounds.contains(point))
            {
                const int area = box.bounds.getWidth() * box.bounds.getHeight();
                if (area <= bestArea) { bestArea = area; selectedIndex = i; }
            }
        }
        if (selectedIndex >= 0)
        {
            dragStart = point;
            originalBounds = contract.boxes.getReference(selectedIndex).bounds;
            const auto screen = toScreen(originalBounds);
            resizing = juce::Point<float>(screen.getRight(), screen.getBottom()).getDistanceFrom(event.position) <= 14.0f;
        }
        if (onSelectionChanged) onSelectionChanged();
        repaint();
    }

    void mouseDrag(const juce::MouseEvent& event) override
    {
        if (selectedIndex < 0 || selectedIndex >= contract.boxes.size()) return;
        const auto current = toContract(event.position);
        auto snap = [](int value) { return value - (value % 2); };
        auto& box = contract.boxes.getReference(selectedIndex);
        if (resizing)
        {
            box.bounds.setSize(juce::jmax(2, snap(originalBounds.getWidth() + current.x - dragStart.x)),
                               juce::jmax(2, snap(originalBounds.getHeight() + current.y - dragStart.y)));
        }
        else
        {
            box.bounds.setPosition(snap(originalBounds.getX() + current.x - dragStart.x),
                                   snap(originalBounds.getY() + current.y - dragStart.y));
        }
        if (onGeometryChanged) onGeometryChanged();
        repaint();
    }

private:
    static std::array<juce::Colour, 5> layerColours()
    {
        return { juce::Colour(0xffb8b8b8), juce::Colour(0xff20bfff), juce::Colour(0xffff4fc3),
                 juce::Colour(0xff39e75f), juce::Colour(0xffffdf3f) };
    }

    juce::Rectangle<float> canvasRect() const
    {
        const auto area = getLocalBounds().toFloat().reduced(12.0f);
        if (contract.width <= 0 || contract.height <= 0) return area;
        const float scale = juce::jmin(area.getWidth() / static_cast<float>(contract.width),
                                      area.getHeight() / static_cast<float>(contract.height));
        return { area.getCentreX() - contract.width * scale * 0.5f,
                 area.getCentreY() - contract.height * scale * 0.5f,
                 contract.width * scale, contract.height * scale };
    }
    juce::Rectangle<float> toScreen(const juce::Rectangle<int>& r) const
    {
        const auto canvas = canvasRect(); const float sx = canvas.getWidth() / static_cast<float>(contract.width);
        const float sy = canvas.getHeight() / static_cast<float>(contract.height);
        return { canvas.getX() + r.getX() * sx, canvas.getY() + r.getY() * sy, r.getWidth() * sx, r.getHeight() * sy };
    }
    juce::Point<int> toContract(juce::Point<float> p) const
    {
        const auto canvas = canvasRect();
        return { juce::roundToInt((p.x - canvas.getX()) * contract.width / canvas.getWidth()),
                 juce::roundToInt((p.y - canvas.getY()) * contract.height / canvas.getHeight()) };
    }

    BoxContract& contract;
    juce::Image background;
    int& selectedIndex;
    std::array<bool, 5>& visibleLayers;
    juce::Point<int> dragStart;
    juce::Rectangle<int> originalBounds;
    bool resizing = false;
};

class BoxContractEditorComponent final : public juce::Component,
                                         private juce::Button::Listener,
                                         private juce::ComboBox::Listener,
                                         private juce::TextEditor::Listener
{
public:
    BoxContractEditorComponent(const BoxContract& initial, const juce::Image& screenshot,
                               std::function<void(const BoxContract&, bool)> saveHandler)
        : original(initial), contract(initial), image(screenshot), canvas(contract, screenshot, selectedIndex, visibleLayers), onSave(std::move(saveHandler))
    {
        title.setText("FIVE-LAYER CONTRACT EDITOR", juce::dontSendNotification);
        title.setFont(juce::Font(juce::FontOptions(18.0f, juce::Font::bold)));
        title.setColour(juce::Label::textColourId, juce::Colours::cyan);
        addAndMakeVisible(title); addAndMakeVisible(canvas);
        canvas.onSelectionChanged = [this] { syncInspector(); };
        canvas.onGeometryChanged = [this] { syncGeometryFields(); validate(); };

        const juce::StringArray layerNames { "FULL", "CONT", "SUB", "MOD", "COMP" };
        const juce::StringArray layerDescriptions { "Full containers", "Containers", "Sub-containers", "Module containers", "Components" };
        const juce::Colour layerText[] = { juce::Colour(0xffb8b8b8), juce::Colour(0xff20bfff), juce::Colour(0xffff4fc3), juce::Colour(0xff39e75f), juce::Colour(0xffffdf3f) };
        for (int i = 0; i < 5; ++i)
        {
            layerVisibility[i].setButtonText(layerNames[i]); layerVisibility[i].setToggleState(true, juce::dontSendNotification);
            layerVisibility[i].setTooltip(layerDescriptions[i]); layerVisibility[i].setColour(juce::ToggleButton::textColourId, layerText[i]);
            layerVisibility[i].addListener(this); addAndMakeVisible(layerVisibility[i]);
            level.addItem(BoxAudit::levels()[i], i + 1);
        }
        addLabelled("ID", id); addLabelled("Level", level); addLabelled("Parent", parent);
        for (auto* editor : { &id, &x, &y, &w, &h }) editor->addListener(this);
        level.addListener(this); parent.addListener(this);
        addLabelled("X", x); addLabelled("Y", y); addLabelled("W", w); addLabelled("H", h);

        setupButton(addChild, "ADD CHILD"); setupButton(remove, "DELETE TREE"); setupButton(suggest, "SUGGEST CONTROLS");
        setupButton(saveDraft, "SAVE DRAFT"); setupButton(approve, "APPROVE & SAVE"); setupButton(revert, "REVERT");
        violations.setMultiLine(true); violations.setReadOnly(true); violations.setScrollbarsShown(true);
        violations.setColour(juce::TextEditor::backgroundColourId, juce::Colour(0xff0d1e16));
        addAndMakeVisible(violations); addAndMakeVisible(status);
        status.setColour(juce::Label::textColourId, juce::Colours::orange);
        selectedIndex = contract.boxes.isEmpty() ? -1 : 0;
        rebuildParentChoices(); syncInspector(); validate();
    }

    const BoxContract& getContract() const { return contract; }
    const juce::Image& getScreenshot() const { return image; }

    void resized() override
    {
        auto outer = getLocalBounds().reduced(12);
        title.setBounds(outer.removeFromTop(34)); outer.removeFromTop(8);
        auto inspector = outer.removeFromRight(330); outer.removeFromRight(12);
        canvas.setBounds(outer);
        auto row = inspector.removeFromTop(24);
        for (auto& toggle : layerVisibility) { toggle.setBounds(row.removeFromLeft(66)); }
        inspector.removeFromTop(8);
        layoutField(inspector, *labels[0], id, 30); layoutField(inspector, *labels[1], level, 30); layoutField(inspector, *labels[2], parent, 30);
        auto geometry = inspector.removeFromTop(30);
        for (int i = 3; i < 7; ++i)
        {
            auto cell = geometry.removeFromLeft(82); labels[i]->setJustificationType(juce::Justification::centred); labels[i]->setBounds(cell.removeFromLeft(22));
            auto* editor = i == 3 ? &x : i == 4 ? &y : i == 5 ? &w : &h; editor->setBounds(cell.reduced(2, 0));
        }
        inspector.removeFromTop(8);
        auto buttons1 = inspector.removeFromTop(32); addChild.setBounds(buttons1.removeFromLeft(104)); buttons1.removeFromLeft(6); remove.setBounds(buttons1.removeFromLeft(104)); buttons1.removeFromLeft(6); suggest.setBounds(buttons1);
        inspector.removeFromTop(8); violations.setBounds(inspector.removeFromTop(juce::jmax(120, inspector.getHeight() - 96)));
        inspector.removeFromTop(6); status.setBounds(inspector.removeFromTop(24));
        auto buttons2 = inspector.removeFromTop(34); saveDraft.setBounds(buttons2.removeFromLeft(100)); buttons2.removeFromLeft(6); approve.setBounds(buttons2.removeFromLeft(118)); buttons2.removeFromLeft(6); revert.setBounds(buttons2);
    }

private:
    void addLabelled(const juce::String& text, juce::Component& component)
    {
        auto* label = labels.add(new juce::Label()); label->setText(text, juce::dontSendNotification);
        label->setColour(juce::Label::textColourId, juce::Colours::lightgrey);
        label->setFont(juce::Font(juce::FontOptions(12.0f)));
        addAndMakeVisible(*label); addAndMakeVisible(component);
    }
    void setupButton(juce::TextButton& button, const juce::String& text)
    { button.setButtonText(text); button.addListener(this); addAndMakeVisible(button); }
    static void layoutField(juce::Rectangle<int>& area, juce::Label& label, juce::Component& component, int height)
    { auto row = area.removeFromTop(height); label.setBounds(row.removeFromLeft(62)); component.setBounds(row); area.removeFromTop(4); }

    void buttonClicked(juce::Button* button) override
    {
        for (int i = 0; i < 5; ++i) if (button == &layerVisibility[i])
        { visibleLayers[static_cast<size_t>(i)] = layerVisibility[i].getToggleState(); canvas.repaint(); return; }
        if (button == &addChild) addChildBox();
        else if (button == &remove) deleteSelectedTree();
        else if (button == &suggest) suggestControls();
        else if (button == &saveDraft) { applyInspector(); contract.provenance = "draft"; if (onSave) onSave(contract, false); status.setText("Draft saved", juce::dontSendNotification); }
        else if (button == &approve) { applyInspector(); contract.provenance = "declared"; validate(); if (lastErrors == 0 && onSave) { onSave(contract, true); original = contract; status.setText("Approved contract saved", juce::dontSendNotification); } }
        else if (button == &revert) { contract = original; selectedIndex = -1; rebuildParentChoices(); syncInspector(); validate(); canvas.repaint(); }
    }
    void comboBoxChanged(juce::ComboBox*) override { applyInspector(); }
    void textEditorReturnKeyPressed(juce::TextEditor&) override { applyInspector(); }
    void textEditorFocusLost(juce::TextEditor&) override { applyInspector(); }

    void applyInspector()
    {
        if (selectedIndex < 0 || selectedIndex >= contract.boxes.size()) return;
        auto& box = contract.boxes.getReference(selectedIndex);
        const auto previousId = box.id;
        box.id = id.getText().trim(); box.level = level.getText(); box.parent = parent.getText();
        if (box.id != previousId)
            for (auto& candidate : contract.boxes) if (candidate.parent == previousId) candidate.parent = box.id;
        auto snap = [](int value) { return value - (value % 2); };
        box.bounds = { snap(x.getText().getIntValue()), snap(y.getText().getIntValue()),
                       juce::jmax(2, snap(w.getText().getIntValue())), juce::jmax(2, snap(h.getText().getIntValue())) };
        rebuildParentChoices(box.parent); validate(); canvas.repaint();
    }
    void syncInspector()
    {
        const bool enabled = selectedIndex >= 0 && selectedIndex < contract.boxes.size();
        juce::Component* fields[] = { &id, &level, &parent, &x, &y, &w, &h };
        for (auto* field : fields) field->setEnabled(enabled);
        if (!enabled) { id.clear(); x.clear(); y.clear(); w.clear(); h.clear(); return; }
        const auto& box = contract.boxes.getReference(selectedIndex);
        id.setText(box.id, false); level.setText(box.level, juce::dontSendNotification); rebuildParentChoices(box.parent); syncGeometryFields();
    }
    void syncGeometryFields()
    {
        if (selectedIndex < 0 || selectedIndex >= contract.boxes.size()) return;
        const auto& r = contract.boxes.getReference(selectedIndex).bounds;
        x.setText(juce::String(r.getX()), false); y.setText(juce::String(r.getY()), false);
        w.setText(juce::String(r.getWidth()), false); h.setText(juce::String(r.getHeight()), false);
    }
    void rebuildParentChoices(const juce::String& selected = {})
    {
        parent.clear(juce::dontSendNotification); parent.addItem("canvas", 1);
        int item = 2; for (const auto& box : contract.boxes) parent.addItem(box.id, item++);
        parent.setText(selected, juce::dontSendNotification);
    }
    juce::String uniqueId(const juce::String& base) const
    {
        juce::String idValue = base; int suffix = 2;
        auto exists = [&](const juce::String& candidate) { for (const auto& box : contract.boxes) if (box.id == candidate) return true; return false; };
        while (exists(idValue)) idValue = base + "_" + juce::String(suffix++); return idValue;
    }
    void addChildBox()
    {
        BoxContract::Box box; box.orientation = "vertical";
        if (selectedIndex >= 0 && selectedIndex < contract.boxes.size())
        {
            const auto& owner = contract.boxes.getReference(selectedIndex); const int layer = BoxAudit::levels().indexOf(owner.level);
            box.parent = owner.id; box.level = BoxAudit::levels()[juce::jlimit(0, 4, layer + 1)]; box.bounds = owner.bounds.reduced(8);
        }
        else { box.parent = "canvas"; box.level = "full_container"; box.bounds = juce::Rectangle<int>(8, 8, contract.width - 16, contract.height - 16); }
        box.id = uniqueId(box.level); contract.boxes.add(box); selectedIndex = contract.boxes.size() - 1;
        rebuildParentChoices(box.parent); syncInspector(); validate(); canvas.repaint();
    }
    void deleteSelectedTree()
    {
        if (selectedIndex < 0 || selectedIndex >= contract.boxes.size()) return;
        std::set<juce::String> doomed { contract.boxes.getReference(selectedIndex).id };
        bool changed = true; while (changed) { changed = false; for (const auto& box : contract.boxes) if (doomed.contains(box.parent) && !doomed.contains(box.id)) { doomed.insert(box.id); changed = true; } }
        for (int i = contract.boxes.size(); --i >= 0;) if (doomed.contains(contract.boxes.getReference(i).id)) contract.boxes.remove(i);
        selectedIndex = -1; rebuildParentChoices(); syncInspector(); validate(); canvas.repaint();
    }
    void suggestControls()
    {
        if (selectedIndex < 0 || selectedIndex >= contract.boxes.size() || contract.boxes.getReference(selectedIndex).level != "module_container")
        { status.setText("Select a module container first", juce::dontSendNotification); return; }
        const auto owner = contract.boxes.getReference(selectedIndex); auto area = owner.bounds.reduced(4);
        juce::Array<juce::Range<int>> bands; int start = -1;
        for (int yy = area.getY(); yy < area.getBottom(); yy += 2)
        {
            int activity = 0;
            if (image.isValid() && yy > 0 && yy < image.getHeight())
                for (int xx = area.getX() + 2; xx < area.getRight(); xx += 3)
                {
                    const auto a = image.getPixelAt(juce::jlimit(0, image.getWidth() - 1, xx), yy);
                    const auto b = image.getPixelAt(juce::jlimit(0, image.getWidth() - 1, xx - 2), yy);
                    if (std::abs(a.getPerceivedBrightness() - b.getPerceivedBrightness()) > 0.10f) ++activity;
                }
            const bool active = activity >= juce::jmax(2, area.getWidth() / 36);
            if (active && start < 0) start = yy; else if (!active && start >= 0) { if (yy - start >= 12) bands.add({ start, yy }); start = -1; }
        }
        if (start >= 0) bands.add({ start, area.getBottom() });
        if (bands.isEmpty())
        {
            const int gap = 4, height = (area.getHeight() - 3 * gap) / 4;
            for (int i = 0; i < 4; ++i) bands.add({ area.getY() + i * (height + gap), area.getY() + i * (height + gap) + height });
        }
        while (bands.size() > 8) bands.removeLast();
        for (int i = 0; i < bands.size(); ++i)
        {
            auto range = bands[i]; int top = range.getStart() - (range.getStart() & 1), height = range.getLength() - (range.getLength() & 1);
            BoxContract::Box box; box.id = uniqueId(owner.id + "_suggested_control"); box.level = "component"; box.parent = owner.id;
            box.bounds = { area.getX(), top, area.getWidth() - (area.getWidth() & 1), juce::jmax(12, height) }; contract.boxes.add(box);
        }
        contract.provenance = "draft"; rebuildParentChoices(owner.id); validate(); canvas.repaint();
        status.setText(juce::String(bands.size()) + " suggestions added — review before approval", juce::dontSendNotification);
    }
    void validate()
    {
        const auto result = BoxAudit::run(contract, contract.width, contract.height); juce::String text;
        lastErrors = 0;
        if (auto* root = result.getDynamicObject())
        {
            lastErrors = static_cast<int>(root->getProperty("error_count"));
            text << root->getProperty("status").toString() << "  errors=" << juce::String(lastErrors)
                 << " warnings=" << root->getProperty("warning_count").toString() << "\n\n";
            if (auto* array = root->getProperty("violations").getArray()) for (const auto& value : *array) if (auto* v = value.getDynamicObject())
                text << v->getProperty("id").toString() << "  " << v->getProperty("code").toString() << "\n"
                     << v->getProperty("message").toString() << "\n\n";
        }
        violations.setText(text, false); approve.setEnabled(lastErrors == 0);
        status.setColour(juce::Label::textColourId, lastErrors == 0 ? juce::Colours::lightgreen : juce::Colours::salmon);
    }

    BoxContract original, contract;
    juce::Image image;
    int selectedIndex = -1, lastErrors = 0;
    std::array<bool, 5> visibleLayers { true, true, true, true, true };
    BoxContractCanvas canvas;
    std::function<void(const BoxContract&, bool)> onSave;
    juce::Label title, status;
    juce::OwnedArray<juce::Label> labels;
    std::array<juce::ToggleButton, 5> layerVisibility;
    juce::TextEditor id, x, y, w, h, violations;
    juce::ComboBox level, parent;
    juce::TextButton addChild, remove, suggest, saveDraft, approve, revert;
};

class BoxContractEditorWindow final : public juce::DocumentWindow
{
public:
    BoxContractEditorWindow(const juce::String& pluginName, std::unique_ptr<BoxContractEditorComponent> content)
        : juce::DocumentWindow(pluginName + " — Box Contract Editor", juce::Colour(0xff07110d), juce::DocumentWindow::allButtons)
    {
        setUsingNativeTitleBar(true); setResizable(true, false); setContentOwned(content.release(), true);
        setResizeLimits(1000, 700, 1800, 1200);
        centreWithSize(1240, 820); setVisible(true);
    }
    void closeButtonPressed() override { setVisible(false); }
};
}
