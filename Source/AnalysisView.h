#pragma once

// Zoro VST Viewer 3 - analysis dashboard + playback panel.

#include "PlaybackEngine.h"
#include "Recorder.h"
#include "Theme.h"
#include <juce_gui_basics/juce_gui_basics.h>

namespace zoro::ui
{
//==============================================================================
class AnalysisView final : public juce::Component, private juce::Timer
{
public:
    explicit AnalysisView(AnalysisEngine& e, bool live = true) : engine(e)
    {
        if (live) startTimerHz(30);
    }

    void setTitle(const juce::String& t) { title = t; }
    void setStatus(const juce::String& s) { status = s; }
    void setHeaderVisible(bool v) { headerVisible = v; repaint(); }

    juce::Image renderToImage(int w, int h)
    {
        setSize(w, h);
        return createComponentSnapshot(getLocalBounds(), false, 1.0f);
    }

    void paint(juce::Graphics& g) override
    {
        const auto s = engine.getSnapshot();
        g.fillAll(col::bg);

        auto area = getLocalBounds().reduced(10);
        if (headerVisible) { paintHeader(g, area.removeFromTop(30), s); area.removeFromTop(8); }

        const bool compact = area.getHeight() < 520;
        auto left = area.removeFromLeft(compact ? 290 : juce::jlimit(300, 360, area.getWidth() / 4));
        area.removeFromLeft(10);
        paintLevels(g, left, s, compact);

        if (! compact)
        {
            auto specR = area.removeFromTop(static_cast<int>(area.getHeight() * 0.40)); area.removeFromTop(10);
            auto row2 = area.removeFromTop(static_cast<int>(area.getHeight() * 0.40)); area.removeFromTop(10);
            auto sgR = row2.removeFromLeft(static_cast<int>(row2.getWidth() * 0.62)); row2.removeFromLeft(10);
            auto balR = row2;
            const int third = (area.getWidth() - 20) / 3;
            auto scopeR = area.removeFromLeft(third); area.removeFromLeft(10);
            auto xferR = area.removeFromLeft(third); area.removeFromLeft(10);
            auto vecR = area;

            paintSpectrum(g, specR);
            paintSpectrogram(g, sgR);
            paintBalance(g, balR, s);
            paintScope(g, scopeR);
            paintTransfer(g, xferR, s);
            paintVector(g, vecR);
        }
        else
        {
            auto right = area.removeFromRight(juce::jlimit(250, 340, area.getWidth() / 3)); area.removeFromRight(10);
            auto scopeR = right.removeFromTop(right.getHeight() / 2 - 5); right.removeFromTop(10);
            auto specR = area.removeFromTop(static_cast<int>(area.getHeight() * 0.58)); area.removeFromTop(10);
            paintSpectrum(g, specR);
            paintSpectrogram(g, area);
            paintScope(g, scopeR);
            paintTransfer(g, right, s);
        }
    }

private:
    void timerCallback() override
    {
        if (! isShowing()) return;
        repaint();   // v3: the PlaybackEngine advances the spectrum (30 Hz), so every view scrolls at one speed
    }

    static void card(juce::Graphics& g, juce::Rectangle<int> r, const juce::String& name) { drawCard(g, r, name); }

    void paintHeader(juce::Graphics& g, juce::Rectangle<int> r, const AnalysisSnapshot& s)
    {
        g.setColour(col::text); g.setFont(uiFont(16.0f, true));
        g.drawText(title.isEmpty() ? "Analyzer" : title, r.removeFromLeft(r.getWidth() / 2), juce::Justification::centredLeft);
        g.setColour(col::dim); g.setFont(monoFont(12.0f));
        const auto info = juce::String(s.sampleRate / 1000.0, 1) + " kHz  |  " + juce::String(s.blockSize) + " smp  |  "
                        + juce::String(s.elapsedSec, 1) + " s  |  " + status;
        g.drawText(info, r, juce::Justification::centredRight);
    }

    void meterBar(juce::Graphics& g, juce::Rectangle<float> r, float db, float peakDb, juce::Colour c)
    {
        g.setColour(col::grid); g.fillRoundedRectangle(r, 2.0f);
        const float f = juce::jlimit(0.0f, 1.0f, (db + 60.0f) / 60.0f);
        g.setColour(db > -1.0f ? col::bad : db > -9.0f ? col::warn : c);
        g.fillRoundedRectangle(r.withWidth(r.getWidth() * f), 2.0f);
        const float pf = juce::jlimit(0.0f, 1.0f, (peakDb + 60.0f) / 60.0f);
        g.setColour(col::text); g.fillRect(r.getX() + r.getWidth() * pf - 1.0f, r.getY(), 2.0f, r.getHeight());
    }

    static int chip(juce::Graphics& g, int x, int y, const juce::String& label, const juce::String& value, juce::Colour c)
    {
        g.setFont(monoFont(10.5f));
        const int w = textWidth(g.getCurrentFont(), label + " " + value) + 14;
        auto r = juce::Rectangle<float>((float) x, (float) y, (float) w, 18.0f);
        g.setColour(c.withAlpha(0.14f)); g.fillRoundedRectangle(r, 9.0f);
        g.setColour(c.withAlpha(0.7f)); g.drawRoundedRectangle(r.reduced(0.5f), 9.0f, 1.0f);
        g.setColour(col::dim); g.drawText(label, r.withTrimmedLeft(7).toNearestInt(), juce::Justification::centredLeft);
        const int lw = textWidth(g.getCurrentFont(), label + " ");
        g.setColour(c); g.drawText(value, r.withTrimmedLeft(7.0f + lw).toNearestInt(), juce::Justification::centredLeft);
        return w + 6;
    }

