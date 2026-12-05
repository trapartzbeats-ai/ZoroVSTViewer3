#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <cmath>
#include <fstream>
#include <atomic>
#include <array>
#include <tuple>
#include "AuditEngine.h"
#include "BoxAudit.h"
#include "BoxContractEditor.h"
#include "AnalysisView.h"
#include "PluginLibrary.h"
#include "PresetStore.h"
#include "AppPaths.h"
#include "Shell.h"
#include "ControlServer.h"
#include "JsfxAdapter.h"
#include "parameter.h"
#include <BinaryData.h>
#if JUCE_WINDOWS
 #include <windows.h>
#endif

//==============================================================================
using zoro::PluginEntry;
using zoro::PluginLibrary;

namespace
{
    juce::Image getViewerLogoImage()
    {
        return juce::ImageFileFormat::loadFrom(BinaryData::zorovstviewer256_png,
                                               BinaryData::zorovstviewer256_pngSize);
    }

    class ViewerMainWindow final : public juce::DocumentWindow
    {
    public:
        ViewerMainWindow(const juce::String& title, juce::Colour background, int buttons)
            : juce::DocumentWindow(title, background, buttons) {}

        void closeButtonPressed() override
        {
            // Defer teardown until the native close callback has returned. The
            // app owns this window and destroys it during shutdown.
            juce::MessageManager::callAsync([]
            {
                if (auto* app = juce::JUCEApplication::getInstance())
                    app->systemRequestedQuit();
            });
        }
    };

    const double kTwoPi = juce::MathConstants<double>::twoPi;

    bool isBypassParameter(juce::AudioProcessorParameter* param)
    {
        return param->getName(64).toLowerCase().contains("bypass");
    }

    bool pluginHasAudioOutput(juce::AudioProcessor& proc)
    {
        return proc.getMainBusNumOutputChannels() > 0;
    }

    int countExposedParameters(juce::AudioProcessor& proc)
    {
        if (auto* jsfx = dynamic_cast<JsfxAdapterProcessor*>(&proc))
            return juce::jmin(jsfx->getDeclaredSliderCount(), proc.getParameters().size());
        int count = 0;
        for (auto* parameter : proc.getParameters())
            if (auto* slider = dynamic_cast<YsfxParameter*>(parameter))
            {
                if (slider->existsAsSlider()) ++count;
            }
            else ++count;
        return count;
    }
}

//==============================================================================
// A proper diagnostic signal generator.
//
// This used to be one fixed sine (0.15 * sin(phase + s*0.125) — a single pure
// tone around 877 Hz at 44.1 kHz, forever). That is a terrible probe:
//   * a spectrum analyser fed one pure tone shows one spike and reads as "dead"
//     everywhere else, so a broken analyser and a working one look identical;
//   * a gate/compressor/limiter has nothing to react to except a constant
//     level, so dynamic behaviour is never exercised;
//   * a DC-blocking or DC-offset bug can never show up.
//
// A diagnostic probe has to be BROADBAND and VARIED. Each mode below is aimed
// at a different class of defect.
enum class ProbeSignal
{
    tone,      // pure sine — reference level for meters
    pink,      // pink noise — broadband; lights up the WHOLE spectrum analyser
    sweep,     // log sweep 20 Hz..20 kHz — proves frequency-dependent DSP
    impulse,   // periodic impulse train — exposes latency, DC blocking, ringing
    mixed      // pink noise + periodic tones + impulses — the default stress case
};

ProbeSignal parseProbeSignal(const juce::String& s)
{
    if (s == "tone")     return ProbeSignal::tone;
    if (s == "sweep")    return ProbeSignal::sweep;
    if (s == "impulse")  return ProbeSignal::impulse;
    if (s == "mixed")    return ProbeSignal::mixed;
    return ProbeSignal::pink;   // pink is the safest default
}

const char* probeSignalName(ProbeSignal s)
{
    switch (s)
    {
        case ProbeSignal::tone:    return "tone";
        case ProbeSignal::sweep:   return "sweep";
        case ProbeSignal::impulse: return "impulse";
        case ProbeSignal::mixed:   return "mixed";
        case ProbeSignal::pink:    break;
    }
    return "pink";
}

class SignalGenerator
{
public:
    SignalGenerator(ProbeSignal mode, double sampleRate, int seed)
        : probeMode(mode), sampleRateHz(sampleRate), rng(static_cast<juce::uint32>(seed))
    {
        // Voss-McCartney-ish pink noise state, plus one-pole state for brown-ish tilt.
        pinkState[7] = {};
    }

    float nextSample()
    {
        switch (probeMode)
        {
            case ProbeSignal::tone:   return nextTone();
            case ProbeSignal::sweep:  return nextSweep();
            case ProbeSignal::impulse: return nextImpulse();
            case ProbeSignal::mixed:  return nextMixed();
            case ProbeSignal::pink:
            default:                   return nextPink();
        }
    }

private:
    float nextTone()
    {
        // Keep the historical 877 Hz reference tone, but derive the increment
        // properly from the actual sample rate instead of the old bogus
        // (0.125 * sr / sr) expression that was really just 0.125.
        const double inc = kTwoPi * 877.0 / sampleRateHz;
        const auto v = static_cast<float>(0.15 * std::sin(tonePhase));
        tonePhase += inc;
        if (tonePhase > kTwoPi) tonePhase -= kTwoPi;
        return v;
    }

    float nextPink()
    {
        // Paul Kellet's economy pink filter (7 poles).
        const float white = rng.nextFloat() * 2.0f - 1.0f;
        pinkState[0] = 0.99886f * pinkState[0] + white * 0.0555179f;
        pinkState[1] = 0.99332f * pinkState[1] + white * 0.0750759f;
        pinkState[2] = 0.96900f * pinkState[2] + white * 0.1538520f;
        pinkState[3] = 0.86650f * pinkState[3] + white * 0.3104856f;
        pinkState[4] = 0.55000f * pinkState[4] + white * 0.5329522f;
        pinkState[5] = -0.7616f * pinkState[5] - white * 0.0168980f;
        const auto pink = pinkState[0] + pinkState[1] + pinkState[2] + pinkState[3]
                        + pinkState[4] + pinkState[5] + pinkState[6] + white * 0.5362f;
        pinkState[6] = white * 0.115926f;
        return juce::jlimit(-1.0f, 1.0f, pink * 0.22f);
    }

    float nextSweep()
    {
        // Exponential log sweep 20 Hz -> 20 kHz over ~8 seconds, repeated.
        const double secondsPerCycle = 8.0;
        auto t = static_cast<float>((++sampleCounter % static_cast<int>(secondsPerCycle * sampleRateHz)))
               / static_cast<float>(sampleRateHz);
        const double f0 = 20.0, f1 = 20000.0;
        const double phaseInc = kTwoPi * f0 * std::pow(f1 / f0, t / secondsPerCycle) / sampleRateHz;
        const auto v = static_cast<float>(0.18 * std::sin(sweepPhase));
        sweepPhase += phaseInc;
        if (sweepPhase > kTwoPi) sweepPhase -= kTwoPi;
        return v;
    }

    float nextImpulse()
    {
        // Impulse train at 20 Hz — constant broadband excitation in the spectrum
        // domain, and a clean latency probe.
        ++sampleCounter;
        if (impulseCountdown <= 0)
        {
            impulseCountdown = static_cast<int>(sampleRateHz / 20.0);
            return 0.85f;
        }
        --impulseCountdown;
        return 0.0f;
    }

    float nextMixed()
    {
        // Broadband noise (drives the analyser) + a few steady partials (give
        // resonators/peaks something to ring on) + sparse impulses (latency/DC).
        const float pink = nextPink();
        const float t1 = static_cast<float>(0.05 * std::sin(phase1));
        const float t2 = static_cast<float>(0.04 * std::sin(phase2));
        const float t3 = static_cast<float>(0.03 * std::sin(phase3));
        phase1 += static_cast<double>(kTwoPi * 440.0 / sampleRateHz);
        phase2 += static_cast<double>(kTwoPi * 3000.0 / sampleRateHz);
        phase3 += static_cast<double>(kTwoPi * 90.0 / sampleRateHz);

        const auto v = pink * 0.55f + t1 + t2 + t3 + nextImpulse() * 0.5f;
        return juce::jlimit(-1.0f, 1.0f, v);
    }

    ProbeSignal probeMode;
    double sampleRateHz;
    juce::Random rng;
    float pinkState[8] = {};
    double phase1 = 0.0, phase2 = 0.0, phase3 = 0.0;
    double tonePhase = 0.0, sweepPhase = 0.0;
    int sampleCounter = 0;
    int impulseCountdown = 0;

    static constexpr double kTwoPi = 6.283185307179586;
};

//==============================================================================
// Feeds a diagnostic probe through processBlock so meters, analysers and
// dynamics all respond (preview).
class SignalTimer  : public juce::Timer
{
public:
    SignalTimer(juce::AudioProcessor& proc, int blockSize, ProbeSignal mode, int seed)
        : processor(proc)
    {
        const int inCh  = juce::jmax(1, proc.getTotalNumInputChannels());
        const int outCh = juce::jmax(1, proc.getMainBusNumOutputChannels());
        const int channels = juce::jmax(inCh, outCh);
        buffer = juce::AudioBuffer<float>(channels, blockSize);
        generator = std::make_unique<SignalGenerator>(mode, proc.getSampleRate(), seed);
    }

    void timerCallback() override
    {
        if (!pluginHasAudioOutput(processor))
            return;
        const int n = buffer.getNumSamples();
        buffer.clear();
        if (generator != nullptr)
        {
            for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
                for (int s = 0; s < n; ++s)
                    buffer.setSample(ch, s, generator->nextSample());
        }
        juce::MidiBuffer midi;
        processor.processBlock(buffer, midi);
    }

private:
    juce::AudioProcessor& processor;
    juce::AudioBuffer<float> buffer;
    std::unique_ptr<SignalGenerator> generator;
};

//==============================================================================
class ExitTimer  : public juce::Timer
{
public:
    ExitTimer(juce::JUCEApplication& app, double secs)
        : application(app) { startTimer(static_cast<int>(secs * 1000.0)); }

    void timerCallback() override
    {
        std::cout << "Auto-exit timeout reached\n";
        application.quit();
    }

private:
    juce::JUCEApplication& application;
};

//==============================================================================
// Live audio diagnosis engine: continuously processes a 1 kHz tone and measures
// peak/RMS/NaN/silence so the UI can show real-time meters (the toolkit's
// "processes audio safely" gate, made live).
class DiagnosticEngine  : public juce::Timer
{
public:
    explicit DiagnosticEngine(juce::AudioProcessor& proc) : processor(proc) {}
    ~DiagnosticEngine() override { stop(); }

    // v3: the plugin normally runs inside the live chain. These borrow it for the test tone.
    std::function<void()> onAcquire, onRelease;

    void start(int sr = 44100, int n = 512)
    {
        if (running) return;
        if (onAcquire) onAcquire();
        if (!pluginHasAudioOutput(processor))
        {
            std::cerr << "VIEWER_WARN: plugin exposes no audio output bus; test tone disabled\n";
            if (onRelease) onRelease();
            return;
        }
        const int inCh  = juce::jmax(1, processor.getTotalNumInputChannels());
        const int outCh = juce::jmax(1, processor.getMainBusNumOutputChannels());
        const int ch = juce::jmax(inCh, outCh);
        buffer = juce::AudioBuffer<float>(ch, n);
        sampleRate = sr; blockSize = n;
        processor.prepareToPlay(sr, n);
        running = true;
        startTimerHz(30);
    }

    void stop()
    {
        const bool wasRunning = running;
        running = false;
        stopTimer();
        peakLin = 0; rmsLin = 0; nan = false; inf = false; silent = true;
        if (wasRunning && onRelease) onRelease();
    }

    bool isRunning() const { return running; }

    float getPeakDb() const { return static_cast<float>(juce::Decibels::gainToDecibels(peakLin)); }
    float getRmsDb()   const { return static_cast<float>(juce::Decibels::gainToDecibels(rmsLin)); }
    bool  hasNan()     const { return nan; }
    bool  hasInf()     const { return inf; }
    bool  isSilent()   const { return silent; }
    int   getChannels()const { return processor.getTotalNumOutputChannels(); }

    std::function<void()> onUpdate;

    void timerCallback() override
    {
        const int n = blockSize;
        const int ch = processor.getTotalNumOutputChannels();
        const int inputChannels = buffer.getNumChannels();
        buffer.clear();
        for (int c = 0; c < inputChannels; ++c)
            for (int s = 0; s < n; ++s)
                buffer.setSample(c, s, static_cast<float>(0.5 * std::sin(phase + kTwoPi * freq * s / sampleRate)));

        phase += kTwoPi * freq * n / sampleRate;
        juce::MidiBuffer midi;
        try
        {
            processor.processBlock(buffer, midi);
        }
        catch (...)
        {
            stop();
            std::cerr << "VIEWER_WARN: processBlock threw during diagnosis\n";
            return;
        }

        float pk = 0; double sq = 0; int cnt = 0;
        bool hNan = false, hInf = false, sil = true;
        for (int c = 0; c < ch; ++c)
            for (int s = 0; s < n; ++s)
            {
                const float v = buffer.getSample(c, s);
                if (std::isnan(v)) hNan = true;
                else if (std::isinf(v)) hInf = true;
                else
                {
                    const float a = std::fabs(v);
                    if (a > pk) pk = a;
                    if (a > 1.0e-6f) sil = false;
                    sq += static_cast<double>(v) * v;
                    ++cnt;
                }
            }

        peakLin = pk;
        rmsLin = cnt ? static_cast<float>(std::sqrt(sq / cnt)) : 0.0f;
        nan = hNan; inf = hInf; silent = sil;

        if (onUpdate) onUpdate();
    }

private:
    juce::AudioProcessor& processor;
    juce::AudioBuffer<float> buffer;
    double phase = 0.0;
    double freq = 1000.0;
    int sampleRate = 44100, blockSize = 512;
    bool running = false;
    float peakLin = 0, rmsLin = 0;
    bool nan = false, inf = false, silent = true;
};

//==============================================================================
// One parameter row in the live inspector. Two-way bound to the host parameter.
class ParamRow  : public juce::Component,
                  public juce::Slider::Listener,
                  public juce::Button::Listener,
                  public juce::ComboBox::Listener,
                  public juce::AudioProcessorParameter::Listener,
                  private juce::AsyncUpdater
{
public:
    explicit ParamRow(juce::AudioProcessorParameter* p) : param(p)
    {
        param->addListener(this);
        nameLabel.setText(param->getName(256), juce::dontSendNotification);
        nameLabel.setColour(juce::Label::textColourId, zoro::ui::col::text);
        valueLabel.setText(param->getText(param->getValue(), 64), juce::dontSendNotification);
        valueLabel.setColour(juce::Label::textColourId, zoro::ui::col::accent);
        const int steps = param->getNumSteps();
        if (param->isBoolean() || steps == 2)
        {
            toggle.setButtonText(param->getText(param->getValue(), 32));
            toggle.setToggleState(param->getValue() >= 0.5f, juce::dontSendNotification);
            toggle.addListener(this); addAndMakeVisible(toggle);
            controlType = ControlType::toggle;
        }
        else if (param->isDiscrete() && steps > 1 && steps <= 128)
        {
            for (int i = 0; i < steps; ++i)
                combo.addItem(param->getText(static_cast<float>(i) / static_cast<float>(steps - 1), 64), i + 1);
            combo.setSelectedItemIndex(juce::roundToInt(param->getValue() * (steps - 1)), juce::dontSendNotification);
            combo.addListener(this); addAndMakeVisible(combo);
            controlType = ControlType::choice;
        }
        else
        {
            slider.setRange(0.0, 1.0, 0.001);
            slider.setValue(param->getValue(), juce::dontSendNotification);
            slider.addListener(this); addAndMakeVisible(slider);
        }
        setTitle(param->getName(256));
        setDescription("Host parameter: " + param->getName(256));
        addAndMakeVisible(nameLabel);
        addAndMakeVisible(valueLabel);
    }

    ~ParamRow() override
    {
        cancelPendingUpdate();
        slider.removeListener(this);
        toggle.removeListener(this);
        combo.removeListener(this);
        param->removeListener(this);
    }

    void resized() override
    {
        auto a = getLocalBounds();
        nameLabel.setBounds(a.removeFromLeft(a.getWidth() / 2).reduced(2));
        valueLabel.setBounds(a.removeFromRight(72).reduced(2));
        auto control = a.reduced(2);
        slider.setBounds(control); toggle.setBounds(control); combo.setBounds(control);
    }

    void sliderDragStarted(juce::Slider*) override { param->beginChangeGesture(); }
    void sliderDragEnded(juce::Slider*) override   { param->endChangeGesture(); }

    void sliderValueChanged(juce::Slider* s) override
    {
        if (s == &slider)
            param->setValueNotifyingHost(static_cast<float>(s->getValue()));
    }

    void parameterValueChanged(int, float v) override
    {
        pendingValue.store(v, std::memory_order_relaxed);
        triggerAsyncUpdate();
    }

    void buttonClicked(juce::Button* b) override
    {
        if (b != &toggle) return;
        param->beginChangeGesture();
        param->setValueNotifyingHost(toggle.getToggleState() ? 1.0f : 0.0f);
        param->endChangeGesture();
    }

    void comboBoxChanged(juce::ComboBox* box) override
    {
        if (box != &combo) return;
        const int steps = juce::jmax(2, param->getNumSteps());
        param->beginChangeGesture();
        param->setValueNotifyingHost(static_cast<float>(combo.getSelectedItemIndex()) / static_cast<float>(steps - 1));
        param->endChangeGesture();
    }

    void parameterGestureChanged(int, bool) override {}

    static constexpr int kRowHeight = 28;

private:
    void handleAsyncUpdate() override
    {
        const auto v = pendingValue.load(std::memory_order_relaxed);
        slider.setValue(v, juce::dontSendNotification);
        toggle.setToggleState(v >= 0.5f, juce::dontSendNotification);
        toggle.setButtonText(param->getText(v, 32));
        if (controlType == ControlType::choice)
            combo.setSelectedItemIndex(juce::roundToInt(v * (juce::jmax(2, param->getNumSteps()) - 1)), juce::dontSendNotification);
        valueLabel.setText(param->getText(v, 64), juce::dontSendNotification);
    }

    juce::AudioProcessorParameter* param;
    enum class ControlType { slider, toggle, choice } controlType = ControlType::slider;
    std::atomic<float> pendingValue { 0.0f };
    juce::Label nameLabel, valueLabel;
    juce::Slider slider { juce::Slider::LinearHorizontal, juce::Slider::NoTextBox };
    juce::ToggleButton toggle;
    juce::ComboBox combo;
};

//==============================================================================
class ParameterPanel  : public juce::Component
{
public:
    explicit ParameterPanel(juce::AudioProcessor& proc)
    {
        addAndMakeVisible(search);
        search.setTextToShowWhenEmpty("Filter parameters...", zoro::ui::col::faint);
        search.onTextChange = [this]() { applyFilter(); };
        addAndMakeVisible(countLabel);
        countLabel.setColour(juce::Label::textColourId, zoro::ui::col::dim);
        countLabel.setJustificationType(juce::Justification::centredRight);

        viewport.setViewedComponent(&list, false);
        addAndMakeVisible(viewport);
        const auto& params = proc.getParameters();
        const auto* jsfx = dynamic_cast<JsfxAdapterProcessor*>(&proc);
        for (int i = 0; i < params.size(); ++i)
            if (jsfx != nullptr)
            {
                if (jsfx->isDeclaredSliderIndex(i)) rows.add(new ParamRow(params[i]));
            }
            else rows.add(new ParamRow(params[i]));
        for (auto* r : rows)
            list.addAndMakeVisible(r);
        list.setSize(360, rows.size() * ParamRow::kRowHeight);
        applyFilter();
    }

    void paint(juce::Graphics& g) override { g.fillAll(zoro::ui::col::bg); }

    void resized() override
    {
        auto a = getLocalBounds();
        auto top = a.removeFromTop(36).reduced(8, 5);
        countLabel.setBounds(top.removeFromRight(70));
        search.setBounds(top);
        viewport.setBounds(a);
        layoutRows();
    }

private:
    void applyFilter()
    {
        const auto q = search.getText().trim();
        int shown = 0;
        for (auto* r : rows)
        {
            const bool match = q.isEmpty() || r->getName().containsIgnoreCase(q) || r->getTitle().containsIgnoreCase(q);
            r->setVisible(match);
            if (match) ++shown;
        }
        countLabel.setText(juce::String(shown) + " / " + juce::String(rows.size()), juce::dontSendNotification);
        layoutRows();
    }

    void layoutRows()
    {
        int visible = 0;
        for (auto* r : rows) if (r->isVisible()) ++visible;
        list.setSize(viewport.getMaximumVisibleWidth(), juce::jmax(viewport.getHeight(), visible * ParamRow::kRowHeight));
        int y = 0;
        for (auto* r : rows)
            if (r->isVisible()) { r->setBounds(0, y, list.getWidth(), ParamRow::kRowHeight); y += ParamRow::kRowHeight; }
    }

    juce::TextEditor search;
    juce::Label countLabel;
    juce::Viewport viewport;
    juce::Component list;
    juce::OwnedArray<ParamRow> rows;
};

//==============================================================================
class InfoPanel  : public juce::Component
{
public:
    InfoPanel(juce::AudioProcessor& proc, const juce::String& name, const juce::String& version,
              const juce::String& path, int ins, int outs,
              int params, int presets, int latency, double tail)
    {
        viewport.setViewedComponent(&body, false);
        viewport.setScrollBarsShown(true, false);
        addAndMakeVisible(viewport);

        auto head = [this](const juce::String& t) { rows.push_back({ t, {}, true, zoro::ui::col::accent }); };
        auto row = [this](const juce::String& l, const juce::String& v, juce::Colour c = zoro::ui::col::text) { rows.push_back({ l, v, false, c }); };

        head("Identity");
        row("Plugin", name);
        row("Version", version.isEmpty() ? "-" : version);
        juce::String vendor = "-", category = "-", format = "VST3", uid = "-";
        bool instrument = false;
        if (auto* jsfx = dynamic_cast<JsfxAdapterProcessor*>(&proc))
        {
            vendor = "YSFX runtime";
            category = "JSFX / EEL2";
            format = "JSFX source";
        }
        else if (auto* inst = dynamic_cast<juce::AudioPluginInstance*>(&proc))
        {
            const auto d = inst->getPluginDescription();
            vendor = d.manufacturerName.isEmpty() ? "-" : d.manufacturerName;
            category = d.category.isEmpty() ? "-" : d.category;
            format = d.pluginFormatName.isEmpty() ? "VST3" : d.pluginFormatName;
            uid = juce::String::toHexString(d.uniqueId);
            instrument = d.isInstrument;
        }
        row("Vendor", vendor); row("Category", category); row("Format", format);
        row("Type", instrument ? "Instrument" : proc.isMidiEffect() ? "MIDI effect" : "Effect");
        row("Unique ID", uid);
        row("Path", path);
        if (auto* jsfx = dynamic_cast<JsfxAdapterProcessor*>(&proc))
        {
            row("JSFX compatibility", jsfx->getCompatibilitySummary(),
                jsfx->getDeclaredSliderCount() > jsfx->getRuntimeSliderLimit() ? zoro::ui::col::warn : zoro::ui::col::ok);
            const auto messages = jsfx->getRuntimeMessages();
            if (messages.isNotEmpty()) row("Runtime messages", messages, zoro::ui::col::warn);
        }

        head("Buses & MIDI");
        row("Main I/O", juce::String(ins) + " in / " + juce::String(outs) + " out");
        for (bool isInput : { true, false })
            for (int i = 0; i < proc.getBusCount(isInput); ++i)
                if (auto* bus = proc.getBus(isInput, i))
                    row(juce::String(isInput ? "In " : "Out ") + juce::String(i) + (isInput && i > 0 ? " (aux)" : ""),
                        bus->getName() + "  -  " + bus->getCurrentLayout().getDescription() + (bus->isEnabled() ? "" : "  (off)"),
                        bus->isEnabled() ? zoro::ui::col::text : zoro::ui::col::faint);
        row("MIDI in", proc.acceptsMidi() ? "yes" : "no", proc.acceptsMidi() ? zoro::ui::col::ok : zoro::ui::col::faint);
        row("MIDI out", proc.producesMidi() ? "yes" : "no", proc.producesMidi() ? zoro::ui::col::ok : zoro::ui::col::faint);

        head("Parameters");
        int automatable = 0, discrete = 0, boolean = 0, meta = 0, meters = 0;
        const auto* jsfx = dynamic_cast<JsfxAdapterProcessor*>(&proc);
        for (int i = 0; i < proc.getParameters().size(); ++i)
        {
            if (jsfx != nullptr && !jsfx->isDeclaredSliderIndex(i)) continue;
            auto* p = proc.getParameters()[i];
            if (p->isAutomatable()) ++automatable;
            if (p->isDiscrete()) ++discrete;
            if (p->isBoolean()) ++boolean;
            if (p->isMetaParameter()) ++meta;
            const auto cat = p->getCategory();
            if (cat == juce::AudioProcessorParameter::inputMeter || cat == juce::AudioProcessorParameter::outputMeter
                || cat == juce::AudioProcessorParameter::compressorLimiterGainReductionMeter
                || cat == juce::AudioProcessorParameter::expanderGateGainReductionMeter
                || cat == juce::AudioProcessorParameter::analysisMeter || cat == juce::AudioProcessorParameter::otherMeter)
                ++meters;
        }
        row("Total", juce::String(params));
        row("Automatable", juce::String(automatable));
        row("Discrete / boolean", juce::String(discrete) + " / " + juce::String(boolean));
        row("Meta / meter", juce::String(meta) + " / " + juce::String(meters));
        row("Bypass parameter", proc.getBypassParameter() != nullptr ? "yes" : "no");
        row("Programs", juce::String(presets));

        head("Timing & format");
        const double sr = proc.getSampleRate() > 0 ? proc.getSampleRate() : 44100.0;
        row("Latency", juce::String(latency) + " smp  (" + juce::String(1000.0 * latency / sr, 2) + " ms)");
        row("Tail", juce::String(tail, 3) + " s");
        row("Double precision", proc.supportsDoublePrecisionProcessing() ? "supported" : "float only");
        row("Editor", proc.hasEditor() ? "yes" : "no");

        head("Viewer");
        row("Zoro VST Viewer", "3.0.0");
        row("JUCE", juce::SystemStats::getJUCEVersion());
        row("OS", juce::SystemStats::getOperatingSystemName());

        body.rows = &rows;
        int h = 12; for (auto& r : rows) h += r.header ? 34 : 22;
        body.setSize(360, h + 8);
    }

    void resized() override
    {
        viewport.setBounds(getLocalBounds());
        body.setSize(viewport.getMaximumVisibleWidth(), body.getHeight());
    }

    void paint(juce::Graphics& g) override { g.fillAll(zoro::ui::col::bg); }

private:
    struct Row { juce::String label, value; bool header; juce::Colour colour; };

    struct Body : public juce::Component
    {
        const std::vector<Row>* rows = nullptr;
        void paint(juce::Graphics& g) override
        {
            if (rows == nullptr) return;
            int y = 8;
            for (auto& r : *rows)
            {
                if (r.header)
                {
                    y += 10;
                    g.setColour(zoro::ui::col::accent); g.setFont(zoro::ui::uiFont(11.0f, true));
                    g.drawText(r.label.toUpperCase(), 14, y, getWidth() - 28, 16, juce::Justification::centredLeft);
                    g.setColour(zoro::ui::col::border); g.fillRect(14, y + 20, getWidth() - 28, 1);
                    y += 24;
                }
                else
                {
                    g.setColour(zoro::ui::col::dim); g.setFont(zoro::ui::uiFont(12.0f));
                    g.drawText(r.label, 14, y, 120, 20, juce::Justification::centredLeft);
                    g.setColour(r.colour); g.setFont(zoro::ui::monoFont(11.5f));
                    g.drawText(r.value, 138, y, getWidth() - 152, 20, juce::Justification::centredLeft, true);
                    y += 22;
                }
            }
        }
    };

    std::vector<Row> rows;
    Body body;
    juce::Viewport viewport;
};

//==============================================================================
class DiagnosticsPanel  : public juce::Component,
                           public juce::Button::Listener
{
public:
    explicit DiagnosticsPanel(DiagnosticEngine& eng)
        : engine(eng)
    {
        addAndMakeVisible(runButton);
        runButton.setButtonText("Run Test Tone");
        runButton.addListener(this);

        addAndMakeVisible(peakLabel);
        addAndMakeVisible(rmsLabel);
        addAndMakeVisible(warnLabel);

        addAndMakeVisible(exportButton);
        exportButton.setButtonText("Export Report (JSON)");
        exportButton.addListener(this);

        engine.onUpdate = [this]() { repaint(); updateLabels(); };
    }

    void buttonClicked(juce::Button* b) override
    {
        if (b == &runButton)
        {
            if (engine.isRunning()) { engine.stop(); runButton.setButtonText("Run Test Tone"); }
            else { engine.start(); runButton.setButtonText("Stop Test Tone"); }
        }
        else if (b == &exportButton)
        {
            if (onExport) onExport();
        }
    }

    std::function<void()> onExport;

    void resized() override
    {
        auto a = getLocalBounds().reduced(8);
        runButton.setBounds(a.removeFromTop(28));
        peakRect = a.removeFromTop(22); a.removeFromTop(6);
        rmsRect  = a.removeFromTop(22); a.removeFromTop(6);
        peakLabel.setBounds(peakRect.removeFromLeft(46));
        rmsLabel.setBounds(rmsRect.removeFromLeft(46));
        warnLabel.setBounds(a.removeFromTop(22));
        exportButton.setBounds(a.removeFromTop(28));
        updateLabels();
    }

    void paint(juce::Graphics& g) override
    {
        drawMeter(g, peakRect, engine.getPeakDb());
        drawMeter(g, rmsRect,  engine.getRmsDb());
    }

    void updateLabels()
    {
        peakLabel.setText("Peak", juce::dontSendNotification);
        rmsLabel.setText("RMS", juce::dontSendNotification);
        juce::String w;
        if (engine.hasNan()) w += " NaN";
        if (engine.hasInf()) w += " Inf";
        if (engine.isSilent()) w += " silent";
        if (w.isEmpty()) w = "ok";
        warnLabel.setText("Status:" + w + "  (" + juce::String(engine.getPeakDb()) + " / " + juce::String(engine.getRmsDb()) + " dB)",
                          juce::dontSendNotification);
        warnLabel.setColour(juce::Label::textColourId, (engine.isSilent() || engine.hasNan() || engine.hasInf())
                            ? zoro::ui::col::warn : zoro::ui::col::ok);
    }

private:
    void drawMeter(juce::Graphics& g, juce::Rectangle<int> r, float db)
    {
        g.setColour(zoro::ui::col::grid); g.fillRoundedRectangle(r.toFloat(), 3.0f);
        const float frac = juce::jlimit(0.0f, 1.0f, (db + 60.0f) / 60.0f);
        auto fill = r.withWidth(static_cast<int>(r.getWidth() * frac));
        const juce::Colour c = db > -6.0f ? zoro::ui::col::bad
                              : db > -24.0f ? zoro::ui::col::warn : zoro::ui::col::ok;
        g.setColour(c); g.fillRoundedRectangle(fill.toFloat(), 3.0f);
        g.setColour(zoro::ui::col::border); g.drawRoundedRectangle(r.toFloat(), 3.0f, 1.0f);
    }

    DiagnosticEngine& engine;
    juce::TextButton runButton, exportButton;
    juce::Label peakLabel, rmsLabel, warnLabel;
    juce::Rectangle<int> peakRect, rmsRect;
};

