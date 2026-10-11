#pragma once

// Zoro VST Viewer 3 - the chain canvas (node system UI).
//
// Shows the ChainHost graph as nodes and wires:
//   * INPUT (the test track / signal, plus its sidechain feed), plugin nodes, OUTPUT.
//   * Drag from an output port to an input port to wire; the lower port on a node is its sidechain.
//   * Drag a plugin from the library drawer onto a node to load it there, or onto empty space to
//     add it at the end of the chain. Double-click a node to open it in the Studio.
//   * Each node shows its plugin, a live meter, latency / CPU / loudness, and buttons for bypass,
//     mute, listen (solo this node's output) and the RMT link. Right-click for everything else.
//   * Wires animate while audio runs. Wheel pans, Ctrl+wheel zooms, drag empty space to pan.

#include "ChainEngine.h"
#include "PlaybackEngine.h"
#include "PluginLibrary.h"
#include "Theme.h"
#include <juce_gui_basics/juce_gui_basics.h>
#include <map>
#include <set>

namespace zoro::ui
{
struct ChainActions
{
    using NodeID = juce::AudioProcessorGraph::NodeID;
    std::function<void(NodeID)> focusNode;                                      // open in the Studio
    std::function<void(NodeID, const juce::String&)> setNodePlugin;             // "" = empty the node
    std::function<void(NodeID)> removeNode;
    std::function<NodeID(NodeID after, bool parallel, const juce::String&)> addNode;  // after invalid = end of chain
    std::function<void()> saveChain, loadChain, resetChain;
};

class ChainCanvas final : public juce::Component, public juce::DragAndDropTarget, private juce::Timer
{
public:
    using NodeID = juce::AudioProcessorGraph::NodeID;

    ChainCanvas(PlaybackEngine& e, PluginLibrary& lib, ChainActions a)
        : engine(e), chain(e.chain), library(lib), actions(std::move(a))
    {
        setWantsKeyboardFocus(true);
        for (auto* b : { &seriesButton, &parallelButton, &arrangeButton, &saveButton, &loadButton, &resetButton })
        {
            addAndMakeVisible(b);
            b->setFramed(true);
        }
        seriesButton.onClick = [this] { if (actions.addNode) select(actions.addNode(selectedNode.uid != 0 ? selectedNode : chain.getFocused(), false, {})); };
        parallelButton.onClick = [this] { if (actions.addNode) select(actions.addNode(selectedNode.uid != 0 ? selectedNode : chain.getFocused(), true, {})); };
        arrangeButton.onClick = [this] { autoArrange(); };
        saveButton.onClick = [this] { if (actions.saveChain) actions.saveChain(); };
        loadButton.onClick = [this] { if (actions.loadChain) actions.loadChain(); };
        resetButton.onClick = [this] { if (actions.resetChain) actions.resetChain(); };
        startTimerHz(30);
    }

    // The chain changed (topology, focus, plugins).
    void refresh()
    {
        if (selectedNode.uid != 0 && ! isNode(selectedNode)) selectedNode = {};
        selectedWire = -1;
        repaint();
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced(12).removeFromTop(30);
        seriesButton.setBounds(r.removeFromLeft(96)); r.removeFromLeft(6);
        parallelButton.setBounds(r.removeFromLeft(108)); r.removeFromLeft(6);
        arrangeButton.setBounds(r.removeFromLeft(98)); r.removeFromLeft(16);
        saveButton.setBounds(r.removeFromLeft(80)); r.removeFromLeft(6);
        loadButton.setBounds(r.removeFromLeft(80)); r.removeFromLeft(6);
        resetButton.setBounds(r.removeFromLeft(84));
    }

    //------------------------------------------------------------------------------ painting
    void paint(juce::Graphics& g) override
    {
        g.fillAll(col::bg);
        paintGrid(g);

        const auto ws = chain.wires();
        for (int i = 0; i < (int) ws.size(); ++i) paintWire(g, ws[(size_t) i], i == selectedWire);
        if (draggingWire) paintPendingWire(g);

        paintIoNode(g, chain.audioIn, true);
        paintIoNode(g, chain.audioOut, false);
        for (auto id : chain.slotIds()) paintSlot(g, id);

        // footer hint + stats
        auto foot = getLocalBounds().reduced(14, 10).removeFromBottom(18);
        g.setFont(uiFont(11.5f)); g.setColour(col::faint);
        g.drawText("Drag from an output to an input to wire (lower input = sidechain)  |  drop plugins from the library  |  double-click a node to open it  |  Del removes  |  Ctrl+wheel zooms",
                   foot, juce::Justification::centredLeft, true);
        g.setColour(col::dim); g.setFont(monoFont(11.0f));
        const int lat = chain.totalLatency();
        g.drawText(juce::String((int) chain.slotIds().size()) + " nodes  |  chain latency " + juce::String(lat) + " smp ("
                       + juce::String(1000.0 * lat / juce::jmax(1.0, engine.analysis.getSampleRate()), 2) + " ms)",
                   getLocalBounds().reduced(14, 12).removeFromTop(30).removeFromRight(360), juce::Justification::centredRight);
        if (dropHover) { g.setColour(col::accent.withAlpha(0.5f)); g.drawRect(getLocalBounds(), 2); }
    }