    void paintLevels(juce::Graphics& g, juce::Rectangle<int> r, const AnalysisSnapshot& s, bool compact)
    {
        card(g, r, "Levels");
        auto a = r.reduced(12, 0); a.removeFromTop(26);
        a.removeFromBottom(6);

        auto group = [&](const juce::String& name, const SideStats& st, juce::Colour c)
        {
            g.setColour(c); g.setFont(uiFont(11.5f, true));
            g.drawText(name, a.removeFromTop(compact ? 13 : 16), juce::Justification::centredLeft);
            for (int ch = 0; ch < 2; ++ch)
            {
                auto row = a.removeFromTop(compact ? 11 : 14).toFloat();
                g.setColour(col::faint); g.setFont(monoFont(9.5f));
                g.drawText(ch == 0 ? "L" : "R", row.removeFromLeft(12).toNearestInt(), juce::Justification::centred);
                auto numR = row.removeFromRight(46);
                const float rms = ch == 0 ? st.rmsLDb : st.rmsRDb, pk = ch == 0 ? st.peakLDb : st.peakRDb;
                meterBar(g, row.reduced(0, 1.5f), rms, pk, c);
                g.setColour(col::dim); g.drawText(formatDb(pk), numR.toNearestInt(), juce::Justification::centredRight);
            }
            a.removeFromTop(compact ? 4 : 8);
        };
        group("INPUT", s.in, col::input);
        group("OUTPUT", s.out, col::output);

        // status chips
        {
            int x = a.getX(); const int y = a.getY();
            x += chip(g, x, y, "CLIP", juce::String(static_cast<juce::int64>(s.out.clipSamples)), s.out.clipSamples ? col::bad : col::ok);
            x += chip(g, x, y, "NaN", juce::String(static_cast<juce::int64>(s.out.nonFinite)), s.out.nonFinite ? col::bad : col::ok);
            x += chip(g, x, y, "CPU", juce::String(s.cpuAvgPct, 1) + "%", s.cpuAvgPct > 70 ? col::bad : s.cpuAvgPct > 40 ? col::warn : col::ok);
            if (x + 90 < a.getRight())
                chip(g, x, y, "LAT", juce::String(1000.0 * s.latencySamples / juce::jmax(1.0, s.sampleRate), 1) + "ms", col::accent);
            a.removeFromTop(compact ? 22 : 26);
        }

        auto plr = [](const SideStats& st) { return st.lufsI > kFloorDb + 0.5f ? st.maxTruePeakDb - st.lufsI : kFloorDb; };
        struct Row { const char* label; float in, out; int dec; bool delta; };
        const Row rows[] = {
            { "Peak",        s.in.maxPeakDb,      s.out.maxPeakDb,      1, true },
            { "True peak",   s.in.maxTruePeakDb,  s.out.maxTruePeakDb,  1, true },
            { "RMS",         s.in.sessionRmsDb,   s.out.sessionRmsDb,   1, true },
            { "LUFS-S",      s.in.lufsS,          s.out.lufsS,          1, true },
            { "LUFS-I",      s.in.lufsI,          s.out.lufsI,          1, true },
            { "LUFS-M",      s.in.lufsM,          s.out.lufsM,          1, true },
            { "LRA (LU)",    s.in.lra,            s.out.lra,            1, true },
            { "Crest",       s.in.crestDb,        s.out.crestDb,        1, true },
            { "PLR",         plr(s.in),           plr(s.out),           1, true },
            { "Side ratio %",s.in.widthPct,       s.out.widthPct,       0, true },
            { "Correlation", s.in.correlation,    s.out.correlation,    2, true },
            { "DC offset",   s.in.dcOffset,       s.out.dcOffset,       4, false },
        };
        auto hdr = a.removeFromTop(16);
        g.setColour(col::faint); g.setFont(monoFont(10.0f));
        const int labelW = 84;
        const int cw = (hdr.getWidth() - labelW) / 3;
        auto h2 = hdr.withTrimmedLeft(labelW);
        g.drawText("IN", h2.removeFromLeft(cw), juce::Justification::centredRight);
        g.drawText("OUT", h2.removeFromLeft(cw), juce::Justification::centredRight);
        g.drawText("DELTA", h2, juce::Justification::centredRight);
        const int rowH = compact ? 16 : 19;
        for (const auto& row : rows)
        {
            if (a.getHeight() < rowH) break;
            auto rr = a.removeFromTop(rowH);
            g.setColour(col::dim); g.setFont(uiFont(12.0f));
            g.drawText(row.label, rr.removeFromLeft(labelW), juce::Justification::centredLeft);
            g.setFont(monoFont(12.0f));
            auto fmt = [&](float v) { return v <= kFloorDb + 0.5f ? juce::String("-inf") : row.dec == 0 ? juce::String(juce::roundToInt(v)) : juce::String(v, row.dec); };
            g.setColour(col::input);  g.drawText(fmt(row.in), rr.removeFromLeft(cw), juce::Justification::centredRight);
            g.setColour(col::output); g.drawText(fmt(row.out), rr.removeFromLeft(cw), juce::Justification::centredRight);
            const bool both = row.delta && row.in > kFloorDb + 0.5f && row.out > kFloorDb + 0.5f;
            const float d = row.out - row.in;
            g.setColour(! both ? col::faint : d > 0.05f ? col::warn : d < -0.05f ? col::accent : col::text);
            g.drawText(both ? juce::String(d > 0 ? "+" : "") + (row.dec == 0 ? juce::String(juce::roundToInt(d)) : juce::String(d, row.dec)) : juce::String("-"), rr, juce::Justification::centredRight);
        }
    }

    //----------------------------------------------------------------------
    static float freqToX(double f, juce::Rectangle<float> r)
    {
        return r.getX() + r.getWidth() * static_cast<float>(std::log10(juce::jlimit(20.0, 20000.0, f) / 20.0) / 3.0);
    }

    void paintSpectrum(juce::Graphics& g, juce::Rectangle<int> r)
    {
        card(g, r, "Spectrum  -  input vs output");
        auto plot = r.reduced(40, 0).withTrimmedTop(26).withTrimmedBottom(20).toFloat();
        const float minDb = -100.0f, maxDb = 0.0f;
        auto dbToY = [&](float db) { return plot.getBottom() - plot.getHeight() * juce::jlimit(0.0f, 1.0f, (db - minDb) / (maxDb - minDb)); };

        g.setFont(monoFont(9.0f));
        for (int db = -100; db <= 0; db += 20)
        {
            g.setColour(col::grid); g.drawHorizontalLine(static_cast<int>(dbToY(static_cast<float>(db))), plot.getX(), plot.getRight());
            g.setColour(col::faint); g.drawText(juce::String(db), juce::Rectangle<int>(r.getX() + 4, static_cast<int>(dbToY(static_cast<float>(db))) - 6, 32, 12), juce::Justification::centredRight);
        }
        for (double f : { 20.0, 50.0, 100.0, 200.0, 500.0, 1000.0, 2000.0, 5000.0, 10000.0, 20000.0 })
        {
            const float x = freqToX(f, plot);
            g.setColour(col::grid); g.drawVerticalLine(static_cast<int>(x), plot.getY(), plot.getBottom());
            g.setColour(col::faint);
            g.drawText(f >= 1000 ? juce::String(static_cast<int>(f / 1000)) + "k" : juce::String(static_cast<int>(f)),
                       juce::Rectangle<int>(static_cast<int>(x) - 20, r.getBottom() - 18, 40, 14), juce::Justification::centred);
        }

        const double sr = engine.getSampleRate();
        const double binHz = sr / AnalysisEngine::kFftSize;
        auto makePath = [&](const std::vector<float>& d, bool close)
        {
            juce::Path p; bool started = false;
            const int px = juce::jmax(1, static_cast<int>(plot.getWidth()));
            for (int x = 0; x < px; ++x)
            {
                const double f0 = 20.0 * std::pow(1000.0, static_cast<double>(x) / px);
                const double f1 = 20.0 * std::pow(1000.0, static_cast<double>(x + 1) / px);
                const int k0 = juce::jlimit(1, AnalysisEngine::kNumBins - 1, static_cast<int>(f0 / binHz));
                const int k1 = juce::jlimit(k0, AnalysisEngine::kNumBins - 1, static_cast<int>(f1 / binHz));
                float m = kFloorDb; for (int k = k0; k <= k1; ++k) m = juce::jmax(m, d[static_cast<size_t>(k)]);
                const float y = dbToY(m);
                if (! started) { if (close) p.startNewSubPath(plot.getX() + x, plot.getBottom()); p.lineTo(plot.getX() + x, y); started = true; }
                else p.lineTo(plot.getX() + static_cast<float>(x), y);
            }
            if (close) { p.lineTo(plot.getRight(), plot.getBottom()); p.closeSubPath(); }
            return p;
        };

        {
            juce::Graphics::ScopedSaveState ss(g);
            g.reduceClipRegion(plot.toNearestInt().expanded(0, 2));
            auto inP = makePath(engine.displayIn(), false);
            auto outFill = makePath(engine.displayOut(), true);
            auto outLine = makePath(engine.displayOut(), false);
            g.setColour(col::output.withAlpha(0.14f)); g.fillPath(outFill);
            g.setColour(col::input.withAlpha(0.85f)); g.strokePath(inP, juce::PathStrokeType(1.2f));
            g.setColour(col::output); g.strokePath(outLine, juce::PathStrokeType(1.6f));
        }

        // peak readout
        {
            const auto& d = engine.displayOut();
            int pk = 1; for (int k = 2; k < AnalysisEngine::kNumBins; ++k) if (d[static_cast<size_t>(k)] > d[static_cast<size_t>(pk)]) pk = k;
            if (r.getWidth() > 560 && d[static_cast<size_t>(pk)] > -90.0f)
            {
                const double f = pk * binHz;
                g.setColour(col::dim); g.setFont(monoFont(10.5f));
                g.drawText("peak " + (f >= 1000 ? juce::String(f / 1000.0, 2) + " kHz" : juce::String(juce::roundToInt(f)) + " Hz")
                           + "  " + juce::String(d[static_cast<size_t>(pk)], 1) + " dB",
                           r.getX() + 190, r.getY() + 6, 200, 16, juce::Justification::centredLeft);
            }
        }

        g.setFont(uiFont(11.0f));
        g.setColour(col::input);  g.drawText("input",  r.getRight() - 120, r.getY() + 6, 50, 16, juce::Justification::centredRight);
        g.setColour(col::output); g.drawText("output", r.getRight() - 64,  r.getY() + 6, 52, 16, juce::Justification::centredRight);
    }