//==============================================================================
struct ViewerCallbacks
{
    std::function<void()> onSaveState;
    std::function<void()> onLoadState;
    std::function<void()> onScreenshot;
    std::function<void()> onEvidence;
    std::function<void()> onRuntimeProof;
    std::function<void()> onFullAudit;
    std::function<void()> onBoxEditor;
    // v2.5 playback / analysis / recorder
    std::function<void()> onPlaybackStarting;
    std::function<void()> onOpenAnalyzer;
    std::function<void()> onToggleDrawer;
    bool hasDrawer = false;
    std::function<void()> onSaveReport;
    std::function<juce::Rectangle<int>(int)> onRecordRegion;
    std::function<juce::File(const juce::String&)> onRecordFile;
    // v3
    std::function<void()> onBorrowPlugin, onReturnPlugin;     // legacy tools drive the plugin directly
    std::function<void(const juce::String&)> onTrackSelected; // test track id (or file path) now playing
};

class AuditPanel : public juce::Component, public juce::Button::Listener
{
public:
    explicit AuditPanel(ViewerCallbacks& cb) : callbacks(cb)
    {
        title.setText("UNIFIED PLUGIN AUDIT", juce::dontSendNotification);
        title.setFont(juce::Font(juce::FontOptions(18.0f, juce::Font::bold)));
        title.setColour(juce::Label::textColourId, zoro::ui::col::accent);
        description.setText("Runs identity, parameter, state, DSP torture, box-layout, and visual proof gates.\nProduces JSON, HTML, screenshots, scorecard, and certification artifacts.", juce::dontSendNotification);
        description.setJustificationType(juce::Justification::topLeft);
        description.setColour(juce::Label::textColourId, zoro::ui::col::dim);
        description.setAccessible(true);
        run.setButtonText("RUN FULL AUDIT");
        run.setTitle("Run full plugin audit");
        run.setDescription("Create a complete evidence bundle for the loaded VST3");
        run.addListener(this);
        open.setButtonText("OPEN PROOF GALLERY"); open.addListener(this); open.setEnabled(false);
        historyButton.setButtonText("OPEN PLUGIN HISTORY"); historyButton.addListener(this); historyButton.setEnabled(false);
        boxEditorButton.setButtonText("OPEN BOX CONTRACT EDITOR"); boxEditorButton.addListener(this);
        status.setText("No audit run yet", juce::dontSendNotification);
        status.setColour(juce::Label::textColourId, zoro::ui::col::dim);
        addAndMakeVisible(title); addAndMakeVisible(description); addAndMakeVisible(run);
        addAndMakeVisible(open); addAndMakeVisible(historyButton); addAndMakeVisible(boxEditorButton); addAndMakeVisible(status);
    }
    void buttonClicked(juce::Button* button) override
    {
        if (button == &run) { status.setText("Audit running...", juce::dontSendNotification); if (callbacks.onFullAudit) callbacks.onFullAudit(); }
        else if (button == &open && report.existsAsFile()) report.startAsProcess();
        else if (button == &historyButton && history.existsAsFile()) history.startAsProcess();
        else if (button == &boxEditorButton && callbacks.onBoxEditor) callbacks.onBoxEditor();
    }
    void setResult(const juce::String& result, int score, const juce::File& reportFile, const juce::File& historyFile)
    {
        report = reportFile;
        history = historyFile;
        status.setText(result + "  " + juce::String(score) + "/100", juce::dontSendNotification);
        status.setColour(juce::Label::textColourId, result == "CERTIFIED" ? zoro::ui::col::ok
            : result.contains("FAIL") ? zoro::ui::col::bad : zoro::ui::col::warn);
        open.setEnabled(report.existsAsFile());
        historyButton.setEnabled(history.existsAsFile());
    }
    void resized() override
    {
        auto r = getLocalBounds().reduced(16);
        title.setBounds(r.removeFromTop(34));
        description.setBounds(r.removeFromTop(100));
        run.setBounds(r.removeFromTop(42));
        r.removeFromTop(8); open.setBounds(r.removeFromTop(34));
        r.removeFromTop(6); historyButton.setBounds(r.removeFromTop(34));
        r.removeFromTop(6); boxEditorButton.setBounds(r.removeFromTop(34));
        r.removeFromTop(8); status.setBounds(r.removeFromTop(30));
    }
private:
    ViewerCallbacks& callbacks;
    juce::Label title, description, status;
    juce::TextButton run, open, historyButton, boxEditorButton;
    juce::File report, history;
};

// Forward declarations (defined after VSTViewerApp).
class VSTViewerApp;
void launchRuntimeProof(VSTViewerApp& app, const juce::File& root, const juce::String& name, bool quitWhenDone);

class StatePanel  : public juce::Component,
                     public juce::Button::Listener,
                     public juce::ComboBox::Listener
{
public:
    StatePanel(juce::AudioProcessor& proc, ViewerCallbacks& cb)
        : processor(proc), callbacks(cb)
    {
        const int n = proc.getNumPrograms();
        for (int i = 0; i < n; ++i)
            presetCombo.addItem(proc.getProgramName(i), i + 1);
        if (n == 0) presetCombo.setEnabled(false);
        presetCombo.addListener(this);
        addAndMakeVisible(presetCombo);

        defaultBtn.setButtonText("Set Defaults"); defaultBtn.addListener(this); addAndMakeVisible(defaultBtn);
        bypassBtn.setButtonText("Toggle Bypass"); bypassBtn.addListener(this); addAndMakeVisible(bypassBtn);
        saveBtn.setButtonText("Save State...");   saveBtn.addListener(this);   addAndMakeVisible(saveBtn);
        loadBtn.setButtonText("Load State...");   loadBtn.addListener(this);   addAndMakeVisible(loadBtn);
        shotBtn.setButtonText("Screenshot");      shotBtn.addListener(this);   addAndMakeVisible(shotBtn);
        evidBtn.setButtonText("Capture Evidence");evidBtn.addListener(this);   addAndMakeVisible(evidBtn);
        proofBtn.setButtonText("Runtime Proof");  proofBtn.addListener(this);  addAndMakeVisible(proofBtn);
    }

    void buttonClicked(juce::Button* b) override
    {
        if (b == &defaultBtn)
        {
            for (auto* p : processor.getParameters())
                p->setValueNotifyingHost(p->getDefaultValue());
        }
        else if (b == &bypassBtn)
        {
            for (auto* p : processor.getParameters())
                if (isBypassParameter(p))
                {
                    p->setValueNotifyingHost(p->getValue() > 0.5f ? 0.0f : 1.0f);
                    break;
                }
        }
        else if (b == &saveBtn)  { if (callbacks.onSaveState)  callbacks.onSaveState(); }
        else if (b == &loadBtn)  { if (callbacks.onLoadState)  callbacks.onLoadState(); }
        else if (b == &shotBtn)   { if (callbacks.onScreenshot) callbacks.onScreenshot(); }
        else if (b == &evidBtn)   { if (callbacks.onEvidence)  callbacks.onEvidence(); }
        else if (b == &proofBtn)  { if (callbacks.onRuntimeProof) callbacks.onRuntimeProof(); }
    }

    void comboBoxChanged(juce::ComboBox*) override
    {
        processor.setCurrentProgram(presetCombo.getSelectedItemIndex());
    }

    void resized() override
    {
        auto a = getLocalBounds().reduced(8);
        presetCombo.setBounds(a.removeFromTop(26)); a.removeFromTop(6);
        defaultBtn.setBounds(a.removeFromTop(26)); a.removeFromTop(4);
        bypassBtn.setBounds(a.removeFromTop(26));  a.removeFromTop(4);
        saveBtn.setBounds(a.removeFromTop(26));    a.removeFromTop(4);
        loadBtn.setBounds(a.removeFromTop(26));    a.removeFromTop(4);
        shotBtn.setBounds(a.removeFromTop(26));    a.removeFromTop(4);
        evidBtn.setBounds(a.removeFromTop(26));    a.removeFromTop(4);
        proofBtn.setBounds(a.removeFromTop(26));
    }

private:
    juce::AudioProcessor& processor;
    ViewerCallbacks& callbacks;
    juce::ComboBox presetCombo;
    juce::TextButton defaultBtn, bypassBtn, saveBtn, loadBtn, shotBtn, evidBtn, proofBtn;
};

//==============================================================================
class HeaderBar final : public juce::Component, private juce::Timer
{
public:
    HeaderBar(zoro::PlaybackEngine& pe, const juce::String& name, const juce::String& subtitle,
              std::function<void()> dockToggle, std::function<void()> popOut, std::function<void()> libToggle = {})
        : engine(pe), title(name), sub(subtitle), hasLib(static_cast<bool>(libToggle))
    {
        if (libToggle)
        {
            addAndMakeVisible(libButton); libButton.setButtonText("LIBRARY");
            libButton.onClick = [libToggle]() { libToggle(); };
        }
        addAndMakeVisible(dockButton); dockButton.setButtonText("ANALYZER"); dockButton.setClickingTogglesState(true);
        dockButton.onClick = [this, dockToggle]() { if (dockToggle) dockToggle(); };
        addAndMakeVisible(popButton); popButton.setButtonText("POP OUT");
        popButton.onClick = [popOut]() { if (popOut) popOut(); };
        startTimerHz(10);
    }

    void setDockState(bool open) { dockButton.setToggleState(open, juce::dontSendNotification); }

    // v3: inside the shell the top bar already shows the live chips and the library button.
    void setInShell(bool inShell)
    {
        showChips = ! inShell;
        if (hasLib) libButton.setVisible(! inShell);
        resized(); repaint();
    }

    void resized() override
    {
        auto a = getLocalBounds().reduced(10, 8);
        popButton.setBounds(a.removeFromRight(80)); a.removeFromRight(6);
        dockButton.setBounds(a.removeFromRight(96));
        if (hasLib && libButton.isVisible()) { a.removeFromRight(6); libButton.setBounds(a.removeFromRight(84)); }
        chipsArea = a.removeFromRight(juce::jmin(a.getWidth() / 2, 420));
    }

    void paint(juce::Graphics& g) override
    {
        using namespace zoro::ui;
        g.fillAll(col::panel);
        g.setColour(col::border); g.fillRect(0, getHeight() - 1, getWidth(), 1);
        auto a = getLocalBounds().reduced(14, 0);
        auto left = a.withTrimmedRight(getWidth() - chipsArea.getX());
        g.setColour(col::text); g.setFont(uiFont(16.0f, true));
        g.drawText(title, left.getX(), 7, left.getWidth(), 22, juce::Justification::centredLeft, true);
        g.setColour(col::dim); g.setFont(monoFont(10.5f));
        g.drawText(sub, left.getX(), 30, left.getWidth(), 16, juce::Justification::centredLeft, true);

        // live chips
        if (! showChips) return;
        const auto s = engine.analysis.getSnapshot();
        const bool run = engine.isRunning();
        int x = chipsArea.getRight();
        auto chip = [&](const juce::String& l, const juce::String& v, juce::Colour c)
        {
            g.setFont(monoFont(11.0f));
            const int w = textWidth(g.getCurrentFont(), l + " " + v) + 18;
            x -= w + 6;
            auto r = juce::Rectangle<float>((float) x, (float) (getHeight() / 2 - 11), (float) w, 22.0f);
            g.setColour(c.withAlpha(0.14f)); g.fillRoundedRectangle(r, 11.0f);
            g.setColour(c.withAlpha(0.65f)); g.drawRoundedRectangle(r.reduced(0.5f), 11.0f, 1.0f);
            const int lw = textWidth(g.getCurrentFont(), l + " ");
            g.setColour(col::dim); g.drawText(l, r.withTrimmedLeft(9).toNearestInt(), juce::Justification::centredLeft);
            g.setColour(c); g.drawText(v, r.withTrimmedLeft(9.0f + lw).toNearestInt(), juce::Justification::centredLeft);
        };
        chip("CPU", juce::String(s.cpuAvgPct, 1) + "%", s.cpuAvgPct > 70 ? col::bad : s.cpuAvgPct > 40 ? col::warn : col::ok);
        chip("PK", zoro::formatDb(s.out.maxPeakDb), s.out.maxPeakDb > -0.1f ? col::bad : col::accent);
        chip("LUFS-S", zoro::formatDb(s.out.lufsS), col::accent);
        chip(run ? "AUDIO" : "AUDIO", run ? "LIVE" : "OFF", run ? col::ok : col::faint);
    }

private:
    void timerCallback() override { if (isShowing()) repaint(); }

    zoro::PlaybackEngine& engine;
    juce::String title, sub;
    juce::TextButton dockButton, popButton, libButton;
    bool hasLib = false, showChips = true;
    juce::Rectangle<int> chipsArea;
};

//==============================================================================
class MainComponent  : public juce::Component
{
public:
    static constexpr int kHeaderH = 52;
    static constexpr int kDockH = 340;

    MainComponent(juce::AudioProcessor& proc, juce::AudioProcessorEditor* editor,
                  const juce::String& name, const juce::String& version,
                  const juce::String& path, int ins, int outs, int presets,
                  int latency, double tail, ViewerCallbacks& cb, zoro::PlaybackEngine& session,
                  zoro::TestTrackLibrary* tracks = nullptr)
        : processor(proc), engine(proc), playback(session),
          header(playback, name,
                 (dynamic_cast<JsfxAdapterProcessor*>(&proc) != nullptr ? "JSFX  |  " : "VST3  |  ")
                   + juce::String(ins) + " in / " + juce::String(outs) + " out  |  "
                   + juce::String(countExposedParameters(proc)) + " params  |  latency " + juce::String(latency) + " smp",
                 [this]() { setDockOpen(! dockOpen, true); },
                 [&cb]() { if (cb.onOpenAnalyzer) cb.onOpenAnalyzer(); },
                 cb.hasDrawer ? std::function<void()>([&cb]() { if (cb.onToggleDrawer) cb.onToggleDrawer(); }) : std::function<void()>())
    {
        addAndMakeVisible(header);
        if (editor != nullptr)
        {
            editorComp.reset(editor);
            naturalEditorSize = { editor->getWidth(), editor->getHeight() };
            addAndMakeVisible(editor);
        }

        tabs.setTabBarDepth(34);
        tabs.addTab("Info",       zoro::ui::col::panel,
                    new InfoPanel(proc, name, version, path, ins, outs,
                                  countExposedParameters(proc), presets, latency, tail), true);
        tabs.addTab("Parameters", zoro::ui::col::panel, new ParameterPanel(proc), true);
        tabs.addTab("Diagnose",   zoro::ui::col::panel, new DiagnosticsPanel(engine), true);
        tabs.addTab("State",      zoro::ui::col::panel, new StatePanel(proc, cb), true);
        tabs.addTab("Audit",      zoro::ui::col::panel, new AuditPanel(cb), true);

        zoro::ui::PlaybackHooks hooks;
        hooks.beforeStart = [this, &cb]() { engine.stop(); if (cb.onPlaybackStarting) cb.onPlaybackStarting(); };
        hooks.openAnalyzer = [&cb]() { if (cb.onOpenAnalyzer) cb.onOpenAnalyzer(); };
        hooks.saveReport = [&cb]() { if (cb.onSaveReport) cb.onSaveReport(); };
        hooks.recordRegion = [&cb](int target) { return cb.onRecordRegion ? cb.onRecordRegion(target) : juce::Rectangle<int>(); };
        hooks.recordFile = [&cb](const juce::String& n) { return cb.onRecordFile ? cb.onRecordFile(n) : juce::File(); };
        hooks.tracks = tracks;
        hooks.onTrackSelected = [&cb](const juce::String& id) { if (cb.onTrackSelected) cb.onTrackSelected(id); };
        engine.onAcquire = [&cb]() { if (cb.onBorrowPlugin) cb.onBorrowPlugin(); };
        engine.onRelease = [&cb]() { if (cb.onReturnPlugin) cb.onReturnPlugin(); };
        tabs.addTab("Play", zoro::ui::col::panel, new zoro::ui::PlaybackPanel(playback, std::move(hooks), proc.acceptsMidi()), true);
        addAndMakeVisible(tabs);

        dock = std::make_unique<zoro::ui::AnalysisView>(playback.analysis);
        dock->setHeaderVisible(false);
        addChildComponent(*dock);
    }

    ~MainComponent() override { engine.stop(); dock = nullptr; }

    juce::Component* getTabContent(int index) const { return tabs.getTabContentComponent(index); }
    zoro::PlaybackEngine& getPlayback() { return playback; }
    juce::AudioProcessor& getProcessor() { return processor; }
    juce::AudioProcessorEditor* getPluginEditor() const { return editorComp.get(); }
    juce::Rectangle<int> getEditorScreenBounds() const { return editorComp != nullptr ? editorComp->getScreenBounds() : juce::Rectangle<int>(); }
    void showTab(int index) { tabs.setCurrentTabIndex(index); }
    void setInShell(bool inShell) { header.setInShell(inShell); }
    void showPlayTab() { showTab(5); }
    bool isDockOpen() const { return dockOpen; }

    void setDockOpen(bool open, bool resizeWindow)
    {
        if (open == dockOpen) return;
        dockOpen = open;
        dock->setVisible(open);
        header.setDockState(open);
        if (resizeWindow)
            if (auto* w = findParentComponentOfClass<juce::DocumentWindow>())
                w->setSize(w->getWidth(), w->getHeight() + (open ? kDockH : -kDockH));
        resized();
    }

    void paint(juce::Graphics& g) override { g.fillAll(zoro::ui::col::bg); }

    void resized() override
    {
        auto b = getLocalBounds();
        header.setBounds(b.removeFromTop(kHeaderH));
        const int panelW = juce::jmax(360, juce::jmin(460, getWidth() / 3));
        tabs.setBounds(b.removeFromRight(panelW));
        if (dockOpen) dock->setBounds(b.removeFromBottom(juce::jmin(kDockH, b.getHeight() / 2 + 60)));
        if (editorComp != nullptr) layoutEditor(b);
    }

private:
    juce::AudioProcessor& processor;
    DiagnosticEngine engine;
    zoro::PlaybackEngine& playback;  // v3: the app-level engine (outlives this component)
    HeaderBar header;
    std::unique_ptr<juce::AudioProcessorEditor> editorComp;
    juce::Point<int> naturalEditorSize;
    float editorScale = 1.0f;

    // v3: a fixed-size editor larger than the space is scaled down to fit (plugin content scaling),
    // because a native plugin window cannot be clipped: it would paint over the transport bar.
    void layoutEditor(juce::Rectangle<int> area)
    {
        auto* ed = editorComp.get();
        if (ed->isResizable()) { ed->setBounds(area); return; }
        if (naturalEditorSize.x > 0 && naturalEditorSize.y > 0)
        {
            const float want = juce::jlimit(0.4f, 1.0f, juce::jmin((float) area.getWidth() / (float) naturalEditorSize.x,
                                                                   (float) area.getHeight() / (float) naturalEditorSize.y));
            if (std::abs(want - editorScale) > 0.02f)
            {
                editorScale = want;
                ed->setScaleFactor(want);
            }
        }
        ed->setTopLeftPosition(area.getPosition());
    }
    juce::TabbedComponent tabs { juce::TabbedButtonBar::TabsAtTop };
    std::unique_ptr<zoro::ui::AnalysisView> dock;
    bool dockOpen = false;
};

//==============================================================================
// WorkshopComponent - the viewer shell: collapsible plugin drawer (left) + review area.
//==============================================================================
class WorkshopComponent  : public juce::Component
{
public:
    static constexpr int kDrawerW = 330;
    static constexpr int kStripW = 30;

    WorkshopComponent(PluginLibrary& lib, std::function<void(const PluginEntry&)> onOpen, bool startOpen)
        : drawer(lib, thumbCache, std::move(onOpen), getViewerLogoImage()), open(startOpen)
    {
        thumbCache.onChanged = [this] { drawer.thumbsChanged(); };
        addAndMakeVisible(drawer);
        drawer.setVisible(open);
        addAndMakeVisible(toggle);
        drawer.onHover = [this](const zoro::ui::HoverPreview& p)
        {
            if (! open) return;
            auto hp = p;
            hp.rowY = drawer.localPointToGlobal(juce::Point<int>(0, p.rowY)).y;   // screen coords: popup is a top-level window
            popup.show(hp, getScreenBounds().withTrimmedLeft(kDrawerW));
        };
        drawer.onHoverEnd = [this]() { popup.hide(); };
        toggle.setTooltip("Plugin library (Ctrl+P)");
        toggle.onClick = [this]() { setDrawerOpen(! open, true); };
        updateToggleText();
        reviewPlaceholder.setColour(juce::Label::textColourId, zoro::ui::col::dim);
        reviewPlaceholder.setJustificationType(juce::Justification::centred);
        reviewPlaceholder.setText("WORKSHOP\n\nPick a plugin from the library drawer to open it.\n\n"
                                  "+ Folder adds a folder of VST3s (it is scanned and remembered),\n"
                                  "Find VST3 folders adds the standard install locations,\n"
                                  "and the search box filters by name, vendor or folder.",
                                  juce::dontSendNotification);
        addAndMakeVisible(reviewPlaceholder);
        setWantsKeyboardFocus(true);
    }

    ~WorkshopComponent() override { thumbCache.onChanged = nullptr; }
    zoro::ui::PluginDrawer& getDrawer() { return drawer; }
    bool isDrawerOpen() const { return open; }
    void toggleDrawer() { setDrawerOpen(! open, true); }

    void setDrawerOpen(bool shouldOpen, bool resizeWindow)
    {
        if (shouldOpen == open) { if (open) drawer.focusSearch(); return; }
        open = shouldOpen;
        drawer.setVisible(open);
        updateToggleText();
        if (resizeWindow)
            if (auto* w = findParentComponentOfClass<juce::DocumentWindow>())
                w->setSize(w->getWidth() + (open ? kDrawerW - kStripW : kStripW - kDrawerW), w->getHeight());
        resized();
        if (open) drawer.focusSearch();
    }

    // The app calls this with the built review component (MainComponent) for a plugin.
    void setReviewComponent(std::unique_ptr<juce::Component> comp)
    {
        reviewComp = std::move(comp);
        if (reviewComp != nullptr)
        {
            reviewPlaceholder.setVisible(false);
            addAndMakeVisible(reviewComp.get());
        }
        else
        {
            reviewPlaceholder.setVisible(true);
        }
        resized();
    }

    bool keyPressed(const juce::KeyPress& k) override
    {
        if (k == juce::KeyPress('p', juce::ModifierKeys::commandModifier, 0) || k == juce::KeyPress('k', juce::ModifierKeys::commandModifier, 0))
        {
            setDrawerOpen(true, true); drawer.focusSearch(); return true;
        }
        return false;
    }

    void paint(juce::Graphics& g) override
    {
        g.fillAll(zoro::ui::col::bg);
        if (! open)
        {
            auto strip = getLocalBounds().removeFromLeft(kStripW);
            g.setColour(zoro::ui::col::panel); g.fillRect(strip);
            g.setColour(zoro::ui::col::border); g.fillRect(strip.getRight() - 1, 0, 1, getHeight());
            juce::Graphics::ScopedSaveState ss(g);
            g.addTransform(juce::AffineTransform::rotation(-juce::MathConstants<float>::halfPi, 15.0f, 60.0f));
            g.setColour(zoro::ui::col::dim); g.setFont(zoro::ui::uiFont(11.0f, true));
            g.drawText("PLUGIN LIBRARY", juce::Rectangle<int>(-85, 50, 200, 20), juce::Justification::centredLeft);
        }
    }

    void resized() override
    {
        auto b = getLocalBounds();
        if (open)
        {
            drawer.setBounds(b.removeFromLeft(kDrawerW));
            toggle.setBounds(kDrawerW - 40, 9, 28, 26);
        }
        else
        {
            b.removeFromLeft(kStripW);
            toggle.setBounds(1, 9, 28, 26);
        }
        reviewPlaceholder.setBounds(b);
        if (reviewComp != nullptr) reviewComp->setBounds(b);
    }

private:
    void updateToggleText() { toggle.setButtonText(open ? juce::String::fromUTF8("\xc2\xab") : juce::String::fromUTF8("\xc2\xbb")); }

    zoro::ThumbnailCache thumbCache;   // v3: the drawer takes a shared cache
    zoro::ui::PluginDrawer drawer;
    zoro::ui::PreviewPopup popup;
    juce::TextButton toggle;
    juce::Label reviewPlaceholder;
    std::unique_ptr<juce::Component> reviewComp;
    bool open = true;
};

//==============================================================================
class VSTViewerApp  : public juce::JUCEApplication
{
public:
    VSTViewerApp() {}
    bool thumbnailMode = false;

    const juce::String getApplicationName() override { return "Zoro VST Viewer 3"; }
    const juce::String getApplicationVersion() override { return "3.0.0"; }

    // v3: a crash writes a stack trace to %APPDATA%\ZoroVSTViewer3\crash-logs (and stderr).
    static void crashHandler(void*)
    {
        const auto trace = juce::SystemStats::getStackBacktrace();
        std::cerr << "VIEWER_CRASH\n" << trace << std::endl;
        const auto dir = zoro::appDataDir().getChildFile("crash-logs");
        dir.createDirectory();
        dir.getChildFile("crash-" + juce::Time::getCurrentTime().formatted("%Y%m%d-%H%M%S") + ".txt")
           .replaceWithText("Zoro VST Viewer 3 crash\n" + juce::SystemStats::getOperatingSystemName() + "\n\n" + trace);
    }

