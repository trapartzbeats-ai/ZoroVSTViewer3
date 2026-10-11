#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_cryptography/juce_cryptography.h>
#include <cmath>
#include <set>

namespace zoro
{
struct AuditEngine
{
    static juce::var parameterAudit(juce::AudioProcessor& processor)
    {
        auto root = std::make_unique<juce::DynamicObject>();
        auto items = juce::Array<juce::var>();
        auto issues = juce::Array<juce::var>();
        std::set<juce::String> names, ids;
        int automatable = 0, discrete = 0, booleans = 0;

        const auto& parameters = processor.getParameters();
        for (int i = 0; i < parameters.size(); ++i)
        {
            auto* p = parameters[i];
            const auto name = p->getName(256).trim();
            auto id = juce::String(i);
            if (auto* withID = dynamic_cast<juce::AudioProcessorParameterWithID*>(p))
                id = withID->getParameterID();

            auto item = std::make_unique<juce::DynamicObject>();
            item->setProperty("index", i);
            item->setProperty("id", id);
            item->setProperty("name", name);
            item->setProperty("label", p->getLabel());
            item->setProperty("value", p->getValue());
            item->setProperty("default", p->getDefaultValue());
            item->setProperty("steps", p->getNumSteps());
            item->setProperty("automatable", p->isAutomatable());
            item->setProperty("boolean", p->isBoolean());
            item->setProperty("discrete", p->isDiscrete());
            item->setProperty("orientation_inverted", p->isOrientationInverted());
            items.add(juce::var(item.release()));

            if (name.isEmpty()) issues.add("parameter[" + juce::String(i) + "] has no name");
            if (!names.insert(name.toLowerCase()).second)
                issues.add("duplicate parameter name: " + name);
            if (!ids.insert(id).second)
                issues.add("duplicate parameter id: " + id);
            if (!p->isAutomatable()) issues.add("non-automatable parameter: " + name);
            const bool finiteStepped = p->getNumSteps() > 1
                && p->getNumSteps() != juce::AudioProcessor::getDefaultNumParameterSteps();
            if (!p->isDiscrete() && !finiteStepped && p->getLabel().isEmpty())
                issues.add("continuous parameter has no unit label: " + name);
            if (p->isAutomatable()) ++automatable;
            if (p->isDiscrete()) ++discrete;
            if (p->isBoolean()) ++booleans;
        }

        root->setProperty("status", issues.isEmpty() ? "PASS" : "WARN");
        root->setProperty("count", parameters.size());
        root->setProperty("automatable_count", automatable);
        root->setProperty("discrete_count", discrete);
        root->setProperty("boolean_count", booleans);
        root->setProperty("parameters", juce::var(items));
        root->setProperty("issues", juce::var(issues));
        return juce::var(root.release());
    }