    void paintSpectrogram(juce::Graphics& g, juce::Rectangle<int> r)
    {
        card(g, r, "Spectrogram  -  output");
        auto plot = r.reduced(40, 0).withTrimmedTop(26).withTrimmedBottom(8);
        g.drawImage(engine.getSpectrogram(), plot.toFloat(), juce::RectanglePlacement::stretchToFit);
        for (double f : { 100.0, 1000.0, 10000.0 })
        {
            const float frac = static_cast<float>(std::log10(f / 20.0) / 3.0);
            const int y = plot.getBottom() - static_cast<int>(frac * plot.getHeight());
            g.setColour(col::border.withAlpha(0.7f)); g.drawHorizontalLine(y, static_cast<float>(plot.getX()), static_cast<float>(plot.getRight()));
            g.setColour(col::faint); g.setFont(monoFont(9.0f));
            g.drawText(f >= 1000 ? juce::String(static_cast<int>(f / 1000)) + "k" : juce::String(static_cast<int>(f)),
                       juce::Rectangle<int>(r.getX() + 4, y - 6, 32, 12), juce::Justification::centredRight);
        }
    }

    void paintBalance(juce::Graphics& g, juce::Rectangle<int> r, const AnalysisSnapshot&)
    {
        card(g, r, "Tonal balance");
        auto a = r.reduced(14, 0); a.removeFromTop(30);
        const auto bi = engine.balance(false), bo = engine.balance(true);
        const char* names[] = { "LOW  20-250", "MID  250-4k", "HIGH  4k-20k" };
        const int rowH = juce::jmax(22, (a.getHeight() - 24) / 3);
        for (int i = 0; i < 3; ++i)
        {
            auto row = a.removeFromTop(rowH);
            g.setColour(col::dim); g.setFont(monoFont(10.5f));
            g.drawText(names[i], row.removeFromTop(13), juce::Justification::centredLeft);
            auto bars = row.reduced(0, 1);
            auto numW = bars.removeFromRight(88);
            auto top = bars.removeFromTop(bars.getHeight() / 2 - 1).toFloat(); bars.removeFromTop(2);
            auto bot = bars.toFloat();
            g.setColour(col::grid); g.fillRoundedRectangle(top, 2.0f); g.fillRoundedRectangle(bot, 2.0f);
            g.setColour(col::input);  g.fillRoundedRectangle(top.withWidth(top.getWidth() * bi[static_cast<size_t>(i)] / 100.0f), 2.0f);
            g.setColour(col::output); g.fillRoundedRectangle(bot.withWidth(bot.getWidth() * bo[static_cast<size_t>(i)] / 100.0f), 2.0f);
            g.setColour(col::text); g.setFont(monoFont(10.5f));
            g.drawText(juce::String(juce::roundToInt(bi[static_cast<size_t>(i)])) + "% > " + juce::String(juce::roundToInt(bo[static_cast<size_t>(i)])) + "%", numW, juce::Justification::centredRight);
        }
        g.setColour(col::dim); g.setFont(monoFont(10.5f));
        const auto cin = engine.spectralCentroid(false), cout_ = engine.spectralCentroid(true);
        g.drawText("centroid " + juce::String(juce::roundToInt(cin)) + " > " + juce::String(juce::roundToInt(cout_)) + " Hz",
                   a.removeFromBottom(18), juce::Justification::centredLeft);
    }

    void paintScope(juce::Graphics& g, juce::Rectangle<int> r)
    {
        card(g, r, "Scope");
        auto plot = r.reduced(12, 0).withTrimmedTop(26).withTrimmedBottom(10).toFloat();
        g.setColour(col::grid);
        g.drawHorizontalLine(static_cast<int>(plot.getCentreY()), plot.getX(), plot.getRight());
        g.drawHorizontalLine(static_cast<int>(plot.getY()), plot.getX(), plot.getRight());
        g.drawHorizontalLine(static_cast<int>(plot.getBottom()), plot.getX(), plot.getRight());

        constexpr int len = 1536;
        std::vector<float> in, out;
        engine.copyScope(in, out, len * 2);
        int trig = 0;
        for (int i = 8; i < len; ++i) if (out[static_cast<size_t>(i - 1)] < 0.0f && out[static_cast<size_t>(i)] >= 0.0f) { trig = i; break; }
        auto path = [&](const std::vector<float>& d)
        {
            juce::Path p;
            for (int i = 0; i < len; ++i)
            {
                const float x = plot.getX() + plot.getWidth() * i / (len - 1);
                const float y = plot.getCentreY() - plot.getHeight() * 0.5f * juce::jlimit(-1.0f, 1.0f, d[static_cast<size_t>(trig + i)]);
                if (i == 0) p.startNewSubPath(x, y); else p.lineTo(x, y);
            }
            return p;
        };
        g.setColour(col::input.withAlpha(0.8f)); g.strokePath(path(in), juce::PathStrokeType(1.0f));
        g.setColour(col::output); g.strokePath(path(out), juce::PathStrokeType(1.4f));
    }