    void initialise(const juce::String&) override
    {
        juce::SystemStats::setApplicationCrashHandler(crashHandler);
        juce::LookAndFeel::setDefaultLookAndFeel(&proLaf);
        auto args = juce::JUCEApplication::getCommandLineParameterArray();
        juce::String vstPath;
        bool previewSignal = false;
        juce::String probeSignalNameArg = "pink";
        juce::String requestedState = "default";
        double exitAfterSecs = 0.0;
        bool showHelp = false;
        bool listParams = false;
        bool diagnose = false;
        bool noWindow = false;
        int descriptionIndex = 0;
        juce::String runtimeProofDir;
        juce::String fullAuditDir;
        juce::String isolatedAuditDir;
        juce::String layoutContractPath;
        juce::String validateLayoutContractPath;
        bool openBoxEditorRequested = false;
        juce::String boxEditorProofPath;
        juce::String renderContractEditorPath;
        juce::String screenshotPath;
        juce::String loadStatePath, saveStatePath;
        juce::String presetRequest;
        juce::StringArray setParamPairs;

        for (int i = 0; i < args.size(); ++i)
        {
            auto& arg = args[i];
            if (arg == "-h" || arg == "--help") showHelp = true;
            else if (arg.endsWithIgnoreCase(".vst3") || arg.endsWithIgnoreCase(".jsfx")) vstPath = arg;
            else if (arg == "--preview-signal" || arg == "--preview-signal=true") previewSignal = true;
            else if (arg == "--probe-signal" && i + 1 < args.size()) { probeSignalNameArg = args[++i]; previewSignal = true; }
            else if (arg.startsWith("--probe-signal=")) { probeSignalNameArg = arg.fromFirstOccurrenceOf("=", false, false); previewSignal = true; }
            else if (arg == "--state" && i + 1 < args.size()) requestedState = args[++i];
            else if (arg.startsWith("--state=")) requestedState = arg.fromFirstOccurrenceOf("=", false, false);
            else if (arg == "--exit-after" && i + 1 < args.size()) exitAfterSecs = args[++i].getDoubleValue();
            else if (arg.startsWith("--exit-after=")) exitAfterSecs = arg.fromFirstOccurrenceOf("=", false, false).getDoubleValue();
            else if (arg == "--json-report" && i + 1 < args.size()) jsonReportPath = args[++i];
            else if (arg.startsWith("--json-report=")) jsonReportPath = arg.fromFirstOccurrenceOf("=", false, false);
            else if (arg == "--load-state" && i + 1 < args.size()) loadStatePath = args[++i];
            else if (arg.startsWith("--load-state=")) loadStatePath = arg.fromFirstOccurrenceOf("=", false, false);
            else if (arg == "--save-state" && i + 1 < args.size()) saveStatePath = args[++i];
            else if (arg.startsWith("--save-state=")) saveStatePath = arg.fromFirstOccurrenceOf("=", false, false);
            else if (arg == "--preset" && i + 1 < args.size()) presetRequest = args[++i];
            else if (arg.startsWith("--preset=")) presetRequest = arg.fromFirstOccurrenceOf("=", false, false);
            else if (arg == "--list-params") listParams = true;
            else if (arg == "--diagnose") diagnose = true;
            else if (arg == "--no-window") noWindow = true;
            else if (arg == "--description-index" && i + 1 < args.size()) descriptionIndex = args[++i].getIntValue();
            else if (arg.startsWith("--description-index=")) descriptionIndex = arg.fromFirstOccurrenceOf("=", false, false).getIntValue();
            else if (arg == "--screenshot" && i + 1 < args.size()) screenshotPath = args[++i];
            else if (arg.startsWith("--screenshot=")) screenshotPath = arg.fromFirstOccurrenceOf("=", false, false);
            else if (arg.startsWith("--thumbnail=")) { screenshotPath = arg.fromFirstOccurrenceOf("=", false, false); thumbnailMode = true; }
            else if (arg == "--runtime-proof" && i + 1 < args.size()) runtimeProofDir = args[++i];
            else if (arg.startsWith("--runtime-proof=")) runtimeProofDir = arg.fromFirstOccurrenceOf("=", false, false);
            else if (arg == "--full-audit" && i + 1 < args.size()) fullAuditDir = args[++i];
            else if (arg.startsWith("--full-audit=")) fullAuditDir = arg.fromFirstOccurrenceOf("=", false, false);
            else if (arg == "--isolated-audit" && i + 1 < args.size()) isolatedAuditDir = args[++i];
            else if (arg.startsWith("--isolated-audit=")) isolatedAuditDir = arg.fromFirstOccurrenceOf("=", false, false);
            else if (arg == "--layout-contract" && i + 1 < args.size()) layoutContractPath = args[++i];
            else if (arg.startsWith("--layout-contract=")) layoutContractPath = arg.fromFirstOccurrenceOf("=", false, false);
            else if (arg == "--validate-layout-contract" && i + 1 < args.size()) validateLayoutContractPath = args[++i];
            else if (arg.startsWith("--validate-layout-contract=")) validateLayoutContractPath = arg.fromFirstOccurrenceOf("=", false, false);
            else if (arg == "--play-render" && i + 1 < args.size()) { playOpts.dir = args[++i]; playOpts.requested = true; }
            else if (arg.startsWith("--play-render=")) { playOpts.dir = arg.fromFirstOccurrenceOf("=", false, false); playOpts.requested = true; }
            else if (arg.startsWith("--play-signal=")) playOpts.signal = arg.fromFirstOccurrenceOf("=", false, false);
            else if (arg.startsWith("--play-file=")) playOpts.file = arg.fromFirstOccurrenceOf("=", false, false);
            else if (arg.startsWith("--play-seconds=")) playOpts.seconds = juce::jlimit(0.5, 3600.0, arg.fromFirstOccurrenceOf("=", false, false).getDoubleValue());
            else if (arg.startsWith("--play-sample-rate=")) playOpts.sampleRate = juce::jlimit(8000.0, 192000.0, arg.fromFirstOccurrenceOf("=", false, false).getDoubleValue());
            else if (arg.startsWith("--play-input-db=")) playOpts.inputDb = arg.fromFirstOccurrenceOf("=", false, false).getDoubleValue();
            else if (arg.startsWith("--play-output-db=")) playOpts.outputDb = arg.fromFirstOccurrenceOf("=", false, false).getDoubleValue();
            else if (arg.startsWith("--play-freq=")) playOpts.freq = arg.fromFirstOccurrenceOf("=", false, false).getDoubleValue();
            else if (arg == "--play-midi") playOpts.midi = true;
            else if (arg == "--play-midi-drums") { playOpts.midi = true; playOpts.midiKind = 1; }
            else if (arg.startsWith("--ui-snapshot=")) playOpts.uiSnapshot = arg.fromFirstOccurrenceOf("=", false, false);
            else if (arg.startsWith("--ui-tab=")) playOpts.uiTab = arg.fromFirstOccurrenceOf("=", false, false).getIntValue();
            else if (arg == "--ui-no-dock") playOpts.uiDock = false;
            else if (arg == "--control") controlPort = 47615;
            else if (arg.startsWith("--control=")) controlPort = arg.fromFirstOccurrenceOf("=", false, false).getIntValue();
            else if (arg == "--ui-drawer") playOpts.uiDrawer = true;
            else if (arg.startsWith("--ui-search=")) playOpts.uiSearch = arg.fromFirstOccurrenceOf("=", false, false);
            else if (arg.startsWith("--library-root=")) playOpts.libRoots.add(arg.fromFirstOccurrenceOf("=", false, false));
            else if (arg == "--box-editor") openBoxEditorRequested = true;
            else if (arg == "--box-editor-proof" && i + 1 < args.size()) { boxEditorProofPath = args[++i]; openBoxEditorRequested = true; }
            else if (arg.startsWith("--box-editor-proof=")) { boxEditorProofPath = arg.fromFirstOccurrenceOf("=", false, false); openBoxEditorRequested = true; }
            else if (arg == "--render-contract-editor" && i + 1 < args.size()) renderContractEditorPath = args[++i];
            else if (arg.startsWith("--render-contract-editor=")) renderContractEditorPath = arg.fromFirstOccurrenceOf("=", false, false);
            else if (arg == "--set-param" && i + 2 < args.size())
            {
                setParamPairs.add(args[i + 1]); setParamPairs.add(args[i + 2]); i += 2;
            }
        }

        if (fullAuditDir.isNotEmpty())
        {
            runtimeProofDir = fullAuditDir;
            pendingFullAuditRoot = juce::File(fullAuditDir);
        }
        requestedLayoutContractPath = layoutContractPath;

        if (validateLayoutContractPath.isNotEmpty())
        {
            const auto contract = zoro::BoxContract::load(juce::File(validateLayoutContractPath));
            const auto result = zoro::BoxAudit::run(contract, contract.width, contract.height);
            const auto status = auditStatus(result);
            std::cout << juce::JSON::toString(result, true) << "\n";
            setApplicationReturnValue(status.contains("FAIL") ? 2 : status.contains("MANUAL") ? 3 : 0);
            quit(); return;
        }
        if (renderContractEditorPath.isNotEmpty())
        {
            const auto contract = zoro::BoxContract::load(juce::File(layoutContractPath));
            if (contract.error.isNotEmpty()) { std::cerr << "BOX_EDITOR_RENDER_FAIL: " << contract.error << "\n"; setApplicationReturnValue(2); quit(); return; }
            juce::Image synthetic(juce::Image::RGB, contract.width, contract.height, true);
            { juce::Graphics g(synthetic); g.fillAll(juce::Colour(0xff10151d));
              g.setColour(juce::Colour(0xff1a2630)); for (int xValue = 0; xValue < contract.width; xValue += 32) g.drawVerticalLine(xValue, 0.0f, static_cast<float>(contract.height));
              for (int yValue = 0; yValue < contract.height; yValue += 32) g.drawHorizontalLine(yValue, 0.0f, static_cast<float>(contract.width));
              g.setColour(juce::Colours::cyan.withAlpha(0.7f)); g.setFont(28.0f); g.drawText("CONTRACT EDITOR PROOF CANVAS", synthetic.getBounds(), juce::Justification::centred); }
            zoro::BoxContractEditorComponent editor(contract, synthetic, {}); editor.setSize(1240, 820);
            const auto proof = editor.createComponentSnapshot(editor.getLocalBounds(), false);
            const juce::File output(renderContractEditorPath); output.getParentDirectory().createDirectory(); output.deleteFile();
            juce::FileOutputStream stream(output);
            const bool ok = proof.isValid() && stream.openedOk() && juce::PNGImageFormat().writeImageToStream(proof, stream);
            std::cout << (ok ? "BOX_EDITOR_RENDER: " : "BOX_EDITOR_RENDER_FAIL: ") << output.getFullPathName() << "\n";
            setApplicationReturnValue(ok ? 0 : 1); quit(); return;
        }

        if (isolatedAuditDir.isNotEmpty())
        {
            if (vstPath.isEmpty()) { std::cerr << "VIEWER_FAIL: --isolated-audit requires a VST3 path\n"; setApplicationReturnValue(1); quit(); return; }
            const juce::File root(isolatedAuditDir);
            root.createDirectory();
            juce::ChildProcess child;
            const auto executable = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getFullPathName();
            const auto command = "\"" + executable + "\" \"" + vstPath + "\" --description-index=" + juce::String(descriptionIndex)
                               + " --full-audit=\"" + isolatedAuditDir + "\""
                               + (layoutContractPath.isNotEmpty() ? " --layout-contract=\"" + layoutContractPath + "\"" : "");
            const bool started = child.start(command);
            const bool finished = started && child.waitForProcessToFinish(180000);
            if (started && !finished) child.kill();
            const int code = finished ? static_cast<int>(child.getExitCode()) : 124;
            auto isolation = std::make_unique<juce::DynamicObject>();
            isolation->setProperty("status", finished ? "PASS" : "FAIL");
            isolation->setProperty("worker_health", finished ? "PASS" : "FAIL");
            isolation->setProperty("started", started);
            isolation->setProperty("finished", finished);
            isolation->setProperty("exit_code", code);
            isolation->setProperty("timeout_ms", 180000);
            isolation->setProperty("plugin", vstPath.replace("\\", "/"));
            isolation->setProperty("note", finished ? "audit worker completed without crashing; exit code reflects audit gate status"
                                                      : "worker crashed, failed to start, or timed out");
            writeVarToFile(juce::var(isolation.release()), root.getChildFile("reports").getChildFile("isolation.json"));
            setApplicationReturnValue(code);
            quit(); return;
        }

        // Runtime proof must use a real, painted window. A nominally headless
        // request is promoted to an automated visible capture session.
        if (runtimeProofDir.isNotEmpty())
            noWindow = false;

        if (! thumbnailMode)
        {
            const auto imported = zoro::importLegacyDataOnce();
            if (imported.isNotEmpty()) std::cout << "IMPORTED_FROM_2.5: " << imported << "\n";
        }
        library.load();

        if (vstPath.isEmpty() && !showHelp)
        {
            ensureSession(true);
            // No plugin given — open the shell with the library drawer open.
            workshop = makeShell(true);
            callbacks.hasDrawer = true;
            mainWindow = std::make_unique<ViewerMainWindow>(
                "Zoro VST Viewer 3 — Workshop", juce::Colour(0xff080c12), juce::DocumentWindow::allButtons);
            mainWindow->setUsingNativeTitleBar(true);
            mainWindow->setIcon(getViewerLogoImage());
            mainWindow->setContentNonOwned(workshop.get(), false);
            juce::MessageManager::callAsync([w = juce::Component::SafePointer<zoro::ui::Shell>(workshop.get())] { if (w != nullptr) w->restoreLayout(); });
            mainWindow->setResizable(true, false);
            mainWindow->setResizeLimits(900, 560, 10000, 10000);
            {
                auto area = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()->userArea;
                mainWindow->centreWithSize(juce::jmin(1480, area.getWidth() - 40), juce::jmin(900, area.getHeight() - 40));
            }
            mainWindow->setVisible(true);
            startControlServer();
            std::cout << "WORKSHOP: library loaded with " << library.entries().size() << " plugin(s)\n";
            std::cout << "READY\n"; std::cout.flush();
            return;
        }

        if (showHelp || vstPath.isEmpty())
        {
            std::cout << "Usage: ZoroVSTViewer.exe <path/to/plugin.vst3|effect.jsfx>\n"
                         "  (GUI) Launches the live audit workbench: parameter inspector,\n"
                         "       live audio diagnosis, preset/state management, evidence export.\n"
                         "  --preview-signal   Feed a test signal so meters/analyzers respond\n"
                         "  --probe-signal <tone|pink|sweep|impulse|mixed>  Diagnostic probe (default pink).\n"
                         "                      pink lights the whole spectrum, sweep proves freq-dependent DSP,\n"
                         "                      impulse exposes latency/DC/ringing, mixed is the stress case.\n"
                         "  --state <name>     default | bypass-on | bypass-off | <preset>\n"
                         "  --preset <i|name>  Select a factory preset\n"
                         "  --set-param <i> <v>  Set param i to normalized v (repeatable)\n"
                         "  --load-state/--save-state <path>  Full plugin state I/O\n"
                         "  --diagnose         Run a headless audio/structural diagnosis\n"
                         "  --no-window        Headless (no GUI); pair with --diagnose\n"
            "  --screenshot <p>   Snapshot the plugin's editor canvas to PNG <p> (live window)\n"
                         "  --list-params      Print the parameter index/value map\n"
                         "  --ui-snapshot=<png>  Headless: render the whole viewer UI (after a --play render) to PNG;\n"
                         "                       --ui-tab=0..5 (Info,Parameters,Diagnose,State,Audit,Play) --ui-no-dock\n"
                         "  --control[=port]   Start the local JSON control port on 127.0.0.1 (default 47615) for the viewer MCP adapter\n"
                         "  --ui-drawer [--ui-search=<text>] [--library-root=<dir>]  Include the plugin drawer in the snapshot\n"
                         "  --play-render=<dir>  Headless playback render + analysis report (JSON + PNG);\n"
                         "                       with --no-window. Options: --play-signal=sine|sweep|pink|white|\n"
                         "                       impulse|drums|mixed  --play-file=<audio>  --play-seconds=N\n"
                         "                       --play-input-db=-18  --play-freq=1000  --play-midi\n"
                         "                       --play-sample-rate=48000. Exit code 1 if a FAIL finding is raised.\n"
                         "  --exit-after <s>   Auto-quit after N seconds\n"
                         "  --json-report <p>  Write a JSON report\n"
                         "  --full-audit <dir> Run identity, parameters, state, DSP, layout-combo, and visual proof\n"
                         "  --isolated-audit <dir> Run the full audit in a crash-isolated worker process\n"
                         "  --description-index <i> Select one processor when a VST3 bundle exposes multiple descriptions\n"
                         "  --layout-contract <json> Use and persist a named five-layer box contract\n"
                         "  --validate-layout-contract <json> Validate a contract without loading a VST3\n"
                         "  --box-editor       Open the visual contract editor after loading the plugin\n"
                         "  --box-editor-proof <png> Render contract-editor UI proof and exit\n"
                         "  --render-contract-editor <png> Render editor from --layout-contract without a VST3\n"
                         "  -h, --help\n";
            quit();
            return;
        }

        pluginPath = vstPath;
        pluginDir = juce::File(vstPath).getParentDirectory();

        if (juce::File(vstPath).hasFileExtension(".jsfx"))
        {
            auto jsfx = createJsfxAdapter(juce::File(vstPath));
            if (jsfx == nullptr)
            {
                std::cerr << "VIEWER_FAIL: Could not create JSFX adapter for " << vstPath << "\n";
                setApplicationReturnValue(1); quit(); return;
            }
            instance = std::move(jsfx);
            auto* adapter = dynamic_cast<JsfxAdapterProcessor*>(instance.get());
            pluginName = adapter != nullptr ? adapter->getName() : juce::File(vstPath).getFileNameWithoutExtension();
            pluginVersion = "JSFX via YSFX";
            descriptionNames.clear(); descriptionNames.add("JSFX source");
            selectedDescriptionIndex = 0; lastDescriptionCount = 1;
            if (adapter != nullptr)
            {
                std::cout << "JSFX compatibility: " << adapter->getCompatibilitySummary() << "\n";
                const auto messages = adapter->getRuntimeMessages();
                if (messages.isNotEmpty()) std::cout << "YSFX: " << messages.replace("\n", " | ") << "\n";
                if (!adapter->isCompiled())
                {
                    std::cerr << "VIEWER_FAIL: YSFX could not compile " << vstPath << "\n";
                    setApplicationReturnValue(1); quit(); return;
                }
            }
            std::cout << "Plugin: " << pluginName << " (JSFX)\n";
        }
        else
        {
            juce::VST3PluginFormat format;
            juce::OwnedArray<juce::PluginDescription> descs;
            format.findAllTypesForFile(descs, vstPath);
            lastDescriptionCount = descs.size();
            if (descs.isEmpty())
            {
                std::cerr << "VIEWER_FAIL: No VST3 plugin found in " << vstPath << "\n";
                setApplicationReturnValue(1); quit(); return;
            }

            if (descriptionIndex < 0 || descriptionIndex >= descs.size())
            {
                std::cerr << "VIEWER_FAIL: description index " << descriptionIndex << " out of range (0.." << (descs.size() - 1) << ")\n";
                setApplicationReturnValue(1); quit(); return;
            }
            descriptionNames.clear(); for (auto* d : descs) descriptionNames.add(d->name);
            auto* selectedDescription = descs[descriptionIndex];
            selectedDescriptionIndex = descriptionIndex;

            pluginName = selectedDescription->name;
            pluginVersion = selectedDescription->version;
            std::cout << "Plugin: " << pluginName << "\n";

            instance = format.createInstanceFromDescription(*selectedDescription, 44100.0, 512);
            if (instance == nullptr)
            {
                const int layouts[][2] = { { 2, 2 }, { 0, 2 }, { 2, 0 }, { 1, 2 }, { 0, 1 },
                                           { 1, 1 }, { 2, 1 }, { 1, 0 }, { 2, 2 } };
                for (const auto& lay : layouts)
                {
                    auto d = *selectedDescription;
                    d.numInputChannels  = lay[0];
                    d.numOutputChannels = lay[1];
                    instance = format.createInstanceFromDescription(d, 44100.0, 512);
                    if (instance != nullptr) break;
                }
            }
            if (instance == nullptr)
            {
                std::cerr << "VIEWER_FAIL: Failed to create instance from " << vstPath << "\n"
                          << "  (desc requests " << selectedDescription->numInputChannels << " in / "
                          << selectedDescription->numOutputChannels << " out; plugin may need a different bus layout)\n";
                setApplicationReturnValue(1); quit(); return;
            }
        }

        exitState = requestedState.toStdString();
        previewWasActive = previewSignal;
        instance->prepareToPlay(44100.0, 512);

        if (loadStatePath.isNotEmpty() && !loadPluginState(loadStatePath))
            std::cerr << "VIEWER_WARN: Could not load state from " << loadStatePath << "\n";

        applyState(requestedState, presetRequest);
        applySetParamPairs(setParamPairs);

        if (listParams)
            listParameters();

        bool editorOpened = false;
        int editorW = 0, editorH = 0;
        auto* editor = instance->createEditorIfNeeded();
        if (editor != nullptr)
        {
            editorOpened = true;
            editorW = editor->getWidth();
            editorH = editor->getHeight();
            if (noWindow && screenshotPath.isEmpty())
            {
                if (runtimeProofDir.isEmpty())
                {
                    delete editor; editor = nullptr;
                }
                else
                {
                    editorPtr = editor; // keep so the proof can screenshot it
                }
            }
            else
            {
                editorPtr = editor;
            }
        }
        else if (!noWindow)
        {
            std::cerr << "VIEWER_FAIL: No editor available for " << pluginName << "\n";
            setApplicationReturnValue(1); quit(); return;
        }

        lastEditorOpened = editorOpened; lastEditorW = editorW; lastEditorH = editorH;

        if (diagnose || noWindow)
            lastDiagnostics = buildDiagnosisVar(editorOpened, editorW, editorH);

        if (noWindow)
        {
            if (saveStatePath.isNotEmpty() && !savePluginState(saveStatePath))
            {
                std::cerr << "VIEWER_FAIL: Could not save state to " << saveStatePath << "\n";
                setApplicationReturnValue(1);
            }
            if (jsonReportPath.isNotEmpty()) writeJsonReport(jsonReportPath);
            printDiagnosis();
            if (playOpts.requested) runPlayRender();
            if (playOpts.uiSnapshot.isNotEmpty()) runUiSnapshot();
            std::cout << "READY\n"; std::cout.flush();

            if (runtimeProofDir.isNotEmpty())
            {
                launchRuntimeProof(*this, juce::File(runtimeProofDir), pluginName, true);
                return; // controller quits the app when the proof finishes
            }
            quit(); return;
        }

        const bool interactiveShell = ! noWindow && screenshotPath.isEmpty() && runtimeProofDir.isEmpty()
                                    && ! openBoxEditorRequested && exitAfterSecs <= 0.0;
        callbacks.hasDrawer = interactiveShell;
        callbacks.hasDrawer = true;
        wirePlaybackCallbacks();
        callbacks.onSaveState  = [this]() { saveStateInteractive(); };
        callbacks.onLoadState  = [this]() { loadStateInteractive(); };
        callbacks.onScreenshot = [this]() { screenshotEditor(); };
        callbacks.onEvidence   = [this]() { captureEvidence(); };
        callbacks.onRuntimeProof = [this]()
        {
            juce::FileChooser fc("Choose runtime proof output folder", defaultProofRoot(), "*");
            if (!fc.browseForDirectory()) return;
            auto root = fc.getResult();
            root.createDirectory();
            launchRuntimeProof(*this, root, pluginName, false);
        };
        callbacks.onFullAudit = [this]() { chooseFullAuditInteractive(); };
        callbacks.onBoxEditor = [this]() { openBoxContractEditor(); };

        // v3: interactive sessions run the plugin inside the app-level chain; automated capture
        // modes keep driving it directly, exactly as v2.5 did.
        ensureSession(interactiveShell);
        if (interactiveShell) putInstanceInChain();

        mainComponent = std::make_unique<MainComponent>(
            *instance, editor, pluginName, pluginVersion, pluginPath,
            instance->getMainBusNumInputChannels(), instance->getMainBusNumOutputChannels(),
            instance->getNumPrograms(), instance->getLatencySamples(),
            static_cast<double>(instance->getTailLengthSeconds()), callbacks, *session, &tracks);
        activeMainComponent = mainComponent.get();
        if (interactiveShell) mainComponent->setInShell(true);

        auto* diagPanel = dynamic_cast<DiagnosticsPanel*>(mainComponent->getTabContent(2));
        if (diagPanel != nullptr)
            diagPanel->onExport = [this]() { exportReportInteractive(); };

        if (previewSignal)
        {
            const auto probeMode = parseProbeSignal(probeSignalNameArg);
            std::cout << "Preview signal: ON (" << probeSignalName(probeMode) << ", stereo, 30fps)\n";
            signalTimer = std::make_unique<SignalTimer>(*instance, 512, probeMode, 0x5EED);
            signalTimer->startTimerHz(30);
        }

        mainWindow = std::make_unique<ViewerMainWindow>(
            pluginName, juce::Colour(0xff080c12), juce::DocumentWindow::allButtons);
        mainWindow->setUsingNativeTitleBar(true);
        mainWindow->setIcon(getViewerLogoImage());
        const int winH = juce::jmax(editorH, 600) + MainComponent::kHeaderH;
        if (interactiveShell)
        {
            // Interactive session: host the plugin inside the shell so the library drawer is available.
            workshop = makeShell(false);
            workshop->setCurrentPlugin(pluginPath);
            workshop->setReviewComponent(std::unique_ptr<juce::Component>(mainComponent.release()));
            workshop->setPresetTarget(instance.get(), pluginName, pluginPath);
            mainWindow->setContentNonOwned(workshop.get(), false);
            juce::MessageManager::callAsync([w = juce::Component::SafePointer<zoro::ui::Shell>(workshop.get())] { if (w != nullptr) w->restoreLayout(); });
            mainWindow->setResizable(true, false);
            mainWindow->setResizeLimits(900, 560, 10000, 10000);
            mainWindow->centreWithSize(juce::jmax(editorW, 900) + 460 + zoro::ui::Shell::kStripW,
                                       winH + zoro::ui::TopBar::kHeight + zoro::ui::TransportBar::kHeight);
        }
        else
        {
            mainWindow->setContentOwned(mainComponent.release(), true);
            mainWindow->setResizable(true, false);
            mainWindow->centreWithSize(juce::jmax(editorW, 900) + 460, winH);
        }
        if (thumbnailMode)
        {
            mainWindow->setTopLeftPosition(-20000, -20000);
           #if JUCE_WINDOWS
            // Background preview capture: never activate, never take focus, no taskbar button.
            if (auto* peer = mainWindow->getPeer())
                if (auto hwnd = static_cast<HWND>(peer->getNativeHandle()))
                    SetWindowLongPtr(hwnd, GWL_EXSTYLE, GetWindowLongPtr(hwnd, GWL_EXSTYLE) | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW);
           #endif
        }
        mainWindow->setVisible(true);
        startControlServer();

        if (openBoxEditorRequested)
            juce::Timer::callAfterDelay(900, [this, proofPath = boxEditorProofPath]()
            {
                openBoxContractEditor();
                if (proofPath.isNotEmpty())
                    juce::Timer::callAfterDelay(1000, [this, proofPath]()
                    {
                        bool ok = false;
                        if (boxEditorWindow != nullptr)
                        {
                            if (auto* sourceEditor = dynamic_cast<zoro::BoxContractEditorComponent*>(boxEditorWindow->getContentComponent()))
                            {
                                zoro::BoxContractEditorComponent proofEditor(sourceEditor->getContract(), sourceEditor->getScreenshot(), {});
                                proofEditor.setSize(1240, 820);
                                const auto image = proofEditor.createComponentSnapshot(proofEditor.getLocalBounds(), false);
                                const juce::File proofFile(proofPath); proofFile.getParentDirectory().createDirectory(); proofFile.deleteFile();
                                juce::FileOutputStream stream(proofFile);
                                ok = sourceEditor->getScreenshot().isValid() && !sourceEditor->getContract().boxes.isEmpty()
                                    && imageHasVisualContent(image) && stream.openedOk() && juce::PNGImageFormat().writeImageToStream(image, stream);
                            }
                        }
                        std::cout << (ok ? "BOX_EDITOR_PROOF: " : "BOX_EDITOR_PROOF_FAILED: ") << proofPath << "\n";
                        if (!ok) setApplicationReturnValue(1);
                        quit();
                    });
            });

        if (runtimeProofDir.isNotEmpty())
            launchRuntimeProof(*this, juce::File(runtimeProofDir), pluginName, true);

        if (screenshotPath.isNotEmpty())
        {
            // Live-canvas snapshot: let the window actually paint, then save
            // the editor's canvas to PNG and quit. Uses the visible-window
            // compositing path (createComponentSnapshot on a real peer).
            // Complex JUCE editors can finish their first child paints after
            // the host window itself becomes visible. Give meters, graphs,
            // custom panels, and native-backed children a full settle window
            // before the proof frame is captured.
            //
            // The capture chain is 1600 + 300 + 600*3 = 3700ms. An --exit-after
            // shorter than that used to arm the exit timer at the same time as
            // this chain, so the app quit mid-capture and wrote NOTHING with no
            // error. The screenshot path now owns its lifetime: it quits itself
            // when it is done, and a user-supplied --exit-after is only honoured
            // if it is LONGER than the capture needs (a safety net, not a race).
            if (exitAfterSecs > 0.0 && exitAfterSecs < 5.0)
                std::cout << "VIEWER_NOTE: --exit-after " << exitAfterSecs
                          << "s is too short for the capture chain (~3.7s); ignoring it.\n";

            juce::Timer::callAfterDelay(1600, [this, shotPath = screenshotPath]()
            {
                captureCommandLineScreenshot(shotPath, 0);
            });
        }

        if (jsonReportPath.isNotEmpty())
            writeJsonReport(jsonReportPath);

        if (saveStatePath.isNotEmpty() && !savePluginState(saveStatePath))
            std::cerr << "VIEWER_WARN: Could not save state to " << saveStatePath << "\n";

        if (diagnose)
            printDiagnosis();

        if (exitAfterSecs > 0.0)
        {
            // A pending --screenshot owns its own lifetime (it quits when the
            // capture chain finishes), so a short --exit-after would only race
            // it and produce a silent zero-byte failure. Treat the exit as a
            // safety net: arm it only when it is genuinely longer than the work.
            const bool screenshotOwnsExit = screenshotPath.isNotEmpty();
            const bool exitIsSafetyNet = screenshotOwnsExit && exitAfterSecs < 5.0;

            if (! exitIsSafetyNet)
            {
                exitTimer = std::make_unique<ExitTimer>(*this, exitAfterSecs);
                std::cout << "Auto-exit: " << exitAfterSecs << "s\n";
            }
        }

        std::cout << "READY\n"; std::cout.flush();
    }

    // Load a plugin from the library and show it in the workshop's review area.
    void openInWorkshop(const PluginEntry& entry)
    {
        // Tear down the previous plugin: UI (and its editor) first, then take it out of the chain.
        // The session engine, the test track and the transport keep running throughout.
        ensureSession(true);
        signalTimer = nullptr;
        activeMainComponent = nullptr;
        if (workshop != nullptr)
            { workshop->setPresetTarget(nullptr, {}, {}); workshop->setReviewComponent(nullptr); }
        editorPtr = nullptr;
        mainComponent = nullptr;
        takeInstanceOutOfChain();
        if (instance != nullptr)
        {
            instance->releaseResources();
            instance = nullptr;
        }

        pluginPath = entry.path;
        pluginDir = juce::File(entry.path).getParentDirectory();
        selectedDescriptionIndex = 0;
        if (juce::File(entry.path).hasFileExtension(".jsfx"))
        {
            instance = createJsfxAdapter(juce::File(entry.path));
            lastDescriptionCount = 1;
            descriptionNames.clear(); descriptionNames.add("JSFX source");
            auto* adapter = dynamic_cast<JsfxAdapterProcessor*>(instance.get());
            if (adapter == nullptr || !adapter->isCompiled())
            {
                std::cerr << "WORKSHOP: JSFX load/compile failed for " << entry.path << "\n";
                instance = nullptr;
                return;
            }
            pluginName = adapter->getName();
            pluginVersion = "JSFX via YSFX";
            std::cout << "JSFX compatibility: " << adapter->getCompatibilitySummary() << "\n";
        }
        else
        {
            juce::VST3PluginFormat format;
            juce::OwnedArray<juce::PluginDescription> descs;
            format.findAllTypesForFile(descs, entry.path);
            lastDescriptionCount = descs.size();
            descriptionNames.clear(); for (auto* d : descs) descriptionNames.add(d->name);
            if (descs.isEmpty())
            {
                std::cerr << "WORKSHOP: could not load " << entry.path << "\n";
                return;
            }
            pluginName = descs[0]->name;
            pluginVersion = descs[0]->version;
            instance = format.createInstanceFromDescription(*descs[0], 44100.0, 512);
            if (instance == nullptr)
            {
                const int layouts[][2] = { { 2, 2 }, { 0, 2 }, { 2, 0 }, { 1, 2 }, { 0, 1 }, { 1, 1 }, { 2, 1 }, { 1, 0 } };
                for (const auto& lay : layouts)
                {
                    auto d = *descs[0];
                    d.numInputChannels = lay[0]; d.numOutputChannels = lay[1];
                    instance = format.createInstanceFromDescription(d, 44100.0, 512);
                    if (instance != nullptr) break;
                }
            }
            if (instance == nullptr) { std::cerr << "WORKSHOP: failed to instantiate\n"; return; }
        }
        if (mainWindow != nullptr) mainWindow->setName("Zoro VST Viewer 3 - " + pluginName);
        std::cout << "WORKSHOP: opening " << pluginName << (juce::File(entry.path).hasFileExtension(".jsfx") ? " (JSFX)" : "") << "\n";
        instance->prepareToPlay(44100.0, 512);

        auto* editor = instance->createEditorIfNeeded();
        if (editor != nullptr) editorPtr = editor;

        putInstanceInChain();
        session->analysis.reset();   // fresh statistics for the new plugin; the song keeps playing
        library.recordOpened(pluginPath);

        wirePlaybackCallbacks();
        callbacks.onSaveState  = [this]() { saveStateInteractive(); };
        callbacks.onLoadState  = [this]() { loadStateInteractive(); };
        callbacks.onScreenshot = [this]() { screenshotEditor(); };
        callbacks.onEvidence   = [this]() { captureEvidence(); };
        callbacks.onRuntimeProof = [this]()
        {
            juce::FileChooser fc("Choose runtime proof output folder", defaultProofRoot(), "*");
            if (!fc.browseForDirectory()) return;
            auto root = fc.getResult(); root.createDirectory();
            launchRuntimeProof(*this, root, pluginName, false);
        };
        callbacks.onFullAudit = [this]() { chooseFullAuditInteractive(); };
        callbacks.onBoxEditor = [this]() { openBoxContractEditor(); };

        mainComponent = std::make_unique<MainComponent>(
            *instance, editor, pluginName, pluginVersion, pluginPath,
            instance->getMainBusNumInputChannels(), instance->getMainBusNumOutputChannels(),
            instance->getNumPrograms(), instance->getLatencySamples(),
            static_cast<double>(instance->getTailLengthSeconds()), callbacks, *session, &tracks);
        activeMainComponent = mainComponent.get();
        if (workshop != nullptr) mainComponent->setInShell(true);
        auto* diagPanel = dynamic_cast<DiagnosticsPanel*>(mainComponent->getTabContent(2));
        if (diagPanel != nullptr) diagPanel->onExport = [this]() { exportReportInteractive(); };

        if (workshop != nullptr)
        {
            workshop->setReviewComponent(std::unique_ptr<juce::Component>(mainComponent.release()));
            workshop->setPresetTarget(instance.get(), pluginName, pluginPath);
            workshop->setCurrentPlugin(pluginPath);
            workshop->setSection(zoro::ui::Section::studio);
        }
        fitWindowToEditor(editor);
    }