    //------------------------------------------------------------------------------ mouse
    void mouseDown(const juce::MouseEvent& e) override
    {
        grabKeyboardFocus();
        const auto p = e.position;
        if (e.mods.isPopupMenu())
        {
            const auto n = nodeAt(p);
            if (n.uid != 0 && isSlot(n)) { select(n); showNodeMenu(n); return; }
            const int w = wireAt(p);
            if (w >= 0) { selectedWire = w; selectedNode = {}; repaint(); showWireMenu(w); return; }
            showCanvasMenu(p);
            return;
        }
        if (auto port = portAt(p); port.node.uid != 0 && port.output)
        {
            draggingWire = true; wireFrom = port; wireEnd = p; repaint();
            return;
        }
        const auto n = nodeAt(p);
        if (n.uid != 0)
        {
            if (isSlot(n))
                if (const int b = buttonAt(n, p); b >= 0) { pressNodeButton(n, b); return; }
            select(n);
            movingNode = n;
            moveOffset = toWorld(p) - chain.getPosition(n);
            return;
        }
        const int w = wireAt(p);
        if (w >= 0) { selectedWire = w; selectedNode = {}; repaint(); return; }
        selectedNode = {}; selectedWire = -1;
        panning = true; panStart = pan; panMouse = p;
        repaint();
    }

    void mouseDrag(const juce::MouseEvent& e) override
    {
        if (draggingWire) { wireEnd = e.position; repaint(); return; }
        if (movingNode.uid != 0)
        {
            chain.setPosition(movingNode, toWorld(e.position) - moveOffset);
            repaint();
            return;
        }
        if (panning) { pan = panStart + (e.position - panMouse) / zoom; repaint(); }
    }

    void mouseUp(const juce::MouseEvent& e) override
    {
        if (draggingWire)
        {
            draggingWire = false;
            const auto target = portAt(e.position);
            if (target.node.uid != 0 && ! target.output && target.node != wireFrom.node) connectPorts(wireFrom, target);
            repaint();
        }
        movingNode = {};
        panning = false;
    }

    void mouseDoubleClick(const juce::MouseEvent& e) override
    {
        const auto n = nodeAt(e.position);
        if (n.uid != 0 && isSlot(n) && actions.focusNode) actions.focusNode(n);
    }

    void mouseMove(const juce::MouseEvent& e) override
    {
        const auto port = portAt(e.position);
        const auto n = nodeAt(e.position);
        setMouseCursor(port.node.uid != 0 ? juce::MouseCursor::CrosshairCursor
                       : n.uid != 0 ? (isSlot(n) && buttonAt(n, e.position) >= 0 ? juce::MouseCursor::PointingHandCursor : juce::MouseCursor::DraggingHandCursor)
                       : juce::MouseCursor::NormalCursor);
        hoverPort = port;
        repaint();
    }

    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override
    {
        if (e.mods.isCtrlDown() || e.mods.isCommandDown())
        {
            const auto before = toWorld(e.position);
            zoom = juce::jlimit(0.45f, 1.8f, zoom * (w.deltaY > 0 ? 1.1f : 1.0f / 1.1f));
            pan += toWorld(e.position) - before;   // keep the point under the mouse fixed
        }
        else pan += juce::Point<float>(w.deltaX, w.deltaY) * 260.0f / zoom;
        repaint();
    }

    bool keyPressed(const juce::KeyPress& k) override
    {
        if (k == juce::KeyPress::deleteKey || k == juce::KeyPress::backspaceKey)
        {
            if (selectedWire >= 0) { removeWire(selectedWire); return true; }
            if (selectedNode.uid != 0 && isSlot(selectedNode) && actions.removeNode) { const auto n = selectedNode; selectedNode = {}; actions.removeNode(n); return true; }
        }
        if (selectedNode.uid != 0 && isSlot(selectedNode))
        {
            auto* s = chain.slot(selectedNode);
            if (k.getTextCharacter() == 'b') { s->bypass = ! s->bypass.load(); repaint(); return true; }
            if (k.getTextCharacter() == 'm') { s->mute = ! s->mute.load(); repaint(); return true; }
            if (k.getTextCharacter() == 'l') { toggleProbe(selectedNode); return true; }
            if (k == juce::KeyPress::returnKey && actions.focusNode) { actions.focusNode(selectedNode); return true; }
        }
        return false;
    }

