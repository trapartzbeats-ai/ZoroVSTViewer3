#pragma once

// Zoro VST Viewer 3 - dark pro-audio theme, look-and-feel, vector icons.

#include <juce_gui_basics/juce_gui_basics.h>

namespace zoro::ui
{
namespace col
{
    // v3 palette: deeper neutrals, violet accent, cyan stays the colour of the signal.
    inline const juce::Colour bg       { 0xff090b0f };
    inline const juce::Colour panel    { 0xff11141a };
    inline const juce::Colour panelHi  { 0xff181c24 };
    inline const juce::Colour panelTop { 0xff1f2430 };
    inline const juce::Colour border   { 0xff262c37 };
    inline const juce::Colour grid     { 0xff1b2029 };
    inline const juce::Colour text     { 0xffe9edf3 };
    inline const juce::Colour dim      { 0xff8d96a6 };
    inline const juce::Colour faint    { 0xff5a6474 };
    inline const juce::Colour input    { 0xff8d9db3 };
    inline const juce::Colour output   { 0xff4cc9f0 };
    inline const juce::Colour accent   { 0xff8f7dff };
    inline const juce::Colour accent2  { 0xff4cc9f0 };
    inline const juce::Colour ok       { 0xff52d68a };
    inline const juce::Colour warn     { 0xffffb454 };
    inline const juce::Colour bad      { 0xffff6170 };
}

inline juce::Font uiFont(float h, bool bold = false)
{
    return juce::Font(juce::FontOptions(h, bold ? juce::Font::bold : juce::Font::plain));
}

inline juce::Font monoFont(float h)
{
    return juce::Font(juce::FontOptions(juce::Font::getDefaultMonospacedFontName(), h, juce::Font::plain));
}

inline int textWidth(const juce::Font& f, const juce::String& s)
{
    juce::GlyphArrangement ga;
    ga.addLineOfText(f, s, 0.0f, 0.0f);
    return juce::roundToInt(ga.getBoundingBox(0, -1, true).getWidth());
}

// A titled rounded card used by every dashboard panel.
inline void drawCard(juce::Graphics& g, juce::Rectangle<int> r, const juce::String& name)
{
    g.setColour(col::panel); g.fillRoundedRectangle(r.toFloat(), 6.0f);
    g.setColour(col::border); g.drawRoundedRectangle(r.toFloat().reduced(0.5f), 6.0f, 1.0f);
    if (name.isNotEmpty())
    {
        g.setColour(col::dim); g.setFont(uiFont(11.0f, true));
        g.drawText(name.toUpperCase(), r.getX() + 12, r.getY() + 6, r.getWidth() - 24, 16, juce::Justification::centredLeft);
    }
}


//==============================================================================
// Vector icons (drawn as paths, so they never depend on a font having the glyph).
enum class Icon { play, pause, stop, rewind, loop, plus, minus, trash, save, folder, power, link, headphones,
                  grid, chain, studio, presets, star, starOutline, gear, dice, undo, lock, unlock, ab, arrange, close, waveform, bypass,
                  expand, collapse, detach, dock, fullscreen };

inline juce::Path makeIcon(Icon icon, juce::Rectangle<float> r)
{
    juce::Path p;
    const auto c = r.getCentre();
    const float s = juce::jmin(r.getWidth(), r.getHeight());
    auto box = juce::Rectangle<float>(s, s).withCentre(c);
    auto u = [&](float fx, float fy) { return juce::Point<float>(box.getX() + fx * s, box.getY() + fy * s); };
    switch (icon)
    {
        case Icon::play:   p.addTriangle(u(0.28f, 0.18f), u(0.28f, 0.82f), u(0.84f, 0.5f)); break;
        case Icon::pause:  p.addRoundedRectangle(u(0.24f, 0.18f).x, u(0, 0.18f).y, s * 0.17f, s * 0.64f, s * 0.03f);
                           p.addRoundedRectangle(u(0.59f, 0.18f).x, u(0, 0.18f).y, s * 0.17f, s * 0.64f, s * 0.03f); break;
        case Icon::stop:   p.addRoundedRectangle(juce::Rectangle<float>(s * 0.56f, s * 0.56f).withCentre(c), s * 0.06f); break;
        case Icon::rewind: p.addRectangle(u(0.2f, 0.2f).x, u(0, 0.2f).y, s * 0.1f, s * 0.6f);
                           p.addTriangle(u(0.82f, 0.2f), u(0.82f, 0.8f), u(0.32f, 0.5f)); break;
        case Icon::plus:   p.addRectangle(u(0.45f, 0.18f).x, u(0, 0.18f).y, s * 0.1f, s * 0.64f);
                           p.addRectangle(u(0.18f, 0.45f).x, u(0, 0.45f).y, s * 0.64f, s * 0.1f); break;
        case Icon::minus:  p.addRectangle(u(0.18f, 0.45f).x, u(0, 0.45f).y, s * 0.64f, s * 0.1f); break;
        case Icon::close:  { juce::Path x; x.addRectangle(-0.05f * s, -0.32f * s, 0.1f * s, 0.64f * s);
                             x.addRectangle(-0.32f * s, -0.05f * s, 0.64f * s, 0.1f * s);
                             x.applyTransform(juce::AffineTransform::rotation(juce::MathConstants<float>::pi / 4.0f).translated(c)); p = x; break; }
        case Icon::star:
        case Icon::starOutline: p.addStar(c, 5, s * 0.2f, s * 0.44f, 0.0f); break;
        case Icon::grid:   for (int y = 0; y < 3; ++y) for (int x = 0; x < 3; ++x)
                               p.addRoundedRectangle(u(0.16f + x * 0.25f, 0.16f + y * 0.25f).x, u(0, 0.16f + y * 0.25f).y, s * 0.18f, s * 0.18f, s * 0.03f);
                           break;
        case Icon::presets: for (int i = 0; i < 3; ++i)
                            {
                                p.addRectangle(u(0.18f, 0.22f + i * 0.28f).x, u(0, 0.22f + i * 0.28f).y, s * 0.64f, s * 0.06f);
                                p.addEllipse(juce::Rectangle<float>(s * 0.16f, s * 0.16f).withCentre(u(i == 1 ? 0.62f : 0.36f, 0.25f + i * 0.28f)));
                            }
                            break;
        case Icon::studio: p.addRoundedRectangle(u(0.14f, 0.2f).x, u(0, 0.2f).y, s * 0.72f, s * 0.5f, s * 0.05f);
                           p.addRectangle(u(0.34f, 0.76f).x, u(0, 0.76f).y, s * 0.32f, s * 0.06f); break;
        case Icon::chain:  p.addRoundedRectangle(u(0.08f, 0.36f).x, u(0, 0.36f).y, s * 0.28f, s * 0.28f, s * 0.05f);
                           p.addRoundedRectangle(u(0.64f, 0.36f).x, u(0, 0.36f).y, s * 0.28f, s * 0.28f, s * 0.05f);
                           p.addRectangle(u(0.36f, 0.47f).x, u(0, 0.47f).y, s * 0.28f, s * 0.06f); break;
        case Icon::trash:  p.addRectangle(u(0.22f, 0.22f).x, u(0, 0.22f).y, s * 0.56f, s * 0.07f);
                           p.addRectangle(u(0.4f, 0.14f).x, u(0, 0.14f).y, s * 0.2f, s * 0.08f);
                           p.addRoundedRectangle(u(0.28f, 0.32f).x, u(0, 0.32f).y, s * 0.44f, s * 0.52f, s * 0.04f); break;
        case Icon::save:   p.addRoundedRectangle(u(0.18f, 0.18f).x, u(0, 0.18f).y, s * 0.64f, s * 0.64f, s * 0.06f);
                           break;
        case Icon::folder: p.addRoundedRectangle(u(0.14f, 0.3f).x, u(0, 0.3f).y, s * 0.72f, s * 0.48f, s * 0.05f);
                           p.addRoundedRectangle(u(0.14f, 0.22f).x, u(0, 0.22f).y, s * 0.3f, s * 0.12f, s * 0.03f); break;
        case Icon::dice:   p.addRoundedRectangle(u(0.18f, 0.18f).x, u(0, 0.18f).y, s * 0.64f, s * 0.64f, s * 0.12f); break;
        case Icon::ab:     p.addRoundedRectangle(u(0.1f, 0.26f).x, u(0, 0.26f).y, s * 0.36f, s * 0.48f, s * 0.06f);
                           p.addRoundedRectangle(u(0.54f, 0.26f).x, u(0, 0.26f).y, s * 0.36f, s * 0.48f, s * 0.06f); break;
        case Icon::waveform: for (int i = 0; i < 7; ++i)
                             {
                                 const float h = 0.15f + 0.6f * std::abs(std::sin((float) i * 1.3f + 0.4f));
                                 p.addRoundedRectangle(u(0.14f + i * 0.11f, 0.5f - h / 2).x, u(0, 0.5f - h / 2).y, s * 0.06f, s * h, s * 0.03f);
                             }
                             break;
        default: break;
    }
    return p;
}

// Icons drawn as strokes (outlines) rather than fills.
inline bool iconIsStroked(Icon i)
{
    switch (i)
    {
        case Icon::loop: case Icon::power: case Icon::link: case Icon::headphones: case Icon::gear: case Icon::undo:
        case Icon::lock: case Icon::unlock: case Icon::starOutline: case Icon::save: case Icon::dice: case Icon::ab:
        case Icon::arrange: case Icon::bypass:
        case Icon::expand: case Icon::collapse: case Icon::detach: case Icon::dock: case Icon::fullscreen: return true;
        default: return false;
    }
}

inline void drawIcon(juce::Graphics& g, Icon icon, juce::Rectangle<float> r, juce::Colour colour)
{
    const float s = juce::jmin(r.getWidth(), r.getHeight());
    const auto c = r.getCentre();
    const float stroke = juce::jmax(1.3f, s * 0.085f);
    g.setColour(colour);
    juce::PathStrokeType st(stroke, juce::PathStrokeType::curved, juce::PathStrokeType::rounded);
    auto arc = [&](float radius, float from, float to)
    {
        juce::Path a; a.addCentredArc(c.x, c.y, radius, radius, 0.0f, from, to, true); g.strokePath(a, st);
    };
    switch (icon)
    {
        case Icon::loop:
        {
            arc(s * 0.3f, 0.5f, 5.2f);
            juce::Path head; head.addTriangle(c.x + s * 0.12f, c.y - s * 0.42f, c.x + s * 0.12f, c.y - s * 0.18f, c.x + s * 0.32f, c.y - s * 0.3f);
            head.applyTransform(juce::AffineTransform::rotation(-0.25f, c.x, c.y));
            g.fillPath(head);
            return;
        }
        case Icon::power:
            arc(s * 0.3f, 0.6f, juce::MathConstants<float>::twoPi - 0.6f);
            g.drawLine(c.x, c.y - s * 0.38f, c.x, c.y - s * 0.02f, stroke);
            return;
        case Icon::undo:
            arc(s * 0.28f, -2.4f, 1.6f);
            { juce::Path h; h.addTriangle(c.x - s * 0.42f, c.y - s * 0.12f, c.x - s * 0.12f, c.y - s * 0.22f, c.x - s * 0.24f, c.y + s * 0.08f); g.fillPath(h); }
            return;
        case Icon::link:
        {
            auto a = juce::Rectangle<float>(s * 0.42f, s * 0.24f).withCentre({ c.x - s * 0.14f, c.y });
            auto b = juce::Rectangle<float>(s * 0.42f, s * 0.24f).withCentre({ c.x + s * 0.14f, c.y });
            g.drawRoundedRectangle(a, s * 0.12f, stroke); g.drawRoundedRectangle(b, s * 0.12f, stroke);
            return;
        }
        case Icon::headphones:
            arc(s * 0.3f, -1.75f, 1.75f);
            g.fillRoundedRectangle(c.x - s * 0.38f, c.y, s * 0.14f, s * 0.3f, s * 0.04f);
            g.fillRoundedRectangle(c.x + s * 0.24f, c.y, s * 0.14f, s * 0.3f, s * 0.04f);
            return;
        case Icon::gear:
            g.drawEllipse(juce::Rectangle<float>(s * 0.3f, s * 0.3f).withCentre(c), stroke);
            for (int i = 0; i < 8; ++i)
            {
                const float a = (float) i * juce::MathConstants<float>::twoPi / 8.0f;
                g.drawLine(c.x + std::cos(a) * s * 0.24f, c.y + std::sin(a) * s * 0.24f, c.x + std::cos(a) * s * 0.38f, c.y + std::sin(a) * s * 0.38f, stroke * 1.2f);
            }
            return;
        case Icon::lock:
        case Icon::unlock:
            g.fillRoundedRectangle(c.x - s * 0.26f, c.y - s * 0.04f, s * 0.52f, s * 0.38f, s * 0.06f);
            if (icon == Icon::lock) arc(s * 0.17f, -1.57f, 1.57f);
            else { juce::Path a; a.addCentredArc(c.x + s * 0.12f, c.y - s * 0.08f, s * 0.17f, s * 0.17f, 0.0f, -1.9f, 1.2f, true); g.strokePath(a, st); }
            g.drawLine(c.x - s * 0.17f, c.y - s * 0.18f, c.x - s * 0.17f, c.y - s * 0.02f, stroke);
            if (icon == Icon::lock) g.drawLine(c.x + s * 0.17f, c.y - s * 0.18f, c.x + s * 0.17f, c.y - s * 0.02f, stroke);
            return;
        case Icon::dice:
            g.strokePath(makeIcon(Icon::dice, r), st);
            for (auto d : { juce::Point<float>(-0.15f, -0.15f), juce::Point<float>(0.0f, 0.0f), juce::Point<float>(0.15f, 0.15f) })
                g.fillEllipse(juce::Rectangle<float>(s * 0.11f, s * 0.11f).withCentre(c + d * s));
            return;
        case Icon::save:
            g.strokePath(makeIcon(Icon::save, r), st);
            g.fillRect(c.x - s * 0.16f, c.y - s * 0.32f, s * 0.32f, s * 0.16f);
            g.fillRoundedRectangle(c.x - s * 0.2f, c.y + s * 0.06f, s * 0.4f, s * 0.2f, s * 0.03f);
            return;
        case Icon::ab:
        {
            g.strokePath(makeIcon(Icon::ab, r), st);
            g.setFont(uiFont(s * 0.36f, true));
            g.drawText("A", juce::Rectangle<float>(s * 0.36f, s * 0.48f).withCentre({ c.x - s * 0.22f, c.y }), juce::Justification::centred);
            g.drawText("B", juce::Rectangle<float>(s * 0.36f, s * 0.48f).withCentre({ c.x + s * 0.22f, c.y }), juce::Justification::centred);
            return;
        }
        case Icon::arrange:
            for (int i = 0; i < 3; ++i)
                g.drawRoundedRectangle(juce::Rectangle<float>(s * 0.22f, s * 0.22f).withCentre({ c.x + (i - 1) * s * 0.3f, c.y + (i == 1 ? -s * 0.14f : s * 0.14f) }), s * 0.04f, stroke);
            return;
        case Icon::expand:
        case Icon::collapse:
        {
            // two diagonal arrows: outward = expand, inward = collapse
            const bool out = icon == Icon::expand;
            auto arrow = [&](juce::Point<float> tip, juce::Point<float> tail)
            {
                g.drawLine({ tail, tip }, stroke);
                const auto d = (tip - tail) / juce::jmax(0.001f, tip.getDistanceFrom(tail));
                const juce::Point<float> n(-d.y, d.x);
                const float h = s * 0.16f;
                g.drawLine({ tip, tip - d * h + n * h }, stroke);
                g.drawLine({ tip, tip - d * h - n * h }, stroke);
            };
            const juce::Point<float> tr(c.x + s * 0.34f, c.y - s * 0.34f), bl(c.x - s * 0.34f, c.y + s * 0.34f);
            const juce::Point<float> in1(c.x + s * 0.08f, c.y - s * 0.08f), in2(c.x - s * 0.08f, c.y + s * 0.08f);
            if (out) { arrow(tr, in1); arrow(bl, in2); }
            else     { arrow(in1, tr); arrow(in2, bl); }
            return;
        }
        case Icon::detach:
        case Icon::dock:
        {
            // a window with an arrow leaving it (detach) or coming into it (dock)
            g.drawRoundedRectangle(juce::Rectangle<float>(c.x - s * 0.38f, c.y - s * 0.22f, s * 0.5f, s * 0.6f), s * 0.05f, stroke);
            const juce::Point<float> a(c.x - s * 0.02f, c.y + s * 0.02f), b(c.x + s * 0.38f, c.y - s * 0.38f);
            const auto tip = icon == Icon::detach ? b : a, tail = icon == Icon::detach ? a : b;
            g.drawLine({ tail, tip }, stroke);
            const auto d = (tip - tail) / tip.getDistanceFrom(tail);
            const juce::Point<float> n(-d.y, d.x);
            const float h = s * 0.16f;
            g.drawLine({ tip, tip - d * h + n * h }, stroke);
            g.drawLine({ tip, tip - d * h - n * h }, stroke);
            return;
        }
        case Icon::fullscreen:
        {
            // four corner brackets
            const float e = s * 0.38f, l = s * 0.18f;
            for (int sx : { -1, 1 })
                for (int sy : { -1, 1 })
                {
                    const juce::Point<float> corner(c.x + sx * e, c.y + sy * e);
                    g.drawLine(corner.x, corner.y, corner.x - sx * l, corner.y, stroke);
                    g.drawLine(corner.x, corner.y, corner.x, corner.y - sy * l, stroke);
                }
            return;
        }
        case Icon::bypass:
            g.drawLine(c.x - s * 0.36f, c.y + s * 0.1f, c.x - s * 0.1f, c.y + s * 0.1f, stroke);
            g.drawLine(c.x - s * 0.1f, c.y + s * 0.1f, c.x + s * 0.2f, c.y - s * 0.18f, stroke);
            g.drawLine(c.x + s * 0.12f, c.y + s * 0.1f, c.x + s * 0.36f, c.y + s * 0.1f, stroke);
            return;
        case Icon::starOutline:
            g.strokePath(makeIcon(Icon::star, r), juce::PathStrokeType(juce::jmax(1.0f, s * 0.06f), juce::PathStrokeType::curved));
            return;
        default:
            g.fillPath(makeIcon(icon, r));
            return;
    }
}

// A compact button that shows an icon (and optionally a short label). Toggle state lights it up.
class IconButton final : public juce::Button
{
public:
    IconButton(Icon i, const juce::String& tooltip = {}, const juce::String& label = {})
        : juce::Button(tooltip), icon(i), text(label)
    {
        setTooltip(tooltip);
    }