    // ── v2.5 playback / analysis / recorder wiring ──────────────────────────
    void wirePlaybackCallbacks()
    {
        callbacks.onPlaybackStarting = [this]() { signalTimer = nullptr; };
        callbacks.onBorrowPlugin = [this]() { borrowPluginForTools(); };
        callbacks.onReturnPlugin = [this]() { returnPluginFromTools(); };
        callbacks.onTrackSelected = [this](const juce::String& key) { currentTrackKey = key; };
        callbacks.onOpenAnalyzer = [this]() { openAnalyzerWindow(); };
        callbacks.onToggleDrawer = [this]() { if (workshop != nullptr) workshop->toggleDrawer(); };
        callbacks.onSaveReport = [this]() { savePlaybackReportInteractive(); };
        callbacks.onRecordRegion = [this](int target) -> juce::Rectangle<int>
        {
            if (target == 2)
            {
                openAnalyzerWindow();
                if (analysisWindow != nullptr && analysisWindow->getContentComponent() != nullptr)
                    return analysisWindow->getContentComponent()->getScreenBounds();
            }
            if (target == 1 && activeMainComponent != nullptr)
            {
                const auto r = activeMainComponent->getEditorScreenBounds();
                if (! r.isEmpty()) return r;
            }
            if (mainWindow != nullptr && mainWindow->getContentComponent() != nullptr)
                return mainWindow->getContentComponent()->getScreenBounds();
            if (activeMainComponent != nullptr) return activeMainComponent->getTopLevelComponent()->getScreenBounds();
            return {};
        };
        callbacks.onRecordFile = [this](const juce::String& stem) -> juce::File
        {
            const auto dir = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory)
                                 .getChildFile("Zoro VST Viewer 3").getChildFile("recordings");
            return dir.getChildFile(juce::File::createLegalFileName(pluginName) + "-" + stem + "-"
                                    + juce::Time::getCurrentTime().formatted("%Y%m%d-%H%M%S") + ".mp4");
        };
    }

    // ── v2.6 control port (MCP adapter) ────────────────────────────────────
    void startControlServer()
    {
        if (controlPort <= 0 || controlServer != nullptr) return;
        controlServer = std::make_unique<zoro::ControlServer>(controlPort,
            [this](const juce::String& c, const juce::var& a, juce::String& e) { return handleControl(c, a, e); });
        if (controlServer->start()) std::cout << "CONTROL_PORT: " << controlPort << "\n";
        else { std::cerr << "CONTROL_PORT_FAILED: " << controlPort << "\n"; controlServer = nullptr; }
        std::cout.flush();
    }

    zoro::ui::PlaybackPanel* playPanel() const
    {
        return activeMainComponent != nullptr ? dynamic_cast<zoro::ui::PlaybackPanel*>(activeMainComponent->getTabContent(5)) : nullptr;
    }

    static juce::var obj(std::initializer_list<std::pair<const char*, juce::var>> kv)
    {
        auto* o = new juce::DynamicObject();
        for (auto& p : kv) o->setProperty(p.first, p.second);
        return juce::var(o);
    }

    juce::Image grabWindow(juce::DocumentWindow* window = nullptr, bool fast = false)
    {
        if (window == nullptr) window = mainWindow.get();
        if (window == nullptr) return {};
       #if JUCE_WINDOWS
        if (auto* peer = window->getPeer())
            if (auto hwnd = static_cast<HWND>(peer->getNativeHandle()))
            {
                RECT rc{}; GetClientRect(hwnd, &rc);
                const int w = rc.right - rc.left, h = rc.bottom - rc.top;
                if (w > 0 && h > 0)
                {
                    HDC screen = GetDC(nullptr); HDC mem = CreateCompatibleDC(screen);
                    HBITMAP bmp = CreateCompatibleBitmap(screen, w, h);
                    auto old = SelectObject(mem, bmp);
                    const BOOL ok = PrintWindow(hwnd, mem, 1 /*PW_CLIENTONLY*/ | 2 /*PW_RENDERFULLCONTENT*/);
                    juce::Image img(juce::Image::ARGB, w, h, true);
                    if (ok)
                    {
                        BITMAPINFO bi{}; bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER); bi.bmiHeader.biWidth = w;
                        bi.bmiHeader.biHeight = -h; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
                        juce::Image::BitmapData bd(img, juce::Image::BitmapData::writeOnly);
                        GetDIBits(mem, bmp, 0, (UINT) h, bd.data, &bi, DIB_RGB_COLORS);
                        if (! fast)
                            for (int y = 0; y < h; ++y)
                                for (int x = 0; x < w; ++x) { auto c = bd.getPixelColour(x, y); bd.setPixelColour(x, y, c.withAlpha(1.0f)); }
                    }
                    SelectObject(mem, old); DeleteObject(bmp); DeleteDC(mem); ReleaseDC(nullptr, screen);
                    if (ok && (fast || imageHasVisualContent(img))) return img;
                }
            }
       #endif
        if (auto* c = window->getContentComponent())
            return c->createComponentSnapshot(c->getLocalBounds(), true, 1.0f);
        return {};
    }

    // Fast grab of one native child window (the plugin editor): PrintWindow renders it even when other windows cover it.
    juce::Image grabChild(HWND hwnd, UINT flags = 3)
    {
        RECT rc{}; GetClientRect(hwnd, &rc);
        const int w = rc.right - rc.left, h = rc.bottom - rc.top;
        if (w <= 0 || h <= 0) return {};
        HDC screen = GetDC(nullptr); HDC mem = CreateCompatibleDC(screen);
        HBITMAP bmp = CreateCompatibleBitmap(screen, w, h);
        auto old = SelectObject(mem, bmp);
        BOOL ok;
        if (flags == 0) { HDC wd = GetDC(hwnd); ok = BitBlt(mem, 0, 0, w, h, wd, 0, 0, SRCCOPY | CAPTUREBLT); ReleaseDC(hwnd, wd); }   // 0 = plain copy of the window DC (fast, needs the window to be visible)
        else ok = PrintWindow(hwnd, mem, flags);
        juce::Image img(juce::Image::ARGB, w, h, false);
        if (ok)
        {
            BITMAPINFO bi{}; bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER); bi.bmiHeader.biWidth = w;
            bi.bmiHeader.biHeight = -h; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
            juce::Image::BitmapData bd(img, juce::Image::BitmapData::writeOnly);
            GetDIBits(mem, bmp, 0, (UINT) h, bd.data, &bi, DIB_RGB_COLORS);
        }
        SelectObject(mem, old); DeleteObject(bmp); DeleteDC(mem); ReleaseDC(nullptr, screen);
        return ok ? img : juce::Image();
    }

    juce::var handleControl(const juce::String& cmd, const juce::var& a, juce::String& err)
    {
        auto* mc = activeMainComponent;
        if (cmd == "quit")
        {
            juce::MessageManager::callAsync([] { if (auto* app = juce::JUCEApplication::getInstance()) app->systemRequestedQuit(); });
            return obj({ { "quitting", true } });
        }
        if (cmd == "ping") return obj({ { "app", "Zoro VST Viewer 3" }, { "version", getApplicationVersion() }, { "plugin", pluginName }, { "pluginLoaded", mc != nullptr } });

        if (cmd == "section" && workshop != nullptr)
        {
            const auto idx = static_cast<zoro::ui::Section>(juce::jlimit(0, zoro::ui::kNumSections - 1,
                                                                          a.hasProperty("index") ? (int) a["index"] : (int) workshop->getSection()));
            const auto action = a["action"].toString();
            if (action.isEmpty() || action == "show") workshop->setSection(idx);
            else if (action == "detach")
            {
                juce::Rectangle<int> r;
                if (a.hasProperty("width")) r = { (int) a["x"], (int) a["y"], (int) a["width"], (int) a["height"] };
                workshop->detachSection(idx, r, (bool) a["fullScreen"]);
            }
            else if (action == "dock") workshop->dockSection(idx);
            else if (action == "resize")
            {
                if (auto* w = workshop->windowFor(idx)) w->setBounds((int) a["x"], (int) a["y"], (int) a["width"], (int) a["height"]);
                else { err = "that section is not in its own window"; return {}; }
            }
            else if (action == "fullscreen") workshop->setDetachedFullScreen(idx, (bool) a["on"]);
            else if (action == "expand") workshop->setExpanded((bool) a["on"]);
            else if (action == "mainFullScreen")
            {
                if (mainWindow != nullptr && mainWindow->isFullScreen() != (bool) a["on"]) workshop->toggleFullScreen();
            }
            else if (action != "layout") { err = "section action must be show | detach | dock | resize | fullscreen | expand | mainFullScreen | layout"; return {}; }
            return workshop->describeLayout();
        }
        if (cmd == "shootout" && workshop != nullptr)
        {
            auto& so = workshop->getShootout();
            const auto action = a["action"].toString();
            juce::String e;
            if (action == "add") e = a["plugin"].toString() == "studio" ? so.addStudioCurrent() : so.addPath(a["plugin"].toString());
            else if (action == "start") e = so.startRemote();
            else if (action == "stop") so.stopRemote();
            else if (action == "select") so.selectLetter((int) a["letter"]);
            if (e.isNotEmpty()) { err = e; return {}; }
            return so.describe();
        }
        if (cmd == "dna" && workshop != nullptr)
        {
            auto& dv = workshop->getDna();
            const auto action = a["action"].toString();
            if (action == "run") { juce::String e; auto r = dv.analyseSync(a["plugin"].toString(), e); if (e.isNotEmpty()) { err = e; return {}; } return r; }
            if (action == "similar") return dv.similarRemote();
            if (action == "overlay") { dv.overlayRemote(juce::jlimit(1, 4, (int) a["count"])); return {}; }
            if (action == "export") return obj({ { "png", dv.exportShownTo(juce::File(a["file"].toString())).getFullPathName() } });
            err = "dna action must be run | similar | overlay | export"; return {};
        }
        if (cmd == "screenshot")
        {
            juce::DocumentWindow* target = nullptr;
            if (a.hasProperty("window") && workshop != nullptr)
            {
                target = workshop->windowFor(static_cast<zoro::ui::Section>(juce::jlimit(0, zoro::ui::kNumSections - 1, (int) a["window"])));
                if (target == nullptr) { err = "that section is not in its own window"; return {}; }
            }
            const auto img = grabWindow(target);
            if (! img.isValid()) { err = "could not capture the window"; return {}; }
            juce::MemoryOutputStream mos;
            if (! juce::PNGImageFormat().writeImageToStream(img, mos)) { err = "png encode failed"; return {}; }
            juce::String path;
            if (a["path"].toString().isNotEmpty())
            {
                const juce::File f(a["path"].toString()); f.getParentDirectory().createDirectory(); f.replaceWithData(mos.getData(), mos.getDataSize());
                path = f.getFullPathName();
            }
            return obj({ { "width", img.getWidth() }, { "height", img.getHeight() }, { "path", path },
                         { "png_base64", juce::Base64::toBase64(mos.getData(), mos.getDataSize()) } });
        }
        if (cmd == "library_list")
        {
            if (workshop == nullptr) { err = "no plugin library in this window"; return {}; }
            if (a.hasProperty("search")) workshop->getDrawer().setSearchText(a["search"].toString());
            if (a.hasProperty("openDrawer") && (bool) a["openDrawer"]) workshop->setDrawerOpen(true, true);
            return workshop->getDrawer().describeShown(a.hasProperty("limit") ? (int) a["limit"] : 200);
        }
        if (cmd == "library_add_folder")
        {
            const juce::File f(a["path"].toString());
            if (! f.isDirectory()) { err = "not a folder: " + f.getFullPathName(); return {}; }
            if (workshop != nullptr) workshop->getDrawer().addFolderAndScan(f.getFullPathName()); else library.addRoot(f.getFullPathName());
            return obj({ { "added", f.getFullPathName() } });
        }
        if (cmd == "open_plugin")
        {
            const auto want = a["plugin"].toString().trim();
            const PluginEntry* hit = nullptr;
            for (auto* e : library.entries())
                if (e->path.equalsIgnoreCase(want) || e->name.equalsIgnoreCase(want)) { hit = e; break; }
            if (hit == nullptr)
                for (auto* e : library.entries())
                    if (e->name.containsIgnoreCase(want)) { hit = e; break; }
            PluginEntry adhoc;
            if (hit == nullptr && juce::File(want).exists()) { adhoc.path = want; adhoc.name = juce::File(want).getFileNameWithoutExtension(); hit = &adhoc; }
            if (hit == nullptr) { err = "plugin not found in library: " + want; return {}; }
            const PluginEntry entry = *hit;
            openInWorkshop(entry);
            return obj({ { "opened", pluginName }, { "path", pluginPath }, { "loaded", activeMainComponent != nullptr } });
        }

        if (cmd == "front")   // keep the viewer above everything (used while a screen recording is running)
        {
            if (activeMainComponent != nullptr)
                if (auto* top = activeMainComponent->getTopLevelComponent()) { top->setAlwaysOnTop(true); top->toFront(true); }
            return obj({ { "front", true } });
        }
        // ---- video + audio recording of the plugin editor (remote): {action:"start", file, target:1, gainDb} / {action:"stop"} ----
        // The audio tap is post output-gain; gainDb (default = minus the output level) brings a quietly monitored take back to a normal level in the file.
        if (cmd == "record")
        {
            ensureSession(false);
            const auto action = a["action"].toString();
            if (action == "start")
            {
                if (remoteRecorder.isRecording() || ! remoteDone.load()) { err = "already recording"; return {}; }
                if (! remotePaths.valid()) remotePaths = zoro::findTempoBinaries();
                if (activeMainComponent != nullptr)   // filming the screen: the viewer must be in front of everything
                    if (auto* top = activeMainComponent->getTopLevelComponent()) { top->setAlwaysOnTop(true); top->toFront(true); }
                const auto bounds = callbacks.onRecordRegion ? callbacks.onRecordRegion(a.hasProperty("target") ? (int) a["target"] : 1) : juce::Rectangle<int>();
                const juce::File file(a["file"].toString());
                if (bounds.isEmpty() || file == juce::File()) { err = "no recording region or file"; return {}; }
                const float gainDb = a.hasProperty("gainDb") ? (float) (double) a["gainDb"] : -session->source.outputGainDb.load();
                remoteGain = juce::Decibels::decibelsToGain(juce::jlimit(-12.0f, 60.0f, gainDb));
                remoteScratch.setSize(2, 16384, false, true, true);
                juce::String e;
                // audioOnly: write the (boosted) output audio as raw s16le stereo to `file` and report the editor's PHYSICAL screen region, so an external tool (ffmpeg gdigrab) can film it
                remoteAudioOnly = a.hasProperty("audioOnly") && (bool) a["audioOnly"];
                if (a.hasProperty("framesDir"))   // window-independent filming: PrintWindow frames of the editor area, written as numbered JPEGs
                {
                    const juce::File dir(a["framesDir"].toString()); dir.createDirectory();
                    for (auto& old : dir.findChildFiles(juce::File::findFiles, false, "*.jpg")) old.deleteFile();
                    if (! remotePcm.open(file)) { err = "cannot create " + file.getFullPathName(); return {}; }
                    remoteAudioOnly = true; remoteDone = false; remoteFrameDir = dir; remoteFrameCount = 0;
                    auto phys = juce::Desktop::getInstance().getDisplays().logicalToPhysical(bounds);
                    if (mainWindow != nullptr && mainWindow->getPeer() != nullptr)
                    {
                        POINT o { 0, 0 }; ClientToScreen(static_cast<HWND>(mainWindow->getPeer()->getNativeHandle()), &o);
                        phys = phys.translated(-o.x, -o.y);
                    }
                    remoteCrop = juce::Rectangle<int>(phys.getX(), phys.getY(), phys.getWidth() & ~1, phys.getHeight() & ~1);
                    session->source.setOutputTap([this](const juce::AudioBuffer<float>& b, int n)
                    {
                        const int m = juce::jmin(n, remoteScratch.getNumSamples());
                        for (int c = 0; c < 2; ++c) remoteScratch.copyFrom(c, 0, b, juce::jmin(c, b.getNumChannels() - 1), 0, m);
                        remoteScratch.applyGain(0, m, remoteGain);
                        remotePcm.push(remoteScratch, m);
                    });
                    remoteEditorHwnd = nullptr; remotePrintFlags = a.hasProperty("printFlags") ? (int) a["printFlags"] : 3;
                    if (mainWindow != nullptr && mainWindow->getPeer() != nullptr)
                    {
                        struct Find { juce::Rectangle<int> want; HWND best = nullptr; int bestErr = 1 << 30; POINT origin {}; } f;
                        f.want = remoteCrop; ClientToScreen(static_cast<HWND>(mainWindow->getPeer()->getNativeHandle()), &f.origin);
                        EnumChildWindows(static_cast<HWND>(mainWindow->getPeer()->getNativeHandle()), [](HWND w, LPARAM lp) -> BOOL
                        {
                            auto& F = *reinterpret_cast<Find*>(lp); RECT r{}; GetWindowRect(w, &r);
                            const int err = std::abs((r.left - F.origin.x) - F.want.getX()) + std::abs((r.top - F.origin.y) - F.want.getY())
                                          + std::abs((r.right - r.left) - F.want.getWidth()) + std::abs((r.bottom - r.top) - F.want.getHeight());
                            if (IsWindowVisible(w) && err < F.bestErr) { F.bestErr = err; F.best = w; }
                            return TRUE;
                        }, reinterpret_cast<LPARAM>(&f));
                        if (f.bestErr <= 8) remoteEditorHwnd = f.best;
                    }
                    remoteFrameStartMs = juce::Time::getMillisecondCounterHiRes();
                    remoteFrameTimer.fn = [this]
                    {
                        juce::Image img; juce::Rectangle<int> r;
                        if (remoteEditorHwnd != nullptr) { img = grabChild(static_cast<HWND>(remoteEditorHwnd), (UINT) remotePrintFlags); r = img.getBounds(); }
                        else { img = grabWindow(nullptr, true); r = remoteCrop.getIntersection(img.getBounds()); }
                        if (! img.isValid() || r.isEmpty()) return;
                        const int idx = remoteFrameCount++;
                        auto copy = img.getClippedImage(r).createCopy();
                        const auto file = remoteFrameDir.getChildFile("f" + juce::String(idx).paddedLeft('0', 6) + ".jpg");
                        remoteWriters.addJob([copy, file] { juce::JPEGImageFormat jpg; jpg.setQuality(0.88f); juce::FileOutputStream out(file); if (out.openedOk()) jpg.writeImageToStream(copy, out); });
                    };
                    remoteFrameTimer.startTimerHz(24);
                    return obj({ { "recording", true }, { "w", remoteCrop.getWidth() }, { "h", remoteCrop.getHeight() }, { "rate", session->getDeviceRate() } });
                }
                if (remoteAudioOnly)
                {
                    if (! remotePcm.open(file)) { err = "cannot create " + file.getFullPathName(); return {}; }
                    remoteDone = false;
                    session->source.setOutputTap([this](const juce::AudioBuffer<float>& b, int n)
                    {
                        const int m = juce::jmin(n, remoteScratch.getNumSamples());
                        for (int c = 0; c < 2; ++c) remoteScratch.copyFrom(c, 0, b, juce::jmin(c, b.getNumChannels() - 1), 0, m);
                        remoteScratch.applyGain(0, m, remoteGain);
                        remotePcm.push(remoteScratch, m);
                    });
                    const auto phys = juce::Desktop::getInstance().getDisplays().logicalToPhysical(bounds);
                    return obj({ { "recording", true }, { "x", phys.getX() }, { "y", phys.getY() }, { "w", phys.getWidth() & ~1 }, { "h", phys.getHeight() & ~1 },
                                 { "rate", session->getDeviceRate() } });
                }
                if (! remoteRecorder.start(bounds, file, session->getDeviceRate(), 30, remotePaths, e)) { err = e.isEmpty() ? "record start failed" : e; return {}; }
                session->source.setOutputTap([this](const juce::AudioBuffer<float>& b, int n)
                {
                    const int m = juce::jmin(n, remoteScratch.getNumSamples());
                    for (int c = 0; c < 2; ++c) remoteScratch.copyFrom(c, 0, b, juce::jmin(c, b.getNumChannels() - 1), 0, m);
                    remoteScratch.applyGain(0, m, remoteGain);
                    remoteRecorder.pushAudio(remoteScratch, m);
                });
                return obj({ { "recording", true }, { "x", bounds.getX() }, { "y", bounds.getY() }, { "w", bounds.getWidth() }, { "h", bounds.getHeight() } });
            }
            if (action == "stop")   // finalising the MP4 can take a while: do it off the UI thread, poll with "status"
            {
                session->source.setOutputTap(nullptr);
                const double secs = remoteRecorder.elapsedSeconds();
                remoteDone = false; remoteOk = false;
                if (remoteFrameTimer.isTimerRunning())
                {
                    remoteFrameTimer.stopTimer(); remoteWriters.removeAllJobs(false, 20000);
                    const double sec = (juce::Time::getMillisecondCounterHiRes() - remoteFrameStartMs) / 1000.0;
                    remotePcm.close(); remoteOk = true; remoteDone = true;
                    return obj({ { "stopping", false }, { "frames", remoteFrameCount }, { "seconds", sec } });
                }
                if (remoteAudioOnly) { remotePcm.close(); remoteOk = true; remoteDone = true; return obj({ { "stopping", false }, { "seconds", secs } }); }
                juce::Thread::launch([this] { remoteOk = remoteRecorder.stop(); remoteDone = true; });
                return obj({ { "stopping", true }, { "seconds", secs } });
            }
            if (action == "status")
                return obj({ { "done", remoteDone.load() }, { "ok", remoteOk.load() }, { "file", remoteRecorder.getOutput().getFullPathName() }, { "status", remoteRecorder.getStatus() } });
            err = "record action must be start | stop | status"; return {};
        }

        // ---- v3: transport / test tracks / chain ------------------------------------------------
        if (cmd == "transport" || cmd == "tracks" || cmd == "chain") ensureSession(false);
        if (cmd == "transport")
        {
            auto& src = session->source;
            if (a.hasProperty("start")) { if ((bool) a["start"]) { const auto e = session->start(); if (e.isNotEmpty()) { err = e; return {}; } } else session->stop(); }
            if (a.hasProperty("play"))  { if ((bool) a["play"]) src.startFile(); else src.stopFile(); }
            if (a.hasProperty("seek"))  src.seekFile((double) a["seek"]);
            if (a.hasProperty("loop"))  src.setLooping((bool) a["loop"]);
            if (a.hasProperty("loopStart") || a.hasProperty("loopEnd")) src.player.setLoopRegion((double) a["loopStart"], (double) a["loopEnd"]);
            if (a.hasProperty("bypass")) src.hostBypass = (bool) a["bypass"];
            if (a.hasProperty("match")) src.matchLoudness = (bool) a["match"];
            if (a.hasProperty("normalize")) src.normalizeTrack = (bool) a["normalize"];
            if (a.hasProperty("source")) src.inputMode = juce::jlimit(1, 4, (int) a["source"]);
            if (a.hasProperty("outputDb")) src.outputGainDb = juce::jlimit(-100.0f, 6.0f, (float) (double) a["outputDb"]);
            if (a.hasProperty("inputDb")) src.inputGainDb = juce::jlimit(-100.0f, 12.0f, (float) (double) a["inputDb"]);
            const auto snap = session->analysis.getSnapshot();
            return obj({ { "running", session->isRunning() }, { "deviceRate", session->getDeviceRate() },
                         { "track", src.getFileName() }, { "trackKey", currentTrackKey }, { "playing", src.player.isPlaying() },
                         { "position", src.fileTime() }, { "length", src.fileLength() }, { "loop", src.isLooping() },
                         { "trackLufs", (double) src.trackLufs() }, { "inputMode", src.inputMode.load() },
                         { "chainLatency", src.chainLatency.load() }, { "matchGainDb", (double) src.matchGainDb.load() },
                         { "inLufsS", (double) snap.in.lufsS }, { "outLufsS", (double) snap.out.lufsS },
                         { "outPeakDb", (double) snap.out.maxPeakDb }, { "safetyTripped", src.safetyTripped.load() },
                         { "xruns", session->getXRuns() } });
        }
        if (cmd == "tracks")
        {
            const auto action = a["action"].toString();
            if (action == "add")
            {
                const juce::File f(a["file"].toString());
                juce::String e; auto data = zoro::trackio::decode(f, e);
                if (data == nullptr) { err = e; return {}; }
                const auto id = tracks.add(f, data.get(), e);
                if (id.isEmpty()) { err = e; return {}; }
                return obj({ { "id", id } });
            }
            if (action == "select")
            {
                const auto* t = tracks.find(a["id"].toString());
                if (t == nullptr) { err = "no test track with id " + a["id"].toString(); return {}; }
                currentTrackKey = t->id;
                session->loadTrackAsync(t->getFile(), t->lastPosition, (bool) a["play"]);
                return obj({ { "loading", t->name } });
            }
            if (action == "remove") { tracks.remove(a["id"].toString()); return {}; }
            if (action == "sections")
            {
                auto* t = tracks.find(a["id"].toString());
                if (t == nullptr) { err = "no test track with id " + a["id"].toString(); return {}; }
                if (auto* arr = a["sections"].getArray())
                {
                    t->sections.clear();
                    for (auto& sv : *arr) t->sections.push_back({ sv["name"].toString(), sv["purpose"].toString(), (double) sv["start"], (double) sv["end"] });
                    tracks.save();
                    if (workshop != nullptr) workshop->refreshTracks();
                }
                if (a.hasProperty("play") && workshop != nullptr && ! workshop->getTransport().playSectionNamed(t->id, a["play"].toString()))
                { err = "no section named " + a["play"].toString(); return {}; }
                juce::Array<juce::var> out;
                for (auto& sc : t->sections) out.add(obj({ { "name", sc.name }, { "purpose", sc.purpose }, { "start", sc.start }, { "end", sc.end } }));
                return obj({ { "id", t->id }, { "sections", out } });
            }
            juce::Array<juce::var> list;
            for (auto& t : tracks.tracks())
                list.add(obj({ { "id", t.id }, { "name", t.name }, { "file", t.file }, { "seconds", t.seconds },
                               { "lufsI", (double) t.lufsI }, { "truePeakDb", (double) t.truePeakDb }, { "favorite", t.favorite } }));
            return obj({ { "tracks", list }, { "folder", zoro::TestTrackLibrary::dir().getFullPathName() } });
        }
        if (cmd == "chain")
        {
            using NodeID = juce::AudioProcessorGraph::NodeID;
            auto& ch = session->chain;
            const auto action = a["action"].toString();
            const NodeID node { (juce::uint32) (int) a["node"] };
            auto* sl = ch.slot(node);
            if (action == "insert" || action == "parallel")
            {
                addChainNode(a.hasProperty("node") ? node : ch.getFocused(), action == "parallel", a["plugin"].toString());
                return describeChain();
            }
            if (action == "remove")
            {
                if (sl == nullptr) { err = "no node " + a["node"].toString(); return {}; }
                removeChainNode(node);
                return describeChain();
            }
            if (action == "focus") { if (! focusChainNode(node)) { err = "no node " + a["node"].toString(); return {}; } return describeChain(); }
            if (action == "set")
            {
                if (sl == nullptr) { err = "no node " + a["node"].toString(); return {}; }
                if (a.hasProperty("bypass")) sl->bypass = (bool) a["bypass"];
                if (a.hasProperty("mute")) sl->mute = (bool) a["mute"];
                if (a.hasProperty("wet")) sl->wet = (float) (double) a["wet"];
                if (a.hasProperty("gainDb")) sl->gainDb = (float) (double) a["gainDb"];
                if (a.hasProperty("probe")) ch.setProbe((bool) a["probe"] ? node : NodeID());
               #if ZORO_VIEWER_RMT
                if (a.hasProperty("link")) sl->setLinked((bool) a["link"]);
                if (a.hasProperty("trimDb")) sl->rmtCore().setTrimDb((float) (double) a["trimDb"]);
                if (a.hasProperty("mono")) sl->rmtCore().setMono((bool) a["mono"]);
               #endif
                return describeChain();
            }
            if (action == "save")
            {
                const juce::File f(a["file"].toString());
                if (! f.getParentDirectory().isDirectory()) { err = "folder does not exist"; return {}; }
                f.replaceWithText(juce::JSON::toString(ch.toVar(), false));
                return obj({ { "saved", f.getFullPathName() } });
            }
            if (action == "load")
            {
                const auto problems = loadChainFile(juce::File(a["file"].toString()));
                juce::Array<juce::var> pv; for (auto& x : problems) pv.add(x);
                return obj({ { "problems", pv }, { "chain", describeChain() } });
            }
            return describeChain();
        }

        if (mc == nullptr) { err = "no plugin is loaded - use open_plugin first"; return {}; }
        auto* pp = playPanel();

        if (cmd == "presets")
        {
            auto& proc = mc->getProcessor();
            const auto action = a["action"].toString();
            if (action == "save")
            {
                auto u = zoro::PresetStore::captureFrom(proc, pluginName, pluginPath, a["name"].toString());
                u.tags = juce::StringArray::fromTokens(a["tags"].toString(), ",", {}); u.tags.trim(); u.tags.removeEmptyStrings();
                u.notes = a["notes"].toString();
                return obj({ { "file", zoro::PresetStore::save(u).getFullPathName() } });
            }
            if (action == "load")
            {
                zoro::UserPreset u;
                if (! zoro::PresetStore::load(juce::File(a["file"].toString()), u)) { err = "not a Zoro preset"; return {}; }
                zoro::PresetStore::applyTo(proc, u);
                return obj({ { "loaded", u.name } });
            }
            if (action == "export")
            {
                juce::String e;
                if (! zoro::PresetStore::exportVstPreset(proc, juce::File(a["file"].toString()), e)) { err = e; return {}; }
                return obj({ { "exported", a["file"].toString() } });
            }
            if (action == "import")
            {
                juce::String e;
                if (! zoro::PresetStore::importVstPreset(proc, juce::File(a["file"].toString()), e)) { err = e; return {}; }
                return obj({ { "imported", a["file"].toString() } });
            }
            if (action == "randomize")
            {
                juce::Random rng;
                const auto base = zoro::presetops::capture(proc);
                const auto r = zoro::presetops::randomize(proc, base, (float) (double) a["amount"], {}, rng);
                return obj({ { "changed", zoro::presetops::apply(proc, r) } });
            }
            if (action == "morph")
            {
                zoro::UserPreset pa, pb;
                if (! zoro::PresetStore::load(juce::File(a["a"].toString()), pa) || ! zoro::PresetStore::load(juce::File(a["b"].toString()), pb)) { err = "morph needs two preset files (a, b)"; return {}; }
                const auto m = zoro::presetops::morph(proc, pa.params, pb.params, (float) (double) a["t"]);
                return obj({ { "changed", zoro::presetops::apply(proc, m) } });
            }
            juce::Array<juce::var> list;
            for (auto& u : zoro::PresetStore::list(pluginName))
                list.add(obj({ { "name", u.name }, { "file", u.file.getFullPathName() }, { "tags", u.tags.joinIntoString(",") }, { "rating", u.rating } }));
            return obj({ { "presets", list }, { "folder", zoro::PresetStore::dirFor(pluginName).getFullPathName() } });
        }

        if (cmd == "state")
        {
            auto& pe = mc->getPlayback();
            pe.analysis.updateSpectrum();
            auto run = pe.describe(pluginName, pluginPath, getApplicationVersion());
            return obj({ { "play", pp != nullptr ? pp->describeRemote() : juce::var() }, { "report", zoro::buildPlaybackReport(pe.analysis, run) } });
        }
        // Native editor actions used for repeatable plugin interaction proof.
        // They run on the existing message-thread control endpoint and are
        // limited to the loaded plugin's own visible component tree.
        if (cmd == "ui_components" || cmd == "ui_action")
        {
            auto* editor = mc->getPluginEditor();
            if (editor == nullptr) { err = "plugin has no native editor"; return {}; }
            juce::Array<juce::var> components;
            juce::Button* button = nullptr;
            const auto wanted = a["id"].toString();
            std::function<void(juce::Component*)> visit = [&](juce::Component* c)
            {
                if (c->getName().isNotEmpty())
                {
                    components.add(obj({ { "id", c->getName() }, { "visible", c->isShowing() },
                        { "enabled", c->isEnabled() }, { "button", dynamic_cast<juce::Button*>(c) != nullptr } }));
                    if (c->getName() == wanted) button = dynamic_cast<juce::Button*>(c);
                }
                for (auto* child : c->getChildren()) visit(child);
            };
            visit(editor);
            if (cmd == "ui_components") return components;
            if (button == nullptr && a.hasProperty("x") && a.hasProperty("y"))
            {
               #if JUCE_WINDOWS
                // VST3 plug views are HWND children, not host JUCE components.
                // Convert the declared editor point into the peer's client
                // space and dispatch only to a child inside the plugin area.
                auto* peer = editor->getPeer();
                const float x = (float) a["x"], y = (float) a["y"];
                if (peer == nullptr || x < 0 || y < 0 || x >= editor->getWidth() || y >= editor->getHeight())
                    { err = "editor point out of bounds"; return {}; }
                const auto root = (HWND) peer->getNativeHandle();
                RECT client{};GetClientRect(root, &client);
                auto* top = editor->getTopLevelComponent();
                const float sx = (float) (client.right - client.left) / juce::jmax(1, top->getWidth());
                const float sy = (float) (client.bottom - client.top) / juce::jmax(1, top->getHeight());
                POINT origin{};ClientToScreen(root, &origin);
                auto physical = [&](juce::Point<float> p) {const auto q = top->getLocalPoint(editor, p);return POINT {origin.x + juce::roundToInt(q.x * sx), origin.y + juce::roundToInt(q.y * sy)};};
                const auto start = physical({0,0}), end = physical({(float) editor->getWidth(), (float) editor->getHeight()});
                struct Hit {POINT point;RECT area;HWND target=nullptr;long size=LONG_MAX;} hit {physical({x,y}),{start.x,start.y,end.x,end.y}};
                EnumChildWindows(root, [](HWND window, LPARAM value)->BOOL
                {
                    auto& h = *reinterpret_cast<Hit*>(value);RECT r{};GetWindowRect(window, &r);
                    if (IsWindowVisible(window) && PtInRect(&r,h.point) && r.left >= h.area.left-2 && r.top >= h.area.top-2 && r.right <= h.area.right+2 && r.bottom <= h.area.bottom+2)
                    {const auto size = (r.right-r.left)*(r.bottom-r.top);if(size <= h.size){h.target=window;h.size=size;}}
                    return TRUE;
                }, reinterpret_cast<LPARAM>(&hit));
                if (hit.target == nullptr) { err = "native plugin peer not found"; return {}; }
                POINT point=hit.point;ScreenToClient(hit.target,&point);
                const auto packed=MAKELPARAM(point.x,point.y);
                SendMessage(hit.target,WM_MOUSEMOVE,0,packed);
                SendMessage(hit.target,WM_LBUTTONDOWN,MK_LBUTTON,packed);
                SendMessage(hit.target,WM_LBUTTONUP,0,packed);
                return obj({{"triggered",wanted},{"native_peer",true},{"x",x},{"y",y}});
               #else
                err = "native editor point dispatch is currently Windows-only";return {};
               #endif
            }
            if (button == nullptr || !button->isShowing() || !button->isEnabled()) { err = "visible enabled plugin button not found: " + wanted; return {}; }
            button->triggerClick();
            return obj({ { "triggered", wanted } });
        }
        if (cmd == "parameter")
        {
            auto& proc = mc->getProcessor();const int index = (int) a["index"];
            if (index < 0 || index >= proc.getParameters().size()) { err = "parameter index out of range"; return {}; }
            auto* p = proc.getParameters()[index];
            if (a.hasProperty("value"))
            {
                const float value = (float) a["value"];
                if (! std::isfinite(value) || value < 0 || value > 1) { err = "normalized parameter value must be 0..1"; return {}; }
                p->beginChangeGesture();p->setValueNotifyingHost(value);p->endChangeGesture();
            }
            return obj({ { "index", index }, { "name", p->getName(128) }, { "value", p->getValue() }, { "text", p->getCurrentValueAsText() } });
        }
        if (cmd == "play")
        {
            if (pp == nullptr) { err = "no play panel"; return {}; }
            mc->showPlayTab();
            err = pp->applyRemote(a);
            return pp->describeRemote();
        }
        if (cmd == "preset")
        {
            auto& proc = mc->getProcessor();
            const auto name = a["name"].toString();
            const auto idxStr = a["index"].toString();
            const int numPresets = proc.getNumPrograms();
            int index = -1;
            if (name.isNotEmpty())
            {
                for (int p = 0; p < numPresets; ++p)
                    if (proc.getProgramName(p).equalsIgnoreCase(name)) { index = p; break; }
                if (index < 0) { err = "preset not found: " + name + " (" + juce::String(numPresets) + " available)"; return {}; }
            }
            else if (idxStr.isNotEmpty())
            {
                index = (int) idxStr.getIntValue();
                if (index < 0 || index >= numPresets) { err = "preset index out of range: " + idxStr; return {}; }
            }
            else
            {
                juce::Array<juce::var> names;
                for (int p = 0; p < numPresets; ++p) names.add(proc.getProgramName(p));
                return obj({ { "count", numPresets }, { "names", names }, { "current", proc.getProgramName(proc.getCurrentProgram()) } });
            }
            proc.setCurrentProgram(index);
            return obj({ { "index", index }, { "name", proc.getProgramName(index) }, { "count", numPresets } });
        }
        if (cmd == "tab")  { mc->showTab(juce::jlimit(0, 5, (int) a["index"])); return {}; }
        if (cmd == "dock") { mc->setDockOpen((bool) a["open"], true); return obj({ { "dockOpen", mc->isDockOpen() } }); }
        if (cmd == "drawer" && workshop != nullptr) { workshop->setDrawerOpen((bool) a["open"], true); return {}; }
        if (cmd == "analyzer") { openAnalyzerWindow(); return {}; }
        if (cmd == "save_report")
        {
            const juce::File dir(a["dir"].toString().isNotEmpty() ? a["dir"].toString() : defaultProofRoot().getChildFile("control-report").getFullPathName());
            writePlaybackArtifacts(mc->getPlayback(), dir, false);
            return obj({ { "json", dir.getChildFile("playback-report.json").getFullPathName() }, { "png", dir.getChildFile("playback-analysis.png").getFullPathName() } });
        }
        err = "unknown command: " + cmd;
        return {};
    }

    void openAnalyzerWindow()
    {
        if (activeMainComponent == nullptr) return;
        if (analysisWindow != nullptr) { analysisWindow->toFront(true); return; }
        analysisWindow = std::make_unique<zoro::ui::AnalysisWindow>(
            activeMainComponent->getPlayback().analysis, pluginName,
            [this]() { juce::MessageManager::callAsync([this]() { analysisWindow = nullptr; }); });
    }

    juce::var writePlaybackArtifacts(zoro::PlaybackEngine& pe, const juce::File& dir, bool offline)
    {
        dir.createDirectory();
        pe.analysis.updateSpectrum();
        auto run = pe.describe(pluginName, pluginPath, getApplicationVersion());
        run.offline = offline;
        const auto report = zoro::buildPlaybackReport(pe.analysis, run);
        zoro::writeJsonFile(dir.getChildFile("playback-report.json"), report);

        zoro::ui::AnalysisView view(pe.analysis, false);
        view.setTitle(pluginName);
        view.setStatus(offline ? "offline render" : "live capture");
        const auto image = view.renderToImage(1600, 1000);
        const auto png = dir.getChildFile("playback-analysis.png");
        png.deleteFile();
        juce::FileOutputStream os(png);
        if (os.openedOk()) juce::PNGImageFormat().writeImageToStream(image, os);
        return report;
    }

    void savePlaybackReportInteractive()
    {
        if (activeMainComponent == nullptr) return;
        juce::FileChooser fc("Choose playback report output folder", defaultProofRoot(), "*");
        if (! fc.browseForDirectory()) return;
        writePlaybackArtifacts(activeMainComponent->getPlayback(), fc.getResult(), false);
        fc.getResult().getChildFile("playback-report.json").revealToUser();
    }

    void runPlayRender()
    {
        if (instance == nullptr) return;
        zoro::PlaybackEngine pe;
        pe.chain.focusedSlot()->setPlugin(instance, pluginName, pluginPath, selectedDescriptionIndex);
        pe.chain.refresh();
        auto& src = pe.source;
        src.signalType = static_cast<int>(zoro::parseTestSignal(playOpts.signal));
        src.signalFreq = static_cast<float>(playOpts.freq);
        src.inputGainDb = static_cast<float>(playOpts.inputDb);
        src.outputGainDb = static_cast<float>(playOpts.outputDb);
        src.midiPattern = playOpts.midi;
        src.midiPatternKind = playOpts.midiKind;
        if (playOpts.file.isNotEmpty())
        {
            juce::String err;
            if (! src.loadFile(juce::File(playOpts.file), false, err))
            {
                std::cerr << "VIEWER_FAIL: " << err << "\n";
                setApplicationReturnValue(1);
                return;
            }
            src.setLooping(true);
            src.inputMode = static_cast<int>(zoro::InputMode::file);
        }

        std::cout << "PLAY_RENDER: " << playOpts.seconds << " s @ " << playOpts.sampleRate << " Hz, source="
                  << (playOpts.file.isNotEmpty() ? playOpts.file : playOpts.signal) << "\n";
        pe.renderOffline(playOpts.seconds, playOpts.sampleRate, 512);

        const juce::File dir(playOpts.dir);
        const auto report = writePlaybackArtifacts(pe, dir, true);
        std::cout << "PLAY_RENDER_REPORT: " << dir.getChildFile("playback-report.json").getFullPathName() << "\n";
        if (auto* findings = report.getProperty("findings", {}).getArray())
            for (auto& f : *findings)
            {
                std::cout << "  " << f.toString() << "\n";
                if (f.toString().startsWith("FAIL")) setApplicationReturnValue(1);
            }
    }

    void runUiSnapshot()
    {
        if (instance == nullptr) return;
        zoro::PlaybackEngine pe;   // declared first: outlives the components below
        pe.chain.focusedSlot()->setPlugin(instance, pluginName, pluginPath, selectedDescriptionIndex);
        pe.chain.refresh();
        ViewerCallbacks cb;
        cb.hasDrawer = playOpts.uiDrawer;
        auto* ed = instance->createEditorIfNeeded();
        auto mcOwner = std::make_unique<MainComponent>(*instance, ed, pluginName, pluginVersion, pluginPath,
                         instance->getMainBusNumInputChannels(), instance->getMainBusNumOutputChannels(),
                         instance->getNumPrograms(), instance->getLatencySamples(),
                         static_cast<double>(instance->getTailLengthSeconds()), cb, pe);
        auto& mc = *mcOwner;
        const int ew = ed != nullptr ? ed->getWidth() : 640, eh = ed != nullptr ? ed->getHeight() : 400;
        const int dock = playOpts.uiDock ? MainComponent::kDockH : 0;
        mc.setSize(juce::jmax(ew, 900) + 460, juce::jmax(eh, 560) + MainComponent::kHeaderH + dock);
        mc.setDockOpen(playOpts.uiDock, false);
        mc.showTab(juce::jlimit(0, 5, playOpts.uiTab));

        auto& pb = mc.getPlayback();
        pb.source.signalType = static_cast<int>(zoro::parseTestSignal(playOpts.signal));
        pb.source.signalFreq = static_cast<float>(playOpts.freq);
        pb.source.inputGainDb = static_cast<float>(playOpts.inputDb);
        pb.renderOffline(juce::jmax(3.0, playOpts.seconds), playOpts.sampleRate, 512);

        juce::Image image;
        if (playOpts.uiDrawer)
        {
            for (auto& r : playOpts.libRoots)
            {
                library.addRoot(r);
                juce::StringArray found; zoro::collectPluginSources(juce::File(r), 8, found);
                library.replaceRoot(juce::File(r).getFullPathName(), found);
            }
            library.addFromPath(pluginPath);
            WorkshopComponent shell(library, {}, true);
            const int w = mc.getWidth() + WorkshopComponent::kDrawerW, h = mc.getHeight();
            shell.getDrawer().setCurrentPlugin(pluginPath);
            if (playOpts.uiSearch.isNotEmpty()) shell.getDrawer().setSearchText(playOpts.uiSearch);
            shell.setReviewComponent(std::move(mcOwner));
            shell.setSize(w, h);
            image = shell.createComponentSnapshot(shell.getLocalBounds(), false, 1.0f);
        }
        else image = mc.createComponentSnapshot(mc.getLocalBounds(), false, 1.0f);
        const juce::File png(playOpts.uiSnapshot);
        png.getParentDirectory().createDirectory(); png.deleteFile();
        juce::FileOutputStream os(png);
        const bool ok = os.openedOk() && juce::PNGImageFormat().writeImageToStream(image, os);
        std::cout << (ok ? "UI_SNAPSHOT: " : "UI_SNAPSHOT_FAILED: ") << png.getFullPathName() << "\n";
        if (! ok) setApplicationReturnValue(1);
    }

    void shutdown() override
    {
        saveSessionState();
        if (session != nullptr) session->stop();
        analysisWindow = nullptr;
        boxEditorWindow = nullptr;
        signalTimer = nullptr;
        exitTimer = nullptr;
        if (workshop != nullptr)
            { workshop->setPresetTarget(nullptr, {}, {}); workshop->setReviewComponent(nullptr); }
        activeMainComponent = nullptr;
        controlServer = nullptr;
        mainWindow = nullptr;
        mainComponent = nullptr;
        activeMainComponent = nullptr;
        editorPtr = nullptr;
        takeInstanceOutOfChain();
        if (instance != nullptr)
        {
            instance->releaseResources();
        }
        instance = nullptr;
        workshop = nullptr;
        session = nullptr;   // releases any other plugins still in the chain
        juce::LookAndFeel::setDefaultLookAndFeel(nullptr);
    }

    void systemRequestedQuit() override { quit(); }

    // ── v3 session helpers ──
    void ensureSession(bool restore)
    {
        if (session != nullptr) return;
        session = std::make_unique<zoro::PlaybackEngine>();
        if (! restore) return;
        tracks.load();
        if (! sessionState.load()) return;
        auto& src = session->source;
        const auto& st = sessionState;
        src.inputMode = st.inputMode; src.signalType = st.signalType; src.signalFreq = st.signalFreq;
        src.inputGainDb = st.inputDb; src.outputGainDb = st.outputDb; src.sidechainFeed = st.sidechainFeed;
        src.normalizeTrack = st.normalize; src.normalizeTargetLufs = st.normalizeTarget;
        src.matchLoudness = st.matchLoudness; src.limiter = st.limiter; src.monitorMode = st.monitorMode;
        src.setLooping(st.loopOn); src.player.setLoopRegion(st.loopStart, st.loopEnd);
        juce::File track;
        if (auto* t = tracks.find(st.trackId)) track = t->getFile();
        else if (st.trackFile.isNotEmpty()) track = juce::File(st.trackFile);
        if (track.existsAsFile())
        {
            currentTrackKey = st.trackId.isNotEmpty() ? st.trackId : track.getFullPathName();
            session->loadTrackAsync(track, st.position, false);
            std::cout << "SESSION: restoring test track " << track.getFileName() << "\n";
        }
        if (st.inputMode == static_cast<int>(zoro::InputMode::file) && ! track.existsAsFile())
            src.inputMode = static_cast<int>(zoro::InputMode::testSignal);
    }

    void saveSessionState()
    {
        if (session == nullptr || thumbnailMode) return;
        auto& src = session->source;
        auto& st = sessionState;
        st.inputMode = src.inputMode.load(); st.signalType = src.signalType.load(); st.signalFreq = src.signalFreq.load();
        st.inputDb = src.inputGainDb.load(); st.outputDb = src.outputGainDb.load(); st.sidechainFeed = src.sidechainFeed.load();
        st.normalize = src.normalizeTrack.load(); st.normalizeTarget = src.normalizeTargetLufs.load();
        st.matchLoudness = src.matchLoudness.load(); st.limiter = src.limiter.load(); st.monitorMode = src.monitorMode.load();
        st.loopOn = src.isLooping(); st.loopStart = src.player.getLoopStart(); st.loopEnd = src.player.getLoopEnd();
        st.position = src.fileTime();
        st.trackId = {}; st.trackFile = {};
        if (auto* t = tracks.find(currentTrackKey))
        {
            st.trackId = t->id;
            t->lastPosition = st.position; t->loopOn = st.loopOn; t->loopStart = st.loopStart; t->loopEnd = st.loopEnd;
            tracks.save();
        }
        else if (auto data = session->getLoadedTrackData()) st.trackFile = data->file.getFullPathName();
        st.save();
    }

    // v2.5 kept the workshop window at its old size when a bigger plugin was opened from the drawer,
    // so the editor spilled over the side panel. Grow the window (within the screen) to fit it.
    void fitWindowToEditor(juce::AudioProcessorEditor* editor)
    {
        if (mainWindow == nullptr || editor == nullptr || workshop == nullptr) return;
        auto* studioWindow = workshop->windowFor(zoro::ui::Section::studio);
        juce::DocumentWindow* window = studioWindow != nullptr ? studioWindow : static_cast<juce::DocumentWindow*>(mainWindow.get());
        if (window->isFullScreen()) return;
        const bool chrome = studioWindow == nullptr && ! workshop->isExpanded();
        const int drawerW = studioWindow != nullptr || workshop->isExpanded() ? 0
                          : workshop->isDrawerOpen() ? zoro::ui::Shell::kDrawerW : zoro::ui::Shell::kStripW;
        const int editorW = editor->getWidth(), editorH = editor->getHeight();
        // MainComponent gives the side panel max(360, min(460, width / 3)) of its width.
        int contentW = editorW + 360;
        while (contentW - juce::jmax(360, juce::jmin(460, contentW / 3)) < editorW) contentW += 10;
        const int dock = activeMainComponent != nullptr && activeMainComponent->isDockOpen() ? MainComponent::kDockH : 0;
        int wantW = drawerW + contentW, wantH = juce::jmax(editorH, 600) + MainComponent::kHeaderH + dock
                                                + (studioWindow != nullptr ? zoro::ui::Shell::kDetachedHeaderH : zoro::ui::TopBar::kHeight)
                                                + (chrome ? zoro::ui::TransportBar::kHeight : 0);
        auto* content = window->getContentComponent();
        if (content == nullptr) return;
        const int frameW = window->getWidth() - content->getWidth(), frameH = window->getHeight() - content->getHeight();
        auto area = juce::Desktop::getInstance().getDisplays().getDisplayForRect(window->getScreenBounds())->userArea;
        const int newW = juce::jmin(area.getWidth(), juce::jmax(window->getWidth(), wantW + frameW));
        const int newH = juce::jmin(area.getHeight(), juce::jmax(window->getHeight(), wantH + frameH));
        if (newW == window->getWidth() && newH == window->getHeight()) return;
        auto b = window->getBounds().withSize(newW, newH);
        window->setBounds(b.constrainedWithin(area));
    }

    zoro::PluginSlot* liveSlot() const
    {
        return session != nullptr && pluginInChain ? session->chain.focusedSlot() : nullptr;
    }

    void putInstanceInChain()
    {
        if (session == nullptr || instance == nullptr) return;
        auto* slot = session->chain.focusedSlot();
        if (slot == nullptr) { session->chain.resetToSingleSlot(); slot = session->chain.focusedSlot(); }
        auto old = slot->setPlugin(instance, pluginName, pluginPath, selectedDescriptionIndex);
        pluginInChain = true;
        session->chain.refresh();   // delay compensation follows the new plugin's latency
        old = nullptr;
    }

    void takeInstanceOutOfChain()
    {
        if (session == nullptr || ! pluginInChain) return;
        if (auto* slot = session->chain.focusedSlot())
            if (slot->getPlugin() == instance) { auto old = slot->setPlugin(nullptr, {}, {}); session->chain.refresh(); }
        pluginInChain = false;
    }

    std::unique_ptr<zoro::ui::Shell> makeShell(bool drawerOpen)
    {
        using NodeID = juce::AudioProcessorGraph::NodeID;
        zoro::ui::ShellActions a;
        a.openPlugin = [this](const PluginEntry& e) { openInWorkshop(e); };
        a.addToChain = [this](const PluginEntry& e, bool parallel) { addChainNode(session->chain.getFocused(), parallel, e.path); };
        a.beforeAudioStart = [this] { signalTimer = nullptr; };
        a.onTrackSelected = [this](const juce::String& key) { currentTrackKey = key; };
        a.chain.focusNode = [this](NodeID id) { focusChainNode(id); if (workshop != nullptr) workshop->setSection(zoro::ui::Section::studio); };
        a.chain.setNodePlugin = [this](NodeID id, const juce::String& path) { setNodePlugin(id, path); };
        a.chain.removeNode = [this](NodeID id) { removeChainNode(id); };
        a.chain.addNode = [this](NodeID after, bool parallel, const juce::String& path) { return addChainNode(after, parallel, path); };
        a.chain.saveChain = [this] { saveChainInteractive(); };
        a.chain.loadChain = [this] { loadChainInteractive(); };
        a.chain.resetChain = [this] { resetChain(); };
        auto create = [this](const juce::String& path, juce::String& name, juce::String& err) { return createPluginForChain(path, 0, name, err); };
        a.shootout.createPlugin = create;
        a.shootout.focusedProcessor = [this] { return instance.get(); };
        a.shootout.focusedName = [this] { return pluginName; };
        a.shootout.focusedPath = [this] { return pluginPath; };
        a.dna.createPlugin = create;
        a.dna.focusedProcessor = [this] { return instance.get(); };
        a.dna.focusedName = [this] { return pluginName; };
        a.dna.focusedPath = [this] { return pluginPath; };
        callbacks.hasDrawer = true;
        return std::make_unique<zoro::ui::Shell>(library, *session, tracks, std::move(a), getViewerLogoImage(), drawerOpen);
    }

    // Tears down the Studio UI for the focused plugin (Preset Builder first, then the editor).
    void detachStudio()
    {
        signalTimer = nullptr;
        activeMainComponent = nullptr;
        if (workshop != nullptr) { workshop->setPresetTarget(nullptr, {}, {}); workshop->setReviewComponent(nullptr); }
        editorPtr = nullptr;
        mainComponent = nullptr;
    }

    // Loads `path` into a chain node ("" empties it). The focused node goes through the normal open path.
    void setNodePlugin(juce::AudioProcessorGraph::NodeID id, const juce::String& path)
    {
        if (session == nullptr) return;
        auto& ch = session->chain;
        auto* sl = ch.slot(id);
        if (sl == nullptr) return;
        if (id == ch.getFocused())
        {
            if (path.isEmpty())
            {
                detachStudio();
                takeInstanceOutOfChain();
                instance = nullptr; pluginName = {}; pluginPath = {};
                if (workshop != nullptr) workshop->setCurrentPlugin({});
                return;
            }
            PluginEntry e;
            if (auto* known = library.find(path)) e = *known;
            else { e.path = path; e.name = juce::File(path).getFileNameWithoutExtension(); }
            openInWorkshop(e);
            return;
        }
        if (path.isEmpty()) { auto old = sl->setPlugin(nullptr, {}, {}); ch.refresh(); return; }
        juce::String name, err;
        auto plug = createPluginForChain(path, 0, name, err);
        if (plug == nullptr) { std::cerr << "CHAIN: " << err << "\n"; return; }
        auto old = sl->setPlugin(std::move(plug), name, path, 0);
        library.recordOpened(path);
        ch.refresh();
    }

    void removeChainNode(juce::AudioProcessorGraph::NodeID id)
    {
        if (session == nullptr) return;
        auto& ch = session->chain;
        if (ch.slot(id) == nullptr) return;
        const bool wasFocused = id == ch.getFocused();
        if (wasFocused) { detachStudio(); instance = nullptr; pluginInChain = false; }
        auto old = ch.removeSlot(id);
        old = nullptr;
        if (ch.slotIds().empty()) { ch.resetToSingleSlot(); }
        if (wasFocused) focusChainNode(ch.getFocused());
        ch.refresh();
    }

    // New node after `after` (series) or beside it (parallel); an invalid `after` appends at the end.
    juce::AudioProcessorGraph::NodeID addChainNode(juce::AudioProcessorGraph::NodeID after, bool parallel, const juce::String& path)
    {
        using NodeID = juce::AudioProcessorGraph::NodeID;
        if (session == nullptr) return {};
        auto& ch = session->chain;
        NodeID id;
        if (parallel && ch.slot(after) != nullptr) id = ch.addParallel(after);
        else
        {
            if (ch.slot(after) == nullptr)
            {
                after = ch.audioIn;
                for (auto& w : ch.wires()) if (w.to == ch.audioOut && ch.slot(w.from) != nullptr) after = w.from;
            }
            id = ch.insertAfter(after);
        }
        if (path.isNotEmpty())
        {
            juce::String name, err;
            auto plug = createPluginForChain(path, 0, name, err);
            if (plug != nullptr) { ch.slot(id)->setPlugin(std::move(plug), name, path, 0); library.recordOpened(path); }
            else std::cerr << "CHAIN: " << err << "\n";
        }
        ch.refresh();
        return id;
    }

    static juce::File chainsDir() { auto d = zoro::appDataDir().getChildFile("chains"); d.createDirectory(); return d; }

    void saveChainInteractive()
    {
        if (session == nullptr) return;
        chainChooser = std::make_unique<juce::FileChooser>("Save chain", chainsDir().getChildFile("My chain.zchain"), "*.zchain");
        chainChooser->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::warnAboutOverwriting,
            [this](const juce::FileChooser& fc)
            {
                const auto f = fc.getResult();
                if (f == juce::File() || session == nullptr) return;
                f.withFileExtension(".zchain").replaceWithText(juce::JSON::toString(session->chain.toVar(), false));
            });
    }

    void loadChainInteractive()
    {
        chainChooser = std::make_unique<juce::FileChooser>("Load chain", chainsDir(), "*.zchain");
        chainChooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
            [this](const juce::FileChooser& fc)
            {
                const auto problems = loadChainFile(fc.getResult());
                if (! problems.isEmpty())
                    juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, "Chain loaded with problems", problems.joinIntoString("\n"));
            });
    }

    juce::StringArray loadChainFile(const juce::File& f)
    {
        if (session == nullptr || ! f.existsAsFile()) return { "file not found" };
        detachStudio();
        instance = nullptr; pluginInChain = false;
        const auto problems = session->chain.fromVar(juce::JSON::parse(f),
            [this](const juce::String& path, int idx, juce::String& name, juce::String& e) { return createPluginForChain(path, idx, name, e); });
        focusChainNode(session->chain.getFocused());
        return problems;
    }

    void resetChain()
    {
        if (session == nullptr) return;
        detachStudio();
        instance = nullptr; pluginInChain = false; pluginName = {}; pluginPath = {};
        session->chain.resetToSingleSlot();
        if (workshop != nullptr) workshop->setCurrentPlugin({});
    }

    // Creates a plugin instance (VST3 or JSFX) for a chain node. Message thread.
    std::shared_ptr<juce::AudioProcessor> createPluginForChain(const juce::String& path, int descIndex, juce::String& nameOut, juce::String& error)
    {
        const juce::File f(path);
        if (! f.exists()) { error = "not found: " + path; return {}; }
        if (f.hasFileExtension(".jsfx"))
        {
            auto jsfx = createJsfxAdapter(f);
            auto* adapter = dynamic_cast<JsfxAdapterProcessor*>(jsfx.get());
            if (adapter == nullptr || ! adapter->isCompiled()) { error = "JSFX could not be compiled"; return {}; }
            nameOut = adapter->getName();
            std::shared_ptr<juce::AudioProcessor> p(std::move(jsfx));
            return p;
        }
        juce::VST3PluginFormat format;
        juce::OwnedArray<juce::PluginDescription> descs;
        format.findAllTypesForFile(descs, path);
        if (descs.isEmpty()) { error = "no VST3 plugin in " + f.getFileName(); return {}; }
        auto* d = descs[juce::jlimit(0, descs.size() - 1, descIndex)];
        nameOut = d->name;
        std::unique_ptr<juce::AudioPluginInstance> inst = format.createInstanceFromDescription(*d, 44100.0, 512);
        if (inst == nullptr)
        {
            const int layouts[][2] = { { 2, 2 }, { 0, 2 }, { 2, 0 }, { 1, 2 }, { 0, 1 }, { 1, 1 }, { 2, 1 }, { 1, 0 } };
            for (const auto& lay : layouts)
            {
                auto dd = *d; dd.numInputChannels = lay[0]; dd.numOutputChannels = lay[1];
                inst = format.createInstanceFromDescription(dd, 44100.0, 512);
                if (inst != nullptr) break;
            }
        }
        if (inst == nullptr) { error = "could not create an instance of " + d->name; return {}; }
        std::shared_ptr<juce::AudioProcessor> p(std::move(inst));
        return p;
    }

    // Shows another chain node's plugin in the review area (its editor, parameters, audits...).
    bool focusChainNode(juce::AudioProcessorGraph::NodeID id)
    {
        if (session == nullptr) return false;
        auto* slot = session->chain.slot(id);
        if (slot == nullptr) return false;
        signalTimer = nullptr;
        activeMainComponent = nullptr;
        if (workshop != nullptr) { workshop->setPresetTarget(nullptr, {}, {}); workshop->setReviewComponent(nullptr); }
        editorPtr = nullptr;
        mainComponent = nullptr;
        session->chain.setFocused(id);
        instance = slot->getPlugin();
        pluginInChain = instance != nullptr;
        if (instance == nullptr) { pluginName = {}; pluginPath = {}; return true; }
        pluginName = slot->getPluginName(); pluginPath = slot->getPluginPath();
        pluginDir = juce::File(pluginPath).getParentDirectory();
        selectedDescriptionIndex = slot->getDescriptionIndex();
        if (mainWindow != nullptr) mainWindow->setName("Zoro VST Viewer 3 - " + pluginName);
        auto* editor = instance->createEditorIfNeeded();
        editorPtr = editor;
        mainComponent = std::make_unique<MainComponent>(
            *instance, editor, pluginName, pluginVersion, pluginPath,
            instance->getMainBusNumInputChannels(), instance->getMainBusNumOutputChannels(),
            instance->getNumPrograms(), instance->getLatencySamples(),
            static_cast<double>(instance->getTailLengthSeconds()), callbacks, *session, &tracks);
        activeMainComponent = mainComponent.get();
        if (workshop != nullptr) mainComponent->setInShell(true);
        if (auto* diagPanel = dynamic_cast<DiagnosticsPanel*>(mainComponent->getTabContent(2)))
            diagPanel->onExport = [this]() { exportReportInteractive(); };
        if (workshop != nullptr)
        {
            workshop->setCurrentPlugin(pluginPath);
            workshop->setReviewComponent(std::unique_ptr<juce::Component>(mainComponent.release()));
            workshop->setPresetTarget(instance.get(), pluginName, pluginPath);
        }
        fitWindowToEditor(editor);
        return true;
    }

    juce::var describeChain() const
    {
        if (session == nullptr) return {};
        auto& ch = session->chain;
        juce::Array<juce::var> nodes;
        for (auto id : ch.slotIds())
        {
            auto* sl = ch.slot(id);
            nodes.add(obj({ { "id", (int) id.uid }, { "plugin", sl->getPluginName() }, { "path", sl->getPluginPath() },
                            { "focused", id == ch.getFocused() }, { "bypass", sl->bypass.load() }, { "mute", sl->mute.load() },
                            { "wet", (double) sl->wet.load() }, { "gainDb", (double) sl->gainDb.load() },
                            { "latency", sl->getPluginLatency() }, { "cpuPct", (double) sl->cpuPercent() },
                            { "nonFinite", (juce::int64) sl->nonFiniteCount() }, { "blowups", sl->blowupCount() },
                            { "threw", sl->hasThrown() }, { "externalUse", sl->isInExternalUse() }
                           #if ZORO_VIEWER_RMT
                            , { "rmtLinked", sl->isLinked() }, { "rmtLufsS", (double) sl->rmtCore().loudness().shortTerm }
                           #endif
                          }));
        }
        juce::Array<juce::var> ws;
        auto name = [&ch](juce::AudioProcessorGraph::NodeID n) -> juce::var { return n == ch.audioIn ? juce::var("in") : n == ch.audioOut ? juce::var("out") : juce::var((int) n.uid); };
        for (auto& w : ch.wires()) ws.add(obj({ { "from", name(w.from) }, { "to", name(w.to) }, { "sidechain", w.sidechain } }));
        return obj({ { "nodes", nodes }, { "wires", ws }, { "latency", ch.totalLatency() } });
    }

    // Legacy tools (diagnosis tone, audits, runtime proof) call prepareToPlay / processBlock on the
    // plugin from the message thread. While they do, its chain slot passes audio through.
    void borrowPluginForTools()  { if (auto* s = liveSlot()) s->beginExternalUse(); }
    void returnPluginFromTools() { if (auto* s = liveSlot()) s->endExternalUse(); }

    // ── Helpers used by the Runtime Proof controller ──
    juce::String getVstPath() const { return pluginPath; }

    juce::File defaultProofRoot() const
    {
        return juce::File(pluginPath).getParentDirectory().getParentDirectory();
    }

    void applyStateByName(const juce::String& state)
    {
        if (state == "preview-signal")
        {
            applyState("default", juce::String());
            return;
        }
        applyState(state, juce::String());
    }

    void setPreview(bool on)
    {
        if (on && signalTimer == nullptr)
        {
            signalTimer = std::make_unique<SignalTimer>(*instance, 512, activeProbeSignal, 0x5EED);
            signalTimer->startTimerHz(30);
        }
        else if (!on && signalTimer != nullptr)
        {
            signalTimer = nullptr;
        }
    }

    juce::Image captureEditorImage()
    {
        if (editorPtr == nullptr) return {};
        juce::Image img = editorPtr->createComponentSnapshot(editorPtr->getLocalBounds(), false);
        lastCaptureMethod = "juce-component-snapshot";

#if JUCE_WINDOWS
        if (!imageHasVisualContent(img))
        {
            img = captureEditorFromScreen(true);
        }
#endif

#if JUCE_WINDOWS
        if (referenceCapture.isValid() && imageSimilarity(referenceCapture, img) < 0.70f)
            img = captureEditorFromScreen(false);
#endif

        return img;
    }

    bool writeEditorPng(juce::Image img, const juce::File& png, juce::String captureMethod)
    {
        lastCaptureMethod = std::move(captureMethod);

        lastCaptureValid = imageHasVisualContent(img);
        lastCaptureWidth = img.getWidth();
        lastCaptureHeight = img.getHeight();
        if (!lastCaptureValid)
        {
            std::cerr << "VIEWER_FAIL: snapshot is blank or visually empty\n";
            writeSnapshotProof(png, false);
            return false;
        }
        if (!referenceCapture.isValid()) referenceCapture = img.createCopy();

        png.getParentDirectory().createDirectory();
        // FileOutputStream may preserve stale bytes when a previous, larger
        // capture already exists. Remove the old artifact so the PNG header,
        // decoded dimensions, and proof manifest always describe one frame.
        if (png.existsAsFile() && !png.deleteFile())
        {
            std::cerr << "VIEWER_FAIL: could not replace existing snapshot\n";
            writeSnapshotProof(png, false);
            return false;
        }
        juce::FileOutputStream out(png);
        const bool written = out.openedOk() && juce::PNGImageFormat().writeImageToStream(img, out);
        writeSnapshotProof(png, written);
        return written;
    }

    bool saveEditorPng(const juce::File& png)
    {
        auto img = captureEditorImage();
        return writeEditorPng(img, png, lastCaptureMethod);
    }

    void captureCommandLineScreenshot(const juce::String& shotPath, int attempt)
    {
        if (attempt == 0)
        {
            cliBestCapture = {};
            cliBestCaptureMethod = "none";
            cliBestCaptureScore = -1.0f;
        }

        prepareEditorForCapture();
        juce::Timer::callAfterDelay(attempt == 0 ? 300 : 600, [this, shotPath, attempt]()
        {
            auto candidate = captureEditorImage();
            const auto candidateMethod = lastCaptureMethod;
            const auto score = imageVisualScore(candidate);
            if (score > cliBestCaptureScore)
            {
                cliBestCapture = candidate.createCopy();
                cliBestCaptureMethod = candidateMethod;
                cliBestCaptureScore = score;
            }

            if (attempt < 3)
            {
                captureCommandLineScreenshot(shotPath, attempt + 1);
                return;
            }

            juce::File f(shotPath);
            const bool ok = writeEditorPng(cliBestCapture, f, cliBestCaptureMethod + "-best-of-4");
            std::cout << (ok ? "Snapshot: " : "Snapshot FAILED: ")
                      << f.getFullPathName() << "\n";
            std::cout.flush();
            if (!ok) setApplicationReturnValue(1);
            quit();
        });
    }

    juce::String getLastCaptureMethod() const { return lastCaptureMethod; }
    bool wasLastCaptureValid() const { return lastCaptureValid; }
    int getLastCaptureWidth() const { return lastCaptureWidth; }
    int getLastCaptureHeight() const { return lastCaptureHeight; }

    void prepareEditorForCapture()
    {
        if (editorPtr == nullptr) return;
#if JUCE_WINDOWS
        // Keep hover-only states and tooltips out of an automated proof frame.
        // v2.5 did this with SetCursorPos(0, 0), which yanked the user's real mouse to the
        // corner of the screen on every capture (and in every background preview capture).
        // v3 never moves the cursor: it tells the editor's windows the mouse has left instead.
        if (auto* top = editorPtr->getTopLevelComponent())
            if (auto* peer = top->getPeer())
                if (auto root = static_cast<HWND>(peer->getNativeHandle()))
                {
                    PostMessage(root, WM_MOUSELEAVE, 0, 0);
                    EnumChildWindows(root, [](HWND child, LPARAM) -> BOOL { PostMessage(child, WM_MOUSELEAVE, 0, 0); return TRUE; }, 0);
                }
#endif
        editorPtr->repaint();
        if (auto* top = editorPtr->getTopLevelComponent()) top->repaint();
    }

    void resetCaptureReference() { referenceCapture = {}; }

    static float imageSimilarity(const juce::Image& a, const juce::Image& b)
    {
        if (!a.isValid() || !b.isValid() || a.getBounds() != b.getBounds()) return 0.0f;
        int same = 0, total = 0;
        const int stepX = juce::jmax(1, a.getWidth() / 120), stepY = juce::jmax(1, a.getHeight() / 80);
        for (int y = 0; y < a.getHeight(); y += stepY)
            for (int x = 0; x < a.getWidth(); x += stepX)
            {
                const auto x1 = a.getPixelAt(x, y), x2 = b.getPixelAt(x, y);
                if (std::abs(static_cast<int>(x1.getRed()) - static_cast<int>(x2.getRed())) <= 4
                    && std::abs(static_cast<int>(x1.getGreen()) - static_cast<int>(x2.getGreen())) <= 4
                    && std::abs(static_cast<int>(x1.getBlue()) - static_cast<int>(x2.getBlue())) <= 4) ++same;
                ++total;
            }
        return total > 0 ? static_cast<float>(same) / static_cast<float>(total) : 0.0f;
    }

    static bool imageHasVisualContent(const juce::Image& image)
    {
        if (!image.isValid() || image.getWidth() < 2 || image.getHeight() < 2)
            return false;

        int minLum = 255, maxLum = 0, visiblePixels = 0, uniqueColours = 0;
        std::array<bool, 4096> colourBuckets {};
        const int stepX = juce::jmax(1, image.getWidth() / 160);
        const int stepY = juce::jmax(1, image.getHeight() / 100);
        int sampled = 0;
        for (int y = 0; y < image.getHeight(); y += stepY)
            for (int x = 0; x < image.getWidth(); x += stepX)
            {
                const auto c = image.getPixelAt(x, y);
                const int lum = (54 * c.getRed() + 183 * c.getGreen() + 19 * c.getBlue()) / 256;
                minLum = juce::jmin(minLum, lum);
                maxLum = juce::jmax(maxLum, lum);
                if (c.getAlpha() > 8 && lum > 3) ++visiblePixels;
                const int bucket = ((c.getRed() >> 4) << 8) | ((c.getGreen() >> 4) << 4) | (c.getBlue() >> 4);
                if (!colourBuckets[static_cast<size_t>(bucket)])
                {
                    colourBuckets[static_cast<size_t>(bucket)] = true;
                    ++uniqueColours;
                }
                ++sampled;
            }
        // A few painted controls on an otherwise black editor is not proof.
        // Zoro canvases use dark-but-visible root surfaces, so a complete frame
        // should paint at least 45% of the sampled client area above near-black.
        return maxLum >= 20 && maxLum - minLum >= 8 && uniqueColours >= 12
            && visiblePixels >= juce::jmax(4, sampled * 45 / 100);
    }

    static float imageVisualScore(const juce::Image& image)
    {
        if (!image.isValid()) return -1.0f;
        int visible = 0, sampled = 0, minLum = 255, maxLum = 0;
        std::array<bool, 4096> buckets {};
        int unique = 0;
        const int stepX = juce::jmax(1, image.getWidth() / 160);
        const int stepY = juce::jmax(1, image.getHeight() / 100);
        for (int y = 0; y < image.getHeight(); y += stepY)
            for (int x = 0; x < image.getWidth(); x += stepX)
            {
                const auto c = image.getPixelAt(x, y);
                const int lum = (54 * c.getRed() + 183 * c.getGreen() + 19 * c.getBlue()) / 256;
                minLum = juce::jmin(minLum, lum);
                maxLum = juce::jmax(maxLum, lum);
                if (c.getAlpha() > 8 && lum > 3) ++visible;
                const int bucket = ((c.getRed() >> 4) << 8) | ((c.getGreen() >> 4) << 4) | (c.getBlue() >> 4);
                if (!buckets[static_cast<size_t>(bucket)]) { buckets[static_cast<size_t>(bucket)] = true; ++unique; }
                ++sampled;
            }
        const auto coverage = sampled > 0 ? static_cast<float>(visible) / static_cast<float>(sampled) : 0.0f;
        return coverage * 1000.0f + static_cast<float>(unique) * 0.25f
             + static_cast<float>(maxLum - minLum);
    }

