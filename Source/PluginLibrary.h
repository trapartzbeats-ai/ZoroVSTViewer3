#pragma once

// Zoro VST Viewer 3 - plugin library + side drawer.
//
// PluginLibrary  : persistent registry of VST3 / JSFX plugins with user-selected source folders.
//                  v3 adds vendor, version and VST3 sub-categories (read from the bundle's
//                  moduleinfo.json, no plugin load needed), favourites, tags, open counts and the
//                  file stamp, all saved in %APPDATA%\ZoroVSTViewer3\library.json.
// ThumbnailCache : editor previews. v3 keeps an index of what exists (no disk checks while painting),
//                  decodes previews on worker threads, stores a small JPEG "card" next to each PNG
//                  for fast loading, and captures two plugins at a time.
// PluginDrawer   : searchable list + folder manager used by the workshop shell.

#include "Theme.h"
#include "AppPaths.h"
#include <juce_core/juce_core.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <atomic>
#include <list>
#include <map>
#include <memory>
#include <set>
#include <vector>

namespace zoro
{
struct PluginEntry
{
    juce::String path;
    juce::String name;
    juce::String category;     // "Zoro" | "OurPlugins" | "ThirdParty"
    juce::String lastReviewed;
    juce::String root;         // source folder this entry came from ("" = added by hand)

    // v3 metadata
    juce::String vendor, version;
    juce::StringArray subCategories;   // VST3 "Sub Categories", e.g. Fx, Dynamics, EQ, Instrument
    juce::StringArray tags;            // the user's own tags
    bool favorite = false;
    juce::String lastOpened;           // ISO 8601
    int openCount = 0;
    juce::int64 stamp = 0, size = 0;   // last-modified ms and size, recorded at scan time

    bool isValid() const
    {
        const juce::File f(path);
        return path.isNotEmpty() && (f.hasFileExtension(".vst3") || f.hasFileExtension(".jsfx"))
            && (f.existsAsFile() || f.isDirectory());
    }

    bool isInstrument() const { return subCategories.contains("Instrument", true) || subCategories.contains("Synth", true); }
    bool isJsfx() const { return path.endsWithIgnoreCase(".jsfx"); }

    // Lower-case text the search box matches against (built once, not per keystroke).
    juce::String searchText() const
    {
        return (name + " " + vendor + " " + category + " " + subCategories.joinIntoString(" ") + " "
                + tags.joinIntoString(" ") + " " + juce::File(path).getParentDirectory().getFileName() + " " + path).toLowerCase();
    }
};

struct ScanRoot
{
    juce::String path;
    bool enabled = true;
};

// Finds VST3 bundles and JSFX source files below `dir`. Bundles are never
// entered, so binaries inside a VST3 bundle are not reported a second time.
inline void collectPluginSources(const juce::File& dir, int depth, juce::StringArray& out,
                                 const std::atomic<bool>* cancel = nullptr, std::atomic<int>* counter = nullptr)
{
    if (depth < 0 || (cancel != nullptr && cancel->load())) return;
    for (const auto& entry : juce::RangedDirectoryIterator(dir, false, "*", juce::File::findFilesAndDirectories))
    {
        if (cancel != nullptr && cancel->load()) return;
        const auto f = entry.getFile();
        if (f.hasFileExtension(".vst3") || f.hasFileExtension(".jsfx"))
        {
            out.add(f.getFullPathName());
            if (counter != nullptr) ++(*counter);
        }
        else if (entry.isDirectory())
            collectPluginSources(f, depth - 1, out, cancel, counter);
    }
}

namespace libmeta
{
    // moduleinfo.json is JSON5-ish (trailing commas, // comments). Strip those so juce::JSON parses it.
    inline juce::String sanitizeJson5(const juce::String& text)
    {
        juce::String out;
        out.preallocateBytes(text.getNumBytesAsUTF8() + 1);
        auto t = text.getCharPointer();
        bool inString = false;
        while (! t.isEmpty())
        {
            const auto c = t.getAndAdvance();
            if (inString)
            {
                out += c;
                if (c == '\\' && ! t.isEmpty()) out += t.getAndAdvance();
                else if (c == '"') inString = false;
                continue;
            }
            if (c == '"') { inString = true; out += c; continue; }
            if (c == '/' && *t == '/') { while (! t.isEmpty() && *t != '\n') ++t; continue; }
            if (c == ',')
            {
                auto look = t;
                while (! look.isEmpty() && juce::CharacterFunctions::isWhitespace(*look)) ++look;
                if (*look == '}' || *look == ']') continue;   // trailing comma
            }
            out += c;
        }
        return out;
    }

    // Fills vendor / version / sub-categories from the VST3 bundle without loading the plugin.
    inline void readModuleInfo(PluginEntry& e)
    {
        const juce::File bundle(e.path);
        if (! bundle.isDirectory()) return;
        const auto info = bundle.getChildFile("Contents").getChildFile("Resources").getChildFile("moduleinfo.json");
        if (! info.existsAsFile() || info.getSize() > 2 * 1024 * 1024) return;
        const auto v = juce::JSON::parse(sanitizeJson5(info.loadFileAsString()));
        if (! v.isObject()) return;
        e.version = v["Version"].toString();
        e.vendor = v["Factory Info"]["Vendor"].toString();
        if (auto* classes = v["Classes"].getArray())
            for (auto& c : *classes)
                if (c["Category"].toString() == "Audio Module Class")
                {
                    if (c["Vendor"].toString().isNotEmpty()) e.vendor = c["Vendor"].toString();
                    if (c["Version"].toString().isNotEmpty()) e.version = c["Version"].toString();
                    e.subCategories.clear();
                    if (auto* sc = c["Sub Categories"].getArray()) for (auto& s : *sc) e.subCategories.add(s.toString());
                    else for (auto& s : juce::StringArray::fromTokens(c["Sub Categories"].toString(), "|", {})) e.subCategories.add(s);
                    break;
                }
    }

    // A vendor guess from the folder layout (".../VST3/<Vendor>/<Plugin>.vst3") when moduleinfo has none.
    inline juce::String vendorFromFolder(const juce::File& f, const juce::String& root)
    {
        const auto parent = f.getParentDirectory();
        if (root.isNotEmpty() && parent.getFullPathName().equalsIgnoreCase(root)) return {};
        const auto n = parent.getFileName();
        if (n.equalsIgnoreCase("VST3") || n.equalsIgnoreCase("Common Files") || n.equalsIgnoreCase("Release")) return {};
        return n;
    }
}

class PluginLibrary
{
public:
    const juce::OwnedArray<PluginEntry>& entries() const { return entries_; }
    const std::vector<ScanRoot>& roots() const { return roots_; }

    static juce::String guessCategory(const juce::File& f)
    {
        const auto p = f.getFullPathName().toLowerCase();
        if (p.contains("ourplugins")) return "OurPlugins";
        if (p.contains("zoro"))       return "Zoro";
        return "ThirdParty";
    }

    // Builds an entry with all cheap metadata (runs on the scan thread).
    static PluginEntry makeEntry(const juce::String& path, const juce::String& root)
    {
        PluginEntry e;
        const juce::File f(path);
        e.path = f.getFullPathName();
        e.name = f.getFileNameWithoutExtension();
        e.category = guessCategory(f);
        e.root = root;
        e.stamp = f.getLastModificationTime().toMilliseconds();
        e.size = f.isDirectory() ? 0 : f.getSize();
        libmeta::readModuleInfo(e);
        if (e.vendor.isEmpty()) e.vendor = libmeta::vendorFromFolder(f, root);
        if (e.isJsfx()) { e.subCategories.addIfNotAlreadyThere("JSFX"); if (e.vendor.isEmpty()) e.vendor = "JSFX"; }
        return e;
    }

