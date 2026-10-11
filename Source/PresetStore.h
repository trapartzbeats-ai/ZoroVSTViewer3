#pragma once

// Zoro VST Viewer 3 - presets (the Preset Builder's back end).
//
// ParamSnapshot : every parameter's normalized value at one moment.
// presetops     : capture / apply (as host gestures), morph between two snapshots (continuous
//                 parameters glide, stepped and on/off parameters switch at the midpoint) and
//                 randomize around a snapshot while leaving locked parameters alone.
// UserPreset    : a saved sound: the plugin's full state + the parameter snapshot + name, tags,
//                 notes, rating. Stored as JSON in %APPDATA%\ZoroVSTViewer3\presets\<plugin>\.
// PresetStore   : list / save / load / delete, plus VST3 .vstpreset export and import.

#include "AppPaths.h"
#include <juce_audio_processors/juce_audio_processors.h>
#include <set>

namespace zoro
{
struct ParamSnapshot
{
    std::vector<float> values;
    bool isEmpty() const { return values.empty(); }
};

namespace presetops
{
    inline ParamSnapshot capture(juce::AudioProcessor& p)
    {
        ParamSnapshot s;
        for (auto* prm : p.getParameters()) s.values.push_back(prm->getValue());
        return s;
    }

    inline bool isStepped(juce::AudioProcessorParameter* prm)
    {
        return prm->isBoolean() || prm->isDiscrete() || prm->getNumSteps() <= 32;
    }

    // Applies a snapshot as host gestures. `locked` indexes are skipped. Bypass parameters are skipped
    // unless includeBypass is set (a preset should never silently bypass the plugin).
    inline int apply(juce::AudioProcessor& p, const ParamSnapshot& s, const std::set<int>& locked = {}, bool includeBypass = false)
    {
        int changed = 0;
        const auto& params = p.getParameters();
        for (int i = 0; i < params.size() && i < (int) s.values.size(); ++i)
        {
            auto* prm = params[i];
            if (locked.count(i) > 0) continue;
            if (! includeBypass && prm->getName(64).toLowerCase().contains("bypass")) continue;
            const float v = juce::jlimit(0.0f, 1.0f, s.values[(size_t) i]);
            if (std::abs(prm->getValue() - v) < 1.0e-6f) continue;
            prm->beginChangeGesture(); prm->setValueNotifyingHost(v); prm->endChangeGesture();
            ++changed;
        }
        return changed;
    }

    // t = 0 -> a, t = 1 -> b.
    inline ParamSnapshot morph(juce::AudioProcessor& p, const ParamSnapshot& a, const ParamSnapshot& b, float t)
    {
        ParamSnapshot out;
        const auto& params = p.getParameters();
        const size_t n = juce::jmin(a.values.size(), b.values.size());
        t = juce::jlimit(0.0f, 1.0f, t);
        for (size_t i = 0; i < n; ++i)
        {
            auto* prm = (int) i < params.size() ? params[(int) i] : nullptr;
            if (prm != nullptr && isStepped(prm)) out.values.push_back(t < 0.5f ? a.values[i] : b.values[i]);
            else out.values.push_back(a.values[i] + (b.values[i] - a.values[i]) * t);
        }
        return out;
    }

    // Moves every unlocked parameter by up to +-amount (0..1) around `base`. Stepped parameters jump to a
    // random step with probability `amount`. Bypass-like parameters are never touched.
    inline ParamSnapshot randomize(juce::AudioProcessor& p, const ParamSnapshot& base, float amount, const std::set<int>& locked, juce::Random& rng)
    {
        ParamSnapshot out = base;
        const auto& params = p.getParameters();
        amount = juce::jlimit(0.0f, 1.0f, amount);
        for (int i = 0; i < params.size() && i < (int) out.values.size(); ++i)
        {
            auto* prm = params[i];
            if (locked.count(i) > 0 || ! prm->isAutomatable() || prm->getName(64).toLowerCase().contains("bypass")) continue;
            auto& v = out.values[(size_t) i];
            if (isStepped(prm))
            {
                if (rng.nextFloat() < amount)
                {
                    const int steps = juce::jmax(2, prm->getNumSteps());
                    v = (float) rng.nextInt(steps) / (float) (steps - 1);
                }
            }
            else v = juce::jlimit(0.0f, 1.0f, v + (rng.nextFloat() * 2.0f - 1.0f) * amount);
        }
        return out;
    }

    // Parameters whose value differs between two snapshots (for "what changed" lists).
    inline std::vector<int> differences(const ParamSnapshot& a, const ParamSnapshot& b, float tolerance = 1.0e-4f)
    {
        std::vector<int> d;
        for (size_t i = 0; i < juce::jmin(a.values.size(), b.values.size()); ++i)
            if (std::abs(a.values[i] - b.values[i]) > tolerance) d.push_back((int) i);
        return d;
    }
}

//==============================================================================
struct UserPreset
{
    juce::String name, author, notes, pluginName, pluginPath, created, modified;
    juce::StringArray tags;
    int rating = 0;              // 0..5
    juce::MemoryBlock state;     // AudioProcessor::getStateInformation
    ParamSnapshot params;
    juce::File file;             // where it is stored (set by the store)
};

class PresetStore
{
public:
    static juce::String pluginKey(const juce::String& pluginName)
    {
        auto k = juce::File::createLegalFileName(pluginName.trim()).replaceCharacter(' ', '-');
        return k.isEmpty() ? juce::String("unknown-plugin") : k;
    }

    // The folder is only created when a preset is saved (browsing never leaves empty folders behind).
    static juce::File dirFor(const juce::String& pluginName, bool create = false)
    {
        auto d = appDataDir().getChildFile("presets").getChildFile(pluginKey(pluginName));
        if (create) d.createDirectory();
        return d;
    }