    void setIcon(Icon i) { icon = i; repaint(); }
    void setLabel(const juce::String& l) { text = l; repaint(); }
    const juce::String& getLabel() const { return text; }
    void setOnColour(juce::Colour c) { onColour = c; repaint(); }
    void setFramed(bool f) { framed = f; repaint(); }

    void paintButton(juce::Graphics& g, bool hover, bool down) override
    {
        auto r = getLocalBounds().toFloat().reduced(0.5f);
        const bool on = getToggleState();
        if (framed || on || hover)
        {
            auto fill = on ? onColour.withAlpha(0.2f) : col::panelHi;
            if (hover) fill = fill.brighter(0.08f);
            if (down) fill = fill.brighter(0.15f);
            g.setColour(fill); g.fillRoundedRectangle(r, 6.0f);
            g.setColour(on ? onColour.withAlpha(0.8f) : col::border); g.drawRoundedRectangle(r, 6.0f, 1.0f);
        }
        const auto ink = ! isEnabled() ? col::faint : on ? onColour : (hover ? col::text : col::dim.brighter(0.25f));
        auto content = r.reduced(6.0f, 5.0f);
        if (text.isEmpty())
            drawIcon(g, icon, content.withSizeKeepingCentre(juce::jmin(content.getWidth(), 18.0f), juce::jmin(content.getHeight(), 18.0f)), ink);
        else
        {
            const float is = juce::jmin(content.getHeight(), 16.0f);
            drawIcon(g, icon, content.removeFromLeft(is).withSizeKeepingCentre(is, is), ink);
            content.removeFromLeft(6.0f);
            g.setColour(ink); g.setFont(uiFont(12.0f, true));
            g.drawText(text, content, juce::Justification::centredLeft, true);
        }
    }

private:
    Icon icon;
    juce::String text;
    juce::Colour onColour = col::accent;
    bool framed = true;
};

//==============================================================================
class ProLookAndFeel final : public juce::LookAndFeel_V4
{
public:
    ProLookAndFeel()
    {
        setColour(juce::ResizableWindow::backgroundColourId, col::bg);
        setColour(juce::DocumentWindow::textColourId, col::text);
        setColour(juce::Label::textColourId, col::text);
        setColour(juce::Label::outlineColourId, juce::Colours::transparentBlack);
        setColour(juce::TextButton::buttonColourId, col::panelHi);
        setColour(juce::TextButton::buttonOnColourId, col::accent.withAlpha(0.25f));
        setColour(juce::TextButton::textColourOffId, col::text);
        setColour(juce::TextButton::textColourOnId, col::accent);
        setColour(juce::ToggleButton::textColourId, col::text);
        setColour(juce::ToggleButton::tickColourId, col::accent);
        setColour(juce::ComboBox::backgroundColourId, col::panelHi);
        setColour(juce::ComboBox::outlineColourId, col::border);
        setColour(juce::ComboBox::textColourId, col::text);
        setColour(juce::ComboBox::arrowColourId, col::dim);
        setColour(juce::PopupMenu::backgroundColourId, col::panelHi);
        setColour(juce::PopupMenu::textColourId, col::text);
        setColour(juce::PopupMenu::highlightedBackgroundColourId, col::accent.withAlpha(0.3f));
        setColour(juce::PopupMenu::highlightedTextColourId, col::text);
        setColour(juce::Slider::textBoxTextColourId, col::text);
        setColour(juce::Slider::textBoxOutlineColourId, col::border);
        setColour(juce::Slider::textBoxBackgroundColourId, col::panelHi);
        setColour(juce::Slider::trackColourId, col::accent);
        setColour(juce::Slider::backgroundColourId, col::grid);
        setColour(juce::Slider::thumbColourId, col::text);
        setColour(juce::TextEditor::backgroundColourId, col::panelHi);
        setColour(juce::TextEditor::textColourId, col::text);
        setColour(juce::TextEditor::outlineColourId, col::border);
        setColour(juce::TextEditor::focusedOutlineColourId, col::accent);
        setColour(juce::ScrollBar::thumbColourId, col::faint);
        setColour(juce::TabbedComponent::backgroundColourId, col::bg);
        setColour(juce::TabbedButtonBar::tabOutlineColourId, juce::Colours::transparentBlack);
        setColour(juce::TabbedButtonBar::frontOutlineColourId, juce::Colours::transparentBlack);
        setColour(juce::ListBox::backgroundColourId, col::panel);
        setColour(juce::ListBox::textColourId, col::text);
        setColour(juce::AlertWindow::backgroundColourId, col::panel);
        setColour(juce::AlertWindow::textColourId, col::text);
        setColour(juce::TooltipWindow::backgroundColourId, col::panelTop);
        setColour(juce::TooltipWindow::textColourId, col::text);
        setColour(juce::TooltipWindow::outlineColourId, col::border);
        setColour(juce::PopupMenu::headerTextColourId, col::dim);
    }