    bool hasRoot(const juce::String& path) const
    {
        for (auto& r : roots_) if (r.path.equalsIgnoreCase(path)) return true;
        return false;
    }

    void addRoot(const juce::String& path)
    {
        if (! hasRoot(path)) roots_.push_back({ juce::File(path).getFullPathName(), true });
    }

    void removeRoot(int index)
    {
        if (index < 0 || index >= static_cast<int>(roots_.size())) return;
        const auto root = roots_[static_cast<size_t>(index)].path;
        roots_.erase(roots_.begin() + index);
        for (int i = entries_.size(); --i >= 0;)
            if (entries_[i]->root.equalsIgnoreCase(root)) entries_.remove(i);
        ++revision_;
    }

    void setRootEnabled(int index, bool on)
    {
        if (index >= 0 && index < static_cast<int>(roots_.size())) roots_[static_cast<size_t>(index)].enabled = on;
    }

    int countForRoot(const juce::String& root) const
    {
        int n = 0;
        for (auto* e : entries_) if (e->root.equalsIgnoreCase(root)) ++n;
        return n;
    }

    PluginEntry* find(const juce::String& path) const
    {
        for (auto* e : entries_) if (e->path.equalsIgnoreCase(path)) return e;
        return nullptr;
    }

    // Single plugin added by hand (not tied to a folder).
    void addFromPath(const juce::String& path, const juce::String& root = {})
    {
        const juce::File f(path);
        if ((! f.hasFileExtension(".vst3") && ! f.hasFileExtension(".jsfx"))
            || (! f.existsAsFile() && ! f.isDirectory())) return;
        if (auto* e = find(f.getFullPathName())) { if (e->root.isEmpty()) e->root = root; return; }
        entries_.add(new PluginEntry(makeEntry(path, root)));
        ++revision_;
    }

    // Replaces everything that came from `root` with the freshly scanned list, keeping what the
    // user added (favourite, tags, review / open history) for plugins that are still there.
    void replaceRoot(const juce::String& root, const std::vector<PluginEntry>& scanned)
    {
        std::map<juce::String, PluginEntry> keep;
        for (auto* e : entries_) if (e->root.equalsIgnoreCase(root)) keep[e->path.toLowerCase()] = *e;
        for (int i = entries_.size(); --i >= 0;)
            if (entries_[i]->root.equalsIgnoreCase(root)) entries_.remove(i);
        for (auto e : scanned)
        {
            if (find(e.path) != nullptr) continue;
            if (auto it = keep.find(e.path.toLowerCase()); it != keep.end())
            {
                e.lastReviewed = it->second.lastReviewed; e.favorite = it->second.favorite; e.tags = it->second.tags;
                e.lastOpened = it->second.lastOpened; e.openCount = it->second.openCount;
            }
            entries_.add(new PluginEntry(e));
        }
        ++revision_;
    }

    // v2.5 API kept for the command line (--library-root) path.
    void replaceRoot(const juce::String& root, const juce::StringArray& paths)
    {
        std::vector<PluginEntry> scanned;
        for (auto& p : paths) scanned.push_back(makeEntry(p, root));
        replaceRoot(root, scanned);
    }

    void markReviewed(const juce::String& path)
    {
        if (auto* e = find(path)) e->lastReviewed = juce::Time::getCurrentTime().toString(true, true);
    }

    void recordOpened(const juce::String& path)
    {
        if (auto* e = find(path))
        {
            e->lastOpened = juce::Time::getCurrentTime().toISO8601(true);
            ++e->openCount;
            ++revision_;
        }
    }

    void setFavorite(const juce::String& path, bool on) { if (auto* e = find(path)) { e->favorite = on; ++revision_; } }
    void setTags(const juce::String& path, const juce::StringArray& tags) { if (auto* e = find(path)) { e->tags = tags; ++revision_; } }

    // Bumped on every change to the entry list or its metadata (lets views cache their filtering).
    int revision() const { return revision_; }

    static juce::File libraryFile() { return appDataDir().getChildFile("library.json"); }

    void save() const
    {
        auto obj = std::make_unique<juce::DynamicObject>();
        obj->setProperty("schema", "zoro-viewer-library/3");
        juce::Array<juce::var> rootsVar;
        for (auto& r : roots_)
        {
            auto o = std::make_unique<juce::DynamicObject>();
            o->setProperty("path", r.path); o->setProperty("enabled", r.enabled);
            rootsVar.add(juce::var(o.release()));
        }
        obj->setProperty("roots", juce::var(rootsVar));
        juce::Array<juce::var> arr;
        for (auto* e : entries_)
        {
            auto o = std::make_unique<juce::DynamicObject>();
            o->setProperty("path", e->path); o->setProperty("name", e->name);
            o->setProperty("category", e->category); o->setProperty("lastReviewed", e->lastReviewed);
            o->setProperty("root", e->root);
            o->setProperty("vendor", e->vendor); o->setProperty("version", e->version);
            o->setProperty("subCategories", e->subCategories.joinIntoString("|"));
            o->setProperty("tags", e->tags.joinIntoString("|"));
            o->setProperty("favorite", e->favorite);
            o->setProperty("lastOpened", e->lastOpened); o->setProperty("openCount", e->openCount);
            o->setProperty("stamp", e->stamp); o->setProperty("size", e->size);
            arr.add(juce::var(o.release()));
        }
        obj->setProperty("entries", juce::var(arr));
        // write-then-rename, so a crash mid-save never leaves a truncated library
        const auto f = libraryFile();
        const auto tmp = f.getSiblingFile("library.json.tmp");
        tmp.deleteFile();
        bool ok = false;
        if (auto vf = tmp.createOutputStream())
        {
            juce::JSON::writeToStream(*vf, juce::var(obj.release()), juce::JSON::FormatOptions{}.withSpacing(juce::JSON::Spacing::none));
            vf->flush();
            ok = vf->getStatus().wasOk();
        }
        if (ok) tmp.moveFileTo(f);
    }