    //------------------------------------------------------------------------------ drag and drop (from the drawer)
    bool isInterestedInDragSource(const SourceDetails& d) override { return d.description.toString().startsWith("plugin:"); }
    void itemDragEnter(const SourceDetails&) override { dropHover = true; repaint(); }
    void itemDragExit(const SourceDetails&) override { dropHover = false; repaint(); }
    void itemDropped(const SourceDetails& d) override
    {
        dropHover = false;
        const auto path = d.description.toString().fromFirstOccurrenceOf("plugin:", false, false);
        const auto pos = d.localPosition.toFloat();
        const auto n = nodeAt(pos);
        if (n.uid != 0 && isSlot(n)) { if (actions.setNodePlugin) actions.setNodePlugin(n, path); select(n); }
        else if (actions.addNode)
        {
            const auto id = actions.addNode({}, false, path);
            if (id.uid != 0) { chain.setPosition(id, toWorld(pos) - juce::Point<float>(kSlotW / 2.0f, kSlotH / 2.0f)); select(id); }
        }
        repaint();
    }

private:
    static constexpr float kSlotW = 214.0f, kSlotH = 106.0f, kIoW = 120.0f, kIoH = 70.0f;
    enum NodeButton { btnBypass = 0, btnMute, btnListen, btnLink, btnCount };

    struct Port { NodeID node; bool output = false, sidechain = false; };

    //------------------------------------------------------------------------------ geometry
    juce::Point<float> toScreen(juce::Point<float> w) const { return (w + pan) * zoom; }
    juce::Point<float> toWorld(juce::Point<float> s) const { return s / zoom - pan; }

    bool isSlot(NodeID id) const { return chain.slot(id) != nullptr; }
    bool isNode(NodeID id) const { return isSlot(id) || id == chain.audioIn || id == chain.audioOut; }

    juce::Rectangle<float> worldRect(NodeID id) const
    {
        const auto p = chain.getPosition(id);
        return isSlot(id) ? juce::Rectangle<float>(p.x, p.y, kSlotW, kSlotH) : juce::Rectangle<float>(p.x, p.y, kIoW, kIoH);
    }

    juce::Rectangle<float> screenRect(NodeID id) const
    {
        const auto w = worldRect(id);
        return { toScreen(w.getPosition()).x, toScreen(w.getPosition()).y, w.getWidth() * zoom, w.getHeight() * zoom };
    }

    juce::Point<float> portPos(const Port& p) const
    {
        const auto r = worldRect(p.node);
        juce::Point<float> w;
        if (p.node == chain.audioIn) w = { r.getRight(), r.getY() + (p.sidechain ? 50.0f : 26.0f) };
        else if (p.node == chain.audioOut) w = { r.getX(), r.getY() + 35.0f };
        else if (p.output) w = { r.getRight(), r.getY() + 44.0f };
        else w = { r.getX(), r.getY() + (p.sidechain ? 80.0f : 36.0f) };
        return toScreen(w);
    }

    std::vector<Port> allPorts() const
    {
        std::vector<Port> ps { { chain.audioIn, true, false }, { chain.audioIn, true, true }, { chain.audioOut, false, false } };
        for (auto id : chain.slotIds()) { ps.push_back({ id, true, false }); ps.push_back({ id, false, false }); ps.push_back({ id, false, true }); }
        return ps;
    }

    Port portAt(juce::Point<float> p) const
    {
        for (auto& port : allPorts()) if (portPos(port).getDistanceFrom(p) <= 9.0f * juce::jmax(0.8f, zoom)) return port;
        return {};
    }

    NodeID nodeAt(juce::Point<float> p) const
    {
        auto ids = chain.slotIds();
        for (auto it = ids.rbegin(); it != ids.rend(); ++it) if (screenRect(*it).contains(p)) return *it;
        if (screenRect(chain.audioIn).contains(p)) return chain.audioIn;
        if (screenRect(chain.audioOut).contains(p)) return chain.audioOut;
        return {};
    }

    juce::Rectangle<float> buttonRect(NodeID id, int b) const
    {
        const auto r = worldRect(id);
        const auto w = juce::Rectangle<float>(r.getX() + 12.0f + (float) b * 28.0f, r.getBottom() - 26.0f, 24.0f, 18.0f);
        return { toScreen(w.getPosition()).x, toScreen(w.getPosition()).y, w.getWidth() * zoom, w.getHeight() * zoom };
    }

    int buttonAt(NodeID id, juce::Point<float> p) const
    {
        for (int b = 0; b < btnCount; ++b)
        {
           #if ! ZORO_VIEWER_RMT
            if (b == btnLink) continue;
           #endif
            if (buttonRect(id, b).contains(p)) return b;
        }
        return -1;
    }