#if JUCE_WINDOWS
    juce::Image captureEditorFromScreen(bool preferPrintWindow)
    {
        auto* top = editorPtr->getTopLevelComponent();
        if (top == nullptr || top->getPeer() == nullptr)
            return {};

        auto hwnd = static_cast<HWND>(top->getPeer()->getNativeHandle());
        if (hwnd == nullptr) return {};

        const auto editorInTop = top->getLocalArea(editorPtr, editorPtr->getLocalBounds());
        POINT clientOrigin { 0, 0 };
        if (!ClientToScreen(hwnd, &clientOrigin)) return {};
        const double scale = static_cast<double>(GetDpiForWindow(hwnd)) / 96.0;
        const juce::Rectangle<int> bounds(
            clientOrigin.x + juce::roundToInt(editorInTop.getX() * scale),
            clientOrigin.y + juce::roundToInt(editorInTop.getY() * scale),
            juce::roundToInt(editorInTop.getWidth() * scale),
            juce::roundToInt(editorInTop.getHeight() * scale));
        if (bounds.isEmpty()) return {};

        if (! thumbnailMode) { ShowWindow(hwnd, SW_RESTORE); BringWindowToTop(hwnd); SetForegroundWindow(hwnd); }
        UpdateWindow(hwnd);

        RECT windowRect {};
        if (!GetWindowRect(hwnd, &windowRect)) return {};
        const int captureWidth = windowRect.right - windowRect.left;
        const int captureHeight = windowRect.bottom - windowRect.top;
        const int cropX = bounds.getX() - windowRect.left;
        const int cropY = bounds.getY() - windowRect.top;
        if (captureWidth <= 0 || captureHeight <= 0 || cropX < 0 || cropY < 0
            || cropX + bounds.getWidth() > captureWidth || cropY + bounds.getHeight() > captureHeight)
            return {};

        HDC screen = GetDC(nullptr);
        if (screen == nullptr) return {};
        HDC memory = CreateCompatibleDC(screen);
        BITMAPINFO info {};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = captureWidth;
        info.bmiHeader.biHeight = -captureHeight;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void* pixels = nullptr;
        HBITMAP bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
        if (memory == nullptr || bitmap == nullptr || pixels == nullptr)
        {
            if (bitmap != nullptr) DeleteObject(bitmap);
            if (memory != nullptr) DeleteDC(memory);
            ReleaseDC(nullptr, screen);
            return {};
        }

        auto old = SelectObject(memory, bitmap);
        BOOL copied = preferPrintWindow ? PrintWindow(hwnd, memory, 2 /* PW_RENDERFULLCONTENT */) : FALSE;
        lastCaptureMethod = "windows-print-window";
        if (!copied && ! thumbnailMode)
        {
            copied = BitBlt(memory, 0, 0, captureWidth, captureHeight,
                            screen, windowRect.left, windowRect.top, SRCCOPY | CAPTUREBLT);
            lastCaptureMethod = "windows-screen-capture";
        }
        juce::Image result;
        if (copied)
        {
            result = juce::Image(juce::Image::ARGB, bounds.getWidth(), bounds.getHeight(), true);
            const auto* bgra = static_cast<const uint8_t*>(pixels);
            for (int y = 0; y < bounds.getHeight(); ++y)
                for (int x = 0; x < bounds.getWidth(); ++x)
                {
                    const auto* p = bgra + ((y + cropY) * captureWidth + x + cropX) * 4;
                    result.setPixelAt(x, y, juce::Colour(p[2], p[1], p[0]));
                }
        }
        SelectObject(memory, old);
        DeleteObject(bitmap);
        DeleteDC(memory);
        ReleaseDC(nullptr, screen);
        return result;
    }
