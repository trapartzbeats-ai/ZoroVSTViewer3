#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <map>
#include <set>
#include <algorithm>

namespace zoro
{
struct BoxContract
{
    struct Box
    {
        juce::String id, level, parent, orientation;
        juce::Rectangle<int> bounds;
        int expectedGap = -1;
    };

    int width = 0, height = 0;
    int generatorVersion = 2;
    juce::String provenance = "auto_generated_inferred";
    juce::String sourcePath;
    juce::Array<Box> boxes;
    juce::String error;

    bool isDeclared() const { return provenance == "declared" || provenance == "stable_declared"; }

    juce::var toVar() const
    {
        auto root = std::make_unique<juce::DynamicObject>();
        root->setProperty("version", 1);
        root->setProperty("generator_version", generatorVersion);
        root->setProperty("provenance", provenance);
        root->setProperty("source_path", sourcePath.replace("\\", "/"));
        auto canvas = std::make_unique<juce::DynamicObject>();
        canvas->setProperty("width", width); canvas->setProperty("height", height);
        root->setProperty("canvas", juce::var(canvas.release()));
        auto array = juce::Array<juce::var>();
        for (const auto& b : boxes)
        {
            auto item = std::make_unique<juce::DynamicObject>();
            item->setProperty("id", b.id); item->setProperty("level", b.level);
            item->setProperty("parent", b.parent); item->setProperty("orientation", b.orientation);
            item->setProperty("x", b.bounds.getX()); item->setProperty("y", b.bounds.getY());
            item->setProperty("width", b.bounds.getWidth()); item->setProperty("height", b.bounds.getHeight());
            if (b.expectedGap >= 0) item->setProperty("expected_gap", b.expectedGap);
            array.add(juce::var(item.release()));
        }
        root->setProperty("boxes", juce::var(array));
        return juce::var(root.release());
    }

    static BoxContract fromVar(const juce::var& value, const juce::String& source)
    {
        BoxContract c; c.sourcePath = source;
        auto* root = value.getDynamicObject();
        if (root == nullptr) { c.error = "contract root must be a JSON object"; return c; }
        c.provenance = root->getProperty("provenance").toString();
        c.generatorVersion = static_cast<int>(root->getProperty("generator_version"));
        if (c.provenance.isEmpty()) c.provenance = "declared";
        if (auto* canvas = root->getProperty("canvas").getDynamicObject())
        {
            c.width = static_cast<int>(canvas->getProperty("width"));
            c.height = static_cast<int>(canvas->getProperty("height"));
        }
        auto* array = root->getProperty("boxes").getArray();
        if (array == nullptr) { c.error = "contract boxes must be an array"; return c; }
        for (const auto& v : *array)
        {
            auto* o = v.getDynamicObject();
            if (o == nullptr) continue;
            Box b;
            b.id = o->getProperty("id").toString(); b.level = o->getProperty("level").toString();
            b.parent = o->getProperty("parent").toString(); b.orientation = o->getProperty("orientation").toString();
            b.bounds = { static_cast<int>(o->getProperty("x")), static_cast<int>(o->getProperty("y")),
                         static_cast<int>(o->getProperty("width")), static_cast<int>(o->getProperty("height")) };
            if (o->hasProperty("expected_gap")) b.expectedGap = static_cast<int>(o->getProperty("expected_gap"));
            c.boxes.add(b);
        }
        if (c.width <= 0 || c.height <= 0) c.error = "contract canvas dimensions must be positive";
        if (c.boxes.isEmpty()) c.error = "contract contains no boxes";
        return c;
    }

    static BoxContract load(const juce::File& file)
    {
        if (!file.existsAsFile()) { BoxContract c; c.error = "contract file does not exist"; c.sourcePath = file.getFullPathName(); return c; }
        auto parsed = juce::JSON::parse(file.loadFileAsString());
        if (!parsed.isObject()) { BoxContract c; c.error = "contract is not valid JSON"; c.sourcePath = file.getFullPathName(); return c; }
        return fromVar(parsed, file.getFullPathName());
    }