    juce::Path wirePath(juce::Point<float> a, juce::Point<float> b) const
    {
        juce::Path p;
        const float dx = juce::jmax(40.0f * zoom, std::abs(b.x - a.x) * 0.5f);
        p.startNewSubPath(a);
        p.cubicTo(a.x + dx, a.y, b.x - dx, b.y, b.x, b.y);
        return p;
    }

    juce::Path wirePathFor(const ChainHost::Wire& w) const
    {
        const bool fromScFeed = w.from == chain.audioIn && w.sidechain;
        return wirePath(portPos({ w.from, true, fromScFeed }), portPos({ w.to, false, w.sidechain }));
    }

    int wireAt(juce::Point<float> p) const
    {
        const auto ws = chain.wires();
        for (int i = 0; i < (int) ws.size(); ++i)
        {
            juce::Point<float> nearest;
            const auto path = wirePathFor(ws[(size_t) i]);
            path.getNearestPoint(p, nearest);
            if (nearest.getDistanceFrom(p) < 6.0f) return i;
        }
        return -1;
    }

    //------------------------------------------------------------------------------ actions
    void select(NodeID id) { selectedNode = id; selectedWire = -1; repaint(); }

    void connectPorts(const Port& from, const Port& to)
    {
        if (to.node == chain.audioIn) return;
        if (from.node == chain.audioIn && from.sidechain)
        {
            if (to.sidechain) chain.connectSidechainFeed(to.node);
            else chain.connect(chain.audioIn, to.node, false);
        }
        else chain.connect(from.node, to.node, to.sidechain);
        chain.refresh();
    }

    void removeWire(int index)
    {
        const auto ws = chain.wires();
        if (index < 0 || index >= (int) ws.size()) return;
        const auto w = ws[(size_t) index];
        chain.disconnect(w.from, w.to, w.sidechain);
        chain.refresh();
        selectedWire = -1;
    }

    void toggleProbe(NodeID id)
    {
        auto* s = chain.slot(id);
        chain.setProbe(chain.probedSlot() == s ? NodeID() : id);
        repaint();
    }

    void pressNodeButton(NodeID id, int b)
    {
        auto* s = chain.slot(id);
        if (s == nullptr) return;
        if (b == btnBypass) s->bypass = ! s->bypass.load();
        else if (b == btnMute) s->mute = ! s->mute.load();
        else if (b == btnListen) toggleProbe(id);
       #if ZORO_VIEWER_RMT
        else if (b == btnLink) s->setLinked(! s->isLinked());
       #endif
        repaint();
    }

    // Lays the graph out left to right by depth from the input.
    void autoArrange()
    {
        std::map<juce::uint32, int> depth;
        depth[chain.audioIn.uid] = 0;
        const auto ws = chain.wires();
        for (size_t pass = 0; pass < ws.size() + 2; ++pass)
            for (auto& w : ws)
                if (! w.sidechain || w.from != chain.audioIn)
                    if (auto it = depth.find(w.from.uid); it != depth.end())
                        depth[w.to.uid] = juce::jmax(depth.count(w.to.uid) ? depth[w.to.uid] : 0, it->second + 1);
        int maxDepth = 1;
        for (auto id : chain.slotIds()) { if (! depth.count(id.uid)) depth[id.uid] = 1; maxDepth = juce::jmax(maxDepth, depth[id.uid]); }
        std::map<int, int> rows;
        for (auto id : chain.slotIds())
        {
            const int d = depth[id.uid];
            chain.setPosition(id, { 60.0f + (float) d * 270.0f, 110.0f + (float) rows[d]++ * 150.0f });
        }
        chain.setPosition(chain.audioIn, { 40.0f, 130.0f });
        chain.setPosition(chain.audioOut, { 60.0f + (float) (maxDepth + 1) * 270.0f, 130.0f });
        pan = { 0.0f, 0.0f }; zoom = 1.0f;
        repaint();
    }

    // Library as a menu: vendor submenus. Returned ids map into `menuPaths`.
    juce::PopupMenu libraryMenu(int base)
    {
        menuPaths.clear();
        std::map<juce::String, std::vector<const PluginEntry*>> byVendor;
        for (auto* e : library.entries()) byVendor[e->vendor.isNotEmpty() ? e->vendor : juce::String("Other")].push_back(e);
        juce::PopupMenu m;
        juce::PopupMenu favs;
        for (auto* e : library.entries()) if (e->favorite) { favs.addItem(base + (int) menuPaths.size(), e->name); menuPaths.add(e->path); }
        if (favs.getNumItems() > 0) { m.addSubMenu("Favourites", favs); m.addSeparator(); }
        for (auto& [vendor, list] : byVendor)
        {
            juce::PopupMenu sub;
            auto sorted = list;
            std::sort(sorted.begin(), sorted.end(), [](auto* a, auto* b) { return a->name.compareIgnoreCase(b->name) < 0; });
            for (auto* e : sorted) { sub.addItem(base + (int) menuPaths.size(), e->name); menuPaths.add(e->path); }
            m.addSubMenu(vendor, sub);
        }
        return m;
    }