    void load()
    {
        auto f = libraryFile();
        if (! f.existsAsFile()) return;
        auto vf = f.createInputStream();
        if (! vf) return;
        auto parsed = juce::JSON::parse(*vf);
        auto* obj = parsed.getDynamicObject();
        if (obj == nullptr) return;

        if (auto* ra = obj->getProperty("roots").getArray())
            for (auto& r : *ra)
                if (auto* ro = r.getDynamicObject())
                {
                    const auto p = ro->getProperty("path").toString();
                    if (p.isNotEmpty() && ! hasRoot(p))
                        roots_.push_back({ p, ro->hasProperty("enabled") ? static_cast<bool>(ro->getProperty("enabled")) : true });
                }
        if (auto* legacy = obj->getProperty("scanRoots").getArray())   // pre-2.5 schema
            for (auto& r : *legacy) addRoot(r.toString());

        bool needsMeta = false;
        auto loadEntry = [this, &needsMeta](const juce::var& value)
        {
            auto* eo = value.getDynamicObject();
            if (eo == nullptr) return;
            auto e = std::make_unique<PluginEntry>();
            e->path = eo->getProperty("path").toString();
            e->name = eo->getProperty("name").toString();
            e->category = eo->getProperty("category").toString();
            e->lastReviewed = eo->getProperty("lastReviewed").toString();
            e->root = eo->getProperty("root").toString();
            e->vendor = eo->getProperty("vendor").toString();
            e->version = eo->getProperty("version").toString();
            e->subCategories = juce::StringArray::fromTokens(eo->getProperty("subCategories").toString(), "|", {});
            e->subCategories.removeEmptyStrings();
            e->tags = juce::StringArray::fromTokens(eo->getProperty("tags").toString(), "|", {});
            e->tags.removeEmptyStrings();
            e->favorite = static_cast<bool>(eo->getProperty("favorite"));
            e->lastOpened = eo->getProperty("lastOpened").toString();
            e->openCount = static_cast<int>(eo->getProperty("openCount"));
            e->stamp = static_cast<juce::int64>(eo->getProperty("stamp"));
            e->size = static_cast<juce::int64>(eo->getProperty("size"));
            if (! eo->hasProperty("stamp")) needsMeta = true;   // a v2.5 library: fill the new fields once
            if (e->path.isNotEmpty()) entries_.add(e.release());
        };
        const auto ev = obj->getProperty("entries");
        if (auto* array = ev.getArray())
            for (const auto& v : *array) loadEntry(v);
        else if (ev.isObject())
            for (const auto& kv : ev.getDynamicObject()->getProperties()) loadEntry(kv.value);

        if (needsMeta)
        {
            for (int i = entries_.size(); --i >= 0;)
            {
                auto* e = entries_[i];
                if (e->stamp != 0) continue;
                if (! e->isValid()) { entries_.remove(i); continue; }
                auto fresh = makeEntry(e->path, e->root);
                e->stamp = fresh.stamp; e->size = fresh.size;
                if (e->vendor.isEmpty()) e->vendor = fresh.vendor;
                if (e->version.isEmpty()) e->version = fresh.version;
                if (e->subCategories.isEmpty()) e->subCategories = fresh.subCategories;
            }
            save();
        }
        ++revision_;
    }

    // Removes entries whose files are gone (run off the startup path; touches the disk once per entry).
    int pruneMissing()
    {
        int n = 0;
        for (int i = entries_.size(); --i >= 0;)
            if (! entries_[i]->isValid()) { entries_.remove(i); ++n; }
        if (n > 0) ++revision_;
        return n;
    }

    // Common places VST3s live on this machine (only existing folders are returned).
    static juce::StringArray detectDefaultRoots()
    {
        juce::StringArray c;
        c.add("C:\\Program Files\\Common Files\\VST3");
        c.add("C:\\Program Files (x86)\\Common Files\\VST3");
        c.add("D:\\Projects\\OurPlugins\\VST3");
        c.add(juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getParentDirectory()
                  .getChildFile("Local").getChildFile("Programs").getChildFile("Common").getChildFile("VST3").getFullPathName());
        c.add("/usr/lib/vst3"); c.add("/usr/local/lib/vst3");
        juce::StringArray out;
        for (auto& p : c) if (juce::File(p).isDirectory()) out.add(p);
        return out;
    }

private:
    juce::OwnedArray<PluginEntry> entries_;
    std::vector<ScanRoot> roots_;
    int revision_ = 0;
};

//==============================================================================
// Editor previews.
//   <key>.png       full-size capture (written by the child capture process)
//   <key>.card.jpg  <= 480 x 300 JPEG made from the PNG; this is what lists and grids load
//   <key>.failed    capture failed (kept until the user regenerates)
// Capture runs the viewer itself as a child process (`--thumbnail=<png>`), so a plugin that crashes
// or hangs cannot take the viewer down. v3 runs two captures at once.
class ThumbnailCache final
{
public:
    static constexpr int kCardW = 480, kCardH = 300;
    static constexpr int kMemoryCards = 600;

    ThumbnailCache()
    {
        dir().createDirectory();
        for (const auto& e : juce::RangedDirectoryIterator(dir(), false, "*", juce::File::findFiles))
        {
            const auto n = e.getFile().getFileName();
            if (n.endsWith(".card.jpg")) haveCard.insert(n.dropLastCharacters(9));
            else if (n.endsWith(".png")) havePng.insert(n.dropLastCharacters(4));
            else if (n.endsWith(".failed")) failed.insert(n.dropLastCharacters(7));
        }
        for (int i = 0; i < kWorkers; ++i) workers.add(new Worker(*this, i));
    }

    ~ThumbnailCache()
    {
        *alive = false;
        enabled = false;
        for (auto* w : workers) w->signalThreadShouldExit();
        for (auto* w : workers) w->notify();
        for (auto* w : workers) w->stopThread(35000);
        decodePool.removeAllJobs(true, 5000);
    }

    std::function<void()> onChanged;   // called on the message thread (coalesced)

    static juce::File dir() { return appDataDir().getChildFile("thumbs"); }

    // Same key scheme as v2.5 (so imported previews match), but the file stamp comes from the
    // library entry instead of a disk check on every call.
    juce::String keyFor(const PluginEntry& e) const
    {
        {
            const juce::ScopedLock sl(lock);
            if (auto it = keyCache.find(e.path); it != keyCache.end()) return it->second;
        }
        juce::int64 stamp = e.stamp, size = e.size;
        if (stamp == 0) { const juce::File f(e.path); stamp = f.getLastModificationTime().toMilliseconds(); size = f.getSize(); }
        const auto s = e.path.toLowerCase() + "|" + juce::String(stamp) + "|" + juce::String(size);
        const auto key = juce::File::createLegalFileName(e.name).substring(0, 40) + "-" + juce::String::toHexString(s.hashCode64());
        const juce::ScopedLock sl(lock);
        keyCache[e.path] = key;
        return key;
    }

    juce::File pngFor(const PluginEntry& e) const { return dir().getChildFile(keyFor(e) + ".png"); }
    juce::File cardFor(const PluginEntry& e) const { return dir().getChildFile(keyFor(e) + ".card.jpg"); }
    juce::File failedFor(const PluginEntry& e) const { return dir().getChildFile(keyFor(e) + ".failed"); }

    bool hasThumbnail(const PluginEntry& e) const { const auto k = keyFor(e); const juce::ScopedLock sl(lock); return havePng.count(k) > 0 || haveCard.count(k) > 0; }
    bool hasFailed(const PluginEntry& e) const { const auto k = keyFor(e); const juce::ScopedLock sl(lock); return failed.count(k) > 0; }

    // The preview card, or an invalid image while it is being decoded (onChanged fires when ready).
    // Never touches the disk on the calling thread.
    juce::Image card(const PluginEntry& e)
    {
        const auto key = keyFor(e);
        bool haveFile = false;
        {
            const juce::ScopedLock sl(lock);
            if (auto it = cards.find(key); it != cards.end())
            {
                lru.splice(lru.begin(), lru, it->second.second);
                return it->second.first;
            }
            haveFile = havePng.count(key) > 0 || haveCard.count(key) > 0;
            if (! haveFile || decoding.count(key) > 0) return {};
            decoding.insert(key);
        }
        const auto png = pngFor(e), jpg = cardFor(e);
        auto flag = alive;
        decodePool.addJob([this, flag, key, png, jpg]
        {
            if (! *flag) return;
            auto img = loadOrMakeCard(png, jpg);
            if (! *flag) return;
            {
                const juce::ScopedLock sl(lock);
                decoding.erase(key);
                if (img.isValid())
                {
                    haveCard.insert(key);
                    lru.push_front(key);
                    cards[key] = { img, lru.begin() };
                    while ((int) cards.size() > kMemoryCards && ! lru.empty()) { cards.erase(lru.back()); lru.pop_back(); }
                }
            }
            notifyChanged();
        });
        return {};
    }

    // v2.5 name kept for the drawer.
    juce::Image smallImage(const PluginEntry& e) { return card(e); }

    // Full-size PNG, decoded synchronously (for an explicit "view large" action only).
    juce::Image full(const PluginEntry& e) const { return load(pngFor(e)); }