    void paintVector(juce::Graphics& g, juce::Rectangle<int> r)
    {
        card(g, r, "Vectorscope  -  output");
        auto area = r.reduced(10, 0).withTrimmedTop(26).withTrimmedBottom(8);
        const int side = juce::jmin(area.getWidth(), area.getHeight());
        auto plot = juce::Rectangle<int>(side, side).withCentre(area.getCentre()).toFloat();
        g.setColour(col::grid);
        g.drawLine(plot.getX(), plot.getCentreY(), plot.getRight(), plot.getCentreY());
        g.drawLine(plot.getCentreX(), plot.getY(), plot.getCentreX(), plot.getBottom());
        g.drawLine(plot.getX(), plot.getY(), plot.getRight(), plot.getBottom());
        g.drawLine(plot.getRight(), plot.getY(), plot.getX(), plot.getBottom());
        g.setColour(col::faint); g.setFont(monoFont(9.5f));
        g.drawText("M", plot.toNearestInt().removeFromTop(12), juce::Justification::centredTop);
        g.drawText("L", plot.toNearestInt().removeFromTop(12).removeFromLeft(14), juce::Justification::centred);
        g.drawText("R", plot.toNearestInt().removeFromTop(12).removeFromRight(14), juce::Justification::centred);

        std::vector<float> l, rr;
        engine.copyStereo(l, rr, 2048);
        const float c = plot.getWidth() * 0.5f * 0.92f, cx = plot.getCentreX(), cy = plot.getCentreY();
        g.setColour(col::output.withAlpha(0.35f));
        for (size_t i = 0; i < l.size(); ++i)
        {
            const float m = (l[i] + rr[i]) * 0.7071f, sd = (rr[i] - l[i]) * 0.7071f;
            g.fillRect(cx + juce::jlimit(-1.0f, 1.0f, sd) * c, cy - juce::jlimit(-1.0f, 1.0f, m) * c, 1.6f, 1.6f);
        }
    }

    void paintTransfer(juce::Graphics& g, juce::Rectangle<int> r, const AnalysisSnapshot& s)
    {
        card(g, r, "Transfer curve  -  in vs out level");
        auto plot = r.reduced(34, 0).withTrimmedTop(28).withTrimmedBottom(22).toFloat();
        const float lo = -80.0f, hi = 6.0f;
        auto X = [&](float db) { return plot.getX() + plot.getWidth() * (db - lo) / (hi - lo); };
        auto Y = [&](float db) { return plot.getBottom() - plot.getHeight() * (db - lo) / (hi - lo); };
        g.setFont(monoFont(9.0f));
        for (int db = -80; db <= 0; db += 20)
        {
            g.setColour(col::grid);
            g.drawVerticalLine(static_cast<int>(X(static_cast<float>(db))), plot.getY(), plot.getBottom());
            g.drawHorizontalLine(static_cast<int>(Y(static_cast<float>(db))), plot.getX(), plot.getRight());
            g.setColour(col::faint);
            g.drawText(juce::String(db), juce::Rectangle<int>(static_cast<int>(X(static_cast<float>(db))) - 16, r.getBottom() - 18, 32, 12), juce::Justification::centred);
            g.drawText(juce::String(db), juce::Rectangle<int>(r.getX() + 2, static_cast<int>(Y(static_cast<float>(db))) - 6, 28, 12), juce::Justification::centredRight);
        }
        g.setColour(col::faint);
        { juce::Path d; d.startNewSubPath(X(lo), Y(lo)); d.lineTo(X(hi), Y(hi));
          float dash[] = { 4.0f, 4.0f }; juce::Path out; juce::PathStrokeType(1.0f).createDashedStroke(out, d, dash, 2); g.fillPath(out); }

        juce::Graphics::ScopedSaveState ss(g);
        g.reduceClipRegion(plot.toNearestInt().expanded(2));
        juce::Path band, mean; bool any = false;
        std::vector<std::pair<float, float>> mins, maxs;
        for (int i = 0; i < AnalysisSnapshot::kTransferBins; ++i)
        {
            const auto b = static_cast<size_t>(i);
            if (s.tCount[b] == 0) continue;
            const float x = X(-80.0f + static_cast<float>(i) + 0.5f);
            mins.push_back({ x, Y(s.tMinOut[b]) }); maxs.push_back({ x, Y(s.tMaxOut[b]) });
            if (! any) { mean.startNewSubPath(x, Y(s.tMeanOut[b])); any = true; } else mean.lineTo(x, Y(s.tMeanOut[b]));
        }
        if (! mins.empty())
        {
            band.startNewSubPath(maxs.front().first, maxs.front().second);
            for (auto& p : maxs) band.lineTo(p.first, p.second);
            for (auto it = mins.rbegin(); it != mins.rend(); ++it) band.lineTo(it->first, it->second);
            band.closeSubPath();
            g.setColour(col::output.withAlpha(0.15f)); g.fillPath(band);
            g.setColour(col::output); g.strokePath(mean, juce::PathStrokeType(1.8f));
        }
        else
        {
            g.setColour(col::faint); g.setFont(uiFont(12.0f));
            g.drawText("play audio to build the curve", plot.toNearestInt(), juce::Justification::centred);
        }
    }

    AnalysisEngine& engine;
    juce::String title, status;
    bool headerVisible = true;
};

//==============================================================================
class AnalysisWindow final : public juce::DocumentWindow
{
public:
    AnalysisWindow(AnalysisEngine& e, const juce::String& pluginName, std::function<void()> onClose)
        : juce::DocumentWindow("Analyzer - " + pluginName, col::bg, juce::DocumentWindow::allButtons),
          closed(std::move(onClose))
    {
        view = new AnalysisView(e);
        view->setTitle(pluginName);
        view->setSize(1240, 780);
        setContentOwned(view, true);
        setUsingNativeTitleBar(true);
        setResizable(true, true);
        setResizeLimits(900, 600, 4000, 2400);
        centreWithSize(1240, 780);
        setVisible(true);
    }