    juce::String pathForMenuId(int id, int base) const
    {
        const int i = id - base;
        return i >= 0 && i < menuPaths.size() ? menuPaths[i] : juce::String();
    }

    void showNodeMenu(NodeID id)
    {
        auto* s = chain.slot(id);
        if (s == nullptr) return;
        juce::PopupMenu m, wetMenu, insertMenu;
        m.addSectionHeader(s->isEmpty() ? juce::String("Empty node") : s->getPluginName());
        m.addItem(1, "Open in Studio", ! s->isEmpty());
        m.addSubMenu(s->isEmpty() ? "Load plugin" : "Replace plugin", libraryMenu(10000));
        if (! s->isEmpty()) m.addItem(2, "Empty this node");
        m.addSeparator();
        m.addItem(3, "Bypass", true, s->bypass.load());
        m.addItem(4, "Mute", true, s->mute.load());
        m.addItem(5, "Listen to this node", true, chain.probedSlot() == s);
       #if ZORO_VIEWER_RMT
        m.addItem(6, "RMT link (show in RMT Master)", true, s->isLinked());
        m.addItem(7, "Mono (RMT node)", true, s->rmtCore().mono());
       #endif
        for (int w : { 100, 75, 50, 25, 0 }) wetMenu.addItem(200 + w, juce::String(w) + "% wet", true, juce::roundToInt(s->wet.load() * 100.0f) == w);
        m.addSubMenu("Wet / dry", wetMenu);
        m.addItem(8, "Reset gain (" + juce::String(s->gainDb.load(), 1) + " dB)", s->gainDb.load() != 0.0f);
        m.addSeparator();
        insertMenu.addItem(20, "Empty node after this one");
        insertMenu.addItem(21, "Empty node in parallel");
        m.addSubMenu("Add", insertMenu);
        m.addItem(9, "Remove node");
        juce::Component::SafePointer<ChainCanvas> self(this);
        m.showMenuAsync(juce::PopupMenu::Options(), [self, id](int r)
        {
            if (self == nullptr || r == 0) return;
            auto& c = *self;
            auto* sl = c.chain.slot(id);
            if (sl == nullptr) return;
            if (r == 1 && c.actions.focusNode) c.actions.focusNode(id);
            else if (r == 2 && c.actions.setNodePlugin) c.actions.setNodePlugin(id, {});
            else if (r == 3) sl->bypass = ! sl->bypass.load();
            else if (r == 4) sl->mute = ! sl->mute.load();
            else if (r == 5) c.toggleProbe(id);
           #if ZORO_VIEWER_RMT
            else if (r == 6) sl->setLinked(! sl->isLinked());
            else if (r == 7) sl->rmtCore().setMono(! sl->rmtCore().mono());
           #endif
            else if (r == 8) sl->gainDb = 0.0f;
            else if (r == 9 && c.actions.removeNode) c.actions.removeNode(id);
            else if (r == 20 && c.actions.addNode) c.select(c.actions.addNode(id, false, {}));
            else if (r == 21 && c.actions.addNode) c.select(c.actions.addNode(id, true, {}));
            else if (r >= 200 && r <= 300) sl->wet = (float) (r - 200) / 100.0f;
            else if (r >= 10000 && c.actions.setNodePlugin) c.actions.setNodePlugin(id, c.pathForMenuId(r, 10000));
            c.repaint();
        });
    }

    void showWireMenu(int w)
    {
        juce::PopupMenu m;
        m.addItem(1, "Remove wire");
        juce::Component::SafePointer<ChainCanvas> self(this);
        m.showMenuAsync(juce::PopupMenu::Options(), [self, w](int r) { if (self != nullptr && r == 1) self->removeWire(w); });
    }

    void showCanvasMenu(juce::Point<float> at)
    {
        juce::PopupMenu m;
        m.addSubMenu("Add plugin", libraryMenu(10000));
        m.addItem(1, "Add empty node at the end");
        m.addSeparator();
        m.addItem(2, "Arrange");
        m.addItem(3, "Reset view");
        m.addSeparator();
        m.addItem(4, "Save chain...");
        m.addItem(5, "Load chain...");
        m.addItem(6, "Reset chain (one empty node)");
        juce::Component::SafePointer<ChainCanvas> self(this);
        m.showMenuAsync(juce::PopupMenu::Options(), [self, at](int r)
        {
            if (self == nullptr || r == 0) return;
            auto& c = *self;
            auto place = [&c, at](NodeID id) { if (id.uid != 0) { c.chain.setPosition(id, c.toWorld(at)); c.select(id); } };
            if (r == 1 && c.actions.addNode) place(c.actions.addNode({}, false, {}));
            else if (r == 2) c.autoArrange();
            else if (r == 3) { c.pan = {}; c.zoom = 1.0f; c.repaint(); }
            else if (r == 4 && c.actions.saveChain) c.actions.saveChain();
            else if (r == 5 && c.actions.loadChain) c.actions.loadChain();
            else if (r == 6 && c.actions.resetChain) c.actions.resetChain();
            else if (r >= 10000 && c.actions.addNode) place(c.actions.addNode({}, false, c.pathForMenuId(r, 10000)));
        });
    }