    void regenerate(const PluginEntry& e)
    {
        const auto key = keyFor(e);
        pngFor(e).deleteFile(); cardFor(e).deleteFile(); failedFor(e).deleteFile();
        {
            const juce::ScopedLock sl(lock);
            if (auto it = cards.find(key); it != cards.end()) { lru.erase(it->second.second); cards.erase(it); }
            havePng.erase(key); haveCard.erase(key); failed.erase(key);
        }
        enqueue({ e }, false);
    }

    // Queues plugins that have no thumbnail yet. `replace` drops anything already waiting.
    void enqueue(const std::vector<PluginEntry>& list, bool replace = true)
    {
        {
            const juce::ScopedLock sl(lock);
            if (replace) queue.clear();
            std::set<juce::String> queued;
            for (auto& q : queue) queued.insert(q.path);
            for (auto& e : list)
            {
                const auto k = keyFor(e);
                if (havePng.count(k) > 0 || haveCard.count(k) > 0 || failed.count(k) > 0) continue;
                if (queued.count(e.path) == 0 && capturing.count(e.path) == 0) { queue.push_back(e); queued.insert(e.path); }
            }
        }
        kick();
    }

    // Makes sure the workers are alive and awake (safe to call any time, from the message thread).
    void kick()
    {
        if (! enabled.load()) return;
        bool has; { const juce::ScopedLock sl(lock); has = ! queue.empty(); }
        if (! has) return;
        for (auto* w : workers) { if (! w->isThreadRunning()) w->startThread(); else w->notify(); }
    }

    // Refresh button: forgets earlier failures and re-queues everything that has no preview.
    // regenerateAll also throws away the existing images.
    void refreshAll(const std::vector<PluginEntry>& all, bool regenerateAll)
    {
        for (auto& e : all)
        {
            const auto key = keyFor(e);
            failedFor(e).deleteFile();
            if (regenerateAll) { pngFor(e).deleteFile(); cardFor(e).deleteFile(); }
            const juce::ScopedLock sl(lock);
            failed.erase(key);
            if (regenerateAll) { havePng.erase(key); haveCard.erase(key); }
        }
        if (regenerateAll) { const juce::ScopedLock sl(lock); cards.clear(); lru.clear(); }
        enabled = true;
        enqueue(all, true);
    }

    void setEnabled(bool on) { enabled = on; if (on) kick(); }
    bool isEnabled() const { return enabled.load(); }
    int pending() const { const juce::ScopedLock sl(lock); return static_cast<int>(queue.size() + capturing.size()); }
    juce::String current() const { const juce::ScopedLock sl(lock); return currentNames.joinIntoString(", "); }
    bool isCapturing(const PluginEntry& e) const { const juce::ScopedLock sl(lock); return capturing.count(e.path) > 0; }
    int countReady() const { const juce::ScopedLock sl(lock); std::set<juce::String> all(havePng); all.insert(haveCard.begin(), haveCard.end()); return (int) all.size(); }
    int countFailed() const { const juce::ScopedLock sl(lock); return (int) failed.size(); }

private:
    static constexpr int kWorkers = 2;

    static juce::Image load(const juce::File& f)
    {
        if (! f.existsAsFile()) return {};
        return juce::ImageFileFormat::loadFrom(f);
    }

    // Decodes the JPEG card, or builds it from the PNG (and writes it for next time).
    static juce::Image loadOrMakeCard(const juce::File& png, const juce::File& jpg)
    {
        if (jpg.existsAsFile())
        {
            auto img = load(jpg);
            if (img.isValid()) return img;
        }
        auto big = load(png);
        if (! big.isValid()) return {};
        const float s = juce::jmin((float) kCardW / (float) big.getWidth(), (float) kCardH / (float) big.getHeight(), 1.0f);
        auto cardImg = s < 1.0f ? big.rescaled(juce::jmax(1, juce::roundToInt(big.getWidth() * s)), juce::jmax(1, juce::roundToInt(big.getHeight() * s)),
                                             juce::Graphics::highResamplingQuality)
                              : big.convertedToFormat(juce::Image::RGB);
        if (cardImg.getFormat() != juce::Image::RGB) cardImg = cardImg.convertedToFormat(juce::Image::RGB);
        juce::JPEGImageFormat fmt; fmt.setQuality(0.84f);
        const auto tmp = jpg.getSiblingFile(jpg.getFileName() + ".tmp");
        tmp.deleteFile();
        {
            juce::FileOutputStream os(tmp);
            if (os.openedOk()) fmt.writeImageToStream(cardImg, os);
        }
        tmp.moveFileTo(jpg);
        return cardImg;
    }

    struct Worker final : juce::Thread
    {
        Worker(ThumbnailCache& c, int i) : juce::Thread("VST thumbnail capture " + juce::String(i + 1)), owner(c) {}
        void run() override { owner.workerLoop(*this); }
        ThumbnailCache& owner;
    };

    void workerLoop(Worker& self)
    {
        dir().createDirectory();
        const auto exe = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
        while (! self.threadShouldExit())
        {
            PluginEntry next;
            {
                const juce::ScopedLock sl(lock);
                if (! queue.empty() && enabled.load())
                {
                    next = queue.front(); queue.erase(queue.begin());
                    capturing.insert(next.path); currentNames.addIfNotAlreadyThere(next.name);
                }
            }
            if (next.path.isEmpty()) { self.wait(2000); continue; }
            notifyChanged();

            const auto key = keyFor(next);
            const auto png = dir().getChildFile(key + ".png");
            const auto jpg = dir().getChildFile(key + ".card.jpg");
            juce::ChildProcess child;
            juce::StringArray args { exe.getFullPathName(), next.path, "--thumbnail=" + png.getFullPathName(), "--preview-signal" };
            bool ok = false;
            if (child.start(args, 0))
            {
                const auto t0 = juce::Time::getMillisecondCounter();
                while (child.isRunning() && ! self.threadShouldExit() && enabled.load() && juce::Time::getMillisecondCounter() - t0 < 30000)
                    juce::Thread::sleep(100);
                if (child.isRunning()) child.kill();
                ok = png.existsAsFile() && png.getSize() > 512;
            }
            bool cardOk = false;
            if (ok) cardOk = loadOrMakeCard(png, jpg).isValid();
            else { png.deleteFile(); dir().getChildFile(key + ".failed").replaceWithText("failed " + juce::Time::getCurrentTime().toISO8601(true)); }
            {
                const juce::ScopedLock sl(lock);
                capturing.erase(next.path); currentNames.removeString(next.name);
                if (ok) { havePng.insert(key); if (cardOk) haveCard.insert(key); }
                else failed.insert(key);
            }
            notifyChanged();
        }
    }

    void notifyChanged()
    {
        if (changePending.exchange(true)) return;
        auto flag = alive;
        juce::MessageManager::callAsync([this, flag]
        {
            if (! *flag) return;
            changePending = false;
            if (onChanged) onChanged();
        });
    }

    mutable juce::CriticalSection lock;
    std::vector<PluginEntry> queue;
    std::set<juce::String> capturing, havePng, haveCard, failed, decoding;
    juce::StringArray currentNames;
    mutable std::map<juce::String, juce::String> keyCache;
    std::list<juce::String> lru;
    std::map<juce::String, std::pair<juce::Image, std::list<juce::String>::iterator>> cards;
    std::atomic<bool> enabled { true }, changePending { false };
    std::shared_ptr<std::atomic<bool>> alive = std::make_shared<std::atomic<bool>>(true);
    juce::ThreadPool decodePool { juce::ThreadPoolOptions{}.withThreadName("Viewer preview decode").withNumberOfThreads(2) };
    juce::OwnedArray<Worker> workers;
};

} // namespace zoro