    AnalysisView& getView() { return *view; }
    void closeButtonPressed() override { if (closed) closed(); }

private:
    AnalysisView* view = nullptr;
    std::function<void()> closed;
};


//==============================================================================
struct PlaybackHooks
{
    std::function<void()> beforeStart;                         // stop legacy timers
    std::function<void()> openAnalyzer;
    std::function<void()> saveReport;
    std::function<juce::Rectangle<int>(int)> recordRegion;     // 0 viewer window, 1 plugin editor, 2 analyzer
    std::function<juce::File(const juce::String&)> recordFile; // extension-less suggested name -> output path
    TestTrackLibrary* tracks = nullptr;                        // v3: saved test tracks
    std::function<void(const juce::String&)> onTrackSelected;  // v3: remembers the current track id
};

// v3: the panel is a view of the app-level engine. It is rebuilt whenever the plugin changes, so it
// reads its starting state from the engine instead of resetting it, and it never stops the engine.
class PlaybackPanel final : public juce::Component, private juce::Timer
{
public:
    PlaybackPanel(PlaybackEngine& eng, PlaybackHooks hk, bool acceptsMidi)
        : engine(eng), hooks(std::move(hk)), keyboard(eng.source.keyboardState, juce::MidiKeyboardComponent::horizontalKeyboard)
    {
        auto& src = engine.source;

        addAndMakeVisible(playButton);
        playButton.onClick = [this] { toggleEngine(); };

        addAndMakeVisible(devButton); devButton.setButtonText("Device...");
        devButton.onClick = [this] { showDeviceSettings(); };

        addAndMakeVisible(sourceBox);
        sourceBox.addItem("Test signal", 1); sourceBox.addItem("Test track / file", 2);
        sourceBox.addItem("Live input", 3);  sourceBox.addItem("Silence (MIDI only)", 4);
        sourceBox.setSelectedId(src.inputMode.load(), juce::dontSendNotification);
        sourceBox.onChange = [this] { engine.source.inputMode = sourceBox.getSelectedId(); updateVisibility(); };

        addAndMakeVisible(signalBox);
        const auto names = testSignalNames();
        for (int i = 0; i < names.size(); ++i) signalBox.addItem(names[i], i + 1);
        signalBox.setSelectedId(src.signalType.load(), juce::dontSendNotification);
        signalBox.onChange = [this] { engine.source.signalType = signalBox.getSelectedId(); updateVisibility(); };

        auto setup = [this](juce::Slider& s, juce::Label& l, const juce::String& name, double lo, double hi, double v, const juce::String& suffix)
        {
            addAndMakeVisible(s); addAndMakeVisible(l);
            s.setSliderStyle(juce::Slider::LinearHorizontal); s.setTextBoxStyle(juce::Slider::TextBoxRight, false, 70, 20);
            s.setRange(lo, hi, 0.1); s.setValue(v, juce::dontSendNotification); s.setTextValueSuffix(suffix);
            l.setText(name, juce::dontSendNotification); l.setColour(juce::Label::textColourId, col::dim);
        };
        setup(freqSlider, freqLabel, "Frequency", 20, 20000, src.signalFreq.load(), " Hz");
        freqSlider.setSkewFactorFromMidPoint(1000.0); freqSlider.setNumDecimalPlacesToDisplay(0);
        freqSlider.onValueChange = [this] { engine.source.signalFreq = static_cast<float>(freqSlider.getValue()); };
        setup(inGain, inLabel, "Input level", -60, 12, src.inputGainDb.load(), " dB");
        inGain.onValueChange = [this] { engine.source.inputGainDb = static_cast<float>(inGain.getValue()); };
        setup(outGain, outLabel, "Output level", -60, 6, src.outputGainDb.load(), " dB");
        outGain.onValueChange = [this] { engine.source.outputGainDb = static_cast<float>(outGain.getValue()); };

        for (auto* t : { &scToggle, &midiToggle, &bypassToggle, &loopToggle, &normToggle, &matchToggle, &limitToggle }) addAndMakeVisible(t);
        scToggle.setButtonText("Feed sidechain"); scToggle.setToggleState(src.sidechainFeed.load(), juce::dontSendNotification);
        scToggle.onClick = [this] { engine.source.sidechainFeed = scToggle.getToggleState(); };
        midiToggle.setButtonText(src.midiPatternKind.load() == 1 ? "MIDI drum pattern" : "MIDI arpeggio");
        midiToggle.setToggleState(src.midiPattern.load(), juce::dontSendNotification);
        midiToggle.onClick = [this] { engine.source.midiPattern = midiToggle.getToggleState(); };
        bypassToggle.setButtonText("A/B: hear dry (latency aligned)");
        bypassToggle.setToggleState(src.hostBypass.load(), juce::dontSendNotification);
        bypassToggle.onClick = [this] { engine.source.hostBypass = bypassToggle.getToggleState(); };
        matchToggle.setButtonText("Match loudness for A/B");
        matchToggle.setToggleState(src.matchLoudness.load(), juce::dontSendNotification);
        matchToggle.onClick = [this] { engine.source.matchLoudness = matchToggle.getToggleState(); if (! matchToggle.getToggleState()) engine.source.matchGainDb = 0.0f; };
        loopToggle.setButtonText("Loop"); loopToggle.setToggleState(src.isLooping(), juce::dontSendNotification);
        loopToggle.onClick = [this] { engine.source.setLooping(loopToggle.getToggleState()); };
        normToggle.setButtonText("Normalize to " + juce::String(juce::roundToInt(src.normalizeTargetLufs.load())) + " LUFS");
        normToggle.setToggleState(src.normalizeTrack.load(), juce::dontSendNotification);
        normToggle.onClick = [this] { engine.source.normalizeTrack = normToggle.getToggleState(); };
        limitToggle.setButtonText("Monitor safety limiter");
        limitToggle.setToggleState(src.limiter.load(), juce::dontSendNotification);
        limitToggle.onClick = [this] { engine.source.limiter = limitToggle.getToggleState(); };

        addAndMakeVisible(monitorBox);
        const auto mons = monitorModeNames();
        for (int i = 0; i < mons.size(); ++i) monitorBox.addItem("Monitor: " + mons[i], i + 1);
        monitorBox.setSelectedId(src.monitorMode.load() + 1, juce::dontSendNotification);
        monitorBox.onChange = [this] { engine.source.monitorMode = monitorBox.getSelectedId() - 1; };

        addAndMakeVisible(trackBox);
        trackBox.onChange = [this] { trackChosen(); };
        addAndMakeVisible(saveTrackButton); saveTrackButton.setButtonText("Save as test track");
        saveTrackButton.setTooltip("Keep this song in the Test Tracks library so it never has to be loaded again");
        saveTrackButton.onClick = [this] { saveCurrentAsTestTrack(); };
        rebuildTrackBox();

        addAndMakeVisible(filePlay); filePlay.onClick = [this] { filePlayClicked(); };
        addAndMakeVisible(fileRewind); fileRewind.setButtonText("|<");
        fileRewind.onClick = [this] { engine.source.rewindFile(); };
        addAndMakeVisible(position);
        position.setSliderStyle(juce::Slider::LinearHorizontal); position.setTextBoxStyle(juce::Slider::NoTextBox, true, 0, 0);
        position.setRange(0.0, 1.0, 0.0);
        position.onDragStart = [this] { dragging = true; };
        position.onDragEnd = [this] { dragging = false; engine.source.seekFile(position.getValue()); };
        addAndMakeVisible(fileLabel); fileLabel.setColour(juce::Label::textColourId, col::dim); fileLabel.setFont(monoFont(11.0f));

        addAndMakeVisible(analyzerButton); analyzerButton.setButtonText("OPEN ANALYZER");
        analyzerButton.onClick = [this] { if (hooks.openAnalyzer) hooks.openAnalyzer(); };
        addAndMakeVisible(resetButton); resetButton.setButtonText("Reset stats");
        resetButton.onClick = [this] { engine.analysis.reset(); };
        addAndMakeVisible(reportButton); reportButton.setButtonText("Save report (JSON+PNG)");
        reportButton.onClick = [this] { if (hooks.saveReport) hooks.saveReport(); };

        addAndMakeVisible(recTarget);
        recTarget.addItem("Viewer window", 1); recTarget.addItem("Plugin editor only", 2); recTarget.addItem("Analyzer window", 3);
        recTarget.setSelectedId(1, juce::dontSendNotification);
        addAndMakeVisible(recButton); recButton.setButtonText("RECORD VIDEO");
        recButton.onClick = [this] { toggleRecording(); };

        addAndMakeVisible(status); status.setColour(juce::Label::textColourId, col::dim); status.setFont(uiFont(12.0f));
        status.setJustificationType(juce::Justification::topLeft);

        keyboard.setAvailableRange(36, 84);
        addAndMakeVisible(keyboard);
        keyboard.setVisible(acceptsMidi);
        midiAvailable = acceptsMidi;

        recorderPaths = findTempoBinaries();
        updatePlayButton();
        updateVisibility();
        startTimerHz(10);
    }