    //------------------------------------------------------------------------------ painting helpers
    void paintGrid(juce::Graphics& g)
    {
        const float step = 28.0f * zoom;
        const float ox = std::fmod(pan.x * zoom, step), oy = std::fmod(pan.y * zoom, step);
        g.setColour(col::grid.brighter(0.15f));
        for (float y = oy; y < (float) getHeight(); y += step)
            for (float x = ox; x < (float) getWidth(); x += step)
                g.fillRect(x, y, 1.5f, 1.5f);
    }

    void paintWire(juce::Graphics& g, const ChainHost::Wire& w, bool selected)
    {
        const auto path = wirePathFor(w);
        const auto colour = w.sidechain ? col::warn : col::accent2;
        const bool live = engine.isRunning();
        if (w.sidechain)
        {
            juce::Path dashed;
            const float dashes[] = { 6.0f * zoom, 5.0f * zoom };
            juce::PathStrokeType(1.6f * zoom).createDashedStroke(dashed, path, dashes, 2);
            g.setColour(colour.withAlpha(selected ? 1.0f : 0.55f)); g.fillPath(dashed);
        }
        else
        {
            g.setColour(colour.withAlpha(0.12f)); g.strokePath(path, juce::PathStrokeType(7.0f * zoom));
            g.setColour(colour.withAlpha(selected ? 1.0f : 0.8f)); g.strokePath(path, juce::PathStrokeType((selected ? 3.2f : 2.2f) * zoom));
        }
        if (live)
        {
            // signal flow dots
            const float len = path.getLength();
            const float spacing = 34.0f * zoom;
            const float offset = std::fmod(flowPhase * 60.0f * zoom, spacing);
            g.setColour(colour.brighter(0.5f).withAlpha(w.sidechain ? 0.6f : 0.9f));
            for (float d = offset; d < len; d += spacing)
            {
                const auto pt = path.getPointAlongPath(d);
                g.fillEllipse(juce::Rectangle<float>(3.2f * zoom, 3.2f * zoom).withCentre(pt));
            }
        }
    }

    void paintPendingWire(juce::Graphics& g)
    {
        const auto a = portPos(wireFrom);
        const auto path = wirePath(a, wireEnd);
        g.setColour(col::text.withAlpha(0.7f));
        g.strokePath(path, juce::PathStrokeType(2.0f * zoom));
    }

    void paintPort(juce::Graphics& g, const Port& p)
    {
        const auto pos = portPos(p);
        const bool hover = hoverPort.node == p.node && hoverPort.output == p.output && hoverPort.sidechain == p.sidechain;
        const auto c = p.sidechain ? col::warn : col::accent2;
        const float r = (hover ? 7.0f : 5.5f) * zoom;
        g.setColour(col::bg); g.fillEllipse(juce::Rectangle<float>(r * 2.0f + 3.0f, r * 2.0f + 3.0f).withCentre(pos));
        g.setColour(c); g.drawEllipse(juce::Rectangle<float>(r * 2.0f, r * 2.0f).withCentre(pos), 2.0f);
        if (hover || p.output) g.fillEllipse(juce::Rectangle<float>(r, r).withCentre(pos));
    }