//==============================================================================
namespace zoro::ui
{

struct HoverPreview
{
    juce::Image image;
    juce::String title, subtitle;
    int rowY = 0;           // y of the hovered row in the drawer's coordinates
    bool valid = false;
};

// Larger preview card shown beside the drawer while hovering a plugin row.
class PreviewPopup final : public juce::Component
{
public:
    PreviewPopup() { setInterceptsMouseClicks(false, false); setOpaque(false); }

    void show(const HoverPreview& p, juce::Rectangle<int> available)
    {
        info = p;
        const int maxW = juce::jmin(520, available.getWidth() - 24), maxH = juce::jmin(420, available.getHeight() - 90);
        const float s = juce::jmin(1.0f, (float) maxW / (float) juce::jmax(1, p.image.getWidth()), (float) maxH / (float) juce::jmax(1, p.image.getHeight()));
        const int w = juce::jmax(220, juce::roundToInt(p.image.getWidth() * s)) + 20, h = juce::roundToInt(p.image.getHeight() * s) + 20 + 46;
        const int y = juce::jlimit(available.getY() + 4, juce::jmax(available.getY() + 4, available.getBottom() - h - 4), p.rowY - 20);
        // `available` and p.rowY are in SCREEN coordinates: the popup is its own always-on-top window, so it also
        // sits above the plugin's native editor window (a native child HWND always paints over JUCE components).
        if (! isOnDesktop())
        {
            addToDesktop(juce::ComponentPeer::windowIsTemporary | juce::ComponentPeer::windowIgnoresMouseClicks
                         | juce::ComponentPeer::windowIgnoresKeyPresses);
            setAlwaysOnTop(true);
        }
        setBounds(available.getX() + 10, y, w, h);
        setVisible(true); toFront(false); repaint();
    }

    void hide() { setVisible(false); }

    void paint(juce::Graphics& g) override
    {
        using namespace zoro::ui;
        auto r = getLocalBounds().toFloat().reduced(1.0f);
        g.setColour(juce::Colours::black.withAlpha(0.45f)); g.fillRoundedRectangle(r.translated(0, 3), 8.0f);
        g.setColour(col::panelHi); g.fillRoundedRectangle(r, 8.0f);
        g.setColour(col::border); g.drawRoundedRectangle(r, 8.0f, 1.0f);
        g.setColour(col::text); g.setFont(uiFont(14.0f, true));
        g.drawText(info.title, 12, 8, getWidth() - 24, 20, juce::Justification::centredLeft, true);
        g.setColour(col::dim); g.setFont(monoFont(10.5f));
        g.drawText(info.subtitle, 12, 27, getWidth() - 24, 14, juce::Justification::centredLeft, true);
        auto img = juce::Rectangle<int>(10, 46, getWidth() - 20, getHeight() - 56);
        g.setColour(col::bg); g.fillRoundedRectangle(img.toFloat(), 4.0f);
        g.drawImage(info.image, img.toFloat(), juce::RectanglePlacement::centred);
    }

private:
    HoverPreview info;
};

class PluginDrawer final : public juce::Component, private juce::ListBoxModel, private juce::KeyListener, private juce::Timer
{
public:
    // v3: the preview cache is shared with the grid view, so it is owned by the shell and passed in.
    PluginDrawer(PluginLibrary& lib, ThumbnailCache& cache, std::function<void(const PluginEntry&)> onOpen, juce::Image logoImage = {}, bool enableThumbnails = true)
        : library(lib), openCb(std::move(onOpen)), logo(logoImage), thumbs(cache), thumbsEnabled(enableThumbnails)
    {
        thumbs.setEnabled(enableThumbnails);
        addAndMakeVisible(autoCapture);
        addAndMakeVisible(refreshPreviews);
        refreshPreviews.setButtonText("Refresh previews");
        refreshPreviews.setTooltip("Retry every missing or failed preview. Shift-click regenerates all of them.");
        refreshPreviews.onClick = [this]
        {
            const bool all = juce::ModifierKeys::currentModifiers.isShiftDown();
            std::vector<PluginEntry> every;
            for (auto* e : library.entries()) every.push_back(*e);
            autoCapture.setToggleState(true, juce::dontSendNotification);
            thumbs.refreshAll(every, all);
            list.repaint(); updateStatusLine();
        };
        autoCapture.setButtonText("Auto-capture previews");
        autoCapture.setToggleState(enableThumbnails, juce::dontSendNotification);
        autoCapture.onClick = [this] { thumbs.setEnabled(autoCapture.getToggleState()); if (autoCapture.getToggleState()) queueVisibleThumbs(); updateStatusLine(); };
        list.addMouseListener(this, true);
        addAndMakeVisible(search);
        search.setTextToShowWhenEmpty("Search plugins...  (name, folder, vendor)", col::faint);
        search.setFont(uiFont(13.0f));
        search.onTextChange = [this] { refilter(); };
        search.onReturnKey = [this] { openRow(list.getSelectedRow() >= 0 ? list.getSelectedRow() : 0); };
        search.onEscapeKey = [this] { search.clear(); };
        search.addKeyListener(this);

        addAndMakeVisible(folderFilter);
        folderFilter.onChange = [this] { refilter(); };

        list.setModel(this);
        list.setRowHeight(66);
        list.setColour(juce::ListBox::backgroundColourId, col::panel);
        list.setOutlineThickness(0);
        addAndMakeVisible(list);

        addAndMakeVisible(rootsHeader);
        updateRootsHeader();
        rootsHeader.onClick = [this] { rootsOpen = ! rootsOpen; updateRootsHeader(); resized(); };

        rootsList.setModel(&rootsModel);
        rootsList.setRowHeight(26);
        rootsList.setColour(juce::ListBox::backgroundColourId, col::bg);
        rootsList.setOutlineThickness(0);
        addAndMakeVisible(rootsList);

        for (auto* b : { &addFolderBtn, &rescanBtn, &addFileBtn, &detectBtn }) addAndMakeVisible(b);
        addFolderBtn.setButtonText("+ Folder");  addFolderBtn.onClick = [this] { chooseFolder(); };
        rescanBtn.setButtonText("Rescan");       rescanBtn.onClick = [this] { startScan({}); };
        addFileBtn.setButtonText("+ Plugin");    addFileBtn.onClick = [this] { chooseFile(); };
        detectBtn.setButtonText("Find VST3 folders"); detectBtn.onClick = [this] { addDetected(); };

        addAndMakeVisible(status);
        status.setColour(juce::Label::textColourId, col::dim);
        status.setFont(monoFont(10.5f));

        rootsModel.owner = this;
        rebuildFolderFilter();
        refilter();
        rootsList.updateContent();
        startTimerHz(6);
    }

    ~PluginDrawer() override
    {
        stopTimer();
        cancelScan = true;
        if (scanThread != nullptr) scanThread->stopThread(3000);
    }