    ~PlaybackPanel() override
    {
        stopTimer();
        if (engine.onTrackLoaded) engine.onTrackLoaded = nullptr;
        if (recorder.isRecording()) { engine.source.setOutputTap(nullptr); recorder.stop(); }
        // v3: the engine belongs to the app; the song keeps playing when this panel goes away.
    }

    void paint(juce::Graphics& g) override { g.fillAll(col::bg); }

    void resized() override
    {
        auto a = getLocalBounds().reduced(10);
        auto row = [&a](int h) { auto r = a.removeFromTop(h); a.removeFromTop(6); return r; };

        auto top = row(34);
        playButton.setBounds(top.removeFromLeft(top.getWidth() - 90)); top.removeFromLeft(6);
        devButton.setBounds(top);

        auto r = row(24); sourceBox.setBounds(r.removeFromLeft(r.getWidth() / 2 - 3)); r.removeFromLeft(6);
        if (signalBox.isVisible()) signalBox.setBounds(r); else monitorBox.setBounds(r);
        if (freqSlider.isVisible()) { r = row(24); freqLabel.setBounds(r.removeFromLeft(90)); freqSlider.setBounds(r); }
        if (trackBox.isVisible())
        {
            r = row(24); trackBox.setBounds(r.removeFromLeft(r.getWidth() - 136)); r.removeFromLeft(6); saveTrackButton.setBounds(r);
            r = row(24); fileRewind.setBounds(r.removeFromLeft(34)); r.removeFromLeft(4); filePlay.setBounds(r.removeFromLeft(64)); r.removeFromLeft(6);
            position.setBounds(r);
            r = row(18); fileLabel.setBounds(r);
            r = row(22); loopToggle.setBounds(r.removeFromLeft(70)); normToggle.setBounds(r);
        }
        r = row(24); inLabel.setBounds(r.removeFromLeft(90)); inGain.setBounds(r);
        r = row(24); outLabel.setBounds(r.removeFromLeft(90)); outGain.setBounds(r);
        if (signalBox.isVisible()) { r = row(24); monitorBox.setBounds(r); }
        r = row(22); scToggle.setBounds(r.removeFromLeft(r.getWidth() / 2)); midiToggle.setBounds(r);
        r = row(22); bypassToggle.setBounds(r);
        r = row(22); matchToggle.setBounds(r.removeFromLeft(r.getWidth() / 2 + 20)); limitToggle.setBounds(r);
        r = row(30); analyzerButton.setBounds(r.removeFromLeft(r.getWidth() / 2 - 3)); r.removeFromLeft(6); resetButton.setBounds(r);
        r = row(28); reportButton.setBounds(r);
        r = row(26); recTarget.setBounds(r.removeFromLeft(r.getWidth() / 2 - 3)); r.removeFromLeft(6); recButton.setBounds(r);
        if (midiAvailable) keyboard.setBounds(a.removeFromBottom(70));
        status.setBounds(a);
    }

    bool isEngineRunning() const { return engine.isRunning(); }

    // Remote control (message thread). Returns an error string, or empty on success.
    juce::String applyRemote(const juce::var& a)
    {
        auto has = [&a](const char* k) { return a.hasProperty(k); };
        if (has("source"))
        {
            const auto s = a["source"].toString().toLowerCase();
            const int id = s == "signal" || s == "test" ? 1 : s == "file" || s == "track" ? 2 : s == "live" || s == "input" ? 3 : s == "silence" || s == "midi" ? 4 : 0;
            if (id == 0) return "source must be signal|file|live|silence";
            sourceBox.setSelectedId(id, juce::sendNotificationSync);
        }
        if (has("signal"))
        {
            const auto names = testSignalNames(); int id = 0;
            for (int i = 0; i < names.size(); ++i)
                if (names[i].equalsIgnoreCase(a["signal"].toString()) || names[i].toLowerCase().startsWith(a["signal"].toString().toLowerCase())) { id = i + 1; break; }
            if (id == 0) return "unknown signal; options: " + names.joinIntoString(", ");
            signalBox.setSelectedId(id, juce::sendNotificationSync);
        }
        if (has("freq"))      freqSlider.setValue((double) a["freq"], juce::sendNotificationSync);
        if (has("inputDb"))   inGain.setValue((double) a["inputDb"], juce::sendNotificationSync);
        if (has("outputDb"))  outGain.setValue((double) a["outputDb"], juce::sendNotificationSync);
        if (has("sidechain")) { scToggle.setToggleState((bool) a["sidechain"], juce::dontSendNotification); engine.source.sidechainFeed = (bool) a["sidechain"]; }
        if (has("midi"))      { midiToggle.setToggleState((bool) a["midi"], juce::dontSendNotification); engine.source.midiPattern = (bool) a["midi"]; }
        if (has("midiMode"))  { const bool drums = a["midiMode"].toString() == "drums"; engine.source.midiPatternKind = drums ? 1 : 0; midiToggle.setButtonText(drums ? "MIDI drum pattern" : "MIDI arpeggio"); }
        if (has("bypass"))    { bypassToggle.setToggleState((bool) a["bypass"], juce::dontSendNotification); engine.source.hostBypass = (bool) a["bypass"]; }
        if (has("match"))     { matchToggle.setToggleState((bool) a["match"], juce::dontSendNotification); engine.source.matchLoudness = (bool) a["match"]; }
        if (has("normalize")) { normToggle.setToggleState((bool) a["normalize"], juce::dontSendNotification); engine.source.normalizeTrack = (bool) a["normalize"]; }
        if (has("loop"))      { loopToggle.setToggleState((bool) a["loop"], juce::dontSendNotification); engine.source.setLooping((bool) a["loop"]); }
        if (has("monitor"))
        {
            const auto m = monitorModeNames().indexOf(a["monitor"].toString(), true);
            if (m < 0) return "monitor must be one of " + monitorModeNames().joinIntoString(", ");
            monitorBox.setSelectedId(m + 1, juce::sendNotificationSync);
        }
        if (has("file"))
        {
            const juce::File f(a["file"].toString());
            if (! f.existsAsFile()) return "file not found: " + f.getFullPathName();
            { juce::String err; if (! engine.source.loadFile(f, true, err)) return "could not load audio file: " + err; }
            sourceBox.setSelectedId(2, juce::sendNotificationSync);
            if (engine.isRunning() && ! (has("running") && ! (bool) a["running"])) engine.source.startFile();
        }
        if (has("seek"))      engine.source.seekFile((double) a["seek"]);
        if (has("playFile"))  { if ((bool) a["playFile"]) engine.source.startFile(); else engine.source.stopFile(); }
        if (has("reset") && (bool) a["reset"]) engine.analysis.reset();
        if (has("running"))
        {
            const bool want = (bool) a["running"];
            if (want != engine.isRunning()) { lastError = {}; toggleEngine(); if (lastError.isNotEmpty()) return lastError; }
        }
        return {};
    }