    void paintIoNode(juce::Graphics& g, NodeID id, bool isInput)
    {
        const auto r = screenRect(id);
        g.setColour(col::panelHi); g.fillRoundedRectangle(r, 8.0f * zoom);
        g.setColour(selectedNode == id ? col::text : col::border); g.drawRoundedRectangle(r, 8.0f * zoom, 1.2f);
        g.setFont(uiFont(12.0f * zoom, true)); g.setColour(col::text);
        auto t = r.reduced(10.0f * zoom, 6.0f * zoom);
        g.drawText(isInput ? "INPUT" : "OUTPUT", t.removeFromTop(18.0f * zoom), juce::Justification::centredLeft);
        g.setFont(monoFont(9.5f * zoom)); g.setColour(col::dim);
        const auto s = engine.analysis.getSnapshot();
        if (isInput)
        {
            const auto mode = static_cast<InputMode>(engine.source.inputMode.load());
            juce::String src = mode == InputMode::file ? (engine.source.hasFile() ? juce::File(engine.source.getFileName()).getFileNameWithoutExtension() : juce::String("no track"))
                             : mode == InputMode::testSignal ? testSignalNames()[engine.source.signalType.load() - 1]
                             : mode == InputMode::liveInput ? juce::String("live input") : juce::String("MIDI only");
            g.drawText(src, juce::Rectangle<float>(r.getX() + 10.0f * zoom, r.getBottom() - 18.0f * zoom, r.getWidth() - 20.0f * zoom, 14.0f * zoom),
                       juce::Justification::centredLeft, true);
            const auto mainY = portPos({ id, true, false }).y, scY = portPos({ id, true, true }).y;
            g.drawText("main", juce::Rectangle<float>(r.getRight() - 60.0f * zoom, mainY - 7.0f * zoom, 46.0f * zoom, 14.0f * zoom), juce::Justification::centredRight);
            g.setColour(col::warn.withAlpha(0.8f));
            g.drawText(engine.source.sidechainFeed.load() ? "sc" : "sc off", juce::Rectangle<float>(r.getRight() - 60.0f * zoom, scY - 7.0f * zoom, 46.0f * zoom, 14.0f * zoom),
                       juce::Justification::centredRight);
            paintPort(g, { id, true, false });
            paintPort(g, { id, true, true });
        }
        else
        {
            g.drawText(formatDb(s.out.lufsS) + " LUFS-S", t.removeFromTop(14.0f * zoom), juce::Justification::centredLeft);
            g.drawText("pk " + formatDb(s.out.maxPeakDb), t.removeFromTop(14.0f * zoom), juce::Justification::centredLeft);
            paintPort(g, { id, false, false });
        }
    }

    void paintSlot(juce::Graphics& g, NodeID id)
    {
        auto* s = chain.slot(id);
        if (s == nullptr) return;
        const auto r = screenRect(id);
        const bool focused = chain.getFocused() == id, selected = selectedNode == id;
        const bool probed = chain.probedSlot() == s;
        const float rad = 9.0f * zoom;

        g.setColour(juce::Colours::black.withAlpha(0.35f)); g.fillRoundedRectangle(r.translated(0, 3.0f * zoom), rad);
        g.setGradientFill(juce::ColourGradient(col::panelTop, r.getX(), r.getY(), col::panel, r.getX(), r.getBottom(), false));
        g.fillRoundedRectangle(r, rad);
        const auto outline = probed ? col::warn : focused ? col::accent : selected ? col::text.withAlpha(0.7f) : col::border;
        g.setColour(outline); g.drawRoundedRectangle(r.reduced(0.5f), rad, focused || probed ? 2.0f : 1.0f);
        // accent strip
        g.setColour((s->isEmpty() ? col::faint : focused ? col::accent : col::accent2).withAlpha(0.9f));
        g.fillRoundedRectangle(r.getX() + 1.0f, r.getY() + 8.0f * zoom, 3.0f * zoom, r.getHeight() - 16.0f * zoom, 1.5f);

        auto t = r.reduced(12.0f * zoom, 7.0f * zoom);
        const auto* entry = s->isEmpty() ? nullptr : library.find(s->getPluginPath());
        g.setFont(uiFont(13.0f * zoom, true)); g.setColour(s->isEmpty() ? col::faint : col::text);
        g.drawText(s->isEmpty() ? juce::String("Empty node") : s->getPluginName(), t.removeFromTop(17.0f * zoom), juce::Justification::centredLeft, true);
        g.setFont(monoFont(9.5f * zoom)); g.setColour(col::dim);
        g.drawText(s->isEmpty() ? juce::String("drop a plugin here") : (entry != nullptr && entry->vendor.isNotEmpty() ? entry->vendor : juce::String("plugin")),
                   t.removeFromTop(13.0f * zoom), juce::Justification::centredLeft, true);

        // meter
        auto meter = t.removeFromTop(9.0f * zoom).reduced(0, 1.5f * zoom);
        g.setColour(col::bg); g.fillRoundedRectangle(meter, 2.0f);
        const float db = peaks.count(id.uid) ? peaks[id.uid] : kFloorDb;
        const float frac = juce::jlimit(0.0f, 1.0f, (db + 60.0f) / 60.0f);
        g.setColour(db > -0.5f ? col::bad : db > -6.0f ? col::warn : col::accent2);
        g.fillRoundedRectangle(meter.withWidth(meter.getWidth() * frac), 2.0f);

        // stats
        t.removeFromTop(2.0f * zoom);
        juce::String stats = "lat " + juce::String(s->getPluginLatency()) + "  cpu " + juce::String(s->cpuPercent(), 1) + "%";
       #if ZORO_VIEWER_RMT
        const auto ld = s->rmtCore().loudness();
        stats << "  " << (ld.shortTermValid ? juce::String(ld.shortTerm, 1) : juce::String("-")) << " LUFS";
       #endif
        g.setColour(col::dim); g.drawText(stats, t.removeFromTop(13.0f * zoom), juce::Justification::centredLeft, true);

        // buttons
        const std::pair<Icon, bool> btns[] = { { Icon::power, ! s->bypass.load() }, { Icon::minus, s->mute.load() }, { Icon::headphones, probed },
                                               { Icon::link,
                                                #if ZORO_VIEWER_RMT
                                                 s->isLinked()
                                                #else
                                                 false
                                                #endif
                                               } };
        const juce::Colour onCols[] = { col::ok, col::bad, col::warn, col::accent };
        for (int b = 0; b < btnCount; ++b)
        {
           #if ! ZORO_VIEWER_RMT
            if (b == btnLink) continue;
           #endif
            const auto br = buttonRect(id, b);
            const bool on = btns[b].second;
            g.setColour(on ? onCols[b].withAlpha(0.18f) : col::bg.withAlpha(0.6f)); g.fillRoundedRectangle(br, 4.0f);
            g.setColour(on ? onCols[b].withAlpha(0.7f) : col::border); g.drawRoundedRectangle(br, 4.0f, 1.0f);
            if (b == btnMute) { g.setColour(on ? onCols[b] : col::dim); g.setFont(uiFont(10.5f * zoom, true)); g.drawText("M", br, juce::Justification::centred); }
            else drawIcon(g, btns[b].first, br.reduced(4.0f * zoom, 2.0f * zoom), on ? onCols[b] : col::dim);
        }

        // status chips (right of the buttons)
        juce::String chip; juce::Colour cc = col::dim;
        if (s->hasThrown() || s->blowupCount() > 0) { chip = s->hasThrown() ? "THREW" : "BLOW-UP"; cc = col::bad; }
        else if (s->nonFiniteCount() > 0) { chip = "NaN"; cc = col::bad; }
        else if (s->isInExternalUse()) { chip = "IN USE"; cc = col::warn; }
        else if (s->bypass.load()) { chip = "BYPASS"; cc = col::warn; }
        else if (s->wet.load() < 0.999f) { chip = juce::String(juce::roundToInt(s->wet.load() * 100)) + "% WET"; cc = col::accent2; }
        if (chip.isNotEmpty())
        {
            g.setFont(uiFont(9.5f * zoom, true));
            const float cw = (float) textWidth(g.getCurrentFont(), chip) + 12.0f * zoom;
            auto cr = juce::Rectangle<float>(r.getRight() - cw - 10.0f * zoom, r.getBottom() - 25.0f * zoom, cw, 16.0f * zoom);
            g.setColour(cc.withAlpha(0.16f)); g.fillRoundedRectangle(cr, 8.0f * zoom);
            g.setColour(cc); g.drawText(chip, cr, juce::Justification::centred);
        }
        if (s->bypass.load()) { g.setColour(col::bg.withAlpha(0.35f)); g.fillRoundedRectangle(r, rad); }

        paintPort(g, { id, false, false });
        paintPort(g, { id, false, true });
        paintPort(g, { id, true, false });
    }