    static UserPreset captureFrom(juce::AudioProcessor& p, const juce::String& pluginName, const juce::String& pluginPath, const juce::String& name)
    {
        UserPreset u;
        u.name = name.trim().isEmpty() ? juce::String("Untitled") : name.trim();
        u.pluginName = pluginName; u.pluginPath = pluginPath;
        u.created = u.modified = juce::Time::getCurrentTime().toISO8601(true);
        p.getStateInformation(u.state);
        u.params = presetops::capture(p);
        return u;
    }

    // Saves (or overwrites the preset's own file). Returns the file written.
    static juce::File save(UserPreset& u)
    {
        if (u.file == juce::File())
        {
            const auto base = juce::File::createLegalFileName(u.name).substring(0, 80);
            u.file = dirFor(u.pluginName, true).getNonexistentChildFile(base.isEmpty() ? "preset" : base, ".zpreset", false);
        }
        u.modified = juce::Time::getCurrentTime().toISO8601(true);
        auto* o = new juce::DynamicObject();
        o->setProperty("schema", "zoro-viewer-preset/1");
        o->setProperty("name", u.name); o->setProperty("author", u.author); o->setProperty("notes", u.notes);
        o->setProperty("plugin", u.pluginName); o->setProperty("pluginPath", u.pluginPath);
        o->setProperty("created", u.created); o->setProperty("modified", u.modified);
        o->setProperty("tags", u.tags.joinIntoString("|"));
        o->setProperty("rating", u.rating);
        o->setProperty("state", u.state.toBase64Encoding());
        juce::Array<juce::var> vals;
        for (auto v : u.params.values) vals.add((double) v);
        o->setProperty("params", vals);
        const auto tmp = u.file.getSiblingFile(u.file.getFileName() + ".tmp");
        if (tmp.replaceWithText(juce::JSON::toString(juce::var(o), false))) tmp.moveFileTo(u.file);
        return u.file;
    }

    static bool load(const juce::File& f, UserPreset& u)
    {
        const auto v = juce::JSON::parse(f);
        if (v["schema"].toString() != "zoro-viewer-preset/1") return false;
        u = {};
        u.file = f;
        u.name = v["name"].toString(); u.author = v["author"].toString(); u.notes = v["notes"].toString();
        u.pluginName = v["plugin"].toString(); u.pluginPath = v["pluginPath"].toString();
        u.created = v["created"].toString(); u.modified = v["modified"].toString();
        u.tags = juce::StringArray::fromTokens(v["tags"].toString(), "|", {}); u.tags.removeEmptyStrings();
        u.rating = juce::jlimit(0, 5, (int) v["rating"]);
        u.state.fromBase64Encoding(v["state"].toString());
        if (auto* arr = v["params"].getArray()) for (auto& x : *arr) u.params.values.push_back((float) (double) x);
        return true;
    }

    static std::vector<UserPreset> list(const juce::String& pluginName)
    {
        std::vector<UserPreset> out;
        if (! dirFor(pluginName).isDirectory()) return out;
        for (const auto& e : juce::RangedDirectoryIterator(dirFor(pluginName), false, "*.zpreset", juce::File::findFiles))
        {
            UserPreset u;
            if (load(e.getFile(), u)) out.push_back(std::move(u));
        }
        std::sort(out.begin(), out.end(), [](const UserPreset& a, const UserPreset& b) { return a.name.compareNatural(b.name) < 0; });
        return out;
    }

    // Restores the full state, falling back to the parameter snapshot if the state is empty.
    static void applyTo(juce::AudioProcessor& p, const UserPreset& u)
    {
        if (u.state.getSize() > 0) p.setStateInformation(u.state.getData(), (int) u.state.getSize());
        else presetops::apply(p, u.params);
    }

    // Moves the preset file to the recycle bin.
    static bool remove(const UserPreset& u) { return u.file.existsAsFile() && u.file.moveToTrash(); }

    // ---- VST3 .vstpreset (readable by other VST3 hosts) ---------------------------------------------
    static bool exportVstPreset(juce::AudioProcessor& p, const juce::File& dest, juce::String& error)
    {
        juce::MemoryBlock data;
        struct Visitor final : juce::ExtensionsVisitor
        {
            juce::MemoryBlock* out = nullptr;
            void visitVST3Client(const VST3Client& c) override { *out = c.getPreset(); }
        } v;
        v.out = &data;
        if (auto* inst = dynamic_cast<juce::AudioPluginInstance*>(&p)) inst->getExtensions(v);
        if (data.getSize() == 0) { error = "this plugin is not a VST3 (or did not return a preset)"; return false; }
        if (! dest.replaceWithData(data.getData(), data.getSize())) { error = "could not write " + dest.getFullPathName(); return false; }
        return true;
    }

    static bool importVstPreset(juce::AudioProcessor& p, const juce::File& src, juce::String& error)
    {
        juce::MemoryBlock data;
        if (! src.loadFileAsData(data) || data.getSize() == 0) { error = "could not read " + src.getFileName(); return false; }
        bool ok = false;
        struct Visitor final : juce::ExtensionsVisitor
        {
            const juce::MemoryBlock* in = nullptr; bool* result = nullptr;
            void visitVST3Client(const VST3Client& c) override { *result = c.setPreset(*in); }
        } v;
        v.in = &data; v.result = &ok;
        if (auto* inst = dynamic_cast<juce::AudioPluginInstance*>(&p)) inst->getExtensions(v);
        if (! ok) error = "the plugin rejected " + src.getFileName();
        return ok;
    }
};
} // namespace zoro
