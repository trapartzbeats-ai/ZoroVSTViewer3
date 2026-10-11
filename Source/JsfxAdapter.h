#pragma once

// Thin bridge from JSFX source files to the YSFX runtime hosted by the viewer.
// YSFX is third-party code under Apache-2.0; see THIRD_PARTY_NOTICES.md.

#include <juce_audio_processors/juce_audio_processors.h>
#include <ysfx.h>
#include "processor.h"
#include <array>
#include <memory>

class JsfxAdapterProcessor final : public YsfxProcessor
{
public:
    explicit JsfxAdapterProcessor(const juce::File& source)
        : sourcePath(source.getFullPathName()), declaredSliderIndices(readSliderDeclarations(source)),
          declaredSliderCount(countSliderDeclarations(declaredSliderIndices)),
          declaredInputPinCount(countPinDeclarations(source, "in_pin:")),
          declaredOutputPinCount(countPinDeclarations(source, "out_pin:"))
    {
        loadJsfxFile(sourcePath, nullptr, false);

        if (declaredInputPinCount > 2 && declaredInputPinCount <= 4 && getBusCount(true) > 1)
        {
            auto layout = getBusesLayout();
            layout.inputBuses.set(1, declaredInputPinCount == 3
                ? juce::AudioChannelSet::mono() : juce::AudioChannelSet::stereo());
            setBusesLayout(layout);
        }

        if (const auto info = getCurrentInfo(); info && info->effect)
            displayName = juce::String::fromUTF8(ysfx_get_name(info->effect.get()));
        if (displayName.isEmpty())
            displayName = source.getFileNameWithoutExtension();
    }

    const juce::String getName() const override { return displayName; }

    const juce::String& getSourcePath() const { return sourcePath; }
    int getDeclaredSliderCount() const { return declaredSliderCount; }
    bool isDeclaredSliderIndex(int index) const
    {
        return index >= 0 && index < static_cast<int>(declaredSliderIndices.size()) && declaredSliderIndices[static_cast<size_t>(index)];
    }
    int getRuntimeSliderLimit() const { return ysfx_max_sliders; }
    int getDeclaredInputPinCount() const { return declaredInputPinCount; }
    int getDeclaredOutputPinCount() const { return declaredOutputPinCount; }

    juce::String getCompatibilitySummary() const
    {
        juce::String summary = "Loaded as JSFX through YSFX. ";
        if (declaredSliderCount <= ysfx_max_sliders)
            summary += "All " + juce::String(declaredSliderCount) + " declared sliders fit the runtime limit.";
        else
            summary += "Only the first " + juce::String(ysfx_max_sliders) + " of "
                    + juce::String(declaredSliderCount)
                    + " declared sliders are exposed; higher-numbered controls may use defaults or behave differently.";

        if (declaredInputPinCount > 2 && declaredInputPinCount <= 4)
            summary += " Source declares " + juce::String(declaredInputPinCount)
                    + " inputs; the Viewer enables a " + juce::String(declaredInputPinCount == 3 ? "mono" : "stereo")
                    + " auxiliary sidechain bus.";
        else if (declaredInputPinCount > 4)
            summary += " Source declares " + juce::String(declaredInputPinCount)
                    + " input pins; this adapter currently supports stereo main plus one stereo sidechain bus.";
        return summary;
    }

    juce::String getRuntimeMessages()
    {
        if (const auto info = getCurrentInfo())
        {
            if (!info->errors.isEmpty()) return info->errors.joinIntoString("\n");
            if (!info->warnings.isEmpty()) return info->warnings.joinIntoString("\n");
        }
        return {};
    }

    bool isCompiled()
    {
        if (const auto info = getCurrentInfo(); info && info->effect)
            return ysfx_is_compiled(info->effect.get());
        return false;
    }

private:
    static std::array<bool, ysfx_max_sliders> readSliderDeclarations(const juce::File& source)
    {
        std::array<bool, ysfx_max_sliders> declared{};
        for (const auto& line : juce::StringArray::fromLines(source.loadFileAsString()))
        {
            if (!line.startsWithIgnoreCase("slider")) continue;
            const int colon = line.indexOfChar(':');
            if (colon <= 6) continue;
            bool valid = true;
            for (int i = 6; i < colon; ++i)
                if (!juce::CharacterFunctions::isDigit(line[i])) { valid = false; break; }
            const int sliderIndex = line.substring(6, colon).getIntValue() - 1;
            if (valid && sliderIndex >= 0 && sliderIndex < ysfx_max_sliders)
                declared[static_cast<size_t>(sliderIndex)] = true;
        }
        return declared;
    }

    static int countSliderDeclarations(const std::array<bool, ysfx_max_sliders>& declared)
    {
        int count = 0;
        for (bool exists : declared) if (exists) ++count;
        return count;
    }

    static int countPinDeclarations(const juce::File& source, const juce::String& declaration)
    {
        int count = 0;
        for (const auto& line : juce::StringArray::fromLines(source.loadFileAsString()))
            if (line.startsWithIgnoreCase(declaration)) ++count;
        return count;
    }

    juce::String sourcePath;
    juce::String displayName;
    std::array<bool, ysfx_max_sliders> declaredSliderIndices{};
    int declaredSliderCount = 0;
    int declaredInputPinCount = 0;
    int declaredOutputPinCount = 0;
};

inline std::unique_ptr<juce::AudioProcessor> createJsfxAdapter(const juce::File& source)
{
    if (!source.existsAsFile() || !source.hasFileExtension(".jsfx"))
        return {};
    return std::make_unique<JsfxAdapterProcessor>(source);
}
