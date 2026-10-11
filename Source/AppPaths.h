#pragma once

// Zoro VST Viewer 3 - where v3 keeps its data.
//
// v3 has its own folder (%APPDATA%\ZoroVSTViewer3) so it never rewrites anything that
// Zoro VST Viewer 2.5 owns (%APPDATA%\ZoroVSTViewer). On first run the v2.5 plugin library
// and its cached previews are copied over, so nothing has to be rescanned or recaptured.

#include <juce_core/juce_core.h>

namespace zoro
{
inline juce::File legacyAppDataDir()
{
    return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getChildFile("ZoroVSTViewer");
}

inline juce::File appDataDir()
{
    auto d = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getChildFile("ZoroVSTViewer3");
    if (! d.isDirectory()) d.createDirectory();
    return d;
}

// One-time import of the v2.5 library and previews. Copies only; the v2.5 folder is left untouched.
// Returns a short note for the log (empty when there was nothing to do).
inline juce::String importLegacyDataOnce()
{
    const auto marker = appDataDir().getChildFile(".imported-from-2.5");
    if (marker.existsAsFile()) return {};
    juce::String note;
    const auto legacy = legacyAppDataDir();
    const auto lib = legacy.getChildFile("library.json");
    if (lib.existsAsFile() && ! appDataDir().getChildFile("library.json").existsAsFile())
        if (lib.copyFileTo(appDataDir().getChildFile("library.json"))) note << "library ";
    const auto thumbs = legacy.getChildFile("thumbs");
    if (thumbs.isDirectory())
    {
        const auto dst = appDataDir().getChildFile("thumbs");
        dst.createDirectory();
        int n = 0;
        for (const auto& e : juce::RangedDirectoryIterator(thumbs, false, "*.png", juce::File::findFiles))
            if (! dst.getChildFile(e.getFile().getFileName()).existsAsFile() && e.getFile().copyFileTo(dst.getChildFile(e.getFile().getFileName())))
                ++n;
        if (n > 0) note << n << " previews";
    }
    marker.replaceWithText(juce::Time::getCurrentTime().toISO8601(true));
    return note.trim();
}

// Persistent per-plugin audit logs (v2.5 kept these under ZoroVSTViewer\plugin-logs).
inline juce::File pluginLogsDir() { return appDataDir().getChildFile("plugin-logs"); }
} // namespace zoro