    static juce::var stateRoundTrip(juce::AudioProcessor& processor)
    {
        auto root = std::make_unique<juce::DynamicObject>();
        juce::MemoryBlock original;
        processor.getStateInformation(original);
        const auto& params = processor.getParameters();
        juce::Array<float> before;
        juce::Array<float> mutated;
        for (auto* p : params) before.add(p->getValue());

        for (int i = 0; i < params.size(); ++i)
        {
            auto* parameter = params[i];
            float target = (i % 2 == 0) ? 0.137f : 0.863f;

            if (parameter->isBoolean())
            {
                target = before[i] < 0.5f ? 1.0f : 0.0f;
            }
            else if (parameter->isDiscrete())
            {
                const int numSteps = parameter->getNumSteps();
                if (numSteps > 1 && numSteps != juce::AudioProcessor::getDefaultNumParameterSteps())
                {
                    const int lastStep = numSteps - 1;
                    const int currentStep = juce::jlimit(0, lastStep,
                        juce::roundToInt(before[i] * static_cast<float>(lastStep)));
                    const int targetStep = currentStep == lastStep ? 0 : currentStep + 1;
                    target = static_cast<float>(targetStep) / static_cast<float>(lastStep);
                }
            }

            parameter->setValueNotifyingHost(target);
            mutated.add(parameter->getValue());
        }

        // A hosted VST3 queues parameter changes until processBlock. Apply
        // those changes before restoring the original state, so an old queued
        // mutation cannot overwrite the recalled state on the next fixture.
        processor.releaseResources();
        processor.prepareToPlay(44100.0, 512);
        juce::AudioBuffer<float> mutationBuffer(juce::jmax(1,
            juce::jmax(processor.getTotalNumInputChannels(), processor.getTotalNumOutputChannels())), 512);
        mutationBuffer.clear();
        juce::MidiBuffer mutationMidi;
        processor.processBlock(mutationBuffer, mutationMidi);
        processor.releaseResources();

        if (original.getSize() > 0)
            processor.setStateInformation(original.getData(), static_cast<int>(original.getSize()));

        auto drift = juce::Array<juce::var>();
        for (int i = 0; i < params.size(); ++i)
            if (std::abs(params[i]->getValue() - before[i]) > 1.0e-5f)
            {
                auto finding = std::make_unique<juce::DynamicObject>();
                finding->setProperty("index", i);
                finding->setProperty("name", params[i]->getName(128));
                finding->setProperty("initial_value", before[i]);
                finding->setProperty("mutated_value", mutated[i]);
                finding->setProperty("restored_value", params[i]->getValue());
                finding->setProperty("delta", params[i]->getValue() - before[i]);
                finding->setProperty("severity", "MAJOR");
                drift.add(juce::var(finding.release()));
            }

        root->setProperty("state_bytes", static_cast<juce::int64>(original.getSize()));
        root->setProperty("queued_mutation_applied_before_restore", true);
        root->setProperty("parameter_drift", juce::var(drift));
        root->setProperty("status", original.getSize() == 0 ? "WARN" : (drift.isEmpty() ? "PASS" : "FAIL"));
        if (original.getSize() == 0) root->setProperty("note", "plugin returned an empty state blob");
        return juce::var(root.release());
    }