    std::function<void(const HoverPreview&)> onHover;
    std::function<void()> onHoverEnd;
    void setSearchText(const juce::String& t) { search.setText(t, false); refilter(); }
    void addFolderAndScan(const juce::String& path) { library.addRoot(path); library.save(); refresh(); startScan(juce::File(path).getFullPathName()); }
    // Remote-control helper: the rows currently shown (after search/folder filter).
    juce::var describeShown(int limit = 200) const
    {
        juce::Array<juce::var> rows;
        int n = 0;
        for (auto* e : shown)
        {
            if (n++ >= limit) break;
            auto* o = new juce::DynamicObject();
            o->setProperty("name", e->name); o->setProperty("category", e->category); o->setProperty("path", e->path);
            o->setProperty("preview", thumbs.pngFor(*e).existsAsFile() ? "ready" : (thumbs.failedFor(*e).existsAsFile() ? "failed" : "pending"));
            rows.add(juce::var(o));
        }
        auto* r = new juce::DynamicObject();
        r->setProperty("search", search.getText()); r->setProperty("total", (int) library.entries().size());
        r->setProperty("shown", (int) shown.size()); r->setProperty("rows", rows);
        return juce::var(r);
    }
    void setCurrentPlugin(const juce::String& path) { currentPath = path; list.repaint(); }
    // The shared preview cache changed (called by its owner).
    void thumbsChanged() { list.repaint(); updateStatusLine(); }
    PluginLibrary& getLibrary() { return library; }
    ThumbnailCache& getThumbnails() { return thumbs; }
    void focusSearch() { search.grabKeyboardFocus(); search.selectAll(); }
    void refresh() { rebuildFolderFilter(); refilter(); rootsList.updateContent(); rootsList.repaint(); updateRootsHeader(); resized(); }

    void paint(juce::Graphics& g) override
    {
        g.fillAll(col::panel);
        g.setColour(col::border); g.fillRect(getWidth() - 1, 0, 1, getHeight());
        auto brand = getLocalBounds().reduced(12, 0).removeFromTop(44);
        if (logo.isValid())
        {
            g.drawImage(logo, brand.removeFromLeft(30).withSizeKeepingCentre(26, 26).toFloat(), juce::RectanglePlacement::centred);
            brand.removeFromLeft(8);
        }
        g.setColour(col::text); g.setFont(uiFont(13.0f, true));
        brand.removeFromRight(36);   // room for the collapse button
        g.drawText("PLUGIN LIBRARY", brand.removeFromLeft(brand.getWidth() - 56), juce::Justification::centredLeft);
        g.setColour(col::dim); g.setFont(monoFont(11.0f));
        g.drawText(juce::String(shown.size()) + " / " + juce::String(library.entries().size()), brand, juce::Justification::centredRight);
    }

    void resized() override
    {
        auto a = getLocalBounds();
        a.removeFromTop(44);
        auto sr = a.removeFromTop(30).reduced(10, 2); search.setBounds(sr);
        auto fr = a.removeFromTop(30).reduced(10, 2); folderFilter.setBounds(fr);

        // bottom: folders section
        const int rootRows = juce::jlimit(1, 5, static_cast<int>(library.roots().size()));
        auto bottom = a.removeFromBottom(juce::jmin(a.getHeight() / 2 + 40, 24 + 26 + (rootsOpen ? rootRows * 26 + 8 + 30 + 30 + 18 : 0)));
        status.setBounds(bottom.removeFromBottom(18).reduced(12, 0));
        { auto ar = bottom.removeFromBottom(26).reduced(12, 1); refreshPreviews.setBounds(ar.removeFromRight(112)); ar.removeFromRight(6); autoCapture.setBounds(ar); }
        rootsHeader.setBounds(bottom.removeFromTop(24).reduced(10, 1));
        if (rootsOpen)
        {
            auto btns = bottom.removeFromBottom(30).reduced(10, 2);
            const int w = btns.getWidth() / 3;
            addFolderBtn.setBounds(btns.removeFromLeft(w - 3)); btns.removeFromLeft(3);
            rescanBtn.setBounds(btns.removeFromLeft(w - 3)); btns.removeFromLeft(3);
            addFileBtn.setBounds(btns);
            auto detect = bottom.removeFromBottom(30).reduced(10, 2);
            detectBtn.setBounds(detect);
            rootsList.setBounds(bottom.reduced(10, 2));
        }
        for (auto* c : std::initializer_list<juce::Component*> { &rootsList, &addFolderBtn, &rescanBtn, &addFileBtn, &detectBtn })
            c->setVisible(rootsOpen);
        list.setBounds(a.reduced(0, 4));
    }

private:
    void updateRootsHeader()
    {
        rootsHeader.setButtonText(juce::String(rootsOpen ? "v  " : ">  ") + "SOURCE FOLDERS (" + juce::String(static_cast<int>(library.roots().size())) + ")");
    }

    //---------------------------------------------------------------- list model
    int getNumRows() override { return static_cast<int>(shown.size()); }

    void paintListBoxItem(int row, juce::Graphics& g, int w, int h, bool selected) override
    {
        if (row < 0 || row >= static_cast<int>(shown.size())) return;
        const auto* e = shown[static_cast<size_t>(row)];
        const bool loaded = e->path.equalsIgnoreCase(currentPath);
        auto r = juce::Rectangle<float>(6.0f, 2.0f, (float) w - 12.0f, (float) h - 4.0f);
        if (selected || loaded)
        {
            g.setColour(loaded ? col::accent.withAlpha(0.16f) : col::panelHi); g.fillRoundedRectangle(r, 5.0f);
        }
        if (loaded) { g.setColour(col::accent); g.fillRoundedRectangle(r.getX(), r.getY() + 6, 3.0f, r.getHeight() - 12, 1.5f); }

        // thumbnail
        auto tb = juce::Rectangle<float>(14.0f, 8.0f, 88.0f, (float) h - 16.0f);
        g.setColour(col::bg); g.fillRoundedRectangle(tb, 4.0f);
        const auto img = thumbs.smallImage(*e);
        if (img.isValid())
            g.drawImage(img, tb.reduced(1.0f), juce::RectanglePlacement::centred);
        else
        {
            g.setColour(col::faint); g.setFont(monoFont(9.5f));
            const bool failed = thumbs.hasFailed(*e);
            const bool capturing = thumbs.isCapturing(*e) && thumbs.isEnabled();
            const bool ready = thumbs.hasThumbnail(*e);
            g.drawText(failed ? "no preview" : capturing ? "capturing..." : ready ? "loading" : thumbs.isEnabled() ? "queued" : "-", tb.toNearestInt(), juce::Justification::centred);
        }
        g.setColour(col::border); g.drawRoundedRectangle(tb, 4.0f, 1.0f);

        const int tx = 112;
        g.setColour(loaded ? col::accent : col::text); g.setFont(uiFont(13.0f, true));
        g.drawText(e->name, juce::Rectangle<int>(tx, 10, w - tx - 34, 18), juce::Justification::centredLeft, true);
        g.setColour(col::dim); g.setFont(monoFont(10.5f));
        const auto parent = juce::File(e->path).getParentDirectory().getFileName();
        juce::String meta = e->vendor.isNotEmpty() ? e->vendor : e->category;
        if (e->subCategories.size() > 0) meta << "  |  " << e->subCategories.joinIntoString(" ");
        g.drawText(meta, juce::Rectangle<int>(tx, 29, w - tx - 10, 15), juce::Justification::centredLeft, true);
        g.setColour(col::faint);
        g.drawText(parent, juce::Rectangle<int>(tx, 44, w - tx - 10, 14), juce::Justification::centredLeft, true);
        if (e->favorite)
        {
            g.setColour(col::warn); g.setFont(uiFont(13.0f, true));
            g.drawText(juce::String::fromUTF8("\xe2\x98\x85"), juce::Rectangle<int>(w - 32, 36, 20, 18), juce::Justification::centred);
        }
        if (e->lastReviewed.isNotEmpty())
        {
            g.setColour(col::ok.withAlpha(0.8f)); g.setFont(uiFont(13.0f, true));
            g.drawText(juce::String::fromUTF8("\xe2\x9c\x93"), juce::Rectangle<int>(w - 32, 8, 20, 18), juce::Justification::centred);
        }
    }