    static BoxContract inferred(int canvasWidth, int canvasHeight)
    {
        BoxContract c; c.width = canvasWidth; c.height = canvasHeight;
        auto even = [](int n) { return juce::jmax(2, n - (n & 1)); };
        const int outer = 8, majorGap = 8, inner = 4, gap = 8;
        const int headerH = even(juce::jlimit(40, 64, juce::roundToInt(canvasHeight * 0.12)));
        const int footerH = even(juce::jlimit(36, 56, juce::roundToInt(canvasHeight * 0.10)));
        const juce::Rectangle<int> canvas(0, 0, canvasWidth, canvasHeight);
        const auto content = canvas.reduced(outer);
        const juce::Rectangle<int> header(content.getX(), content.getY(), content.getWidth(), headerH);
        const juce::Rectangle<int> footer(content.getX(), content.getBottom() - footerH, content.getWidth(), footerH);
        const juce::Rectangle<int> body(content.getX(), header.getBottom() + majorGap, content.getWidth(),
                                        footer.getY() - majorGap - header.getBottom());
        c.boxes.add({ "full_header", "full_container", "canvas", "horizontal", header, gap });
        c.boxes.add({ "full_body", "full_container", "canvas", "horizontal", body, gap });
        c.boxes.add({ "full_footer", "full_container", "canvas", "horizontal", footer, gap });

        auto splitHorizontal = [&](const juce::Rectangle<int>& area, int count, const juce::String& parent, const juce::String& prefix)
        {
            const auto a = area.reduced(inner);
            const int usable = a.getWidth() - gap * (count - 1);
            const int baseWidth = even(usable / count);
            int x = a.getX();
            for (int i = 0; i < count; ++i)
            {
                int width = (i == count - 1 ? a.getRight() - x : baseWidth);
                width = even(width);
                c.boxes.add({ prefix + juce::String(i + 1), "container", parent, "vertical", { x, a.getY(), width, a.getHeight() }, 6 });
                x += width + gap;
            }
        };
        splitHorizontal(header, 2, "full_header", "header_container_");
        splitHorizontal(body, 3, "full_body", "body_container_");
        splitHorizontal(footer, 2, "full_footer", "footer_container_");

        juce::Array<Box> containers;
        for (const auto& b : c.boxes) if (b.level == "container") containers.add(b);
        for (const auto& parent : containers)
        {
            const auto area = parent.bounds.reduced(inner);
            if (area.getHeight() < 80)
            {
                const auto subId = parent.id + "_sub_1";
                c.boxes.add({ subId, "sub_container", parent.id, "vertical", area, 4 });
                const auto module = area.reduced(inner);
                c.boxes.add({ subId + "_module", "module_container", subId, "", module, -1 });
                c.boxes.add({ subId + "_component", "component", subId + "_module", "", module.reduced(inner), -1 });
                continue;
            }
            const int subGap = 6;
            const int topHeight = even((area.getHeight() - subGap) / 2);
            const juce::Rectangle<int> top(area.getX(), area.getY(), area.getWidth(), topHeight);
            const juce::Rectangle<int> bottom(area.getX(), top.getBottom() + subGap, area.getWidth(), even(area.getBottom() - top.getBottom() - subGap));
            const auto topId = parent.id + "_sub_1", bottomId = parent.id + "_sub_2";
            c.boxes.add({ topId, "sub_container", parent.id, "vertical", top, 4 });
            c.boxes.add({ bottomId, "sub_container", parent.id, "vertical", bottom, 4 });
            const auto topModule = top.reduced(inner), bottomModule = bottom.reduced(inner);
            c.boxes.add({ topId + "_module", "module_container", topId, "", topModule, -1 });
            c.boxes.add({ bottomId + "_module", "module_container", bottomId, "", bottomModule, -1 });
            c.boxes.add({ topId + "_component", "component", topId + "_module", "", topModule.reduced(inner), -1 });
            c.boxes.add({ bottomId + "_component", "component", bottomId + "_module", "", bottomModule.reduced(inner), -1 });
        }
        return c;
    }
};

struct BoxAudit
{
    static juce::StringArray levels()
    {
        return { "full_container", "container", "sub_container", "module_container", "component" };
    }