    static juce::var dspTorture(juce::AudioProcessor& processor, int sampleRate = 44100, int blockSize = 512)
    {
        auto root = std::make_unique<juce::DynamicObject>();
        auto cases = juce::Array<juce::var>();
        juce::MemoryBlock original;
        processor.getStateInformation(original);
        const int inCh = juce::jmax(1, processor.getMainBusNumInputChannels());
        const int outCh = processor.getMainBusNumOutputChannels();
        const int channels = juce::jmax(inCh, outCh);
        int failures = 0;
        int warnings = 0;

        if (outCh <= 0)
        {
            root->setProperty("status", "MANUAL_STANDARD_REQUIRED");
            root->setProperty("note", "plugin exposes no audio output bus");
            root->setProperty("cases", juce::var(cases));
            return juce::var(root.release());
        }

        enum class Signal { silence, impulse, sineLow, sineFull, noise, sweep };
        const std::pair<const char*, Signal> tests[] = {
            { "silence", Signal::silence }, { "impulse", Signal::impulse },
            { "sine_-18db", Signal::sineLow }, { "sine_full_scale", Signal::sineFull },
            { "noise", Signal::noise }, { "frequency_sweep", Signal::sweep }
        };

        juce::Random random(0x5a4f524f);
        for (const auto& test : tests)
        {
            juce::AudioBuffer<float> buffer(channels, blockSize);
            double phase = 0.0, sumSq = 0.0, sum = 0.0;
            float peak = 0.0f;
            int finite = 0;
            bool nan = false, inf = false, threw = false;
            const auto started = juce::Time::getMillisecondCounterHiRes();
            try
            {
                for (int block = 0; block < 12; ++block)
                {
                    buffer.clear();
                    for (int c = 0; c < inCh && c < channels; ++c)
                        for (int s = 0; s < blockSize; ++s)
                        {
                            float value = 0.0f;
                            const double t = static_cast<double>(block * blockSize + s) / sampleRate;
                            if (test.second == Signal::impulse) value = (block == 0 && s == 0) ? 1.0f : 0.0f;
                            else if (test.second == Signal::sineLow) value = static_cast<float>(0.1259 * std::sin(phase));
                            else if (test.second == Signal::sineFull) value = static_cast<float>(std::sin(phase));
                            else if (test.second == Signal::noise) value = random.nextFloat() * 2.0f - 1.0f;
                            else if (test.second == Signal::sweep)
                            {
                                const double frequency = 20.0 * std::pow(1000.0, t / 0.14);
                                value = static_cast<float>(0.5 * std::sin(phase));
                                phase += juce::MathConstants<double>::twoPi * frequency / sampleRate;
                            }
                            if (test.second == Signal::sineLow || test.second == Signal::sineFull)
                                phase += juce::MathConstants<double>::twoPi * 1000.0 / sampleRate;
                            buffer.setSample(c, s, value);
                        }
                    juce::MidiBuffer midi;
                    processor.processBlock(buffer, midi);
                    for (int c = 0; c < outCh && c < channels; ++c)
                        for (int s = 0; s < blockSize; ++s)
                        {
                            const float v = buffer.getSample(c, s);
                            if (std::isnan(v)) nan = true;
                            else if (std::isinf(v)) inf = true;
                            else { peak = juce::jmax(peak, std::abs(v)); sumSq += v * v; sum += v; ++finite; }
                        }
                }
            }
            catch (...) { threw = true; }

            auto item = std::make_unique<juce::DynamicObject>();
            const bool failed = threw || nan || inf;
            if (failed) ++failures;
            item->setProperty("name", test.first);
            item->setProperty("status", failed ? "FAIL" : "PASS");
            item->setProperty("peak_db", juce::Decibels::gainToDecibels(peak));
            item->setProperty("rms_db", juce::Decibels::gainToDecibels(finite > 0 ? std::sqrt(sumSq / finite) : 0.0));
            item->setProperty("dc", finite > 0 ? sum / finite : 0.0);
            item->setProperty("nan", nan);
            item->setProperty("inf", inf);
            item->setProperty("threw", threw);
            item->setProperty("elapsed_ms", juce::Time::getMillisecondCounterHiRes() - started);
            cases.add(juce::var(item.release()));
        }

        juce::AudioProcessorParameter* bypass = nullptr;
        for (auto* p : processor.getParameters())
            if (p->getName(128).containsIgnoreCase("bypass")) { bypass = p; break; }
        if (bypass != nullptr)
        {
            struct LevelMeasurement { double outputDb = -100.0; double inputDb = -100.0; };
            auto measure = [&](float bypassValue)
            {
                bypass->setValueNotifyingHost(bypassValue);
                juce::AudioBuffer<float> buffer(channels, blockSize);
                double outputSum = 0.0, inputSum = 0.0, phase = 0.0;
                int outputCount = 0, inputCount = 0;
                for (int block = 0; block < 8; ++block)
                {
                    for (int c = 0; c < inCh && c < channels; ++c)
                        for (int s = 0; s < blockSize; ++s)
                        {
                            const auto input = static_cast<float>(0.25 * std::sin(phase));
                            buffer.setSample(c, s, input);
                            inputSum += input * input;
                            ++inputCount;
                            phase += juce::MathConstants<double>::twoPi * 1000.0 / sampleRate;
                        }
                    juce::MidiBuffer midi; processor.processBlock(buffer, midi);
                    for (int c = 0; c < outCh && c < channels; ++c)
                        for (int s = 0; s < blockSize; ++s)
                        {
                            const auto v = buffer.getSample(c, s);
                            outputSum += v * v;
                            ++outputCount;
                        }
                }
                return LevelMeasurement {
                    juce::Decibels::gainToDecibels(outputCount > 0 ? std::sqrt(outputSum / outputCount) : 0.0),
                    juce::Decibels::gainToDecibels(inputCount > 0 ? std::sqrt(inputSum / inputCount) : 0.0)
                };
            };
            const auto active = measure(0.0f);
            const auto bypassed = measure(1.0f);
            const auto activeDelta = bypassed.outputDb - active.outputDb;
            const auto dryDelta = bypassed.outputDb - bypassed.inputDb;
            const bool matched = std::abs(dryDelta) <= 0.1;
            if (!matched) ++warnings;
            auto item = std::make_unique<juce::DynamicObject>();
            item->setProperty("name", "bypass_level_match");
            item->setProperty("status", matched ? "PASS" : "WARN");
            item->setProperty("active_rms_db", active.outputDb);
            item->setProperty("bypass_rms_db", bypassed.outputDb);
            item->setProperty("dry_input_rms_db", bypassed.inputDb);
            item->setProperty("active_vs_bypass_delta_db", activeDelta);
            item->setProperty("bypass_vs_dry_delta_db", dryDelta);
            item->setProperty("tolerance_db", 0.1);
            cases.add(juce::var(item.release()));
        }

        // Slam all parameters to boundaries and cycle presets, while preserving the original state.
        const auto& params = processor.getParameters();
        bool slamFailed = false;
        try
        {
            juce::AudioBuffer<float> slamBuffer(channels, blockSize);
            auto processAndCheck = [&]()
            {
                slamBuffer.clear();
                for (int c = 0; c < inCh && c < channels; ++c)
                    for (int s = 0; s < blockSize; ++s)
                        slamBuffer.setSample(c, s, static_cast<float>(0.2 * std::sin(juce::MathConstants<double>::twoPi * 440.0 * s / sampleRate)));
                juce::MidiBuffer midi; processor.processBlock(slamBuffer, midi);
                for (int c = 0; c < outCh && c < channels; ++c)
                    for (int s = 0; s < blockSize; ++s)
                        if (!std::isfinite(slamBuffer.getSample(c, s))) slamFailed = true;
            };
            for (int pass = 0; pass < 2; ++pass)
                for (auto* p : params) { p->setValueNotifyingHost(pass == 0 ? 0.0f : 1.0f); processAndCheck(); }
            for (int preset = 0; preset < processor.getNumPrograms(); ++preset)
            { processor.setCurrentProgram(preset); processAndCheck(); }
            if (slamFailed) ++failures;
        }
        catch (...) { slamFailed = true; ++failures; }

        if (original.getSize() > 0)
            processor.setStateInformation(original.getData(), static_cast<int>(original.getSize()));
        auto slam = std::make_unique<juce::DynamicObject>();
        slam->setProperty("name", "parameter_slam_and_preset_cycle");
        slam->setProperty("status", slamFailed ? "FAIL" : "PASS");
        slam->setProperty("parameter_count", params.size());
        slam->setProperty("preset_count", processor.getNumPrograms());
        cases.add(juce::var(slam.release()));

        root->setProperty("status", failures > 0 ? "FAIL" : warnings > 0 ? "WARN" : "PASS");
        root->setProperty("sample_rate", sampleRate);
        root->setProperty("block_size", blockSize);
        root->setProperty("cases", juce::var(cases));
        return juce::var(root.release());
    }