#endif

    void writeSnapshotProof(const juce::File& png, bool written)
    {
        auto proof = std::make_unique<juce::DynamicObject>();
        proof->setProperty("plugin", pluginName);
        proof->setProperty("vst3_path", pluginPath.replace("\\", "/"));
        proof->setProperty("screenshot", png.getFullPathName().replace("\\", "/"));
        proof->setProperty("width", lastCaptureWidth);
        proof->setProperty("height", lastCaptureHeight);
        proof->setProperty("capture_method", lastCaptureMethod);
        proof->setProperty("visual_content_valid", lastCaptureValid);
        proof->setProperty("png_written", written);
        proof->setProperty("captured_at", juce::Time::getCurrentTime().toISO8601(true));
        proof->setProperty("viewer_version", getApplicationVersion());
        proof->setProperty("plugin_binary_sha256", zoro::AuditEngine::binaryHash(juce::File(pluginPath)));
        proof->setProperty("viewer_sha256", zoro::AuditEngine::binaryHash(
            juce::File::getSpecialLocation(juce::File::currentExecutableFile)));
        writeVarToFile(juce::var(proof.release()),
                       png.getSiblingFile(png.getFileName() + ".proof.json"));
    }

    void onRuntimeProofDone(const juce::File& root)
    {
        juce::File manifest = root.getChildFile("reports")
                                  .getChildFile("runtimeproof")
                                  .getChildFile("runtimeproof_manifest.json");
        std::cout << "Runtime proof manifest: " << manifest.getFullPathName() << "\n";
        std::cout << "  (ingest with: zoro vst runtimeproof --plugin \""
                  << root.getFullPathName() << "\")\n";
        std::cout.flush();
        if (pendingFullAuditRoot != juce::File() && pendingFullAuditRoot == root)
        {
            generateFullAudit(root, manifest);
            pendingFullAuditRoot = juce::File();
        }
    }

    void chooseFullAuditInteractive()
    {
        juce::FileChooser chooser("Choose full audit output folder", defaultProofRoot(), "*");
        if (!chooser.browseForDirectory()) return;
        pendingFullAuditRoot = chooser.getResult();
        pendingFullAuditRoot.createDirectory();
        launchRuntimeProof(*this, pendingFullAuditRoot, pluginName, false);
    }

    void saveBoxEditorUiProof(const juce::File& store, const juce::String& saveKind)
    {
        if (boxEditorWindow == nullptr || boxEditorWindow->getContentComponent() == nullptr) return;
        auto* sourceEditor = dynamic_cast<zoro::BoxContractEditorComponent*>(boxEditorWindow->getContentComponent());
        if (sourceEditor == nullptr || !sourceEditor->getScreenshot().isValid()) return;

        zoro::BoxContractEditorComponent proofEditor(sourceEditor->getContract(), sourceEditor->getScreenshot(), {});
        proofEditor.setSize(1240, 820);
        proofEditor.resized();
        const auto image = proofEditor.createComponentSnapshot(proofEditor.getLocalBounds(), false);
        const auto proofFile = store.getChildFile("box-editor-proof.png");
        proofFile.deleteFile();
        bool written = false;
        if (image.isValid() && image.getWidth() > 0 && image.getHeight() > 0)
        {
            juce::FileOutputStream stream(proofFile);
            written = stream.openedOk() && juce::PNGImageFormat().writeImageToStream(image, stream);
        }
        auto proof = std::make_unique<juce::DynamicObject>();
        proof->setProperty("status", written ? "PASS" : "FAIL_MISSING_PROOF");
        proof->setProperty("plugin", pluginName); proof->setProperty("save_kind", saveKind);
        proof->setProperty("width", image.getWidth()); proof->setProperty("height", image.getHeight());
        proof->setProperty("screenshot", proofFile.getFullPathName().replace("\\", "/"));
        proof->setProperty("captured_at", juce::Time::getCurrentTime().toISO8601(true));
        writeVarToFile(juce::var(proof.release()), store.getChildFile("box-editor-proof.json"));
    }

    void openBoxContractEditor()
    {
        if (editorPtr == nullptr) return;
        const auto store = persistentPluginStore(); store.createDirectory();
        const auto snapshot = store.getChildFile("box-editor-source.png");
        snapshot.deleteFile();
        if (!saveEditorPng(snapshot)) { std::cerr << "BOX_EDITOR_FAIL: could not capture editor\n"; return; }
        const auto image = juce::ImageFileFormat::loadFrom(snapshot);
        if (!image.isValid()) { std::cerr << "BOX_EDITOR_FAIL: captured source image could not be decoded\n"; return; }
        const auto stable = store.getChildFile("layout-contract.json");
        const auto draft = store.getChildFile("layout-contract.draft.json");
        zoro::BoxContract contract;
        if (draft.existsAsFile()) contract = zoro::BoxContract::load(draft);
        else if (stable.existsAsFile()) contract = zoro::BoxContract::load(stable);
        if (contract.error.isNotEmpty() || contract.width != image.getWidth() || contract.height != image.getHeight())
            contract = zoro::BoxContract::inferred(image.getWidth(), image.getHeight());

        auto saveHandler = [this, store](const zoro::BoxContract& edited, bool approved)
        {
            auto saved = edited;
            saved.provenance = approved ? "declared" : "draft";
            saved.sourcePath = approved ? store.getChildFile("layout-contract.json").getFullPathName()
                                        : store.getChildFile("layout-contract.draft.json").getFullPathName();
            const auto json = juce::JSON::toString(saved.toVar(), true);
            if (approved)
            {
                const auto versions = store.getChildFile("contract-versions"); versions.createDirectory();
                const auto stamp = juce::Time::getCurrentTime().formatted("%Y%m%d-%H%M%S");
                versions.getChildFile(stamp + ".json").replaceWithText(json);
                store.getChildFile("layout-contract.json").replaceWithText(json);
                store.getChildFile("layout-contract.draft.json").deleteFile();
            }
            else store.getChildFile("layout-contract.draft.json").replaceWithText(json);
            saveBoxEditorUiProof(store, approved ? "approved" : "draft");
        };
        auto content = std::make_unique<zoro::BoxContractEditorComponent>(contract, image, saveHandler);
        boxEditorWindow = std::make_unique<zoro::BoxContractEditorWindow>(pluginName, std::move(content));
    }

    juce::var writeResponsiveSizeProof(const juce::File& runtimeDir, const juce::File& auditOut)
    {
        auto root = std::make_unique<juce::DynamicObject>();
        auto states = juce::Array<juce::var>();
        if (editorPtr == nullptr)
        {
            root->setProperty("status", "FAIL_MISSING_PROOF");
            return juce::var(root.release());
        }
        const auto original = juce::Point<int>(editorPtr->getWidth(), editorPtr->getHeight());
        auto even = [](int value) { value = juce::jmax(2, value); return value - (value & 1); };
        int minW = even(juce::roundToInt(original.x * 0.75)), minH = even(juce::roundToInt(original.y * 0.75));
        int maxW = even(juce::roundToInt(original.x * 1.25)), maxH = even(juce::roundToInt(original.y * 1.25));
        if (auto* constrainer = editorPtr->getConstrainer())
        {
            if (constrainer->getMinimumWidth() > 0) minW = even(constrainer->getMinimumWidth());
            if (constrainer->getMinimumHeight() > 0) minH = even(constrainer->getMinimumHeight());
            if (constrainer->getMaximumWidth() > 0 && constrainer->getMaximumWidth() < 4096) maxW = even(constrainer->getMaximumWidth());
            if (constrainer->getMaximumHeight() > 0 && constrainer->getMaximumHeight() < 4096) maxH = even(constrainer->getMaximumHeight());
        }
        minW = juce::jlimit(juce::jmin(240, original.x), original.x, minW);
        minH = juce::jlimit(juce::jmin(180, original.y), original.y, minH);
        maxW = juce::jlimit(original.x, 1600, maxW); maxH = juce::jlimit(original.y, 1200, maxH);

        auto labelImage = [](const juce::File& raw, const juce::File& overlay, const juce::String& label)
        {
            auto image = juce::ImageFileFormat::loadFrom(raw); if (!image.isValid()) return false;
            image = image.createCopy();
            { juce::Graphics g(image); g.setColour(juce::Colours::black.withAlpha(0.86f)); g.fillRoundedRectangle(6.0f, 6.0f, 250.0f, 28.0f, 4.0f);
              g.setColour(juce::Colours::cyan); g.setFont(13.0f); g.drawText(label, 12, 6, 238, 28, juce::Justification::centredLeft); }
            juce::FileOutputStream stream(overlay); return stream.openedOk() && juce::PNGImageFormat().writeImageToStream(image, stream);
        };
        auto addState = [&](const juce::String& name, juce::Point<int> requested, const juce::File& raw, bool capture)
        {
            if (capture) { editorPtr->setSize(requested.x, requested.y); prepareEditorForCapture(); saveEditorPng(raw); }
            const juce::Point<int> actual(editorPtr->getWidth(), editorPtr->getHeight());
            const auto overlay = auditOut.getChildFile("responsive_" + name + "_overlay.png");
            const bool imageOk = labelImage(raw, overlay, name.toUpperCase() + "  " + juce::String(actual.x) + "×" + juce::String(actual.y));
            auto state = std::make_unique<juce::DynamicObject>();
            state->setProperty("name", name); state->setProperty("requested_width", requested.x); state->setProperty("requested_height", requested.y);
            state->setProperty("actual_width", actual.x); state->setProperty("actual_height", actual.y);
            state->setProperty("changed_from_default", actual != original); state->setProperty("image_valid", imageOk);
            state->setProperty("overlay", overlay.getFileName()); states.add(juce::var(state.release()));
            return actual;
        };

        const auto defaultRaw = runtimeDir.getChildFile("default.png");
        editorPtr->setSize(original.x, original.y);
        const auto defaultActual = addState("default", original, defaultRaw, false);
        bool minChanged = false, maxChanged = false;
        if (editorPtr->isResizable())
        {
            const auto minActual = addState("minimum", { minW, minH }, auditOut.getChildFile("responsive_minimum.png"), true);
            minChanged = minActual != defaultActual;
            const auto maxActual = addState("maximum", { maxW, maxH }, auditOut.getChildFile("responsive_maximum.png"), true);
            maxChanged = maxActual != defaultActual;
            editorPtr->setSize(original.x, original.y); prepareEditorForCapture();
        }
        root->setProperty("resizable", editorPtr->isResizable()); root->setProperty("states", juce::var(states));
        root->setProperty("status", !editorPtr->isResizable() ? "PASS_FIXED_SIZE" : (minChanged && maxChanged ? "PASS" : "MANUAL_HOST_RESIZE_REQUIRED"));
        root->setProperty("note", editorPtr->isResizable() ? "minimum and maximum use declared constrainer limits when practical, otherwise 75% and 125% probes; requested and actual sizes are both recorded"
                                                            : "fixed-size editor has one supported canvas state");
        return juce::var(root.release());
    }

    juce::String stablePluginKey() const
    {
        auto key = pluginName.toLowerCase().retainCharacters("abcdefghijklmnopqrstuvwxyz0123456789-_");
        if (key.isEmpty()) key = juce::String::toHexString(pluginPath.hashCode64());
        return key;
    }

    juce::File persistentPluginStore() const
    {
        return zoro::pluginLogsDir().getChildFile(stablePluginKey());
    }

    zoro::BoxContract resolveBoxContract(const juce::File& auditOut)
    {
        const auto stableFile = persistentPluginStore().getChildFile("layout-contract.json");
        const auto bundleFile = juce::File(pluginPath);
        const auto workspaceContract = bundleFile.getParentDirectory().getParentDirectory()
            .getChildFile("contracts")
            .getChildFile(bundleFile.getFileNameWithoutExtension() + ".layout.json");
        zoro::BoxContract contract;
        bool loaded = false, generated = false, explicitValid = false;
        juce::String requestedError;
        if (requestedLayoutContractPath.isNotEmpty())
        {
            contract = zoro::BoxContract::load(juce::File(requestedLayoutContractPath));
            loaded = contract.error.isEmpty();
            explicitValid = loaded;
            requestedError = contract.error;
            if (loaded && contract.provenance == "auto_generated_inferred")
                contract.provenance = "declared";
        }
        else if (workspaceContract.existsAsFile())
        {
            contract = zoro::BoxContract::load(workspaceContract);
            loaded = contract.error.isEmpty();
            explicitValid = loaded;
            if (loaded && !contract.isDeclared())
                contract.provenance = "declared";
        }
        else if (stableFile.existsAsFile())
        {
            contract = zoro::BoxContract::load(stableFile);
            loaded = contract.error.isEmpty();
            if (loaded && contract.provenance == "auto_generated_inferred" && contract.generatorVersion < 2)
                loaded = false;
        }
        if (!loaded)
        {
            contract = zoro::BoxContract::inferred(editorPtr != nullptr ? editorPtr->getWidth() : lastEditorW,
                                                     editorPtr != nullptr ? editorPtr->getHeight() : lastEditorH);
            generated = true;
            if (requestedLayoutContractPath.isNotEmpty())
                contract.error = "requested contract could not be loaded: " + requestedError;
        }
        contract.sourcePath = requestedLayoutContractPath.isNotEmpty() ? requestedLayoutContractPath
                             : workspaceContract.existsAsFile() ? workspaceContract.getFullPathName()
                             : stableFile.existsAsFile() ? stableFile.getFullPathName() : "auto-generated";
        writeVarToFile(contract.toVar(), auditOut.getChildFile("layout_contract.json"));
        persistentPluginStore().createDirectory();
        if (explicitValid || (generated && requestedLayoutContractPath.isEmpty()))
            stableFile.replaceWithText(juce::JSON::toString(contract.toVar(), true));
        currentBoxContract = contract;
        return contract;
    }

    static juce::String auditStatus(const juce::var& value)
    {
        if (auto* object = value.getDynamicObject()) return object->getProperty("status").toString();
        return "FAIL";
    }

    void generateFullAudit(const juce::File& root, const juce::File& runtimeManifest)
    {
        setPreview(false);
        const auto out = root.getChildFile("reports").getChildFile("full-audit");
        out.createDirectory();

        auto identity = std::make_unique<juce::DynamicObject>();
        identity->setProperty("plugin", pluginName);
        identity->setProperty("plugin_version", pluginVersion);
        identity->setProperty("plugin_description_count", lastDescriptionCount);
        identity->setProperty("selected_description_index", selectedDescriptionIndex);
        auto descriptionArray = juce::Array<juce::var>(); for (const auto& name : descriptionNames) descriptionArray.add(name);
        identity->setProperty("descriptions", juce::var(descriptionArray));
        identity->setProperty("vst3_path", pluginPath.replace("\\", "/"));
        identity->setProperty("plugin_binary_sha256", zoro::AuditEngine::binaryHash(juce::File(pluginPath)));
        identity->setProperty("viewer_version", getApplicationVersion());
        identity->setProperty("viewer_sha256", zoro::AuditEngine::binaryHash(
            juce::File::getSpecialLocation(juce::File::currentExecutableFile)));
        identity->setProperty("captured_at", juce::Time::getCurrentTime().toISO8601(true));
        identity->setProperty("status", "PASS");
        const juce::var identityVar(identity.release());

        const auto parameterAudit = zoro::AuditEngine::parameterAudit(*instance);
        const auto stateAudit = zoro::AuditEngine::stateRoundTrip(*instance);
        const auto dspAudit = zoro::AuditEngine::dspTorture(*instance);
        const auto processingMatrix = zoro::AuditEngine::processingMatrix(*instance);
        const auto latencyAudit = zoro::AuditEngine::latencyAudit(*instance);
        const auto channelAudit = zoro::AuditEngine::channelLayoutAudit(*instance);
        const auto nativeLayoutAudit = zoro::AuditEngine::layoutComboAudit(editorPtr);
        const auto boxContract = resolveBoxContract(out);
        const auto layoutAudit = zoro::BoxAudit::run(boxContract, editorPtr != nullptr ? editorPtr->getWidth() : 0,
                                                     editorPtr != nullptr ? editorPtr->getHeight() : 0);
        currentLayoutAudit = layoutAudit;
        auto responsiveAudit = zoro::AuditEngine::responsiveAudit(editorPtr);
        const auto responsiveSizeProof = writeResponsiveSizeProof(root.getChildFile("reports").getChildFile("runtimeproof"), out);
        if (auto* responsive = responsiveAudit.getDynamicObject())
        {
            responsive->setProperty("size_proof", responsiveSizeProof);
            const auto sizeStatus = auditStatus(responsiveSizeProof);
            if (sizeStatus == "PASS" || sizeStatus == "PASS_FIXED_SIZE") responsive->setProperty("status", "PASS");
            else if (sizeStatus.contains("FAIL")) responsive->setProperty("status", sizeStatus);
        }
        const auto hostAudit = zoro::AuditEngine::hostDiscovery();

        writeVarToFile(identityVar, out.getChildFile("identity.json"));
        writeVarToFile(parameterAudit, out.getChildFile("parameter_map.json"));
        writeVarToFile(stateAudit, out.getChildFile("state_roundtrip.json"));
        writeVarToFile(dspAudit, out.getChildFile("dsp_torture.json"));
        writeVarToFile(processingMatrix, out.getChildFile("processing_matrix.json"));
        writeVarToFile(latencyAudit, out.getChildFile("latency_audit.json"));
        writeVarToFile(channelAudit, out.getChildFile("channel_layouts.json"));
        writeVarToFile(layoutAudit, out.getChildFile("layout_combo_audit.json"));
        writeVarToFile(nativeLayoutAudit, out.getChildFile("native_component_hierarchy.json"));
        writeVarToFile(responsiveAudit, out.getChildFile("responsive_audit.json"));
        writeVarToFile(responsiveSizeProof, out.getChildFile("responsive_size_proof.json"));
        writeVarToFile(hostAudit, out.getChildFile("host_adapters.json"));
        writeVisualDiff(root.getChildFile("reports").getChildFile("runtimeproof").getChildFile("default.png"),
                        root.getChildFile("reports").getChildFile("runtimeproof").getChildFile("bypass-on.png"),
                        out.getChildFile("state_visual_diff.png"));
        writeComboOverlay(root.getChildFile("reports").getChildFile("runtimeproof").getChildFile("default.png"),
                          out.getChildFile("combo_debug_overlay.png"), boxContract, layoutAudit);

        const juce::var gates[] = { identityVar, parameterAudit, stateAudit, dspAudit, processingMatrix, latencyAudit, channelAudit, layoutAudit, responsiveAudit, hostAudit };
        int pass = 0, warn = 0, fail = 0, manual = 0;
        for (const auto& gate : gates)
        {
            const auto status = auditStatus(gate);
            if (status == "PASS" || status == "CERTIFIED") ++pass;
            else if (status.contains("FAIL")) ++fail;
            else if (status.contains("MANUAL")) ++manual;
            else ++warn;
        }
        int score = 100;
        if (auditStatus(identityVar).contains("FAIL")) score -= 40;
        if (auditStatus(parameterAudit) == "WARN") score -= 5; else if (auditStatus(parameterAudit).contains("FAIL")) score -= 20;
        if (auditStatus(stateAudit).contains("FAIL")) score -= 25;
        if (auditStatus(dspAudit) == "WARN") score -= 10; else if (auditStatus(dspAudit).contains("FAIL")) score -= 40;
        if (auditStatus(processingMatrix).contains("FAIL")) score -= 35;
        if (auditStatus(latencyAudit).contains("FAIL")) score -= 20;
        if (auditStatus(channelAudit).contains("FAIL")) score -= 20;
        if (auditStatus(layoutAudit).contains("FAIL")) score -= 20;
        if (auditStatus(responsiveAudit).contains("FAIL")) score -= 15;
        score = juce::jlimit(0, 100, score);
        const int coverageScore = juce::roundToInt(100.0 * static_cast<double>(pass + warn + fail) / static_cast<double>(std::size(gates)));
        const juce::String finalStatus = fail > 0 ? "FAIL" : manual > 0 ? "MANUAL_STANDARD_REQUIRED" : warn > 0 ? "WARN" : "CERTIFIED";

        auto summary = std::make_unique<juce::DynamicObject>();
        summary->setProperty("plugin", pluginName);
        summary->setProperty("status", finalStatus);
        summary->setProperty("score", score);
        summary->setProperty("plugin_score", score);
        summary->setProperty("coverage_score", coverageScore);
        summary->setProperty("pass_gates", pass);
        summary->setProperty("warn_gates", warn);
        summary->setProperty("fail_gates", fail);
        summary->setProperty("manual_gates", manual);
        summary->setProperty("identity", identityVar);
        summary->setProperty("parameter_audit", parameterAudit);
        summary->setProperty("state_roundtrip", stateAudit);
        summary->setProperty("dsp_torture", dspAudit);
        summary->setProperty("processing_matrix", processingMatrix);
        summary->setProperty("latency_audit", latencyAudit);
        summary->setProperty("channel_layouts", channelAudit);
        summary->setProperty("layout_combo_audit", layoutAudit);
        summary->setProperty("responsive_audit", responsiveAudit);
        summary->setProperty("host_adapters", hostAudit);
        summary->setProperty("runtimeproof_manifest", runtimeManifest.getFullPathName().replace("\\", "/"));
        const juce::var summaryVar(summary.release());
        writeVarToFile(summaryVar, out.getChildFile("audit_summary.json"));

        auto scorecard = std::make_unique<juce::DynamicObject>();
        scorecard->setProperty("score", score);
        scorecard->setProperty("plugin_score", score);
        scorecard->setProperty("coverage_score", coverageScore);
        scorecard->setProperty("status", finalStatus);
        scorecard->setProperty("identity", auditStatus(identityVar));
        scorecard->setProperty("parameters", auditStatus(parameterAudit));
        scorecard->setProperty("state", auditStatus(stateAudit));
        scorecard->setProperty("dsp", auditStatus(dspAudit));
        scorecard->setProperty("processing_matrix", auditStatus(processingMatrix));
        scorecard->setProperty("latency", auditStatus(latencyAudit));
        scorecard->setProperty("channel_layouts", auditStatus(channelAudit));
        scorecard->setProperty("layout_combo", auditStatus(layoutAudit));
        scorecard->setProperty("responsive", auditStatus(responsiveAudit));
        scorecard->setProperty("host_adapters", auditStatus(hostAudit));
        writeVarToFile(juce::var(scorecard.release()), out.getChildFile("scorecard.json"));

        const auto runtimeRel = juce::String("../runtimeproof/");
        juce::String findingsHtml;
        auto addFinding = [&](const juce::String& severity, const juce::String& area, const juce::String& gateStatus)
        { if (gateStatus != "PASS") findingsHtml << "<div class='finding " << severity << "' data-severity='" << severity << "'><b>" << severity << " · " << area << "</b><br>" << gateStatus << "</div>"; };
        addFinding("BLOCKER", "DSP torture", auditStatus(dspAudit));
        addFinding("BLOCKER", "Processing matrix", auditStatus(processingMatrix));
        addFinding("MAJOR", "State round-trip", auditStatus(stateAudit));
        addFinding("MAJOR", "Latency", auditStatus(latencyAudit));
        addFinding("MINOR", "Parameter metadata", auditStatus(parameterAudit));
        addFinding("MANUAL", "Layout combo pack", auditStatus(layoutAudit));
        addFinding("MANUAL", "Responsive proof", auditStatus(responsiveAudit));
        addFinding("MANUAL", "Host adapters", auditStatus(hostAudit));
        juce::String boxViolationsHtml;
        if (auto* layoutObject = layoutAudit.getDynamicObject())
            if (auto* violations = layoutObject->getProperty("violations").getArray())
                for (const auto& value : *violations) if (auto* violation = value.getDynamicObject())
                    boxViolationsHtml << "<li><b>" << violation->getProperty("id").toString() << " · "
                        << violation->getProperty("code").toString() << "</b> — "
                        << violation->getProperty("message").toString() << "</li>";
        juce::String responsiveHtml = "<div class='card'><h2>Responsive size proof</h2><img src='responsive_default_overlay.png'>";
        if (out.getChildFile("responsive_minimum_overlay.png").existsAsFile())
            responsiveHtml << "<h3>Minimum</h3><img src='responsive_minimum_overlay.png'><h3>Maximum</h3><img src='responsive_maximum_overlay.png'>";
        responsiveHtml << "<p><a href='responsive_size_proof.json'>Requested and actual dimensions</a></p></div>";
        const auto html = "<!doctype html><html><head><meta charset='utf-8'><title>" + pluginName
            + " audit</title><style>body{font:15px Segoe UI;background:#07110d;color:#d8ffe8;margin:28px}"
              "h1{color:#55ffa1}.score{font-size:48px;font-weight:700}.PASS,.CERTIFIED{color:#55ffa1}"
              ".WARN,.MANUAL_STANDARD_REQUIRED{color:#ffd166}.FAIL{color:#ff5d73}"
              ".grid{display:grid;grid-template-columns:repeat(3,minmax(260px,1fr));gap:16px}"
              "img{width:100%;border:1px solid #28543c}.card{background:#0d1e16;padding:16px;border-radius:8px}"
              "code{color:#8ee7ff}.finding{padding:10px;margin:8px 0;background:#102219;border-left:4px solid #777}.BLOCKER{border-color:#ff315d}.MAJOR{border-color:#ff7b54}.MINOR{border-color:#ffd166}.MANUAL{border-color:#8ee7ff}button{margin:4px;padding:7px 12px}</style>"
              "<script>function f(s){document.querySelectorAll('.finding').forEach(x=>x.style.display=(s==='ALL'||x.dataset.severity===s)?'block':'none')}function boxLayer(f){document.getElementById('boxaudit').src=f}</script></head><body><h1>Zoro Plugin QA Studio</h1><div class='score "
            + finalStatus + "'>Plugin " + juce::String(score) + "/100 · Coverage " + juce::String(coverageScore) + "/100 · " + finalStatus + "</div><p><code>" + pluginPath
            + "</code></p><div class='grid'><div class='card'><h2>Default</h2><img src='" + runtimeRel
            + "default.png'></div><div class='card'><h2>Bypass</h2><img src='" + runtimeRel
            + "bypass-on.png'></div><div class='card'><h2>Preview signal</h2><img src='" + runtimeRel
            + "preview-signal.png'></div><div class='card'><h2>Default ↔ Bypass diff</h2><img src='state_visual_diff.png'></div>"
              "<div class='card'><h2>Five-layer box audit</h2><div><button onclick=\"boxLayer('combo_debug_overlay.png')\">All</button><button onclick=\"boxLayer('combo_layer_full_container.png')\">Full</button><button onclick=\"boxLayer('combo_layer_container.png')\">Container</button><button onclick=\"boxLayer('combo_layer_sub_container.png')\">Sub</button><button onclick=\"boxLayer('combo_layer_module_container.png')\">Module</button><button onclick=\"boxLayer('combo_layer_component.png')\">Component</button></div><img id='boxaudit' src='combo_debug_overlay.png'><p>White: canvas · Gray: full containers · Blue: containers · Pink: sub-containers · Green: modules · Yellow: components.</p><p><a href='combo_debug_overlay.json'>Layer counts and provenance</a> · <a href='layout_contract.json'>Layout contract</a> · <a href='layout_regression.json'>Geometry regression</a></p><h3>Box violations</h3><ul>" + (boxViolationsHtml.isEmpty() ? "<li>None</li>" : boxViolationsHtml) + "</ul></div><div class='card'><h2>Layout regression overlay</h2><img src='layout_regression_overlay.png'></div>" + responsiveHtml + "</div><h2>Gate status</h2><ul><li>Identity: " + auditStatus(identityVar)
            + "</li><li>Parameters: " + auditStatus(parameterAudit) + "</li><li>State: " + auditStatus(stateAudit)
            + "</li><li>DSP torture: " + auditStatus(dspAudit) + "</li><li>Layout combo pack: "
            + auditStatus(layoutAudit) + "</li><li>Processing matrix: " + auditStatus(processingMatrix)
            + "</li><li>Latency: " + auditStatus(latencyAudit) + "</li><li>Host adapters: " + auditStatus(hostAudit)
            + "</li><li>Channel layouts: " + auditStatus(channelAudit)
            + "</li><li>Responsive sizes: " + auditStatus(responsiveAudit)
            + "</li></ul><h2>Findings</h2><button onclick=\"f('ALL')\">All</button><button onclick=\"f('BLOCKER')\">Blocker</button><button onclick=\"f('MAJOR')\">Major</button><button onclick=\"f('MINOR')\">Minor</button><button onclick=\"f('MANUAL')\">Manual</button>"
            + findingsHtml + "<p>Machine-readable details: <a href='audit_summary.json'>audit_summary.json</a></p></body></html>";
        out.getChildFile("index.html").replaceWithText(html);

        out.getChildFile("visual_review.md").replaceWithText("# Visual Review\n\nActual runtime screenshots captured for default, bypass, and preview-signal states. Inspect the gallery in index.html.\n");
        out.getChildFile("paint_resized_parity.md").replaceWithText("# Paint/Resized Parity\n\nStatus: MANUAL_STANDARD_REQUIRED for hosted native surfaces. Component containment evidence is in layout_combo_audit.json.\n");
        out.getChildFile("state_matrix.md").replaceWithText("# State Matrix\n\n- default: captured\n- bypass-on: captured\n- preview-signal: captured\n- state round-trip: " + auditStatus(stateAudit) + "\n");
        out.getChildFile("certification_report.md").replaceWithText("# Certification\n\nStatus: " + finalStatus + "\n\nScore: " + juce::String(score) + "/100\n");
        out.getChildFile("promotion_decision.md").replaceWithText("# Promotion Decision\n\n" + finalStatus + "\n");
        writeAgentFixPacket(out, finalStatus, score, parameterAudit, stateAudit, dspAudit, processingMatrix, latencyAudit, layoutAudit);
        const auto historyFile = writePersistentPluginLog(root, out, summaryVar, identityVar, finalStatus, score, coverageScore);
        if (activeMainComponent != nullptr)
            if (auto* panel = dynamic_cast<AuditPanel*>(activeMainComponent->getTabContent(4)))
                panel->setResult(finalStatus, score, out.getChildFile("index.html"), historyFile);
        if (finalStatus == "FAIL") setApplicationReturnValue(2);
        else if (finalStatus == "MANUAL_STANDARD_REQUIRED") setApplicationReturnValue(3);
        std::cout << "FULL_AUDIT: " << out.getChildFile("index.html").getFullPathName() << "\n";
        std::cout.flush();
    }

    static void writeVisualDiff(const juce::File& beforeFile, const juce::File& afterFile, const juce::File& output)
    {
        const auto before = juce::ImageFileFormat::loadFrom(beforeFile);
        const auto after = juce::ImageFileFormat::loadFrom(afterFile);
        if (!before.isValid() || !after.isValid() || before.getBounds() != after.getBounds()) return;
        juce::Image diff(juce::Image::RGB, before.getWidth(), before.getHeight(), true);
        int changed = 0, minX = before.getWidth(), minY = before.getHeight(), maxX = -1, maxY = -1;
        for (int y = 0; y < before.getHeight(); ++y)
            for (int x = 0; x < before.getWidth(); ++x)
            {
                const auto a = before.getPixelAt(x, y), b = after.getPixelAt(x, y);
                const auto delta = static_cast<juce::uint8>(juce::jlimit(0, 255,
                    std::abs(static_cast<int>(a.getRed()) - static_cast<int>(b.getRed()))
                    + std::abs(static_cast<int>(a.getGreen()) - static_cast<int>(b.getGreen()))
                    + std::abs(static_cast<int>(a.getBlue()) - static_cast<int>(b.getBlue()))));
                diff.setPixelAt(x, y, juce::Colour(delta, static_cast<juce::uint8>(delta / 4), static_cast<juce::uint8>(delta / 4)));
                if (delta > 15) { ++changed; minX = juce::jmin(minX, x); minY = juce::jmin(minY, y); maxX = juce::jmax(maxX, x); maxY = juce::jmax(maxY, y); }
            }
        juce::FileOutputStream stream(output);
        if (stream.openedOk()) juce::PNGImageFormat().writeImageToStream(diff, stream);
        auto metrics = std::make_unique<juce::DynamicObject>();
        metrics->setProperty("changed_pixels", changed);
        metrics->setProperty("changed_percent", 100.0 * changed / static_cast<double>(before.getWidth() * before.getHeight()));
        metrics->setProperty("bounds_x", maxX >= 0 ? minX : -1); metrics->setProperty("bounds_y", maxY >= 0 ? minY : -1);
        metrics->setProperty("bounds_width", maxX >= 0 ? maxX - minX + 1 : 0); metrics->setProperty("bounds_height", maxY >= 0 ? maxY - minY + 1 : 0);
        output.getSiblingFile("visual_diff.json").replaceWithText(juce::JSON::toString(juce::var(metrics.release()), true));
    }

    static void writeComboOverlay(const juce::File& source, const juce::File& output,
                                  const zoro::BoxContract& contract, const juce::var& layoutAudit)
    {
        const auto base = juce::ImageFileFormat::loadFrom(source);
        if (!base.isValid()) return;
        const juce::StringArray levelNames { "full_container", "container", "sub_container", "module_container", "component" };
        const juce::Colour colours[] = { juce::Colour(0xffb8b8b8), juce::Colour(0xff20bfff), juce::Colour(0xffff4fc3),
                                         juce::Colour(0xff39e75f), juce::Colour(0xffffdf3f) };
        const juce::StringArray colourHex { "#B8B8B8", "#20BFFF", "#FF4FC3", "#39E75F", "#FFDF3F" };

        auto colourFor = [&](const juce::String& level)
        { const int index = levelNames.indexOf(level); return index >= 0 ? colours[index] : juce::Colours::white; };
        auto savePng = [](const juce::Image& image, const juce::File& file)
        {
            juce::FileOutputStream stream(file);
            return stream.openedOk() && juce::PNGImageFormat().writeImageToStream(image, stream);
        };
        auto draw = [&](const juce::String& soloLevel)
        {
            auto image = base.createCopy();
            juce::Graphics g(image);
            g.setColour(juce::Colours::white); g.drawRect(image.getBounds().toFloat().reduced(1.0f), 2.0f);
            g.setFont(9.0f);
            for (const auto& box : contract.boxes)
            {
                if (soloLevel.isNotEmpty() && box.level != soloLevel) continue;
                const auto colour = colourFor(box.level);
                const auto r = box.bounds.toFloat();
                g.setColour(colour); g.drawRect(r, box.level == "component" ? 1.5f : 2.0f);
                auto label = r.withHeight(13.0f).withWidth(juce::jmin(r.getWidth(), juce::jmax(42.0f, static_cast<float>(box.id.length() * 5 + 8))));
                g.setColour(juce::Colours::black.withAlpha(0.78f)); g.fillRect(label);
                g.setColour(colour); g.drawFittedText(box.id, label.toNearestInt().reduced(2, 0), juce::Justification::centredLeft, 1);
            }
            if (auto* audit = layoutAudit.getDynamicObject())
                if (auto* violations = audit->getProperty("violations").getArray())
                    for (const auto& value : *violations)
                        if (auto* violation = value.getDynamicObject())
                        {
                            const auto id = violation->getProperty("id").toString();
                            const auto boxId = violation->getProperty("box").toString();
                            for (const auto& box : contract.boxes) if (box.id == boxId && (soloLevel.isEmpty() || box.level == soloLevel))
                            {
                                g.setColour(juce::Colours::red); g.drawRect(box.bounds.toFloat().expanded(2.0f), 3.0f);
                                g.fillRect(box.bounds.getX(), box.bounds.getY(), juce::jmax(42, id.length() * 7), 14);
                                g.setColour(juce::Colours::white); g.drawText(id, box.bounds.getX() + 2, box.bounds.getY(), 80, 14, juce::Justification::centredLeft);
                            }
                        }
            if (soloLevel.isEmpty())
            {
                auto legend = juce::Rectangle<float>(static_cast<float>(image.getWidth() - 158), 6.0f, 152.0f, 100.0f);
                g.setColour(juce::Colours::black.withAlpha(0.84f)); g.fillRoundedRectangle(legend, 4.0f);
                g.setFont(10.0f);
                for (int i = 0; i < levelNames.size(); ++i)
                {
                    const float y = legend.getY() + 6.0f + static_cast<float>(i) * 18.0f;
                    g.setColour(colours[i]); g.drawRect(legend.getX() + 6.0f, y + 2.0f, 11.0f, 11.0f, 1.5f);
                    g.drawText(levelNames[i].toUpperCase(), juce::Rectangle<float>(legend.getX() + 23.0f, y, 124.0f, 15.0f), juce::Justification::centredLeft);
                }
            }
            return image;
        };

        auto composite = draw({});
        savePng(composite, output);
        for (const auto& level : levelNames)
            savePng(draw(level), output.getSiblingFile("combo_layer_" + level + ".png"));

        auto proof = std::make_unique<juce::DynamicObject>();
        proof->setProperty("standard", "zoro-vst-layout-combo-pack");
        proof->setProperty("required_inner_box_layers", 5); proof->setProperty("rendered_inner_box_layers", 5);
        proof->setProperty("canvas_colour", "#FFFFFF"); proof->setProperty("contract_provenance", contract.provenance);
        proof->setProperty("contract_declared", contract.isDeclared());
        auto layers = juce::Array<juce::var>();
        bool allColoursPresent = true;
        for (int i = 0; i < levelNames.size(); ++i)
        {
            int count = 0, renderedPixels = 0;
            for (const auto& box : contract.boxes) if (box.level == levelNames[i]) ++count;
            for (int y = 0; y < composite.getHeight(); ++y) for (int x = 0; x < composite.getWidth(); ++x)
                if (composite.getPixelAt(x, y).getARGB() == colours[i].getARGB()) ++renderedPixels;
            allColoursPresent = allColoursPresent && count > 0 && renderedPixels > 0;
            auto layer = std::make_unique<juce::DynamicObject>();
            layer->setProperty("level", levelNames[i]); layer->setProperty("colour", colourHex[i]);
            layer->setProperty("box_count", count); layer->setProperty("rendered_pixels", renderedPixels);
            layer->setProperty("provenance", contract.provenance); layer->setProperty("solo_image", "combo_layer_" + levelNames[i] + ".png");
            layers.add(juce::var(layer.release()));
        }
        proof->setProperty("layers", juce::var(layers)); proof->setProperty("all_layer_colours_present", allColoursPresent);
        proof->setProperty("status", !allColoursPresent ? "FAIL_RENDERED_LAYER_MISSING" : auditStatus(layoutAudit));
        proof->setProperty("note", contract.isDeclared() ? "Named boxes and violations are rendered from the declared semantic contract."
            : "All five layers are rendered from the saved editable baseline; inference cannot earn semantic PASS.");
        output.getSiblingFile("combo_debug_overlay.json").replaceWithText(juce::JSON::toString(juce::var(proof.release()), true));
    }

    static void writeLayoutRegressionOverlay(const juce::File& source, const juce::File& output,
                                             const zoro::BoxContract& contract, const juce::var& regression)
    {
        auto image = juce::ImageFileFormat::loadFrom(source);
        if (!image.isValid()) return;
        image = image.createCopy();
        juce::StringArray changedIds;
        juce::String classification = "BASELINE";
        if (auto* root = regression.getDynamicObject())
        {
            classification = root->getProperty("classification").toString();
            if (auto* changes = root->getProperty("changes").getArray())
                for (const auto& change : *changes)
                {
                    const auto text = change.toString();
                    if (text.startsWith("CHANGED:") || text.startsWith("ADDED:"))
                        changedIds.add(text.fromFirstOccurrenceOf(":", false, false));
                }
        }
        {
            juce::Graphics g(image); g.setFont(11.0f);
            for (const auto& box : contract.boxes) if (changedIds.contains(box.id))
            {
                g.setColour(juce::Colours::magenta); g.drawRect(box.bounds.toFloat(), 3.0f);
                g.setColour(juce::Colours::black.withAlpha(0.8f)); g.fillRect(box.bounds.getX(), box.bounds.getY(), 120, 15);
                g.setColour(juce::Colours::magenta); g.drawFittedText(box.id, box.bounds.getX() + 2, box.bounds.getY(), 116, 15,
                                                                     juce::Justification::centredLeft, 1);
            }
            g.setColour(juce::Colours::black.withAlpha(0.85f)); g.fillRect(6, 6, 170, 24);
            g.setColour(classification == "REGRESSED" ? juce::Colours::red : juce::Colours::magenta);
            g.drawText(classification, 12, 6, 158, 24, juce::Justification::centredLeft);
        }
        juce::FileOutputStream stream(output); if (stream.openedOk()) juce::PNGImageFormat().writeImageToStream(image, stream);
    }

    void writeAgentFixPacket(const juce::File& out, const juce::String& status, int score,
                             const juce::var& parameters, const juce::var& state,
                             const juce::var& dsp, const juce::var& matrix,
                             const juce::var& latency, const juce::var& layout)
    {
        juce::String text = "# Agent Fix Packet\n\n";
        text << "Plugin: " << pluginName << "\nStatus: " << status << "\nScore: " << score << "/100\n\n";
        text << "## Reproduction\n\n```powershell\n& '" << juce::File::getSpecialLocation(juce::File::currentExecutableFile).getFullPathName()
             << "' '" << pluginPath << "' '--isolated-audit=<output-folder>'\n```\n\n";
        const std::pair<const char*, const juce::var*> gates[] = {
            { "Parameter metadata", &parameters }, { "State round-trip", &state }, { "DSP torture", &dsp },
            { "Processing matrix", &matrix }, { "Latency", &latency }, { "Layout combo pack", &layout }
        };
        text << "## Findings\n\n";
        for (const auto& gate : gates)
        {
            const auto gateStatus = auditStatus(*gate.second);
            if (gateStatus != "PASS")
                text << "- [" << (gateStatus.contains("FAIL") ? "MAJOR" : gateStatus.contains("MANUAL") ? "MANUAL" : "MINOR")
                     << "] " << gate.first << ": " << gateStatus << "\n";
        }
        text << "\n## Acceptance\n\n- Re-run the exact isolated audit.\n- Confirm the failing gate becomes PASS.\n- Confirm plugin and viewer hashes match the new proof.\n- Inspect default, bypass, preview, and state-diff images.\n";
        out.getChildFile("agent_fix_packet.md").replaceWithText(text);
    }

    juce::File writePersistentPluginLog(const juce::File& auditRoot, const juce::File& auditOut,
                                  const juce::var& summary, const juce::var& identity,
                                  const juce::String& status, int score, int coverage)
    {
        auto* id = identity.getDynamicObject();
        if (id == nullptr) return {};
        auto hash = id->getProperty("plugin_binary_sha256").toString();
        if (hash.isEmpty()) hash = juce::String::toHexString(pluginPath.hashCode64());
        const auto base = zoro::pluginLogsDir();
        const auto pluginKey = stablePluginKey();
        const auto store = persistentPluginStore();
        const auto legacyHashStore = base.getChildFile(hash);
        if (!store.exists() && legacyHashStore.isDirectory()) legacyHashStore.moveFileTo(store);
        const auto runs = store.getChildFile("runs"); runs.createDirectory();

        juce::var previous;
        const auto latest = store.getChildFile("latest_summary.json");
        if (latest.existsAsFile()) previous = juce::JSON::parse(latest.loadFileAsString());
        auto regression = std::make_unique<juce::DynamicObject>();
        regression->setProperty("previous_available", previous.isObject());
        regression->setProperty("current_score", score);
        regression->setProperty("current_status", status);
        if (auto* old = previous.getDynamicObject())
        {
            const int oldScore = static_cast<int>(old->getProperty("plugin_score"));
            regression->setProperty("previous_score", oldScore);
            regression->setProperty("previous_status", old->getProperty("status"));
            regression->setProperty("score_delta", score - oldScore);
            regression->setProperty("classification", score > oldScore ? "IMPROVED" : score < oldScore ? "REGRESSED" : "UNCHANGED");
        }
        else regression->setProperty("classification", "BASELINE");
        writeVarToFile(juce::var(regression.release()), auditOut.getChildFile("regression.json"));

        const auto geometry = currentBoxContract.toVar();
        const auto previousGeometryFile = store.getChildFile("latest_layout_geometry.json");
        const auto previousLayoutAuditFile = store.getChildFile("latest_layout_audit.json");
        const auto previousGeometry = previousGeometryFile.existsAsFile() ? juce::JSON::parse(previousGeometryFile.loadFileAsString()) : juce::var();
        const auto previousLayoutAudit = previousLayoutAuditFile.existsAsFile() ? juce::JSON::parse(previousLayoutAuditFile.loadFileAsString()) : juce::var();
        int previousErrors = 0, currentErrors = 0;
        if (auto* old = previousLayoutAudit.getDynamicObject()) previousErrors = static_cast<int>(old->getProperty("error_count"));
        if (auto* now = currentLayoutAudit.getDynamicObject()) currentErrors = static_cast<int>(now->getProperty("error_count"));
        const auto layoutRegression = zoro::BoxAudit::compare(currentBoxContract, previousGeometry, currentErrors, previousErrors);
        writeVarToFile(geometry, auditOut.getChildFile("layout_geometry.json"));
        writeVarToFile(layoutRegression, auditOut.getChildFile("layout_regression.json"));
        writeLayoutRegressionOverlay(auditRoot.getChildFile("reports").getChildFile("runtimeproof").getChildFile("default.png"),
                                     auditOut.getChildFile("layout_regression_overlay.png"), currentBoxContract, layoutRegression);

        const auto stamp = juce::Time::getCurrentTime().formatted("%Y%m%d-%H%M%S");
        const auto run = runs.getChildFile(stamp); run.createDirectory();
        auditOut.copyDirectoryTo(run.getChildFile("full-audit"));
        auditRoot.getChildFile("reports").getChildFile("runtimeproof").copyDirectoryTo(run.getChildFile("runtimeproof"));

        auto entry = std::make_unique<juce::DynamicObject>();
        entry->setProperty("timestamp", juce::Time::getCurrentTime().toISO8601(true));
        entry->setProperty("plugin", pluginName); entry->setProperty("plugin_hash", hash);
        entry->setProperty("status", status); entry->setProperty("plugin_score", score);
        entry->setProperty("coverage_score", coverage); entry->setProperty("run_path", run.getFullPathName().replace("\\", "/"));
        const auto logFile = store.getChildFile("audit-log.jsonl");
        if (logFile.existsAsFile())
        {
            const auto lines = juce::StringArray::fromLines(logFile.loadFileAsString());
            if (!lines.isEmpty() && !juce::JSON::parse(lines[0]).isObject())
                logFile.moveFileTo(store.getChildFile("audit-log-legacy.txt"));
        }
        juce::FileOutputStream log(logFile, 4096);
        if (log.openedOk()) { log.setPosition(logFile.getSize()); log.writeText(juce::JSON::toString(juce::var(entry.release()), true) + "\n", false, false, nullptr); }
        latest.replaceWithText(juce::JSON::toString(summary, true));
        previousGeometryFile.replaceWithText(juce::JSON::toString(geometry, true));
        previousLayoutAuditFile.replaceWithText(juce::JSON::toString(currentLayoutAudit, true));

        juce::Array<juce::File> runDirs; runs.findChildFiles(runDirs, juce::File::findDirectories, false);
        while (runDirs.size() > 20)
        {
            int oldest = -1; juce::Time oldestTime = juce::Time::getCurrentTime();
            for (int i = 0; i < runDirs.size(); ++i)
                if (!runDirs[i].getChildFile(".pinned").existsAsFile() && runDirs[i].getLastModificationTime() < oldestTime)
                { oldest = i; oldestTime = runDirs[i].getLastModificationTime(); }
            if (oldest < 0) break;
            runDirs[oldest].deleteRecursively(); runDirs.remove(oldest);
        }

        const auto historyHtml = "<!doctype html><html><head><meta charset='utf-8'><title>" + pluginName
            + " history</title><style>body{font:14px Segoe UI;background:#07110d;color:#d8ffe8;margin:28px}pre{white-space:pre-wrap;background:#102219;padding:16px}</style></head><body><h1>"
            + pluginName + " audit history</h1><p>Hash: <code>" + hash + "</code></p><pre>"
            + logFile.loadFileAsString().replace("&", "&amp;").replace("<", "&lt;") + "</pre></body></html>";
        store.getChildFile("history.html").replaceWithText(historyHtml);

        auto pointer = std::make_unique<juce::DynamicObject>();
        pointer->setProperty("plugin_log_root", store.getFullPathName().replace("\\", "/"));
        pointer->setProperty("plugin_key", pluginKey);
        pointer->setProperty("current_plugin_hash", hash);
        pointer->setProperty("history", store.getChildFile("history.html").getFullPathName().replace("\\", "/"));
        pointer->setProperty("layout_contract", store.getChildFile("layout-contract.json").getFullPathName().replace("\\", "/"));
        pointer->setProperty("retention_runs", 20);
        pointer->setProperty("pin_rule", "create .pinned in a run folder to exempt it from retention");
        writeVarToFile(juce::var(pointer.release()), auditOut.getChildFile("persistent_log.json"));
        return store.getChildFile("history.html");
    }

    juce::var buildReportVar(const juce::String& stateName)
    {
        auto obj = std::make_unique<juce::DynamicObject>();
        obj->setProperty("plugin", pluginName);
        obj->setProperty("vst3_path", pluginPath.replace("\\", "/"));
        obj->setProperty("state", stateName);
        obj->setProperty("preview_signal", previewWasActive || (signalTimer != nullptr));
        obj->setProperty("bypass_set", bypassWasSet);
        obj->setProperty("parameter_count", countExposedParameters(*instance));
        obj->setProperty("preset_count", instance->getNumPrograms());
        obj->setProperty("preset_index", instance->getCurrentProgram());
        obj->setProperty("preset_name", instance->getProgramName(instance->getCurrentProgram()));
        obj->setProperty("parameters", buildParametersArray());
        obj->setProperty("diagnostics", buildDiagnosisVar(lastEditorOpened, lastEditorW, lastEditorH));
        obj->setProperty("exit_reason", "ready");
        obj->setProperty("viewer_version", getApplicationVersion());
        return juce::var(obj.release());
    }

    void writeVarToFile(const juce::var& v, const juce::File& path)
    {
        path.getParentDirectory().createDirectory();
        std::ofstream f(path.getFullPathName().toRawUTF8());
        if (f.is_open())
            f << juce::JSON::toString(v).toRawUTF8();
    }