    juce::var describeRemote() const
    {
        auto* o = new juce::DynamicObject();
        o->setProperty("running", engine.isRunning());
        o->setProperty("source", sourceBox.getText()); o->setProperty("signal", signalBox.getText());
        o->setProperty("freqHz", freqSlider.getValue()); o->setProperty("inputDb", inGain.getValue()); o->setProperty("outputDb", outGain.getValue());
        o->setProperty("track", engine.source.getFileName());
        o->setProperty("trackPosition", engine.source.fileTime()); o->setProperty("trackLength", engine.source.fileLength());
        o->setProperty("trackPlaying", engine.source.player.isPlaying());
        o->setProperty("trackLufs", (double) engine.source.trackLufs());
        o->setProperty("matchGainDb", (double) engine.source.matchGainDb.load());
        o->setProperty("chainLatency", engine.source.chainLatency.load());
        o->setProperty("monitor", monitorModeNames()[engine.source.monitorMode.load()]);
        o->setProperty("safetyTripped", engine.source.safetyTripped.load()); o->setProperty("xruns", engine.getXRuns());
        o->setProperty("error", lastError);
        return juce::var(o);
    }

    void toggleEngine()
    {
        if (engine.isRunning())
        {
            if (recorder.isRecording()) toggleRecording();
            engine.stop();
        }
        else
        {
            if (hooks.beforeStart) hooks.beforeStart();
            engine.analysis.reset();
            const auto err = engine.start();
            if (err.isNotEmpty()) { lastError = err; updatePlayButton(); return; }
            lastError = {};
            if (static_cast<InputMode>(engine.source.inputMode.load()) == InputMode::file && engine.source.hasFile()) engine.source.startFile();
        }
        updatePlayButton();
    }

    void refreshTracks() { rebuildTrackBox(); }

private:
    void updatePlayButton() { playButton.setButtonText(engine.isRunning() ? "STOP AUDIO" : "START AUDIO"); }

    // v3: the transport bar and the control port change the same engine; keep these widgets in step.
    void syncFromEngine()
    {
        auto& src = engine.source;
        bypassToggle.setToggleState(src.hostBypass.load(), juce::dontSendNotification);
        matchToggle.setToggleState(src.matchLoudness.load(), juce::dontSendNotification);
        normToggle.setToggleState(src.normalizeTrack.load(), juce::dontSendNotification);
        loopToggle.setToggleState(src.isLooping(), juce::dontSendNotification);
        limitToggle.setToggleState(src.limiter.load(), juce::dontSendNotification);
        scToggle.setToggleState(src.sidechainFeed.load(), juce::dontSendNotification);
        if (monitorBox.getSelectedId() != src.monitorMode.load() + 1) monitorBox.setSelectedId(src.monitorMode.load() + 1, juce::dontSendNotification);
        if (! outGain.isMouseButtonDown()) outGain.setValue(src.outputGainDb.load(), juce::dontSendNotification);
        if (! inGain.isMouseButtonDown()) inGain.setValue(src.inputGainDb.load(), juce::dontSendNotification);
        if (sourceBox.getSelectedId() != src.inputMode.load()) { sourceBox.setSelectedId(src.inputMode.load(), juce::dontSendNotification); updateVisibility(); }
        if (src.getFileName() != lastTrackName) { lastTrackName = src.getFileName(); rebuildTrackBox(); }
    }

    void timerCallback() override
    {
        if (! isShowing()) return;
        auto& src = engine.source;
        syncFromEngine();
        updatePlayButton();
        juce::String t;
        if (auto* dev = engine.deviceManager.getCurrentAudioDevice(); dev != nullptr && engine.isRunning())
            t << dev->getTypeName() << ": " << dev->getName() << "\n" << juce::String(dev->getCurrentSampleRate() / 1000.0, 1) << " kHz, "
              << dev->getCurrentBufferSizeSamples() << " smp, xruns " << engine.getXRuns()
              << ", chain latency " << src.chainLatency.load() << " smp\n";
        else t << "Audio engine stopped\n";
        if (src.safetyTripped.load()) t << "SAFETY MUTE: output exceeded +12 dBFS or contained NaN/Inf.\n";
        if (src.processorThrew.load()) t << "processBlock threw an exception.\n";
        if (src.matchLoudness.load()) t << "Loudness match: wet trimmed " << juce::String(src.matchGainDb.load(), 1) << " dB\n";
        if (lastError.isNotEmpty()) t << lastError << "\n";
        if (static_cast<InputMode>(src.inputMode.load()) == InputMode::liveInput)
            t << "Live input: use headphones - speakers will feed back.\n";
        if (src.hasFile())
        {
            const double len = src.fileLength();
            if (! dragging)
            {
                if (len > 0 && std::abs(position.getMaximum() - len) > 0.01) position.setRange(0.0, len, 0.0);
                position.setValue(src.fileTime(), juce::dontSendNotification);
            }
            const juce::String lufs = src.trackLufs() > -70.0f ? juce::String(src.trackLufs(), 1) + " LUFS" : juce::String("-");
            fileLabel.setText(src.getFileName() + "   " + timeText(src.fileTime()) + " / " + timeText(len) + "   " + lufs, juce::dontSendNotification);
        }
        else fileLabel.setText(loadingTrack ? "Loading..." : "No track loaded", juce::dontSendNotification);
        if (recorder.isRecording())
            t << "REC " << juce::String(recorder.elapsedSeconds(), 1) << " s - " << recorder.getStatus() << "\n";
        else if (recorder.getStatus().isNotEmpty()) t << recorder.getStatus() << "\n";
        status.setText(t, juce::dontSendNotification);
        filePlay.setButtonText(src.player.isPlaying() ? "Pause" : "Play");
    }

    static juce::String timeText(double s)
    {
        const int m = (int) (s / 60.0); const double sec = s - m * 60.0;
        return juce::String(m) + ":" + juce::String(sec, 1).paddedLeft('0', 4);
    }

    void updateVisibility()
    {
        const auto mode = static_cast<InputMode>(engine.source.inputMode.load());
        const bool test = mode == InputMode::testSignal, file = mode == InputMode::file;
        signalBox.setVisible(test);
        const bool sine = test && engine.source.signalType.load() == static_cast<int>(TestSignalType::sine);
        freqSlider.setVisible(sine); freqLabel.setVisible(sine);
        for (auto* c : std::initializer_list<juce::Component*> { &trackBox, &saveTrackButton, &filePlay, &fileRewind, &position, &fileLabel, &loopToggle, &normToggle })
            c->setVisible(file);
        resized();
    }