    void listBoxItemClicked(int row, const juce::MouseEvent& e) override
    {
        if (e.mods.isPopupMenu() && row >= 0 && row < static_cast<int>(shown.size()))
        {
            const PluginEntry entry = *shown[static_cast<size_t>(row)];
            juce::PopupMenu m;
            m.addItem(1, "Open");
            m.addItem(5, entry.favorite ? "Remove from favourites" : "Add to favourites");
            m.addItem(2, "Regenerate preview");
            m.addItem(3, "Show in folder");
            m.addSeparator();
            m.addItem(4, "Regenerate ALL previews");
            juce::Component::SafePointer<PluginDrawer> self(this);
            m.showMenuAsync(juce::PopupMenu::Options(), [self, entry](int id)
            {
                if (self == nullptr) return;
                if (id == 2) { self->thumbs.regenerate(entry); self->list.repaint(); }
                else if (id == 3) juce::File(entry.path).revealToUser();
                else if (id == 4) { std::vector<PluginEntry> every; for (auto* e : self->library.entries()) every.push_back(*e); self->thumbs.refreshAll(every, true); self->list.repaint(); }
                else if (id == 5) { self->library.setFavorite(entry.path, ! entry.favorite); self->library.save(); self->refilter(); }
                else if (id == 1) { for (size_t i = 0; i < self->shown.size(); ++i) if (self->shown[i]->path == entry.path) self->openRow(static_cast<int>(i)); }
            });
            return;
        }
        pendingOpenRow = row;   // opened on mouse-up unless the row is dragged away (onto the chain)
    }

    void mouseUp(const juce::MouseEvent& e) override
    {
        const int row = pendingOpenRow;
        pendingOpenRow = -1;
        if (row >= 0 && ! e.mouseWasDraggedSinceMouseDown()) openRow(row);
    }

    // Rows can be dragged onto the chain canvas ("plugin:<path>").
    juce::var getDragSourceDescription(const juce::SparseSet<int>& rows) override
    {
        if (rows.isEmpty()) return {};
        const int row = rows[0];
        if (row < 0 || row >= static_cast<int>(shown.size())) return {};
        return "plugin:" + shown[static_cast<size_t>(row)]->path;
    }

    void mouseMove(const juce::MouseEvent& e) override
    {
        const auto p = e.getEventRelativeTo(&list).getPosition();
        const int row = list.getRowContainingPosition(p.x, p.y);
        if (row == hoverRow) return;
        hoverRow = row;
        if (row < 0 || row >= static_cast<int>(shown.size())) { if (onHoverEnd) onHoverEnd(); return; }
        const auto* en = shown[static_cast<size_t>(row)];
        auto img = thumbs.card(*en);
        if (! img.isValid()) { if (onHoverEnd) onHoverEnd(); return; }
        HoverPreview hp;
        hp.image = img; hp.title = en->name; hp.valid = true;
        hp.subtitle = en->category + "  |  " + juce::File(en->path).getParentDirectory().getFullPathName();
        const auto rowRect = list.getRowPosition(row, true);
        hp.rowY = getLocalPoint(&list, rowRect.getPosition()).y;
        if (onHover) onHover(hp);
    }

    void mouseExit(const juce::MouseEvent&) override
    {
        if (! list.isMouseOver(true)) { hoverRow = -1; if (onHoverEnd) onHoverEnd(); }
    }
    void returnKeyPressed(int row) override { openRow(row); }

    void openRow(int row)
    {
        if (row < 0 || row >= static_cast<int>(shown.size())) return;
        const PluginEntry entry = *shown[static_cast<size_t>(row)];
        library.markReviewed(entry.path);
        library.recordOpened(entry.path);
        library.save();
        setStatus("Loading " + entry.name + "...");
        juce::Component::SafePointer<PluginDrawer> self(this);
        juce::Timer::callAfterDelay(40, [self, entry]() { if (self != nullptr && self->openCb) self->openCb(entry); if (self != nullptr) { self->setCurrentPlugin(entry.path); self->setStatus({}); self->refilter(); } });
    }

    bool keyPressed(const juce::KeyPress& k, juce::Component*) override
    {
        const int n = getNumRows();
        if (n == 0) return false;
        if (k == juce::KeyPress::downKey) { list.selectRow(juce::jmin(n - 1, list.getSelectedRow() + 1)); return true; }
        if (k == juce::KeyPress::upKey)   { list.selectRow(juce::jmax(0, list.getSelectedRow() - 1)); return true; }
        return false;
    }

    //---------------------------------------------------------------- roots model
    struct RootsModel final : juce::ListBoxModel
    {
        PluginDrawer* owner = nullptr;
        int getNumRows() override { return owner != nullptr ? static_cast<int>(owner->library.roots().size()) : 0; }
        void paintListBoxItem(int row, juce::Graphics& g, int w, int h, bool selected) override
        {
            if (owner == nullptr || row < 0 || row >= getNumRows()) return;
            const auto& r = owner->library.roots()[static_cast<size_t>(row)];
            if (selected) { g.setColour(col::panelHi); g.fillRect(0, 0, w, h); }
            auto box = juce::Rectangle<float>(8.0f, (h - 14) * 0.5f, 14.0f, 14.0f);
            g.setColour(r.enabled ? col::accent.withAlpha(0.3f) : col::grid); g.fillRoundedRectangle(box, 3.0f);
            g.setColour(r.enabled ? col::accent : col::border); g.drawRoundedRectangle(box, 3.0f, 1.0f);
            if (r.enabled) { g.setColour(col::accent); g.fillRoundedRectangle(box.reduced(4.0f), 1.5f); }
            const bool exists = juce::File(r.path).isDirectory();
            g.setColour(! exists ? col::bad : r.enabled ? col::text : col::faint); g.setFont(monoFont(10.5f));
            g.drawText(shorten(r.path, w - 90), juce::Rectangle<int>(30, 0, w - 90, h), juce::Justification::centredLeft, true);
            g.setColour(col::dim);
            g.drawText(juce::String(owner->library.countForRoot(r.path)), juce::Rectangle<int>(w - 56, 0, 30, h), juce::Justification::centredRight);
            g.setColour(col::faint); g.setFont(uiFont(14.0f, true));
            g.drawText(juce::String::fromUTF8("\xc3\x97"), juce::Rectangle<int>(w - 24, 0, 20, h), juce::Justification::centred);
        }
        void listBoxItemClicked(int row, const juce::MouseEvent& e) override
        {
            if (owner == nullptr) return;
            const int w = owner->rootsList.getWidth();
            if (e.x < 26) { const auto on = ! owner->library.roots()[static_cast<size_t>(row)].enabled; owner->library.setRootEnabled(row, on); owner->library.save(); owner->refresh(); }
            else if (e.x > w - 28) { owner->library.removeRoot(row); owner->library.save(); owner->refresh(); }
        }
        static juce::String shorten(const juce::String& p, int px)
        {
            const int maxChars = juce::jmax(10, px / 6);
            return p.length() <= maxChars ? p : juce::String::fromUTF8("\xe2\x80\xa6") + p.substring(p.length() - (maxChars - 1));
        }
    };

    //---------------------------------------------------------------- actions
    void chooseFolder()
    {
        chooser = std::make_unique<juce::FileChooser>("Choose a folder that contains VST3 plugins", juce::File(), "*");
        chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                             [this](const juce::FileChooser& fc)
                             {
                                 const auto d = fc.getResult();
                                 if (! d.isDirectory()) return;
                                 library.addRoot(d.getFullPathName());
                                 library.save();
                                 refresh();
                                 startScan(d.getFullPathName());
                             });
    }