private:
    void applyState(const juce::String& state, const juce::String& preset)
    {
        if (state == "default")
        {
            for (auto* p : instance->getParameters())
                p->setValueNotifyingHost(p->getDefaultValue());
            std::cout << "State set: default (all parameters at their defaults)\n";
            return;
        }
        if (state == "bypass-on" || state == "bypass-off")
        {
            const float value = (state == "bypass-on") ? 1.0f : 0.0f;
            for (auto* p : instance->getParameters())
                if (isBypassParameter(p))
                {
                    p->setValueNotifyingHost(value);
                    bypassWasSet = true;
                    std::cout << "State set: bypass=" << (state == "bypass-on" ? "ON" : "OFF") << "\n";
                    break;
                }
            if (!bypassWasSet)
                std::cout << "State note: " << state << " requested but no bypass param found\n";
            return;
        }
        if (!preset.isEmpty()) selectPreset(preset);
        else if (!state.isEmpty() && state != "default") selectPreset(state);
    }

    void selectPreset(const juce::String& request)
    {
        const int numPrograms = instance->getNumPrograms();
        if (numPrograms <= 0) { std::cout << "State note: plugin exposes no presets\n"; return; }
        int index = -1;
        if (request.containsOnly("0123456789")) index = request.getIntValue();
        else for (int p = 0; p < numPrograms; ++p)
            if (instance->getProgramName(p).equalsIgnoreCase(request)) index = p;
        if (index >= 0 && index < numPrograms)
        {
            instance->setCurrentProgram(index);
            std::cout << "State set: preset[" << index << "] = " << instance->getProgramName(index) << "\n";
        }
        else
            std::cout << "State note: preset '" << request << "' not found (" << numPrograms << " available)\n";
    }

    void applySetParamPairs(const juce::StringArray& pairs)
    {
        const int numParams = instance->getParameters().size();
        for (int i = 0; i + 1 < pairs.size(); i += 2)
        {
            const int idx = pairs[i].getIntValue();
            const float v = static_cast<float>(pairs[i + 1].getDoubleValue());
            if (idx < 0 || idx >= numParams)
            {
                std::cerr << "VIEWER_WARN: --set-param index " << idx << " out of range (0.." << (numParams - 1) << ")\n";
                continue;
            }
            instance->getParameters()[idx]->setValueNotifyingHost(juce::jlimit(0.0f, 1.0f, v));
            std::cout << "Param[" << idx << "] set to " << v << "\n";
        }
    }

    void listParameters()
    {
        const auto& params = instance->getParameters();
        std::cout << "Parameters (" << params.size() << "):\n";
        for (int i = 0; i < params.size(); ++i)
        {
            auto* p = params[i];
            const float value = p->getValue();
            std::cout << "  [" << i << "] " << p->getName(256)
                      << " value=" << value << " text='" << p->getText(value, 64) << "'"
                      << " default=" << p->getDefaultValue()
                      << (p->isDiscrete() ? " discrete" : "")
                      << (p->isBoolean() ? " boolean" : "")
                      << (p->isAutomatable() ? "" : " non-automatable")
                      << (isBypassParameter(p) ? " [bypass]" : "") << "\n";
        }
        for (int p = 0; p < instance->getNumPrograms(); ++p)
            std::cout << "  preset[" << p << "] " << instance->getProgramName(p) << "\n";
    }

    bool savePluginState(const juce::String& path)
    {
        try
        {
            juce::MemoryBlock mb;
            instance->getStateInformation(mb);
            if (mb.getSize() == 0) return false;
            return juce::File(path).replaceWithData(mb.getData(), mb.getSize());
        }
        catch (...) { return false; }
    }

    bool loadPluginState(const juce::String& path)
    {
        try
        {
            juce::File f(path);
            if (!f.existsAsFile()) return false;
            juce::MemoryBlock mb;
            if (!f.loadFileAsData(mb) || mb.getSize() == 0) return false;
            instance->setStateInformation(mb.getData(), static_cast<int>(mb.getSize()));
            std::cout << "State loaded from " << path << "\n";
            return true;
        }
        catch (...) { return false; }
    }

    void saveStateInteractive()
    {
        juce::FileChooser fc("Save plugin state", pluginDir, "*.vst3state");
        if (fc.browseForFileToSave(true))
            if (!savePluginState(fc.getResult().getFullPathName()))
                std::cerr << "VIEWER_WARN: save state failed\n";
    }

    void loadStateInteractive()
    {
        juce::FileChooser fc("Load plugin state", pluginDir, "*.vst3state");
        if (fc.browseForFileToOpen())
            if (!loadPluginState(fc.getResult().getFullPathName()))
                std::cerr << "VIEWER_WARN: load state failed\n";
    }

    void screenshotEditor()
    {
        if (editorPtr == nullptr) return;
        juce::FileChooser fc("Save screenshot", pluginDir, "*.png");
        if (fc.browseForFileToSave(true))
        {
            juce::File f = fc.getResult();
            if (!f.hasFileExtension(".png")) f = f.withFileExtension(".png");
            if (saveEditorPng(f))
                std::cout << "Screenshot: " << f.getFullPathName() << "\n";
            else
                std::cerr << "VIEWER_FAIL: screenshot capture failed\n";
        }
    }

    void captureEvidence()
    {
        juce::FileChooser fc("Capture evidence folder", pluginDir, "*");
        if (!fc.browseForDirectory()) return;
        juce::File dir = fc.getResult();
        const juce::String base = pluginName + "_" + exitState.c_str();
        if (editorPtr != nullptr)
        {
            juce::File png = dir.getChildFile(base + ".png");
            if (saveEditorPng(png))
                std::cout << "Evidence screenshot: " << png.getFullPathName() << "\n";
            else
                std::cerr << "VIEWER_FAIL: evidence screenshot capture failed\n";
        }
        writeJsonReport(dir.getChildFile(base + "_report.json").getFullPathName());
        std::cout << "Evidence report: " << dir.getChildFile(base + "_report.json").getFullPathName() << "\n";
    }

    void exportReportInteractive()
    {
        juce::FileChooser fc("Export report (JSON)", pluginDir, "*.json");
        if (fc.browseForFileToSave(true))
        {
            juce::File f = fc.getResult();
            if (!f.hasFileExtension(".json")) f = f.withFileExtension(".json");
            writeJsonReport(f.getFullPathName());
            std::cout << "Report: " << f.getFullPathName() << "\n";
        }
    }

    struct AudioDiag
    {
        bool tested = false, nan = false, inf = false, silent = true;
        int blocks = 0, channels = 0;
        float peak = 0, rms = 0;
    };

    AudioDiag runAudioDiagnosis(int blocks = 16)
    {
        AudioDiag d;
        struct Borrow { VSTViewerApp& a; explicit Borrow(VSTViewerApp& app) : a(app) { a.borrowPluginForTools(); } ~Borrow() { a.returnPluginFromTools(); } } borrow(*this);
        const int sr = 44100, n = 512;
        const int inCh  = juce::jmax(1, instance->getTotalNumInputChannels());
        const int outCh = instance->getMainBusNumOutputChannels();
        const int ch = juce::jmax(inCh, outCh);
        d.channels = outCh;
        if (outCh <= 0)
        {
            d.tested = false;
            d.silent = true;
            return d; // analyzer/tool with no audio output: nothing to feed through
        }
        juce::AudioBuffer<float> buf(ch, n);
        double phase = 0.0;
        const double amp = 0.5;
        d.tested = true; d.blocks = blocks;
        double sumSq = 0; int cnt = 0;
        try
        {
            for (int b = 0; b < blocks; ++b)
            {
                buf.clear();
                for (int c = 0; c < ch; ++c)
                    for (int s = 0; s < n; ++s)
                        buf.setSample(c, s, static_cast<float>(amp * std::sin(phase + kTwoPi * 1000.0 * s / sr)));
                phase += kTwoPi * 1000.0 * n / sr;
                juce::MidiBuffer midi;
                instance->processBlock(buf, midi);
                for (int c = 0; c < outCh; ++c)
                    for (int s = 0; s < n; ++s)
                    {
                        const float v = buf.getSample(c, s);
                        if (std::isnan(v)) d.nan = true;
                        else if (std::isinf(v)) d.inf = true;
                        else { const float a = std::fabs(v); if (a > d.peak) d.peak = a; if (a > 1.0e-6f) d.silent = false; sumSq += (double)v * v; ++cnt; }
                    }
            }
        }
        catch (...)
        {
            d.tested = false;
            d.silent = true;
            return d;
        }
        d.rms = static_cast<float>(std::sqrt(sumSq / (double)juce::jmax(1, cnt)));
        return d;
    }

    juce::var buildDiagnosisVar(bool editorOpened, int editorW, int editorH)
    {
        auto diag = std::make_unique<juce::DynamicObject>();
        diag->setProperty("editor_opened", editorOpened);
        diag->setProperty("editor_width", editorW);
        diag->setProperty("editor_height", editorH);
        auto audio = std::make_unique<juce::DynamicObject>();
        auto d = runAudioDiagnosis();
        audio->setProperty("tested", d.tested);
        audio->setProperty("blocks", d.blocks);
        audio->setProperty("peak_db", static_cast<double>(juce::Decibels::gainToDecibels(d.peak)));
        audio->setProperty("rms_db", static_cast<double>(juce::Decibels::gainToDecibels(d.rms)));
        audio->setProperty("nan_detected", d.nan);
        audio->setProperty("inf_detected", d.inf);
        audio->setProperty("silent", d.silent);
        audio->setProperty("output_channels", d.channels);
        diag->setProperty("audio", juce::var(audio.release()));
        diag->setProperty("latency_samples", instance->getLatencySamples());
        diag->setProperty("tail_seconds", static_cast<double>(instance->getTailLengthSeconds()));
        auto warnings = juce::Array<juce::var>();
        if (!editorOpened) warnings.add(juce::var("no-editor"));
        if (instance->getMainBusNumOutputChannels() <= 0) warnings.add(juce::var("no-audio-output"));
        if (d.nan) warnings.add(juce::var("nan-in-output"));
        if (d.inf) warnings.add(juce::var("inf-in-output"));
        if (d.silent) warnings.add(juce::var("output-silent"));
        diag->setProperty("warnings", juce::var(warnings));
        return juce::var(diag.release());
    }

    void printDiagnosis()
    {
        if (!lastDiagnostics.isObject()) return;
        auto* diag = lastDiagnostics.getDynamicObject();
        auto* audio = diag->getProperty("audio").getDynamicObject();
        std::cout << "DIAGNOSE:\n";
        std::cout << "  editor_opened=" << (diag->getProperty("editor_opened").operator bool() ? "true" : "false")
                  << " size=" << diag->getProperty("editor_width").toString()
                  << "x" << diag->getProperty("editor_height").toString() << "\n";
        std::cout << "  audio: peak=" << audio->getProperty("peak_db").toString()
                  << "dB rms=" << audio->getProperty("rms_db").toString() << "dB"
                  << " ch=" << audio->getProperty("output_channels").toString()
                  << " silent=" << (audio->getProperty("silent").operator bool() ? "true" : "false")
                  << " nan=" << (audio->getProperty("nan_detected").operator bool() ? "true" : "false")
                  << " inf=" << (audio->getProperty("inf_detected").operator bool() ? "true" : "false") << "\n";
        std::cout << "  latency_samples=" << diag->getProperty("latency_samples").toString()
                  << " tail_seconds=" << diag->getProperty("tail_seconds").toString() << "\n";
        auto warns = diag->getProperty("warnings").getArray();
        if (warns != nullptr && !warns->isEmpty())
        {
            std::cout << "  warnings:";
            for (auto& w : *warns) std::cout << " " << w.toString();
            std::cout << "\n";
        }
    }

    juce::var buildParametersArray()
    {
        auto arr = juce::Array<juce::var>();
        const auto& params = instance->getParameters();
        const auto* jsfx = dynamic_cast<JsfxAdapterProcessor*>(instance.get());
        for (int i = 0; i < params.size(); ++i)
        {
            if (jsfx != nullptr && !jsfx->isDeclaredSliderIndex(i))
                continue;
            auto* p = params[i];
            if (auto* slider = dynamic_cast<YsfxParameter*>(p); slider != nullptr && !slider->existsAsSlider())
                continue;
            auto obj = std::make_unique<juce::DynamicObject>();
            const float value = p->getValue();
            obj->setProperty("index", i);
            obj->setProperty("name", p->getName(256));
            obj->setProperty("value", value);
            obj->setProperty("text", p->getText(value, 64));
            obj->setProperty("default", p->getDefaultValue());
            obj->setProperty("is_discrete", p->isDiscrete());
            obj->setProperty("is_boolean", p->isBoolean());
            obj->setProperty("is_automatable", p->isAutomatable());
            obj->setProperty("is_meta", p->isMetaParameter());
            obj->setProperty("is_bypass", isBypassParameter(p));
            arr.add(juce::var(obj.release()));
        }
        return juce::var(arr);
    }

    void writeJsonReport(const juce::String& path)
    {
        writeVarToFile(buildReportVar(juce::String(exitState.c_str())), juce::File(path));
    }

    // v3: shared with the chain slot it plays in (the slot keeps it alive while audio runs).
    std::shared_ptr<juce::AudioProcessor> instance;
    std::unique_ptr<juce::DocumentWindow> mainWindow;
    std::unique_ptr<MainComponent> mainComponent;
    MainComponent* activeMainComponent = nullptr;
    std::unique_ptr<zoro::ui::Shell> workshop;   // v3 shell (top bar, sections, transport)
    std::unique_ptr<zoro::ControlServer> controlServer;
    zoro::ScreenRecorder remoteRecorder; zoro::RecorderPaths remotePaths; juce::AudioBuffer<float> remoteScratch; float remoteGain = 1.0f; std::atomic<bool> remoteDone { true }, remoteOk { false }; zoro::PcmSideWriter remotePcm; bool remoteAudioOnly = false; juce::File remoteFrameDir; int remoteFrameCount = 0; double remoteFrameStartMs = 0; juce::Rectangle<int> remoteCrop; void* remoteEditorHwnd = nullptr; int remotePrintFlags = 3; juce::ThreadPool remoteWriters { 3 };
    struct FnTimer : juce::Timer { std::function<void()> fn; void timerCallback() override { if (fn) fn(); } } remoteFrameTimer;
    int controlPort = 0;
    PluginLibrary library;
    std::unique_ptr<SignalTimer> signalTimer;
    ProbeSignal activeProbeSignal = ProbeSignal::pink;
    std::unique_ptr<ExitTimer> exitTimer;
    juce::AudioProcessorEditor* editorPtr = nullptr;
    ViewerCallbacks callbacks;
    juce::String jsonReportPath, pluginName, pluginVersion, pluginPath;
    juce::File pluginDir;
    juce::var lastDiagnostics;
    bool lastEditorOpened = false; int lastEditorW = 0, lastEditorH = 0;
    std::string exitState = "default";
    bool bypassWasSet = false, previewWasActive = false;
    juce::String lastCaptureMethod { "none" };
    bool lastCaptureValid = false;
    int lastCaptureWidth = 0, lastCaptureHeight = 0;
    juce::Image referenceCapture;
    juce::Image cliBestCapture;
    juce::String cliBestCaptureMethod { "none" };
    float cliBestCaptureScore = -1.0f;
    int lastDescriptionCount = 0;
    int selectedDescriptionIndex = 0;
    juce::StringArray descriptionNames;
    juce::File pendingFullAuditRoot;
    juce::String requestedLayoutContractPath;
    zoro::BoxContract currentBoxContract;
    juce::var currentLayoutAudit;
    std::unique_ptr<zoro::BoxContractEditorWindow> boxEditorWindow;
    zoro::ui::ProLookAndFeel proLaf;
    // v3: one audio engine for the whole session, the saved test tracks, and what was playing.
    std::unique_ptr<zoro::PlaybackEngine> session;
    std::unique_ptr<juce::FileChooser> chainChooser;
    zoro::TestTrackLibrary tracks;
    zoro::SessionState sessionState;
    juce::String currentTrackKey;          // test track id, or a file path for an unsaved song
    bool pluginInChain = false;            // the loaded plugin is live in the session chain
    std::unique_ptr<zoro::ui::AnalysisWindow> analysisWindow;
    struct PlayRenderOptions
    {
        juce::String dir, signal = "pink", file;
        double seconds = 10.0, sampleRate = 48000.0, inputDb = -18.0, outputDb = -6.0, freq = 1000.0;
        bool midi = false, requested = false;
        int midiKind = 0;
        juce::String uiSnapshot, uiSearch; int uiTab = 0; bool uiDock = true, uiDrawer = false; juce::StringArray libRoots;
    } playOpts;
};