    static juce::var channelLayoutAudit(juce::AudioProcessor& processor)
    {
        auto root = std::make_unique<juce::DynamicObject>();
        auto cases = juce::Array<juce::var>();
        const auto original = processor.getBusesLayout();
        struct Candidate { const char* name; juce::AudioProcessor::BusesLayout layout; };
        const Candidate candidates[] = {
            { "mono_to_mono", { { juce::AudioChannelSet::mono() }, { juce::AudioChannelSet::mono() } } },
            { "stereo_to_stereo", { { juce::AudioChannelSet::stereo() }, { juce::AudioChannelSet::stereo() } } },
            { "instrument_stereo", { {}, { juce::AudioChannelSet::stereo() } } }
        };
        int supported = 0;
        for (const auto& candidate : candidates)
        {
            bool ok = false, threw = false;
            try { ok = processor.setBusesLayout(candidate.layout); if (ok) { ++supported; processor.prepareToPlay(44100.0, 512); } }
            catch (...) { threw = true; }
            auto item = std::make_unique<juce::DynamicObject>();
            item->setProperty("name", candidate.name); item->setProperty("supported", ok);
            item->setProperty("status", threw ? "FAIL" : ok ? "SUPPORTED" : "UNSUPPORTED");
            cases.add(juce::var(item.release()));
            processor.setBusesLayout(original);
        }
        processor.prepareToPlay(44100.0, 512);
        root->setProperty("status", "PASS");
        root->setProperty("supported_candidates", supported);
        root->setProperty("current_inputs", processor.getMainBusNumInputChannels());
        root->setProperty("current_outputs", processor.getMainBusNumOutputChannels());
        root->setProperty("note", "unsupported layouts are compatibility facts, not automatic failures");
        root->setProperty("cases", juce::var(cases));
        return juce::var(root.release());
    }