    void chooseFile()
    {
        chooser = std::make_unique<juce::FileChooser>("Add a VST3 plugin or JSFX source", juce::File(), "*.vst3;*.jsfx");
        chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles | juce::FileBrowserComponent::canSelectDirectories,
                             [this](const juce::FileChooser& fc)
                             {
                                 const auto f = fc.getResult();
                                 if (f == juce::File()) return;
                                 library.addFromPath(f.getFullPathName());
                                 library.save(); refresh();
                             });
    }

    void addDetected()
    {
        const auto found = PluginLibrary::detectDefaultRoots();
        if (found.isEmpty()) { setStatus("No standard VST3 folders found - use + Folder"); return; }
        for (auto& p : found) library.addRoot(p);
        library.save(); refresh(); startScan({});
    }

    // Scans one root (or every enabled root when `only` is empty) on a worker thread.
    void startScan(const juce::String& only)
    {
        if (scanThread != nullptr && scanThread->isThreadRunning()) { setStatus("A scan is already running"); return; }
        std::vector<juce::String> todo;
        for (auto& r : library.roots())
            if (r.enabled && (only.isEmpty() || r.path.equalsIgnoreCase(only))) todo.push_back(r.path);
        if (todo.empty()) { setStatus("Add a folder first (+ Folder)"); return; }

        cancelScan = false; foundCount = 0; scanning = true;
        juce::Component::SafePointer<PluginDrawer> self(this);
        scanThread = std::make_unique<ScanThread>("VST3 scan", [self, todo, this]()
        {
            std::vector<std::pair<juce::String, std::vector<PluginEntry>>> results;
            for (auto& root : todo)
            {
                juce::StringArray found;
                collectPluginSources(juce::File(root), 8, found, &cancelScan, &foundCount);
                if (cancelScan.load()) return;
                std::vector<PluginEntry> scanned;
                for (auto& p : found) { if (cancelScan.load()) return; scanned.push_back(PluginLibrary::makeEntry(p, root)); }
                results.push_back({ root, std::move(scanned) });
            }
            juce::MessageManager::callAsync([self, results]()
            {
                if (self == nullptr) return;
                for (auto& r : results) self->library.replaceRoot(r.first, r.second);
                self->library.save();
                self->scanning = false;
                self->refresh();
                self->setStatus("Scan finished: " + juce::String(self->library.entries().size()) + " plugins");
            });
        });
        scanThread->startThread();
    }

    struct ScanThread final : juce::Thread
    {
        ScanThread(juce::String n, std::function<void()> f) : juce::Thread(std::move(n)), fn(std::move(f)) {}
        void run() override { fn(); }
        std::function<void()> fn;
    };

    void timerCallback() override
    {
        if (scanning.load()) setStatus("Scanning...  " + juce::String(foundCount.load()) + " found");
        if (++watchdogTicks >= 18)   // ~3 s: if previews are queued but nothing is running, wake the worker
        {
            watchdogTicks = 0;
            if (thumbs.isEnabled()) { thumbs.kick(); updateStatusLine(); }
        }
    }

    void setStatus(const juce::String& s)
    {
        if (s.isEmpty() && ! scanning.load()) updateStatusLine();
        else status.setText(s, juce::dontSendNotification);
    }

    //---------------------------------------------------------------- filtering
    void rebuildFolderFilter()
    {
        const auto previous = folderFilter.getText();
        folderFilter.clear(juce::dontSendNotification);
        folderFilter.addItem("All folders", 1);
        int id = 2;
        for (auto& r : library.roots()) folderFilter.addItem(r.path, id++);
        folderFilter.addItem("Added individually", 1000);
        int sel = 1;
        for (int i = 0; i < folderFilter.getNumItems(); ++i)
            if (folderFilter.getItemText(i) == previous) sel = folderFilter.getItemId(i);
        folderFilter.setSelectedId(sel, juce::dontSendNotification);
    }

    void refilter()
    {
        shown.clear();
        const auto tokens = juce::StringArray::fromTokens(search.getText().toLowerCase(), " ", "\"");
        const int fid = folderFilter.getSelectedId();
        juce::String rootFilter;
        if (fid >= 2 && fid < 1000 && fid - 2 < static_cast<int>(library.roots().size())) rootFilter = library.roots()[static_cast<size_t>(fid - 2)].path;
        for (auto* e : library.entries())
        {
            if (fid == 1000 && e->root.isNotEmpty()) continue;
            if (rootFilter.isNotEmpty() && ! e->root.equalsIgnoreCase(rootFilter)) continue;
            const auto& hay = haystackFor(e);
            bool ok = true;
            for (auto& t : tokens) if (t.isNotEmpty() && ! hay.contains(t)) { ok = false; break; }
            if (ok) shown.push_back(e);
        }
        std::sort(shown.begin(), shown.end(), [](const PluginEntry* a, const PluginEntry* b)
        {
            if (a->favorite != b->favorite) return a->favorite;
            return a->name.compareIgnoreCase(b->name) < 0;
        });
        list.updateContent();
        if (! shown.empty() && search.getText().isNotEmpty()) list.selectRow(0); else list.deselectAllRows();
        list.repaint(); repaint();
        setStatus({});
        queueVisibleThumbs();
    }

    const juce::String& haystackFor(const PluginEntry* e)
    {
        if (haystackRevision != library.revision()) { haystack.clear(); haystackRevision = library.revision(); }
        auto it = haystack.find(e);
        if (it == haystack.end()) it = haystack.emplace(e, e->searchText()).first;
        return it->second;
    }

    void queueVisibleThumbs()
    {
        if (! thumbs.isEnabled()) return;
        std::vector<PluginEntry> todo;
        for (auto* e : shown) todo.push_back(*e);
        thumbs.enqueue(todo);
    }

    void updateStatusLine()
    {
        if (scanning.load()) return;
        const int have = thumbs.countReady(), failed = thumbs.countFailed();
        const auto cur = thumbs.current();
        juce::String s = juce::String(library.entries().size()) + " plugins | " + juce::String(have) + " previews";
        if (failed > 0) s << " | " << failed << " failed";
        if (thumbs.isEnabled() && thumbs.pending() > 0) s << " | " << thumbs.pending() << " queued";
        if (cur.isNotEmpty() && thumbs.isEnabled()) s << " | " << cur;
        status.setText(s, juce::dontSendNotification);
    }

    PluginLibrary& library;
    std::function<void(const PluginEntry&)> openCb;
    juce::Image logo;
    juce::TextEditor search;
    juce::ComboBox folderFilter;
    juce::ListBox list { "plugins", nullptr };
    juce::TextButton rootsHeader, addFolderBtn, rescanBtn, addFileBtn, detectBtn;
    RootsModel rootsModel;
    juce::ListBox rootsList { "roots", nullptr };
    juce::Label status;
    juce::ToggleButton autoCapture;
    juce::TextButton refreshPreviews;
    int watchdogTicks = 0;
    ThumbnailCache& thumbs;
    bool thumbsEnabled = true;
    int pendingOpenRow = -1;
    int hoverRow = -1;
    std::vector<const PluginEntry*> shown;
    std::map<const PluginEntry*, juce::String> haystack;
    int haystackRevision = -1;
    juce::String currentPath;
    bool rootsOpen = true;
    std::unique_ptr<juce::FileChooser> chooser;
    std::unique_ptr<ScanThread> scanThread;
    std::atomic<bool> cancelScan { false }, scanning { false };
    std::atomic<int> foundCount { 0 };
};

} // namespace zoro::ui