    void timerCallback() override
    {
        if (! isShowing()) return;
        for (auto id : chain.slotIds())
            if (auto* s = chain.slot(id))
            {
                const float now = s->takePeakDb();
                float& held = peaks[id.uid];
                held = juce::jmax(now, (held <= kFloorDb ? kFloorDb : held) - 1.0f);
            }
        flowPhase += engine.isRunning() ? 1.0f / 30.0f : 0.0f;
        repaint();
    }

    PlaybackEngine& engine;
    ChainHost& chain;
    PluginLibrary& library;
    ChainActions actions;
    IconButton seriesButton { Icon::plus, "Add an empty node after the selected one", "SERIES" };
    IconButton parallelButton { Icon::plus, "Add an empty node in parallel with the selected one", "PARALLEL" };
    IconButton arrangeButton { Icon::arrange, "Lay the chain out left to right", "ARRANGE" };
    IconButton saveButton { Icon::save, "Save the chain (.zchain: plugins + their state)", "SAVE" };
    IconButton loadButton { Icon::folder, "Load a .zchain", "LOAD" };
    IconButton resetButton { Icon::trash, "Reset to one empty node", "RESET" };

    juce::Point<float> pan { 0.0f, 0.0f };
    float zoom = 1.0f;
    NodeID selectedNode, movingNode;
    int selectedWire = -1;
    bool draggingWire = false, panning = false, dropHover = false;
    Port wireFrom, hoverPort;
    juce::Point<float> wireEnd, moveOffset, panStart, panMouse;
    std::map<juce::uint32, float> peaks;
    float flowPhase = 0.0f;
    juce::StringArray menuPaths;
};
} // namespace zoro::ui