    static juce::var processingMatrix(juce::AudioProcessor& processor)
    {
        auto root = std::make_unique<juce::DynamicObject>();
        auto results = juce::Array<juce::var>();
        juce::MemoryBlock state; processor.getStateInformation(state);
        const int rates[] = { 44100, 48000, 96000, 192000 };
        const int blocks[] = { 16, 64, 257, 512, 1024 };
        int failures = 0; double worstMs = 0.0, totalMs = 0.0; int runs = 0;

        for (int rate : rates)
            for (int size : blocks)
            {
                auto item = std::make_unique<juce::DynamicObject>();
                bool nan = false, inf = false, threw = false;
                double elapsed = 0.0; float peak = 0.0f;
                try
                {
                    processor.prepareToPlay(rate, size);
                    const int channels = juce::jmax(1, juce::jmax(processor.getMainBusNumInputChannels(), processor.getMainBusNumOutputChannels()));
                    juce::AudioBuffer<float> buffer(channels, size);
                    double phase = 0.0;
                    const auto started = juce::Time::getMillisecondCounterHiRes();
                    for (int block = 0; block < 8; ++block)
                    {
                        for (int c = 0; c < channels; ++c)
                            for (int s = 0; s < size; ++s)
                            {
                                buffer.setSample(c, s, static_cast<float>(0.25 * std::sin(phase)));
                                phase += juce::MathConstants<double>::twoPi * 997.0 / rate;
                            }
                        juce::MidiBuffer midi; processor.processBlock(buffer, midi);
                        for (int c = 0; c < buffer.getNumChannels(); ++c)
                            for (int s = 0; s < size; ++s)
                            {
                                const auto v = buffer.getSample(c, s);
                                nan = nan || std::isnan(v); inf = inf || std::isinf(v);
                                if (std::isfinite(v)) peak = juce::jmax(peak, std::abs(v));
                            }
                    }
                    elapsed = juce::Time::getMillisecondCounterHiRes() - started;
                }
                catch (...) { threw = true; }
                const bool failed = nan || inf || threw;
                if (failed) ++failures;
                worstMs = juce::jmax(worstMs, elapsed); totalMs += elapsed; ++runs;
                item->setProperty("sample_rate", rate); item->setProperty("block_size", size);
                item->setProperty("status", failed ? "FAIL" : "PASS");
                item->setProperty("elapsed_ms_8_blocks", elapsed);
                item->setProperty("peak_db", juce::Decibels::gainToDecibels(peak));
                item->setProperty("nan", nan); item->setProperty("inf", inf); item->setProperty("threw", threw);
                results.add(juce::var(item.release()));
            }
        processor.prepareToPlay(44100.0, 512);
        if (state.getSize() > 0) processor.setStateInformation(state.getData(), static_cast<int>(state.getSize()));
        root->setProperty("status", failures == 0 ? "PASS" : "FAIL");
        root->setProperty("combinations", results.size());
        root->setProperty("worst_elapsed_ms", worstMs);
        root->setProperty("average_elapsed_ms", runs > 0 ? totalMs / runs : 0.0);
        root->setProperty("allocation_instrumentation", "MANUAL_STANDARD_REQUIRED");
        root->setProperty("results", juce::var(results));
        return juce::var(root.release());
    }

    static juce::var latencyAudit(juce::AudioProcessor& processor)
    {
        auto root = std::make_unique<juce::DynamicObject>();
        const int reported = processor.getLatencySamples();
        const int size = juce::jmax(2048, reported + 1024);
        const int channels = juce::jmax(1, juce::jmax(processor.getMainBusNumInputChannels(), processor.getMainBusNumOutputChannels()));
        juce::AudioBuffer<float> buffer(channels, size); buffer.clear();
        for (int c = 0; c < juce::jmax(1, processor.getMainBusNumInputChannels()) && c < channels; ++c) buffer.setSample(c, 0, 1.0f);
        int detected = -1; bool threw = false;
        int peakSample = -1; float peakMagnitude = 0.0f;
        try
        {
            // Hosted VST3 processors must be deactivated before preparation;
            // otherwise their previous processing histories can survive the
            // matrix fixture and contaminate this fresh impulse measurement.
            processor.releaseResources();
            processor.prepareToPlay(44100.0, size);
            juce::MidiBuffer midi; processor.processBlock(buffer, midi);
            for (int s = 0; s < size; ++s)
                for (int c = 0; c < processor.getMainBusNumOutputChannels() && c < channels; ++c)
                {
                    const auto magnitude = std::abs(buffer.getSample(c, s));
                    if (detected < 0 && magnitude > 1.0e-5f) detected = s;
                    if (magnitude > peakMagnitude) { peakMagnitude = magnitude; peakSample = s; }
                }
        }
        catch (...) { threw = true; }
        processor.releaseResources();
        processor.prepareToPlay(44100.0, 512);
        const bool comparable = detected >= 0;
        const bool match = comparable && std::abs(detected - reported) <= 1;
        root->setProperty("reported_samples", reported);
        root->setProperty("detected_samples", detected);
        root->setProperty("impulse_peak_sample", peakSample);
        root->setProperty("impulse_peak_magnitude", peakMagnitude);
        root->setProperty("status", threw ? "FAIL" : !comparable ? "MANUAL_STANDARD_REQUIRED" : match ? "PASS" : "FAIL");
        root->setProperty("note", !comparable ? "no measurable impulse onset in output" : "impulse onset compared with reported latency");
        return juce::var(root.release());
    }