    void drawButtonBackground(juce::Graphics& g, juce::Button& b, const juce::Colour&, bool hover, bool down) override
    {
        auto r = b.getLocalBounds().toFloat().reduced(0.5f);
        const bool on = b.getToggleState();
        auto fill = on ? col::accent.withAlpha(0.22f) : col::panelHi;
        if (hover) fill = fill.brighter(0.08f);
        if (down) fill = fill.brighter(0.16f);
        if (! b.isEnabled()) fill = fill.withAlpha(0.4f);
        g.setColour(fill); g.fillRoundedRectangle(r, 5.0f);
        g.setColour(on ? col::accent.withAlpha(0.8f) : col::border); g.drawRoundedRectangle(r, 5.0f, 1.0f);
    }

    juce::Font getTextButtonFont(juce::TextButton&, int h) override { return uiFont(juce::jmin(13.0f, h * 0.5f + 2.0f), true); }

    void drawToggleButton(juce::Graphics& g, juce::ToggleButton& b, bool hover, bool) override
    {
        auto r = b.getLocalBounds().toFloat();
        auto sw = r.removeFromLeft(30.0f).withSizeKeepingCentre(26.0f, 14.0f);
        const bool on = b.getToggleState();
        g.setColour(on ? col::accent.withAlpha(0.35f) : col::grid); g.fillRoundedRectangle(sw, 7.0f);
        g.setColour(on ? col::accent : (hover ? col::dim : col::border)); g.drawRoundedRectangle(sw, 7.0f, 1.0f);
        g.setColour(on ? col::accent : col::dim);
        g.fillEllipse(juce::Rectangle<float>(10.0f, 10.0f).withCentre({ on ? sw.getRight() - 8.0f : sw.getX() + 8.0f, sw.getCentreY() }));
        g.setColour(b.isEnabled() ? col::text : col::faint); g.setFont(uiFont(12.5f));
        g.drawText(b.getButtonText(), r.withTrimmedLeft(4.0f), juce::Justification::centredLeft);
    }