//==============================================================================
// Sequences a runtime-proof capture across the canonical states and writes a
// manifest in the exact layout the toolkit's runtimeproof/statecheck ingest
// (<root>/reports/runtimeproof/runtimeproof_manifest.json).
class RuntimeProofController  : public juce::Timer
{
public:
    RuntimeProofController(VSTViewerApp& app, const juce::File& root, const juce::String& name, bool quitWhenDone)
        : owner(app), rootDir(root), pluginName(name), quitWhenDone(quitWhenDone)
    {
        owner.borrowPluginForTools();
        owner.resetCaptureReference();
        states.add("default");
        states.add("bypass-on");
        states.add("preview-signal");
        manifestStates = juce::var(new juce::DynamicObject());
        startTimer(50);
    }

    void timerCallback() override
    {
        stopTimer();
        if (index >= states.size()) { finish(); return; }

        const juce::String state = states[index];
        owner.applyStateByName(state);
        const bool preview = (state == "preview-signal");
        owner.setPreview(preview);
        owner.prepareEditorForCapture();
        captureAttempts = 0;

        // Let the UI repaint / meters settle, then capture this state.
        const int settleMs = preview ? 1400 : 1200;
        juce::Timer::callAfterDelay(settleMs,
            [this, state]() { captureFor(state); });
    }

    void captureFor(const juce::String& state)
    {
        auto dir = rootDir.getChildFile("reports").getChildFile("runtimeproof");
        dir.createDirectory();

        auto png = dir.getChildFile(state + ".png");
        const bool ok = owner.saveEditorPng(png);
        if (!ok && captureAttempts < 3)
        {
            ++captureAttempts;
            owner.prepareEditorForCapture();
            juce::Timer::callAfterDelay(500, [this, state]() { captureFor(state); });
            return;
        }
        captureAttempts = 0;
        auto report = owner.buildReportVar(state);
        owner.writeVarToFile(report, dir.getChildFile(state + "_report.json"));

        auto obj = std::make_unique<juce::DynamicObject>();
        obj->setProperty("screenshot", png.getFullPathName());
        obj->setProperty("report", dir.getChildFile(state + "_report.json").getFullPathName());
        obj->setProperty("status", ok ? "PASS" : "FAIL");
        obj->setProperty("capture_method", owner.getLastCaptureMethod());
        obj->setProperty("visual_content_valid", owner.wasLastCaptureValid());
        obj->setProperty("width", owner.getLastCaptureWidth());
        obj->setProperty("height", owner.getLastCaptureHeight());
        obj->setProperty("state", state);
        obj->setProperty("plugin", pluginName);
        obj->setProperty("vst3_path", owner.getVstPath());
        obj->setProperty("timestamp", juce::Time::getCurrentTime().toISO8601(true));
        manifestStates.getDynamicObject()->setProperty(state, juce::var(obj.release()));

        owner.setPreview(false);

        ++index;
        if (index >= states.size()) finish();
        else startTimer(50);
    }

    void finish()
    {
        auto dir = rootDir.getChildFile("reports").getChildFile("runtimeproof");
        dir.createDirectory();

        auto manifest = std::make_unique<juce::DynamicObject>();
        manifest->setProperty("states", manifestStates);
        manifest->setProperty("plugin", pluginName);
        manifest->setProperty("vst3_path", owner.getVstPath());
        manifest->setProperty("captured_at", juce::Time::getCurrentTime().toISO8601(true));
        owner.writeVarToFile(juce::var(manifest.release()),
                              dir.getChildFile("runtimeproof_manifest.json"));

        owner.onRuntimeProofDone(rootDir);
        owner.returnPluginFromTools();
        if (quitWhenDone)
            juce::JUCEApplication::quit();
        delete this;
    }

private:
    VSTViewerApp& owner;
    juce::File rootDir;
    juce::String pluginName;
    bool quitWhenDone = false;
    juce::StringArray states;
    juce::var manifestStates;
    int index = 0;
    int captureAttempts = 0;
};

void launchRuntimeProof(VSTViewerApp& app, const juce::File& root, const juce::String& name, bool quitWhenDone)
{
    new RuntimeProofController(app, root, name, quitWhenDone);  // self-owned; deletes itself when done
}

START_JUCE_APPLICATION(VSTViewerApp)