    static juce::var hostDiscovery()
    {
        auto root = std::make_unique<juce::DynamicObject>();
        auto hosts = juce::Array<juce::var>();
        const std::pair<const char*, const char*> candidates[] = {
            { "FL Studio", "C:/Program Files/Image-Line/FL Studio 2025/FL64.exe" },
            { "Reaper", "C:/Program Files/REAPER (x64)/reaper.exe" },
            { "Ableton Live", "C:/Program Files/Ableton" },
            { "Cubase/Steinberg", "C:/Program Files/Steinberg" }
        };
        int available = 0;
        for (const auto& candidate : candidates)
        {
            const juce::File path(candidate.second); const bool exists = path.exists();
            if (exists) ++available;
            auto host = std::make_unique<juce::DynamicObject>();
            host->setProperty("name", candidate.first); host->setProperty("path", candidate.second);
            host->setProperty("available", exists);
            host->setProperty("status", exists ? "MANUAL_HOST_SESSION_REQUIRED" : "NOT_INSTALLED");
            hosts.add(juce::var(host.release()));
        }
        root->setProperty("status", "MANUAL_HOST_SESSION_REQUIRED");
        root->setProperty("available_hosts", available);
        root->setProperty("hosts", juce::var(hosts));
        return juce::var(root.release());
    }