    static juce::var run(const BoxContract& contract, int actualWidth, int actualHeight)
    {
        auto root = std::make_unique<juce::DynamicObject>();
        auto violations = juce::Array<juce::var>();
        int nextId = 1, errors = 0, warnings = 0;
        root->setProperty("contract_canvas_width", contract.width);
        root->setProperty("contract_canvas_height", contract.height);
        root->setProperty("actual_canvas_width", actualWidth);
        root->setProperty("actual_canvas_height", actualHeight);
        auto add = [&](const juce::String& severity, const juce::String& code, const juce::String& message,
                       const juce::String& boxA = {}, const juce::String& boxB = {})
        {
            auto v = std::make_unique<juce::DynamicObject>();
            v->setProperty("id", "BOX" + juce::String(nextId++).paddedLeft('0', 3));
            v->setProperty("severity", severity); v->setProperty("code", code); v->setProperty("message", message);
            v->setProperty("box", boxA); v->setProperty("related_box", boxB);
            violations.add(juce::var(v.release()));
            if (severity == "ERROR") ++errors; else ++warnings;
        };
        if (contract.error.isNotEmpty()) add("ERROR", "CONTRACT_PARSE", contract.error);
        if (contract.width != actualWidth || contract.height != actualHeight)
            add("ERROR", "CANVAS_MISMATCH",
                "contract canvas " + juce::String(contract.width) + "x" + juce::String(contract.height)
                    + " does not match captured editor canvas " + juce::String(actualWidth) + "x" + juce::String(actualHeight));

        std::map<juce::String, const BoxContract::Box*> byId;
        std::map<juce::String, juce::Array<const BoxContract::Box*>> children;
        std::set<juce::String> required;
        for (const auto& l : levels()) required.insert(l);
        for (const auto& b : contract.boxes)
        {
            if (b.id.isEmpty()) { add("ERROR", "MISSING_ID", "box has no id"); continue; }
            if (byId.contains(b.id)) add("ERROR", "DUPLICATE_ID", "duplicate box id", b.id);
            else byId[b.id] = &b;
            required.erase(b.level);
            children[b.parent].add(&b);
            if (!levels().contains(b.level)) add("ERROR", "UNKNOWN_LEVEL", "unknown hierarchy level", b.id);
            if (b.bounds.isEmpty()) add("ERROR", "ZERO_AREA", "box has zero area", b.id);
            if ((b.bounds.getX() & 1) || (b.bounds.getY() & 1) || (b.bounds.getWidth() & 1) || (b.bounds.getHeight() & 1))
                add("WARNING", "ODD_GRID", "box geometry is not aligned to the 2px grid", b.id);
        }
        for (const auto& missing : required) add("ERROR", "MISSING_LAYER", "required layer has no boxes: " + missing);

        const std::map<juce::String, juce::String> expectedParent {
            { "full_container", "canvas" }, { "container", "full_container" }, { "sub_container", "container" },
            { "module_container", "sub_container" }, { "component", "module_container" }
        };
        const juce::Rectangle<int> canvas(0, 0, contract.width, contract.height);
        for (const auto& b : contract.boxes)
        {
            if (!expectedParent.contains(b.level)) continue;
            if (b.parent == "canvas")
            {
                if (b.level != "full_container") add("ERROR", "PARENT_LEVEL", "only full containers may be direct canvas children", b.id);
                if (!canvas.contains(b.bounds)) add("ERROR", "OVERFLOW", "box overflows canvas", b.id);
                continue;
            }
            auto it = byId.find(b.parent);
            if (it == byId.end()) { add("ERROR", "MISSING_PARENT", "parent id does not exist", b.id, b.parent); continue; }
            if (expectedParent.at(b.level) != it->second->level)
                add("ERROR", "PARENT_LEVEL", "box is attached to the wrong hierarchy level", b.id, b.parent);
            if (!it->second->bounds.contains(b.bounds)) add("ERROR", "OVERFLOW", "child box overflows parent", b.id, b.parent);
        }

        for (auto& [parentId, siblings] : children)
        {
            for (int i = 0; i < siblings.size(); ++i)
                for (int j = i + 1; j < siblings.size(); ++j)
                    if (siblings[i]->bounds.intersects(siblings[j]->bounds))
                        add("ERROR", "SIBLING_OVERLAP", "sibling boxes overlap", siblings[i]->id, siblings[j]->id);
            if (siblings.size() < 2 || parentId == "canvas") continue;
            auto parentIt = byId.find(parentId);
            if (parentIt == byId.end() || parentIt->second->orientation.isEmpty()) continue;
            const bool horizontal = parentIt->second->orientation == "horizontal";
            std::sort(siblings.begin(), siblings.end(), [horizontal](auto* a, auto* b)
            { return horizontal ? a->bounds.getX() < b->bounds.getX() : a->bounds.getY() < b->bounds.getY(); });
            juce::Array<int> gaps;
            for (int i = 1; i < siblings.size(); ++i)
                gaps.add(horizontal ? siblings[i]->bounds.getX() - siblings[i - 1]->bounds.getRight()
                                    : siblings[i]->bounds.getY() - siblings[i - 1]->bounds.getBottom());
            int minGap = gaps[0], maxGap = gaps[0]; for (auto gapValue : gaps) { minGap = juce::jmin(minGap, gapValue); maxGap = juce::jmax(maxGap, gapValue); }
            if (maxGap - minGap > 2) add("WARNING", "UNEVEN_GAPS", "sibling gaps differ by more than 2px", parentId);
            if (parentIt->second->expectedGap >= 0)
                for (auto gapValue : gaps) if (std::abs(gapValue - parentIt->second->expectedGap) > 2)
                { add("WARNING", "EXPECTED_GAP", "sibling gap differs from declared expected_gap", parentId); break; }
        }

        auto counts = std::make_unique<juce::DynamicObject>();
        for (const auto& level : levels()) { int count = 0; for (const auto& b : contract.boxes) if (b.level == level) ++count; counts->setProperty(level, count); }
        root->setProperty("standard", "zoro-vst-layout-combo-pack");
        root->setProperty("contract_provenance", contract.provenance); root->setProperty("contract_declared", contract.isDeclared());
        root->setProperty("required_inner_box_layers", 5); root->setProperty("layer_counts", juce::var(counts.release()));
        root->setProperty("violations", juce::var(violations)); root->setProperty("error_count", errors); root->setProperty("warning_count", warnings);
        root->setProperty("status", errors > 0 ? "FAIL_LAYOUT" : !contract.isDeclared() ? "MANUAL_STANDARD_REQUIRED" : warnings > 0 ? "WARN" : "PASS");
        root->setProperty("note", contract.isDeclared() ? "semantic results use the declared box contract" : "auto-generated geometry is an editable baseline and cannot earn semantic PASS");
        return juce::var(root.release());
    }