    void drawComboBox(juce::Graphics& g, int w, int h, bool, int, int, int, int, juce::ComboBox& box) override
    {
        auto r = juce::Rectangle<float>(0, 0, (float) w, (float) h).reduced(0.5f);
        g.setColour(col::panelHi); g.fillRoundedRectangle(r, 5.0f);
        g.setColour(box.hasKeyboardFocus(true) ? col::accent : col::border); g.drawRoundedRectangle(r, 5.0f, 1.0f);
        juce::Path p; const float cx = w - 14.0f, cy = h * 0.5f;
        p.startNewSubPath(cx - 4, cy - 2); p.lineTo(cx, cy + 2); p.lineTo(cx + 4, cy - 2);
        g.setColour(col::dim); g.strokePath(p, juce::PathStrokeType(1.5f));
    }

    juce::Font getComboBoxFont(juce::ComboBox&) override { return uiFont(12.5f); }

    void drawLinearSlider(juce::Graphics& g, int x, int y, int w, int h, float pos, float, float,
                          juce::Slider::SliderStyle style, juce::Slider& s) override
    {
        if (style != juce::Slider::LinearHorizontal && style != juce::Slider::LinearBar)
        {
            LookAndFeel_V4::drawLinearSlider(g, x, y, w, h, pos, 0, 0, style, s);
            return;
        }
        const float cy = y + h * 0.5f;
        const float x0 = (float) x + 2.0f, x1 = (float) (x + w) - 2.0f;
        g.setColour(col::grid); g.fillRoundedRectangle(x0, cy - 2.0f, x1 - x0, 4.0f, 2.0f);
        g.setColour(s.isEnabled() ? col::accent : col::faint);
        g.fillRoundedRectangle(x0, cy - 2.0f, juce::jmax(0.0f, pos - x0), 4.0f, 2.0f);
        g.setColour(col::text); g.fillEllipse(juce::Rectangle<float>(11.0f, 11.0f).withCentre({ pos, cy }));
    }