    static juce::var layoutComboAudit(juce::Component* editor)
    {
        auto root = std::make_unique<juce::DynamicObject>();
        auto nodes = juce::Array<juce::var>();
        auto violations = juce::Array<juce::var>();
        auto spacingWarnings = juce::Array<juce::var>();
        std::array<int, 7> levelCounts {};
        int maxDepth = 0;
        if (editor == nullptr)
        {
            root->setProperty("status", "FAIL_MISSING_PROOF");
            root->setProperty("violations", juce::var(violations));
            return juce::var(root.release());
        }

        std::function<void(juce::Component&, int, juce::String, juce::Point<int>)> visit;
        visit = [&](juce::Component& component, int depth, juce::String path, juce::Point<int> canvasOrigin)
        {
            maxDepth = juce::jmax(maxDepth, depth);
            auto node = std::make_unique<juce::DynamicObject>();
            const auto bounds = component.getBounds();
            const auto localBounds = component.getLocalBounds();
            const char* levels[] = { "plugin_canvas", "full_container", "container", "sub_container", "module_container", "component", "micro_element" };
            const auto levelIndex = juce::jmin(depth, 6);
            const auto kind = levels[levelIndex];
            ++levelCounts[static_cast<size_t>(levelIndex)];
            node->setProperty("path", path);
            node->setProperty("kind", kind);
            node->setProperty("depth_role_is_candidate", depth > 0);
            node->setProperty("x", canvasOrigin.x); node->setProperty("y", canvasOrigin.y);
            node->setProperty("local_x", bounds.getX()); node->setProperty("local_y", bounds.getY());
            node->setProperty("width", localBounds.getWidth()); node->setProperty("height", localBounds.getHeight());
            node->setProperty("visible", component.isVisible());
            node->setProperty("children", component.getNumChildComponents());
            nodes.add(juce::var(node.release()));

            if (component.isVisible() && bounds.isEmpty())
                violations.add(path + ": visible box has zero area");
            if (depth > 0 && component.isVisible()
                && ((bounds.getX() & 1) != 0 || (bounds.getY() & 1) != 0
                    || (bounds.getWidth() & 1) != 0 || (bounds.getHeight() & 1) != 0))
                spacingWarnings.add(path + ": core bounds contain odd-number spacing");
            if (auto* parent = component.getParentComponent())
            {
                const auto parentArea = parent->getLocalBounds();
                if (component.isVisible() && !parentArea.contains(bounds))
                    violations.add(path + ": box overflows parent fit bounds");
            }
            for (int i = 0; i < component.getNumChildComponents(); ++i)
                if (auto* child = component.getChildComponent(i))
                    visit(*child, depth + 1, path + "/" + juce::String(i),
                          canvasOrigin + child->getPosition());
        };
        visit(*editor, 0, "scene", {});

        auto layerSummary = juce::Array<juce::var>();
        const char* levelNames[] = { "plugin_canvas", "full_container", "container", "sub_container", "module_container", "component", "micro_element" };
        const char* levelColours[] = { "white", "gray", "blue", "pink", "green", "yellow", "yellow" };
        for (int i = 0; i < 7; ++i)
        {
            auto layer = std::make_unique<juce::DynamicObject>();
            layer->setProperty("level", levelNames[i]);
            layer->setProperty("debug_colour", levelColours[i]);
            layer->setProperty("candidate_nodes_at_depth", levelCounts[static_cast<size_t>(i)]);
            layer->setProperty("candidate_available", levelCounts[static_cast<size_t>(i)] > 0);
            layerSummary.add(juce::var(layer.release()));
        }

        root->setProperty("standard", "zoro-vst-layout-combo-pack (Hermes source of truth)");
        root->setProperty("design_mode", "screenshot_repair_audit");
        root->setProperty("hierarchy", "plugin_canvas/full_container/container/sub_container/module_container/component/micro_element");
        root->setProperty("canvas_width", editor->getWidth());
        root->setProperty("canvas_height", editor->getHeight());
        root->setProperty("nodes", juce::var(nodes));
        root->setProperty("violations", juce::var(violations));
        root->setProperty("spacing_warnings", juce::var(spacingWarnings));
        root->setProperty("layer_summary", juce::var(layerSummary));
        root->setProperty("max_inspectable_depth", maxDepth);
        root->setProperty("inspectable_layers", juce::jmin(7, maxDepth + 1));
        root->setProperty("required_inner_box_layers", 5);
        root->setProperty("status", maxDepth < 5
            ? "MANUAL_STANDARD_REQUIRED" : (violations.isEmpty() ? "PASS" : "FAIL_LAYOUT"));
        if (maxDepth < 5)
            root->setProperty("note", "native editor does not expose five trustworthy semantic box layers; the proof overlay marks inferred structure separately from observed JUCE components");
        return juce::var(root.release());
    }

    static juce::var responsiveAudit(juce::AudioProcessorEditor* editor)
    {
        auto root = std::make_unique<juce::DynamicObject>();
        if (editor == nullptr)
        {
            root->setProperty("status", "FAIL_MISSING_PROOF");
            return juce::var(root.release());
        }
        root->setProperty("default_width", editor->getWidth());
        root->setProperty("default_height", editor->getHeight());
        root->setProperty("resizable", editor->isResizable());
        root->setProperty("aspect_ratio", editor->getHeight() > 0 ? static_cast<double>(editor->getWidth()) / editor->getHeight() : 0.0);
        root->setProperty("status", editor->isResizable() ? "MANUAL_STANDARD_REQUIRED" : "PASS");
        root->setProperty("note", editor->isResizable()
            ? "minimum/default/maximum screenshot capture requires host-supported resize gestures"
            : "fixed-size editor; default canvas is the supported responsive state");
        return juce::var(root.release());
    }

    static juce::String binaryHash(const juce::File& vst3)
    {
        juce::File target = vst3;
        if (vst3.isDirectory())
        {
            juce::Array<juce::File> candidates;
            vst3.findChildFiles(candidates, juce::File::findFiles, true, "*.vst3;*.dll");
            if (!candidates.isEmpty()) target = candidates.getFirst();
        }
        return target.existsAsFile() ? juce::SHA256(target).toHexString() : juce::String();
    }
};
}