    static juce::var compare(const BoxContract& current, const juce::var& previousGeometry,
                             int currentErrors, int previousErrors)
    {
        auto root = std::make_unique<juce::DynamicObject>();
        auto changes = juce::Array<juce::var>();
        std::map<juce::String, juce::Rectangle<int>> oldBoxes;
        if (auto* oldRoot = previousGeometry.getDynamicObject())
            if (auto* oldArray = oldRoot->getProperty("boxes").getArray())
                for (const auto& v : *oldArray) if (auto* o = v.getDynamicObject())
                    oldBoxes[o->getProperty("id").toString()] = { static_cast<int>(o->getProperty("x")), static_cast<int>(o->getProperty("y")),
                        static_cast<int>(o->getProperty("width")), static_cast<int>(o->getProperty("height")) };
        int moved = 0, added = 0, removed = 0;
        for (const auto& b : current.boxes)
        {
            auto it = oldBoxes.find(b.id);
            if (it == oldBoxes.end()) { ++added; changes.add("ADDED:" + b.id); }
            else { if (it->second != b.bounds) { ++moved; changes.add("CHANGED:" + b.id); } oldBoxes.erase(it); }
        }
        for (const auto& [id, ignored] : oldBoxes) { juce::ignoreUnused(ignored); ++removed; changes.add("REMOVED:" + id); }
        const bool baseline = !previousGeometry.isObject();
        juce::String classification = baseline ? "BASELINE" : currentErrors > previousErrors ? "REGRESSED"
            : currentErrors < previousErrors ? "IMPROVED" : (moved + added + removed > 0 ? "GEOMETRY_CHANGED" : "UNCHANGED");
        root->setProperty("previous_available", !baseline); root->setProperty("classification", classification);
        root->setProperty("changed", moved); root->setProperty("added", added); root->setProperty("removed", removed);
        root->setProperty("previous_error_count", previousErrors); root->setProperty("current_error_count", currentErrors);
        root->setProperty("changes", juce::var(changes));
        return juce::var(root.release());
    }
};
}