    void drawTabButton(juce::TabBarButton& b, juce::Graphics& g, bool hover, bool) override
    {
        auto r = b.getLocalBounds();
        const bool front = b.isFrontTab();
        g.setColour(front ? col::text : (hover ? col::text.withAlpha(0.8f) : col::dim));
        g.setFont(uiFont(12.5f, front));
        g.drawText(b.getButtonText(), r, juce::Justification::centred);
        if (front) { g.setColour(col::accent); g.fillRect(r.getX() + 6, r.getBottom() - 2, r.getWidth() - 12, 2); }
    }

    void drawTabAreaBehindFrontButton(juce::TabbedButtonBar& bar, juce::Graphics& g, int w, int h) override
    {
        // NOTE: this component sits above the non-front tabs, so it must not fill the area.
        juce::ignoreUnused(bar);
        g.setColour(col::border); g.fillRect(0, h - 1, w, 1);
    }

    int getTabButtonBestWidth(juce::TabBarButton& b, int) override
    {
        return textWidth(uiFont(12.5f, true), b.getButtonText()) + 22;
    }

    void drawScrollbar(juce::Graphics& g, juce::ScrollBar&, int x, int y, int w, int h, bool vertical, int thumbStart, int thumbSize, bool over, bool) override
    {
        g.setColour(over ? col::dim : col::faint.withAlpha(0.7f));
        if (vertical) g.fillRoundedRectangle((float) x + 3, (float) thumbStart, (float) w - 6, (float) thumbSize, 3.0f);
        else          g.fillRoundedRectangle((float) thumbStart, (float) y + 3, (float) thumbSize, (float) h - 6, 3.0f);
    }

    int getDefaultScrollbarWidth() override { return 10; }

    void fillTextEditorBackground(juce::Graphics& g, int w, int h, juce::TextEditor&) override
    {
        g.setColour(col::panelHi); g.fillRoundedRectangle(0, 0, (float) w, (float) h, 5.0f);
    }

    void drawTextEditorOutline(juce::Graphics& g, int w, int h, juce::TextEditor& t) override
    {
        g.setColour(t.hasKeyboardFocus(true) ? col::accent : col::border);
        g.drawRoundedRectangle(0.5f, 0.5f, (float) w - 1, (float) h - 1, 5.0f, 1.0f);
    }
};

} // namespace zoro::ui