    // Track combo: 1 = load a file, 100+ = saved test tracks.
    void rebuildTrackBox()
    {
        trackBox.clear(juce::dontSendNotification);
        trackBox.addItem("Load audio file...", 1);
        const auto cur = engine.source.getFileName();
        int sel = 0;
        if (hooks.tracks != nullptr && ! hooks.tracks->tracks().empty())
        {
            trackBox.addSeparator();
            trackBox.addSectionHeading("TEST TRACKS");
            int id = 100;
            for (auto& t : hooks.tracks->tracks())
            {
                juce::String label = (t.favorite ? juce::String::fromUTF8("\xe2\x98\x85 ") : juce::String()) + t.name;
                if (t.lufsI > -70.0f) label << "   (" << juce::String(t.lufsI, 1) << " LUFS)";
                if (juce::File(t.file).getFileName() == cur) sel = id;
                trackBox.addItem(label, id++);
            }
        }
        if (sel != 0) trackBox.setSelectedId(sel, juce::dontSendNotification);
        else trackBox.setText(cur.isNotEmpty() ? cur : juce::String("Choose a test track..."), juce::dontSendNotification);
    }

    void trackChosen()
    {
        const int id = trackBox.getSelectedId();
        if (id == 1) { chooseFile(); return; }
        if (id >= 100 && hooks.tracks != nullptr)
        {
            const auto idx = (size_t) (id - 100);
            if (idx >= hooks.tracks->tracks().size()) return;
            const auto t = hooks.tracks->tracks()[idx];
            if (! juce::File(t.file).existsAsFile()) { lastError = "The stored copy of \"" + t.name + "\" is missing"; return; }
            loadTrack(juce::File(t.file), t.lastPosition);
            engine.source.setLooping(t.loopOn); loopToggle.setToggleState(t.loopOn, juce::dontSendNotification);
            engine.source.player.setLoopRegion(t.loopStart, t.loopEnd);
            if (hooks.onTrackSelected) hooks.onTrackSelected(t.id);
        }
    }

    void loadTrack(const juce::File& f, double startAt = 0.0)
    {
        loadingTrack = true;
        const bool resume = engine.isRunning();
        juce::Component::SafePointer<PlaybackPanel> self(this);
        engine.onTrackLoaded = [self](const juce::String& err)
        {
            if (self == nullptr) return;
            self->loadingTrack = false;
            self->lastError = err;
            self->sourceBox.setSelectedId(2, juce::dontSendNotification);
            self->updateVisibility();
            self->rebuildTrackBox();
        };
        engine.loadTrackAsync(f, startAt, resume);
    }

    void chooseFile()
    {
        chooser = std::make_unique<juce::FileChooser>("Choose an audio file", juce::File(), trackio::wildcard());
        chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                             [this](const juce::FileChooser& fc)
                             {
                                 const auto f = fc.getResult();
                                 if (! f.existsAsFile()) { rebuildTrackBox(); return; }
                                 loadTrack(f);
                                 if (hooks.onTrackSelected) hooks.onTrackSelected(f.getFullPathName());
                             });
    }

    void saveCurrentAsTestTrack()
    {
        if (hooks.tracks == nullptr) return;
        auto data = engine.getLoadedTrackData();
        if (data == nullptr) { lastError = "Load a song first"; return; }
        juce::String err;
        const auto id = hooks.tracks->add(data->file, data.get(), err);
        if (id.isEmpty()) { lastError = err; return; }
        if (auto* t = hooks.tracks->find(id))
        {
            t->loopOn = engine.source.isLooping();
            t->loopStart = engine.source.player.getLoopStart(); t->loopEnd = engine.source.player.getLoopEnd();
            hooks.tracks->save();
        }
        lastError = "Saved \"" + data->name + "\" to Test Tracks";
        if (hooks.onTrackSelected) hooks.onTrackSelected(id);
        rebuildTrackBox();
    }

    void filePlayClicked()
    {
        if (! engine.source.hasFile()) { chooseFile(); return; }
        if (! engine.isRunning()) toggleEngine();
        if (engine.source.player.isPlaying()) engine.source.stopFile(); else engine.source.startFile();
    }

    void showDeviceSettings()
    {
        const auto err = engine.initialiseDevice();   // opens the device without starting playback
        if (err.isNotEmpty()) lastError = err;
        auto* sel = new juce::AudioDeviceSelectorComponent(engine.deviceManager, 0, 2, 0, 2, true, false, true, false);
        sel->setSize(480, 420);
        juce::DialogWindow::LaunchOptions o;
        o.content.setOwned(sel); o.dialogTitle = "Audio / MIDI devices";
        o.componentToCentreAround = this; o.dialogBackgroundColour = col::panel;
        o.escapeKeyTriggersCloseButton = true; o.useNativeTitleBar = true; o.resizable = false;
        o.launchAsync();
    }

    void toggleRecording()
    {
        if (recorder.isRecording())
        {
            engine.source.setOutputTap(nullptr);
            const bool ok = recorder.stop();
            recButton.setButtonText("RECORD VIDEO");
            lastError = ok ? juce::String() : recorder.getStatus();
            if (ok) juce::File(recorder.getOutput()).revealToUser();
            return;
        }
        if (! recorderPaths.valid()) recorderPaths = findTempoBinaries();
        if (! engine.isRunning()) toggleEngine();
        const auto bounds = hooks.recordRegion ? hooks.recordRegion(recTarget.getSelectedId() - 1) : juce::Rectangle<int>();
        const auto file = hooks.recordFile ? hooks.recordFile("viewer-recording") : juce::File();
        juce::String err;
        if (bounds.isEmpty() || file == juce::File() || ! recorder.start(bounds, file, engine.analysis.getSampleRate(), 30, recorderPaths, err))
        {
            lastError = err.isEmpty() ? juce::String("Cannot determine the recording region") : err;
            return;
        }
        lastError = {};
        engine.source.setOutputTap([this](const juce::AudioBuffer<float>& b, int n) { recorder.pushAudio(b, n); });
        recButton.setButtonText("STOP RECORDING");
    }

    PlaybackEngine& engine;
    PlaybackHooks hooks;
    ScreenRecorder recorder;
    RecorderPaths recorderPaths;
    std::unique_ptr<juce::FileChooser> chooser;
    juce::String lastError;
    bool midiAvailable = false, dragging = false, loadingTrack = false;
    juce::String lastTrackName;

    juce::TextButton playButton, devButton, filePlay, fileRewind, analyzerButton, resetButton, reportButton, recButton, saveTrackButton;
    juce::ComboBox sourceBox, signalBox, recTarget, trackBox, monitorBox;
    juce::Slider freqSlider, inGain, outGain, position;
    juce::Label freqLabel, inLabel, outLabel, fileLabel, status;
    juce::ToggleButton scToggle, midiToggle, bypassToggle, loopToggle, normToggle, matchToggle, limitToggle;
    juce::MidiKeyboardComponent keyboard;
};

} // namespace zoro::ui
