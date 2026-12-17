// Script debugger (docs/gui.md "Script debugger"): the level's Virtools scripts as their behavior graphs, with the
// activity of the frame the Game View's picture shows. The Game View's render engine answers (bts_view_script.h): the
// scripts of an object picked in its picture (the aim button) or of the whole level, each script's graph (once per
// level), its parameters' values while the playhead stands, and, with every exact picture, which building blocks ran,
// are active, which inputs, outputs and links are set. Each graph is one row of the tree, drawn with imnodes: the
// graph's own inputs and parameters on a node at its left, its outputs on one at its right, the building blocks,
// parameter operations and local parameters between them, laid out once along the links.
#define IMGUI_DEFINE_MATH_OPERATORS  // (ImVec2 arithmetic: before imgui.h)
#include "windows/windows.hpp"

#include "app.hpp"
#include "shell.hpp"
#include "ui.hpp"

#include <imgui_internal.h>  // SetKeyOwner: the wheel zooms a row instead of scrolling the list
#include <imnodes.h>
#include <yyjson.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

using ui::tr;

namespace {

// ---- A script's graph, as the engine describes it (docs/engine.md 11.8) ---------------------------------------------

struct Param {
    uint32_t id = 0;
    std::string name, type;
    uint32_t source = 0;          // an input's: the parameter it reads (0: none)
    std::vector<uint32_t> dests;  // an output's: the parameters it writes
    bool setting = false;         // a local parameter shown as a setting
};
struct IO {
    uint32_t id = 0;
    std::string name;
};
struct BLink {
    uint32_t id = 0, from = 0, to = 0;
    int delay = 0;
};
struct Op {
    uint32_t id = 0;
    std::string name;
    Param in1, in2, out;
};
struct Beh {
    uint32_t id = 0, parent = 0, flags = 0;
    std::string name, proto, target;
    bool graph = false;
    std::vector<IO> ins, outs;
    std::vector<Param> pins, pouts, locals;
    std::vector<BLink> links;
    std::vector<Op> ops;
    std::vector<int> subs;  // indexes of its sub-behaviors
};

// A node of a graph's row and where the layout puts it.
struct Node {
    enum Kind { inputs, outputs, behavior, op, local } kind = behavior;
    int id = 0;      // the imnodes id
    int index = -1;  // behavior: the Beh's index; op: the op's index in the graph; local: the local's index
    ImVec2 pos{};
};
struct DrawLink {
    int id, from, to;  // imnodes ids: the link, its start attribute, its end attribute
    uint32_t blink;    // a behavior link's CK id (0: a parameter link)
};
struct Row {
    ImNodesEditorContext* editor = nullptr;
    std::vector<Node> nodes;
    std::vector<DrawLink> links;
    bool placed = false;
    // The zoom (imnodes has none: the row draws at a font size and with style sizes times it, the nodes at their
    // places times it; logical: each node's place at zoom 1, read back after a drag), and what the toolbar asked:
    // the whole graph in view, or a node large in the middle.
    float zoom = 1.0f;
    std::vector<ImVec2> logical;
    bool fit = false;
    int focus = 0;
    int selected = 0;  // the node selected last frame (0: none)
    bool actual = false;  // back to 100 %, about the view's centre
    // Follow: the view eases toward the blocks that ran in the last kRanHold seconds (UI time; the set of one frame
    // changes from frame to frame, the union of a short while does not), and holds still while none ran; a zoom, pan or
    // toolbar request of the user's turns it off. chasing: on the way (from out of the dead zone to the target), to
    // to_zoom; start: go there now (Follow just ticked).
    bool follow = false;
    bool chasing = false, start = false;
    float to_zoom = 1.0f;
    std::vector<double> ran_at;  // per node: when it was last seen running
    ~Row() {
        if (editor) ImNodes::EditorContextFree(editor);
    }
};

struct Graph {
    uint32_t script = 0;
    std::vector<Beh> b;
    std::unordered_map<uint32_t, int> index;  // behavior id -> b's index
    std::map<int, std::unique_ptr<Row>> rows;  // by graph behavior's index
};

std::string str(yyjson_val* v) { return v && yyjson_is_str(v) ? std::string(yyjson_get_str(v)) : std::string(); }
uint32_t u32(yyjson_val* v) { return v && yyjson_is_num(v) ? uint32_t(yyjson_get_uint(v)) : 0u; }

Param param_of(yyjson_val* a) {  // [id, name, type, source|dests|setting]
    Param p;
    if (!a || !yyjson_is_arr(a)) return p;
    p.id = u32(yyjson_arr_get(a, 0));
    p.name = str(yyjson_arr_get(a, 1));
    p.type = str(yyjson_arr_get(a, 2));
    yyjson_val* x = yyjson_arr_get(a, 3);
    if (x && yyjson_is_arr(x)) {
        size_t i, n;
        yyjson_val* d;
        yyjson_arr_foreach(x, i, n, d) p.dests.push_back(u32(d));
    } else if (x) {
        p.source = u32(x);
    }
    return p;
}

std::shared_ptr<Graph> parse_graph(const char* text, size_t bytes, std::string& error) {
    yyjson_doc* doc = yyjson_read(text, bytes, 0);
    if (!doc) return error = "the engine's answer is not JSON", nullptr;
    auto g = std::make_shared<Graph>();
    yyjson_val* root = yyjson_doc_get_root(doc);
    g->script = u32(yyjson_obj_get(root, "script"));
    size_t i, n;
    yyjson_val* v;
    yyjson_arr_foreach(yyjson_obj_get(root, "behaviors"), i, n, v) {
        Beh b;
        b.id = u32(yyjson_obj_get(v, "id"));
        b.parent = u32(yyjson_obj_get(v, "parent"));
        b.name = str(yyjson_obj_get(v, "name"));
        b.proto = str(yyjson_obj_get(v, "proto"));
        b.graph = u32(yyjson_obj_get(v, "graph")) != 0;
        b.flags = u32(yyjson_obj_get(v, "flags"));
        b.target = str(yyjson_obj_get(v, "target"));
        size_t j, m;
        yyjson_val* x;
        yyjson_arr_foreach(yyjson_obj_get(v, "ins"), j, m, x) b.ins.push_back({u32(yyjson_arr_get(x, 0)), str(yyjson_arr_get(x, 1))});
        yyjson_arr_foreach(yyjson_obj_get(v, "outs"), j, m, x) b.outs.push_back({u32(yyjson_arr_get(x, 0)), str(yyjson_arr_get(x, 1))});
        yyjson_arr_foreach(yyjson_obj_get(v, "pins"), j, m, x) b.pins.push_back(param_of(x));
        yyjson_arr_foreach(yyjson_obj_get(v, "pouts"), j, m, x) b.pouts.push_back(param_of(x));
        yyjson_arr_foreach(yyjson_obj_get(v, "locals"), j, m, x) {
            Param p = param_of(x);
            p.setting = p.source != 0, p.source = 0;
            b.locals.push_back(p);
        }
        yyjson_arr_foreach(yyjson_obj_get(v, "links"), j, m, x)
            b.links.push_back({u32(yyjson_arr_get(x, 0)), u32(yyjson_arr_get(x, 1)), u32(yyjson_arr_get(x, 2)), int(yyjson_get_int(yyjson_arr_get(x, 3)))});
        yyjson_arr_foreach(yyjson_obj_get(v, "ops"), j, m, x) {
            Op op;
            op.id = u32(yyjson_arr_get(x, 0));
            op.name = str(yyjson_arr_get(x, 1));
            op.in1 = param_of(yyjson_arr_get(x, 2));
            op.in2 = param_of(yyjson_arr_get(x, 3));
            op.out = param_of(yyjson_arr_get(x, 4));
            b.ops.push_back(op);
        }
        g->index[b.id] = int(g->b.size());
        g->b.push_back(std::move(b));
    }
    yyjson_doc_free(doc);
    for (int k = 0; k < int(g->b.size()); ++k)
        if (auto it = g->index.find(g->b[size_t(k)].parent); it != g->index.end() && it->second != k)
            g->b[size_t(it->second)].subs.push_back(k);
    if (g->b.empty()) return error = "the script has no behaviors", nullptr;
    return g;
}

// ---- The window's state -------------------------------------------------------------------------------------------

struct Script {
    uint32_t id = 0, owner_id = 0;
    std::string name, owner, relation;
    int behaviors = 0;
    bool active = false;
};
// The parameters' values that came with a picture: parameter id -> its text, and whether an operation computed it.
struct Values {
    std::unordered_map<uint32_t, std::pair<std::string, bool>> v;
};

struct Request {
    int32_t kind = 0;
    uint32_t arg = 0;
};

struct State {
    uint32_t object = 0;     // the object picked (0: the whole level)
    std::string object_name;
    bool listed = false;     // the list for this object asked and come
    int64_t list_frame = -1; // the frame the engine stood at for it (a level's own scripts come with its load: the
                             // list is asked again at each frame the playhead stands on)
    bool list_failed = false;
    std::string note;        // what the last answer said wrong
    std::vector<Script> scripts;
    char filter[64] = "";
    std::map<uint32_t, std::shared_ptr<Graph>> graphs;  // by script
    std::map<uint32_t, std::string> graph_errors;
    std::set<uint32_t> open;                            // scripts whose node was open last UI frame
    bool pending = false;
    Request asked;
    double retry_at = 0;       // a request that failed for now (the engine starting, changing): asked again from then
    bts_record_id record = 0;  // the record the ids are of (another level: everything again)
    std::string level_key;
    bool imnodes = false;
    bool follow = false;  // a new row's Follow (the last one ticked or unticked)
    int moved_frame = -10;  // the UI frame a row's follow last moved its view (the main loop keeps drawing)
} g;

void forget_level() {
    g.listed = g.list_failed = false;
    g.scripts.clear();
    g.graphs.clear();
    g.graph_errors.clear();
    g.pending = false;
    g.note.clear();
}

// One request at a time: its answer taken; else the next thing missing asked: the list, an open script's graph, or
// (while the playhead stands on the Game View's exact picture) an open script's values.
void requests(App& app, bts_view* view) {
    if (!view) {
        g.pending = false;
        return;
    }
    if (g.pending) {
        bts_view_script_answer a{};
        if (bts_view_script_result(view, &a) != BTS_OK || a.state == BTS_VIEW_SCRIPT_PENDING) return;
        g.pending = false;
        if (a.state == BTS_VIEW_SCRIPT_FAILED) {  // the engine starting, another engine, no answer: again in a second
            g.note = a.message ? a.message : "";
            g.retry_at = ImGui::GetTime() + 1.0;
            return;
        }
        g.note.clear();
        const std::string text = a.text ? std::string(a.text, size_t(a.bytes)) : std::string();
        const bool ok = a.state == BTS_VIEW_SCRIPT_DONE && a.status == BTS_SCRIPT_OK;
        const std::string why = a.state == BTS_VIEW_SCRIPT_FAILED ? std::string(a.message ? a.message : "")
                                : a.status == BTS_SCRIPT_NOT_FOUND ? std::string(tr("not in the render engine's world", "不在渲染引擎的场景里"))
                                : a.status == BTS_SCRIPT_TOO_BIG ? std::string(tr("too large to send", "太大，传不过来"))
                                                                 : std::string();
        if (g.asked.kind == BTS_SCRIPT_LIST) {
            g.listed = true;
            g.list_frame = a.frame;
            g.list_failed = !ok;
            g.scripts.clear();
            if (!ok) g.note = why;
            if (yyjson_doc* doc = ok ? yyjson_read(text.data(), text.size(), 0) : nullptr) {
                size_t i, n;
                yyjson_val* v;
                yyjson_arr_foreach(yyjson_obj_get(yyjson_doc_get_root(doc), "scripts"), i, n, v) {
                    Script s;
                    s.id = u32(yyjson_obj_get(v, "id"));
                    s.name = str(yyjson_obj_get(v, "name"));
                    s.owner = str(yyjson_obj_get(v, "owner"));
                    s.owner_id = u32(yyjson_obj_get(v, "owner_id"));
                    s.relation = str(yyjson_obj_get(v, "relation"));
                    s.behaviors = int(u32(yyjson_obj_get(v, "behaviors")));
                    s.active = u32(yyjson_obj_get(v, "active")) != 0;
                    g.scripts.push_back(s);
                }
                yyjson_doc_free(doc);
                std::stable_sort(g.scripts.begin(), g.scripts.end(), [](const Script& a, const Script& b) {
                    return a.relation != b.relation ? a.relation == "own" : a.owner != b.owner ? a.owner < b.owner : a.name < b.name;
                });
            }
        } else if (g.asked.kind == BTS_SCRIPT_GRAPH) {
            std::string error = why;
            std::shared_ptr<Graph> graph = ok ? parse_graph(text.data(), text.size(), error) : nullptr;
            if (graph) g.graphs[g.asked.arg] = graph;
            else g.graph_errors[g.asked.arg] = error;
        }
        return;
    }
    if (ImGui::GetTime() < g.retry_at) return;
    Request r;
    if (!g.listed) r = {BTS_SCRIPT_LIST, g.object};
    for (uint32_t s : g.open)
        if (!r.kind && !g.graphs.count(s) && !g.graph_errors.count(s)) r = {BTS_SCRIPT_GRAPH, s};
    int64_t frame = -1;
    uint32_t flags = 0;
    const bool standing = !app.playing && win::game_view_picture(frame, flags) && frame == app.frame &&
                          (flags & BTS_VIEW_EXACT) && !(flags & BTS_VIEW_OLD);
    if (!r.kind && standing && g.list_frame != frame) r = {BTS_SCRIPT_LIST, g.object};
    if (!r.kind) return;
    if (bts_view_script_request(view, r.kind, r.arg) != BTS_OK) return;
    g.asked = r;
    g.pending = true;
}

// ---- Layout: columns along the links, rows in each column in the order the links reach them ------------------------

constexpr int kOutputsBit = 0x40000000;  // the outputs node's imnodes id: the graph's id with this bit

float text_w(const std::string& s) { return ImGui::CalcTextSize(s.c_str()).x; }
constexpr int kValueChars = 14;  // a value's slot, in characters (fixed: the nodes keep their size as values change)

void build_row(Graph& gr, int gi, Row& row) {
    const Beh& G = gr.b[size_t(gi)];
    row.nodes.clear();
    row.links.clear();
    std::unordered_map<uint32_t, int> attr_node;  // attribute (IO or parameter id) -> node index
    const auto add = [&](Node::Kind k, int id, int index) {
        row.nodes.push_back({k, id, index, {}});
        return int(row.nodes.size()) - 1;
    };
    // (the graph's inputs and outputs nodes only when it has some: an empty node has no item to draw)
    const int in_node = G.ins.empty() && G.pins.empty() ? -1 : add(Node::inputs, int(G.id), gi);
    for (const IO& io : G.ins) attr_node[io.id] = in_node;
    for (const Param& p : G.pins) attr_node[p.id] = in_node;
    const int out_node = G.outs.empty() && G.pouts.empty() ? -1 : add(Node::outputs, int(G.id | kOutputsBit), gi);
    for (const IO& io : G.outs) attr_node[io.id] = out_node;
    for (const Param& p : G.pouts) attr_node[p.id] = out_node;
    for (int s : G.subs) {
        const Beh& b = gr.b[size_t(s)];
        const int n = add(Node::behavior, int(b.id), s);
        for (const IO& io : b.ins) attr_node[io.id] = n;
        for (const IO& io : b.outs) attr_node[io.id] = n;
        for (const Param& p : b.pins) attr_node[p.id] = n;
        for (const Param& p : b.pouts) attr_node[p.id] = n;
    }
    for (int k = 0; k < int(G.ops.size()); ++k) {
        const Op& op = G.ops[size_t(k)];
        const int n = add(Node::op, int(op.id), k);
        for (const Param* p : {&op.in1, &op.in2, &op.out})
            if (p->id) attr_node[p->id] = n;
    }
    for (int k = 0; k < int(G.locals.size()); ++k) attr_node[G.locals[size_t(k)].id] = add(Node::local, int(G.locals[size_t(k)].id), k);

    // the links: the graph's behavior links, then each parameter input from its source, each output to the graph's
    // outputs it writes
    std::vector<std::pair<int, int>> edges;  // node -> node, for the layout
    int next = 1;
    const auto link = [&](uint32_t from, uint32_t to, uint32_t blink) {
        auto a = attr_node.find(from), b = attr_node.find(to);
        if (a == attr_node.end() || b == attr_node.end()) return;
        row.links.push_back({next++, int(from), int(to), blink});
        if (a->second != b->second) edges.push_back({a->second, b->second});
    };
    for (const BLink& l : G.links) link(l.from, l.to, l.id);
    const auto params_in = [&](const Param& p) {
        if (p.source) link(p.source, p.id, 0);
    };
    for (int s : G.subs) {
        for (const Param& p : gr.b[size_t(s)].pins) params_in(p);
        for (const Param& p : gr.b[size_t(s)].pouts)
            for (uint32_t d : p.dests) link(p.id, d, 0);
    }
    for (const Op& op : G.ops) {
        params_in(op.in1), params_in(op.in2);
        for (uint32_t d : op.out.dests) link(op.out.id, d, 0);
    }
    for (const Param& p : G.pouts) params_in(p);

    // columns: the longest path from the inputs node along the edges (a loop's edge back left out: depth-first)
    const int n = int(row.nodes.size());
    std::vector<std::vector<int>> out(static_cast<size_t>(n));
    for (auto [a, b] : edges) out[size_t(a)].push_back(b);
    std::vector<int> order, mark(size_t(n), 0);  // 0 new, 1 on the path, 2 done
    std::vector<std::pair<int, int>> forward;
    std::vector<std::pair<int, size_t>> stack;
    const auto dfs = [&](int start) {
        if (mark[size_t(start)]) return;
        stack.push_back({start, 0});
        mark[size_t(start)] = 1;
        while (!stack.empty()) {
            auto& [v, k] = stack.back();
            if (k < out[size_t(v)].size()) {
                const int w = out[size_t(v)][k++];
                if (mark[size_t(w)] == 1) continue;  // back to the path: a loop
                forward.push_back({v, w});
                if (!mark[size_t(w)]) mark[size_t(w)] = 1, stack.push_back({w, 0});
            } else {
                mark[size_t(v)] = 2;
                order.push_back(v);
                stack.pop_back();
            }
        }
    };
    if (in_node >= 0) dfs(in_node);
    for (int v = 0; v < n; ++v) dfs(v);
    std::reverse(order.begin(), order.end());
    std::vector<int> col(size_t(n), 0);
    std::vector<std::vector<int>> in_fwd(static_cast<size_t>(n));
    for (auto [a, b] : forward) in_fwd[size_t(b)].push_back(a);
    for (int v : order)
        for (int u : in_fwd[size_t(v)]) col[size_t(v)] = std::max(col[size_t(v)], col[size_t(u)] + 1);
    // a parameter's source (an operation, a local) sits just left of what reads it
    for (int k = int(order.size()) - 1; k >= 0; --k) {
        const int v = order[size_t(k)];
        if (row.nodes[size_t(v)].kind != Node::op && row.nodes[size_t(v)].kind != Node::local) continue;
        int least = 1 << 30;
        for (int w : out[size_t(v)]) least = std::min(least, col[size_t(w)]);
        if (least < (1 << 30)) col[size_t(v)] = std::max(col[size_t(v)], least - 1);
    }
    int last = 0;
    for (int v = 0; v < n; ++v)
        if (v != out_node) last = std::max(last, col[size_t(v)]);
    if (in_node >= 0) col[size_t(in_node)] = 0;
    if (out_node >= 0) col[size_t(out_node)] = last + 1;

    // sizes: a title and a line per attribute; columns as wide as their widest node
    const float fs = ImGui::GetFontSize(), line = ImGui::GetTextLineHeightWithSpacing(), value_w = ImGui::CalcTextSize("M").x * kValueChars;
    std::vector<float> width(size_t(n), 0), height(size_t(n), 0);
    for (int v = 0; v < n; ++v) {
        const Node& nd = row.nodes[size_t(v)];
        float w = 0;
        int lines = 1;
        const auto widen = [&](const std::string& s, bool value) { w = std::max(w, text_w(s) + (value ? value_w + fs : 0.0f)); };
        if (nd.kind == Node::behavior || nd.kind == Node::inputs || nd.kind == Node::outputs) {
            const Beh& b = gr.b[size_t(nd.index)];
            widen(b.name, false);
            const bool sub = nd.kind == Node::behavior;
            for (const IO& io : (nd.kind == Node::outputs ? b.outs : b.ins)) widen(io.name, false), ++lines;
            if (sub)
                for (const IO& io : b.outs) widen(io.name, false), ++lines;
            if (nd.kind != Node::outputs)
                for (const Param& p : b.pins) widen(p.name, true), ++lines;
            if (nd.kind != Node::inputs)
                for (const Param& p : b.pouts) widen(p.name, true), ++lines;
        } else if (nd.kind == Node::op) {
            const Op& op = G.ops[size_t(nd.index)];
            widen(op.name, false);
            for (const Param* p : {&op.in1, &op.in2, &op.out})
                if (p->id) widen(p->name.empty() ? p->type : p->name, true), ++lines;
        } else {
            widen(G.locals[size_t(nd.index)].name, true);  // (no title: one line)
        }
        width[size_t(v)] = std::max(w, fs * 6) + fs * 1.5f;
        height[size_t(v)] = float(lines) * line + (nd.kind == Node::local ? fs * 0.6f : fs * 1.4f);
    }
    std::map<int, float> col_w;
    for (int v = 0; v < n; ++v) col_w[col[size_t(v)]] = std::max(col_w[col[size_t(v)]], width[size_t(v)]);
    std::map<int, float> col_x;
    float x = 0;
    for (auto& [c, w] : col_w) col_x[c] = x, x += w + fs * 3;
    // in each column, in the order the layout reached the nodes (their sources' places), stacked
    std::vector<float> y(size_t(n), -1);
    std::map<int, float> col_y;
    std::vector<int> by_col(order.begin(), order.end());
    std::stable_sort(by_col.begin(), by_col.end(), [&](int a, int b) { return col[size_t(a)] < col[size_t(b)]; });
    std::vector<float> want(size_t(n), 0);
    for (int v : by_col) {
        float sum = 0;
        int count = 0;
        for (int u : in_fwd[size_t(v)])
            if (y[size_t(u)] >= 0) sum += y[size_t(u)], ++count;
        want[size_t(v)] = count ? sum / float(count) : 0.0f;
    }
    std::stable_sort(by_col.begin(), by_col.end(), [&](int a, int b) {
        return col[size_t(a)] != col[size_t(b)] ? col[size_t(a)] < col[size_t(b)] : want[size_t(a)] < want[size_t(b)];
    });
    for (int v : by_col) {
        float& top = col_y[col[size_t(v)]];
        y[size_t(v)] = std::max(top, want[size_t(v)]);
        top = y[size_t(v)] + height[size_t(v)] + fs * 0.6f;
        row.nodes[size_t(v)].pos = ImVec2(col_x[col[size_t(v)]], y[size_t(v)]);
    }
    row.placed = false;
}

// ---- Drawing --------------------------------------------------------------------------------------------------------

constexpr uint32_t kRan = 0xe0a030, kActive = 0x5ec962, kSet = 0xffd166, kWaiting = 0xb083ff, kParam = 0x4aa8ff;

struct Activity {
    std::unordered_map<uint32_t, bts_view_script_behavior> b;
    std::unordered_map<uint32_t, bts_view_script_link> l;
    Values values;
    int64_t frame = -1;
    bool have = false;
};

std::string value_of(const Values* vals, uint32_t id) {
    if (!vals) return "";
    auto it = vals->v.find(id);
    if (it == vals->v.end()) return "";
    std::string s = it->second.first;
    if (s.size() > size_t(kValueChars)) s = s.substr(0, size_t(kValueChars) - 1) + "…";
    return s;
}

// A parameter's line: its name, its value in a fixed slot at the line's right end (width: the node's body).
void param_line(const Param& p, const Values* vals, float width) {
    const std::string name = p.name.empty() ? p.type : p.name;
    ImGui::TextUnformatted(name.c_str());
    const std::string v = value_of(vals, p.id);
    if (!v.empty()) {
        const float slot = ImGui::CalcTextSize("M").x * kValueChars, name_w = ImGui::CalcTextSize(name.c_str()).x;
        ImGui::SameLine(0, std::max(ImGui::GetFontSize() * 0.5f, width - slot - name_w));
        ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", v.c_str());
    }
}

// Follow: the blocks of the row that ran within kRanHold seconds framed, or, when those would need a zoom below
// kReadable (the chain ran from one end of the graph back to the other), those of the latest frame any ran only; the
// zoom and the view's centre eased toward that (exponentially, time constant kEase). The zoom is never taken below
// kReadable (blocks of one frame far apart: the view centred on them, some out of it, the text still readable). It
// moves only when a framed block is out of the view (and the view is not centred on them already) or the view is
// zoomed out below kZoomIn of the zoom that would fit them, and then goes on until there; the zoom changes only when
// the blocks do not fit or are that small (the zoom stays while the blocks running pass along a chain: the view pans).
constexpr double kRanHold = 0.6;
constexpr float kEase = 0.18f, kReadable = 0.6f, kZoomIn = 0.45f;
void follow_view(const Graph& gr, const Activity& act, Row& row, ImVec2 canvas) {
    const double now = ImGui::GetTime();
    row.ran_at.resize(row.nodes.size(), -1e9);
    for (size_t k = 0; k < row.nodes.size(); ++k)
        if (row.nodes[k].kind == Node::behavior)
            if (auto it = act.b.find(gr.b[size_t(row.nodes[k].index)].id); it != act.b.end() && (it->second.flags & BTS_SCRIPT_EXECUTED))
                row.ran_at[k] = now;
    if (!row.follow || !row.placed || canvas.x < 8 || canvas.y < 8) return row.chasing = false, void();
    double newest = -1e9;
    for (size_t k = 0; k < row.nodes.size(); ++k) newest = std::max(newest, row.ran_at[k]);
    if (now - newest >= kRanHold) return row.chasing = false, void();  // nothing runs: the view stays
    const float margin = ImGui::GetFontSize() * 2.0f;
    ImVec2 lo, hi;
    float fit = 1.0f;
    for (const bool latest : {false, true}) {  // the blocks of the last kRanHold seconds, else of the latest frame
        lo = ImVec2(1e9f, 1e9f), hi = ImVec2(-1e9f, -1e9f);
        for (size_t k = 0; k < row.nodes.size(); ++k)
            if (latest ? row.ran_at[k] == newest : now - row.ran_at[k] < kRanHold) {
                lo = ImMin(lo, row.logical[k]);
                hi = ImMax(hi, row.logical[k] + ImNodes::GetNodeDimensions(row.nodes[k].id) / row.zoom);
            }
        const ImVec2 size = hi - lo;
        fit = std::min({(canvas.x - 2 * margin) / std::max(size.x, 1.0f), (canvas.y - 2 * margin) / std::max(size.y, 1.0f), 1.25f});
        if (fit >= kReadable) break;
    }
    fit = std::max(fit, kReadable);
    const ImVec2 centre = (lo + hi) * 0.5f;
    const ImVec2 pan = ImNodes::EditorContextGetPanning();
    const ImVec2 at = (canvas * 0.5f - pan) / row.zoom;  // the view's centre now, at zoom 1
    if (!row.chasing) {
        const ImVec2 a = lo * row.zoom + pan, b = hi * row.zoom + pan;  // the blocks in the canvas now
        const ImVec2 off = (centre - at) * row.zoom;
        const bool inside = (a.x >= margin * 0.5f && a.y >= margin * 0.5f && b.x <= canvas.x - margin * 0.5f && b.y <= canvas.y - margin * 0.5f) ||
                            std::fabs(off.x) + std::fabs(off.y) < 1.0f;  // (or larger than the view and centred)
        if (!row.start && inside && row.zoom >= fit * kZoomIn) return;
        row.start = false;
        row.chasing = true;
        row.to_zoom = row.zoom <= fit && row.zoom >= fit * kZoomIn ? row.zoom : fit;
    }
    row.to_zoom = std::min(row.to_zoom, fit);  // (more blocks ran since)
    const float to_zoom = row.to_zoom;
    const float t = 1.0f - std::exp(-ImGui::GetIO().DeltaTime / kEase);
    const float zoom = row.zoom + (to_zoom - row.zoom) * t;
    const ImVec2 c = at + (centre - at) * t;
    const ImVec2 off = (centre - c) * zoom;
    if (std::fabs(off.x) + std::fabs(off.y) < 0.5f && std::fabs(zoom - to_zoom) < to_zoom * 0.002f) {
        row.chasing = false;  // there
        row.zoom = to_zoom;
        ImNodes::EditorContextResetPanning(canvas * 0.5f - centre * to_zoom);
    } else {
        row.zoom = zoom;
        ImNodes::EditorContextResetPanning(canvas * 0.5f - c * zoom);
    }
    g.moved_frame = ImGui::GetFrameCount();
}

void draw_row(Graph& gr, int gi, const Activity& act, const Values* vals, float height) {
    auto& slot = gr.rows[gi];
    if (!slot) {
        slot = std::make_unique<Row>();
        slot->editor = ImNodes::EditorContextCreate();
        slot->follow = g.follow;
        build_row(gr, gi, *slot);
    }
    Row& row = *slot;
    const Beh& G = gr.b[size_t(gi)];
    ImGui::PushID(int(G.id));
    ImGui::BeginChild("##row", ImVec2(-1, height), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeY);
    ImNodes::EditorContextSet(row.editor);
    if (!row.placed) {
        row.logical.clear();
        for (const Node& nd : row.nodes) row.logical.push_back(nd.pos);
    }
    // the toolbar: the whole graph, the selected node, 100 %, Follow, the zoom
    {
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ImGui::GetStyle().FramePadding.x, 1.0f));
        if (ImGui::SmallButton(tr("Whole graph", "展示全图"))) row.fit = true, row.follow = false;
        ui::tip(tr("Zoom and move the view so the whole graph fits.", "缩放并移动视图，让整张图放得下。"));
        ImGui::SameLine();
        ImGui::BeginDisabled(!row.selected);
        if (ImGui::SmallButton(tr("Go to the selected block", "定位到选中的模块"))) row.focus = row.selected, row.follow = false;
        ImGui::EndDisabled();
        ui::tip(tr("Zoom in on the block selected (click it first) and centre it. A double click on a block does the same.",
                   "放大并居中显示选中的模块（先单击选中它）。双击模块也一样。"));
        ImGui::SameLine();
        if (ImGui::SmallButton("100%")) row.actual = true, row.follow = false;
        ImGui::SameLine();
        if (ImGui::Checkbox(tr("Follow", "跟随运行"), &row.follow)) g.follow = row.follow, row.start = row.follow, row.chasing = false;
        ui::tip(tr("Keep the blocks running now in view: the view glides to the blocks that ran in the last half second "
                   "and stays still while none runs. Zooming or moving the view yourself turns it off.",
                   "让正在运行的模块一直留在视图里：视图平滑地移到最近半秒内执行过的模块，没有模块执行时保持不动。"
                   "自己缩放或拖动视图会取消跟随。"));
        ImGui::SameLine();
        ImGui::TextDisabled(tr("zoom %.0f%% · wheel: zoom · middle drag (or Alt and drag): move", "缩放 %.0f%% · 滚轮缩放 · 中键拖动（或按住 Alt 拖动）平移"),
                            row.zoom * 100.0f);
        ImGui::PopStyleVar();
    }
    const ImVec2 origin = ImGui::GetCursorScreenPos(), canvas = ImGui::GetContentRegionAvail();
    // a request of the toolbar (or a double click): the zoom and the panning for it, the nodes' sizes from the last
    // frame's draw
    const auto node_size = [&](size_t k) { return ImNodes::GetNodeDimensions(row.nodes[k].id) / row.zoom; };
    if (row.placed && row.fit && !row.nodes.empty()) {
        ImVec2 lo(1e9f, 1e9f), hi(-1e9f, -1e9f);
        for (size_t k = 0; k < row.nodes.size(); ++k) {
            lo = ImMin(lo, row.logical[k]);
            hi = ImMax(hi, row.logical[k] + node_size(k));
        }
        const ImVec2 size = hi - lo;
        row.zoom = std::clamp(std::min(canvas.x / std::max(size.x, 1.0f), canvas.y / std::max(size.y, 1.0f)) * 0.95f, 0.1f, 2.0f);
        ImNodes::EditorContextResetPanning(canvas * 0.5f - (lo + size * 0.5f) * row.zoom);
        row.fit = false;
    } else if (row.actual) {
        const ImVec2 c = canvas * 0.5f, pan = ImNodes::EditorContextGetPanning();
        ImNodes::EditorContextResetPanning(c - (c - pan) * (1.0f / row.zoom));
        row.zoom = 1.0f;
        row.actual = false;
    } else if (row.placed && row.focus) {
        for (size_t k = 0; k < row.nodes.size(); ++k)
            if (row.nodes[k].id == row.focus) {
                const ImVec2 size = node_size(k);
                row.zoom = std::clamp(std::min(canvas.x * 0.6f / std::max(size.x, 1.0f), canvas.y * 0.7f / std::max(size.y, 1.0f)), 0.8f, 2.5f);
                ImNodes::EditorContextResetPanning(canvas * 0.5f - (row.logical[k] + size * 0.5f) * row.zoom);
            }
        row.focus = 0;
    }
    follow_view(gr, act, row, canvas);
    for (size_t k = 0; k < row.nodes.size(); ++k) ImNodes::SetNodeGridSpacePos(row.nodes[k].id, row.logical[k] * row.zoom);
    row.placed = true;
    // the sizes times the zoom: the font, the item spacing, imnodes' own
    const float z = row.zoom;
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * z);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImGui::GetStyle().ItemSpacing * z);
    const ImNodesStyle& base = ImNodes::GetStyle();
    ImNodes::PushStyleVar(ImNodesStyleVar_GridSpacing, base.GridSpacing * z);
    ImNodes::PushStyleVar(ImNodesStyleVar_NodeCornerRounding, base.NodeCornerRounding * z);
    ImNodes::PushStyleVar(ImNodesStyleVar_NodePadding, base.NodePadding * z);
    ImNodes::PushStyleVar(ImNodesStyleVar_PinCircleRadius, base.PinCircleRadius * z);
    ImNodes::PushStyleVar(ImNodesStyleVar_PinQuadSideLength, base.PinQuadSideLength * z);
    ImNodes::PushStyleVar(ImNodesStyleVar_PinTriangleSideLength, base.PinTriangleSideLength * z);
    ImNodes::PushStyleVar(ImNodesStyleVar_PinOffset, base.PinOffset * z);
    ImNodes::PushStyleVar(ImNodesStyleVar_PinHoverRadius, base.PinHoverRadius * z);
    ImNodes::PushStyleVar(ImNodesStyleVar_LinkHoverDistance, base.LinkHoverDistance * z);
    constexpr int kScaledVars = 9;
    const ImVec2 pan_set = ImNodes::EditorContextGetPanning();
    ImNodes::BeginNodeEditor();
    const float fs = ImGui::GetFontSize(), value_w = ImGui::CalcTextSize("M").x * kValueChars;
    const auto beh_state = [&](uint32_t id) -> const bts_view_script_behavior* {
        auto it = act.b.find(id);
        return it == act.b.end() ? nullptr : &it->second;
    };
    const auto io_pin = [&](bool set) { return set ? ImNodesPinShape_TriangleFilled : ImNodesPinShape_Triangle; };
    for (const Node& nd : row.nodes) {
        const bool beh_node = nd.kind == Node::behavior || nd.kind == Node::inputs || nd.kind == Node::outputs;
        const Beh* b = beh_node ? &gr.b[size_t(nd.index)] : nullptr;
        const bts_view_script_behavior* st = b ? beh_state(b->id) : nullptr;
        uint32_t title = ui::col::title;
        if (nd.kind == Node::behavior && st) title = (st->flags & BTS_SCRIPT_EXECUTED) ? 0x6b4a12 : (st->flags & BTS_SCRIPT_ACTIVE) ? 0x24502e : ui::col::title;
        ImNodes::PushColorStyle(ImNodesCol_TitleBar, ui::col::rgb(title));
        ImNodes::PushColorStyle(ImNodesCol_TitleBarHovered, ui::col::rgb(title == ui::col::title ? ui::col::field_hover : title));
        ImNodes::PushColorStyle(ImNodesCol_TitleBarSelected, ui::col::rgb(title == ui::col::title ? ui::col::field_hover : title));
        ImNodes::BeginNode(nd.id);
        if (nd.kind != Node::local) {  // (a local parameter: one line, no title)
            ImNodes::BeginNodeTitleBar();
            const char* title_text = nd.kind == Node::inputs ? tr("In", "输入") : nd.kind == Node::outputs ? tr("Out", "输出") : nullptr;
            if (b && !title_text) ImGui::TextUnformatted(b->name.c_str());
            else if (title_text) ImGui::TextUnformatted(title_text);
            else ImGui::TextColored(ui::col::vec(kParam), "%s", G.ops[size_t(nd.index)].name.c_str());
            ImNodes::EndNodeTitleBar();
        }
        const float w = ImGui::CalcTextSize(b ? b->name.c_str() : "M").x;
        const float body_w = std::max({w, fs * 6, value_w + fs * 4});
        if (nd.kind == Node::behavior) {
            for (const Param& p : b->pins) {
                ImNodes::PushColorStyle(ImNodesCol_Pin, ui::col::rgb(kParam));
                ImNodes::BeginInputAttribute(int(p.id), ImNodesPinShape_Circle);
                param_line(p, vals, body_w);
                ImNodes::EndInputAttribute();
                ImNodes::PopColorStyle();
            }
            for (size_t k = 0; k < b->ins.size(); ++k) {
                const bool set = st && k < 32 && (st->inputs >> k) & 1u;
                ImNodes::PushColorStyle(ImNodesCol_Pin, ui::col::rgb(set ? kSet : ui::col::dim));
                ImNodes::BeginInputAttribute(int(b->ins[k].id), io_pin(set));
                ImGui::TextUnformatted(b->ins[k].name.c_str());
                ImNodes::EndInputAttribute();
                ImNodes::PopColorStyle();
            }
            for (size_t k = 0; k < b->outs.size(); ++k) {
                const bool set = st && k < 32 && (st->outputs >> k) & 1u;
                ImNodes::PushColorStyle(ImNodesCol_Pin, ui::col::rgb(set ? kSet : ui::col::dim));
                ImNodes::BeginOutputAttribute(int(b->outs[k].id), io_pin(set));
                ImGui::Indent(std::max(0.0f, body_w - ImGui::CalcTextSize(b->outs[k].name.c_str()).x));
                ImGui::TextUnformatted(b->outs[k].name.c_str());
                ImGui::Unindent(std::max(0.0f, body_w - ImGui::CalcTextSize(b->outs[k].name.c_str()).x));
                ImNodes::EndOutputAttribute();
                ImNodes::PopColorStyle();
            }
            for (const Param& p : b->pouts) {
                ImNodes::PushColorStyle(ImNodesCol_Pin, ui::col::rgb(kParam));
                ImNodes::BeginOutputAttribute(int(p.id), ImNodesPinShape_CircleFilled);
                param_line(p, vals, body_w);
                ImNodes::EndOutputAttribute();
                ImNodes::PopColorStyle();
            }
        } else if (nd.kind == Node::inputs) {
            const bts_view_script_behavior* gs = beh_state(G.id);
            for (size_t k = 0; k < G.ins.size(); ++k) {
                const bool set = gs && k < 32 && (gs->inputs >> k) & 1u;
                ImNodes::PushColorStyle(ImNodesCol_Pin, ui::col::rgb(set ? kSet : ui::col::dim));
                ImNodes::BeginOutputAttribute(int(G.ins[k].id), io_pin(set));
                ImGui::TextUnformatted(G.ins[k].name.c_str());
                ImNodes::EndOutputAttribute();
                ImNodes::PopColorStyle();
            }
            for (const Param& p : G.pins) {
                ImNodes::PushColorStyle(ImNodesCol_Pin, ui::col::rgb(kParam));
                ImNodes::BeginOutputAttribute(int(p.id), ImNodesPinShape_CircleFilled);
                param_line(p, vals, body_w);
                ImNodes::EndOutputAttribute();
                ImNodes::PopColorStyle();
            }
        } else if (nd.kind == Node::outputs) {
            const bts_view_script_behavior* gs = beh_state(G.id);
            for (size_t k = 0; k < G.outs.size(); ++k) {
                const bool set = gs && k < 32 && (gs->outputs >> k) & 1u;
                ImNodes::PushColorStyle(ImNodesCol_Pin, ui::col::rgb(set ? kSet : ui::col::dim));
                ImNodes::BeginInputAttribute(int(G.outs[k].id), io_pin(set));
                ImGui::TextUnformatted(G.outs[k].name.c_str());
                ImNodes::EndInputAttribute();
                ImNodes::PopColorStyle();
            }
            for (const Param& p : G.pouts) {
                ImNodes::PushColorStyle(ImNodesCol_Pin, ui::col::rgb(kParam));
                ImNodes::BeginInputAttribute(int(p.id), ImNodesPinShape_Circle);
                param_line(p, vals, body_w);
                ImNodes::EndInputAttribute();
                ImNodes::PopColorStyle();
            }
        } else if (nd.kind == Node::op) {
            const Op& op = G.ops[size_t(nd.index)];
            ImNodes::PushColorStyle(ImNodesCol_Pin, ui::col::rgb(kParam));
            for (const Param* p : {&op.in1, &op.in2})
                if (p->id) {
                    ImNodes::BeginInputAttribute(int(p->id), ImNodesPinShape_Circle);
                    param_line(*p, vals, body_w);
                    ImNodes::EndInputAttribute();
                }
            if (op.out.id) {
                ImNodes::BeginOutputAttribute(int(op.out.id), ImNodesPinShape_CircleFilled);
                param_line(op.out, vals, body_w);
                ImNodes::EndOutputAttribute();
            }
            ImNodes::PopColorStyle();
        } else {
            const Param& p = G.locals[size_t(nd.index)];
            ImNodes::PushColorStyle(ImNodesCol_Pin, ui::col::rgb(kParam));
            ImNodes::BeginOutputAttribute(int(p.id), ImNodesPinShape_CircleFilled);
            param_line(p, vals, body_w);
            ImNodes::EndOutputAttribute();
            ImNodes::PopColorStyle();
        }
        ImNodes::EndNode();
        ImNodes::PopColorStyle();
        ImNodes::PopColorStyle();
        ImNodes::PopColorStyle();
    }
    for (const DrawLink& l : row.links) {
        uint32_t c = l.blink ? ui::col::faint : kParam;
        float thick = l.blink ? 2.0f : 1.2f;
        if (l.blink)
            if (auto it = act.l.find(l.blink); it != act.l.end()) {
                if (it->second.flags & BTS_SCRIPT_LINK_FIRED) c = kRan, thick = 3.0f;
                else if (it->second.flags & BTS_SCRIPT_LINK_WAITING) c = kWaiting, thick = 3.0f;
            }
        ImNodes::PushColorStyle(ImNodesCol_Link, ui::col::rgb(c, l.blink ? 255 : 150));
        ImNodes::PushStyleVar(ImNodesStyleVar_LinkThickness, thick * z);
        ImNodes::Link(l.id, l.from, l.to);
        ImNodes::PopStyleVar();
        ImNodes::PopColorStyle();
    }
    ImNodes::MiniMap(0.15f, ImNodesMiniMapLocation_BottomRight);
    ImNodes::EndNodeEditor();
    ImNodes::PopStyleVar(kScaledVars);
    ImGui::PopStyleVar();
    ImGui::PopFont();
    // (the user panned: a drag on the background or a click in the mini map)
    if (const ImVec2 d = ImNodes::EditorContextGetPanning() - pan_set; std::fabs(d.x) + std::fabs(d.y) > 0.5f) row.follow = false;
    // the nodes' places at zoom 1 again (a drag moved some), what is selected, the wheel's zoom about the mouse, a
    // double click's focus
    for (size_t k = 0; k < row.nodes.size(); ++k) row.logical[k] = ImNodes::GetNodeGridSpacePos(row.nodes[k].id) / z;
    row.selected = 0;
    if (ImNodes::NumSelectedNodes() > 0) {
        std::vector<int> sel(static_cast<size_t>(ImNodes::NumSelectedNodes()));
        ImNodes::GetSelectedNodes(sel.data());
        row.selected = sel.front();
    }
    // (over the canvas: the mouse in its rectangle and this row, or a window in it, hovered)
    const ImVec2 mp = ImGui::GetIO().MousePos;
    const bool over = mp.x >= origin.x && mp.y >= origin.y && mp.x < origin.x + canvas.x && mp.y < origin.y + canvas.y &&
                      ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
    if (over) {
        ImGui::SetKeyOwner(ImGuiKey_MouseWheelY, ImGui::GetID("##zoom"));  // (the list does not scroll under the wheel)
        if (const float wheel = ImGui::GetIO().MouseWheel; wheel != 0) {
            const float to = std::clamp(z * std::pow(1.15f, wheel), 0.1f, 3.0f);
            const ImVec2 m = ImGui::GetIO().MousePos - origin, pan = ImNodes::EditorContextGetPanning();
            ImNodes::EditorContextResetPanning(m - (m - pan) * (to / z));  // the point under the mouse stays there
            row.zoom = to;
            row.follow = false;
        }
        int dbl = 0;
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && ImNodes::IsNodeHovered(&dbl)) row.focus = dbl, row.follow = false;
    }
    // what is under the mouse: a building block, a pin, a link
    int hovered = 0;
    if (ImNodes::IsNodeHovered(&hovered)) {
        if (auto it = gr.index.find(uint32_t(hovered)); it != gr.index.end() && uint32_t(hovered) != G.id) {
            const Beh& b = gr.b[size_t(it->second)];
            const bts_view_script_behavior* st = beh_state(b.id);
            std::string t = b.name;
            if (!b.proto.empty() && b.proto != b.name) t += "\n" + std::string(tr("Building block: ", "模块：")) + b.proto;
            else if (b.proto.empty()) t += "\n" + std::string(tr("Behavior graph", "行为图"));
            if (!b.target.empty()) t += "\n" + std::string(tr("Target: ", "目标：")) + b.target;
            t += "\n";
            t += !st ? tr("No activity reported for this frame.", "这一帧没有它的活动数据。")
                 : (st->flags & BTS_SCRIPT_EXECUTED) ? ((st->flags & BTS_SCRIPT_ACTIVE) ? tr("Ran this frame, and stays active.", "这一帧执行了，并且仍处于激活状态。")
                                                                                        : tr("Ran this frame.", "这一帧执行了。"))
                 : (st->flags & BTS_SCRIPT_ACTIVE) ? tr("Active, did not run this frame.", "处于激活状态，这一帧没有执行。")
                                                    : tr("Did not run this frame.", "这一帧没有执行。");
            ui::tip(t.c_str());
        }
    } else if (ImNodes::IsPinHovered(&hovered)) {
        const Param* found = nullptr;
        const auto look = [&](const std::vector<Param>& ps) {
            for (const Param& p : ps)
                if (int(p.id) == hovered) found = &p;
        };
        look(G.pins), look(G.pouts), look(G.locals);
        for (int s : G.subs) look(gr.b[size_t(s)].pins), look(gr.b[size_t(s)].pouts);
        for (const Op& op : G.ops)
            for (const Param* p : {&op.in1, &op.in2, &op.out})
                if (int(p->id) == hovered) found = p;
        if (found) {
            std::string t = (found->name.empty() ? found->type : found->name) + " (" + found->type + ")";
            if (vals)
                if (auto it = vals->v.find(found->id); it != vals->v.end()) {
                    t += "\n" + it->second.first;
                    if (it->second.second) t += std::string("\n") + tr("(the operation's output as last computed)", "（运算的输出，取最近一次计算的值）");
                }
            ui::tip(t.c_str());
        }
    } else if (ImNodes::IsLinkHovered(&hovered)) {
        for (const DrawLink& l : row.links)
            if (l.id == hovered && l.blink) {
                std::string t = tr("Behavior link", "行为连线");
                for (const BLink& bl : G.links)
                    if (bl.id == l.blink && bl.delay) t += "\n" + std::string(tr("Delay ", "延迟 ")) + std::to_string(bl.delay) + tr(" frames", " 帧");
                if (auto it = act.l.find(l.blink); it != act.l.end()) {
                    if (it->second.flags & BTS_SCRIPT_LINK_FIRED) t += std::string("\n") + tr("Fired this frame.", "这一帧触发了。");
                    if (it->second.flags & BTS_SCRIPT_LINK_WAITING)
                        t += "\n" + std::string(tr("Waiting: ", "等待中：")) + std::to_string(it->second.delay) + tr(" frames left", " 帧后触发");
                }
                ui::tip(t.c_str());
            }
    }
    ImGui::EndChild();
    ImGui::PopID();
}

// A graph's node in the tree with its row, and its nested graphs under it.
void graph_tree(Graph& gr, int gi, const Activity& act, const Values* vals, bool root) {
    const Beh& G = gr.b[size_t(gi)];
    const float fs = ImGui::GetFontSize();
    if (!root) {
        const bts_view_script_behavior* st = nullptr;
        if (auto it = act.b.find(G.id); it != act.b.end()) st = &it->second;
        ImGui::PushStyleColor(ImGuiCol_Text, ui::col::vec(st && (st->flags & BTS_SCRIPT_EXECUTED) ? kRan
                                                          : st && (st->flags & BTS_SCRIPT_ACTIVE) ? kActive : ui::col::text));
        const bool open = ImGui::TreeNodeEx(reinterpret_cast<void*>(uintptr_t(G.id)), ImGuiTreeNodeFlags_SpanAvailWidth, "%s",
                                            G.name.c_str());
        ImGui::PopStyleColor();
        if (!open) return;
    }
    draw_row(gr, gi, act, vals, fs * 22);
    for (int s : G.subs)
        if (gr.b[size_t(s)].graph && !gr.b[size_t(s)].subs.empty()) graph_tree(gr, s, act, vals, false);
    if (!root) ImGui::TreePop();
}

}  // namespace

bool win::scripts_moving() { return g.moved_frame >= ImGui::GetFrameCount() - 1; }

void win::scripts_set_object(App& app, uint32_t object, const std::string& name) {
    if (object != g.object || !g.listed) {
        g.object = object;
        g.object_name = name;
        g.listed = g.list_failed = false;
        g.scripts.clear();
        g.pending = false;
    }
    shell::open_window(app, "scripts");
}

void win::scripts(App& app) {
    if (!g.imnodes) {
        ImNodes::CreateContext();
        ImNodesStyle& st = ImNodes::GetStyle();
        st.Colors[ImNodesCol_GridBackground] = ui::col::rgb(ui::col::well);
        st.Colors[ImNodesCol_GridLine] = ui::col::rgb(ui::col::border, 120);
        st.Colors[ImNodesCol_GridLinePrimary] = ui::col::rgb(ui::col::border, 200);
        st.Colors[ImNodesCol_NodeBackground] = ui::col::rgb(ui::col::panel);
        st.Colors[ImNodesCol_NodeBackgroundHovered] = ui::col::rgb(ui::col::field);
        st.Colors[ImNodesCol_NodeBackgroundSelected] = ui::col::rgb(ui::col::field);
        st.Colors[ImNodesCol_NodeOutline] = ui::col::rgb(ui::col::field_border);
        ImNodes::GetIO().EmulateThreeButtonMouse.Modifier = &ImGui::GetIO().KeyAlt;
        g.imnodes = true;
    }
    // The ids are the render engine's world's: another record or level, everything again.
    const bts_record_info cur = app.current();
    const std::string key = std::to_string(cur.level) + "|" + (cur.map_hash ? cur.map_hash : "");
    if (app.record != g.record || key != g.level_key) {
        if (key != g.level_key) g.object = 0, g.object_name.clear();
        g.record = app.record, g.level_key = key;
        forget_level();
    }
    bts_view* view = win::game_view_handle();
    const float fs = ImGui::GetFontSize();

    // the object line: the aim button, what is shown, the whole level
    const bool picking = win::game_view_picking() == win::kScriptPick;
    std::string why;
    const bool can = win::game_view_can_pick(app, &why);
    bool hovered = false;
    if (ui::aim_button("##scripts_aim", picking, can, &hovered)) win::game_view_pick_start(app, win::kScriptPick);
    if (hovered)
        ui::tip(!can && !picking ? why.c_str()
                                 : tr("Pick an object: click this, then a body in the Game View's picture (playback stops; Esc or "
                                      "this button again cancels). The list then shows its own scripts and those with a "
                                      "building block that acts on it.",
                                      "点选物体：先点这个按钮，再在游戏画面里点一个物体（播放会暂停；按 Esc 或再点这个按钮取消）。"
                                      "之后列表显示它自己的脚本，以及含有作用于它的模块的脚本。"));
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    if (picking) {
        const std::string& note = win::game_view_pick_note();
        ImGui::TextColored(ui::col::vec(ui::col::warn), "%s", note.empty() ? tr("Click an object in the Game View · Esc cancels", "在游戏画面里点一个物体 · Esc 取消")
                                                                         : note.c_str());
    } else {
        ImGui::TextColored(ui::col::vec(ui::col::dim), "%s", tr("Scripts of", "脚本："));
        ImGui::SameLine();
        ImGui::TextColored(ui::col::vec(ui::col::bright), "%s", g.object ? g.object_name.c_str() : tr("the whole level", "整个关卡"));
        if (g.object) {
            ImGui::SameLine(0, fs * 0.8f);
            if (ImGui::SmallButton(tr("Whole level", "整个关卡"))) {
                g.object = 0, g.object_name.clear();
                g.listed = g.list_failed = false, g.scripts.clear(), g.pending = false;
            }
        }
    }
    ImGui::SameLine(0, fs);
    ImGui::SetNextItemWidth(fs * 12);
    ImGui::InputTextWithHint("##scripts_filter", tr("Filter", "筛选"), g.filter, sizeof g.filter);
    ui::tip(tr("Only the scripts whose name or owner holds this text.", "只显示名字或所属物体包含这段文字的脚本。"));

    // the activity of the picture shown, and what it is of
    Activity act;
    bts_view_script_activity sa{};
    const bts_view_script_activity* st = nullptr;
    if (view && bts_view_script_state_get(view, &sa) == BTS_OK) {
        st = &sa;
        act.have = true;
        act.frame = st->frame;
        for (uint32_t k = 0; k < st->behavior_count; ++k) act.b[st->behaviors[k].id] = st->behaviors[k];
        for (uint32_t k = 0; k < st->link_count; ++k) act.l[st->links[k].id] = st->links[k];
        // the values: records of an id, flags, a length and the text (bts_view_script.h)
        for (uint32_t at = 0; at + 6 <= st->value_bytes;) {
            uint32_t id = 0;
            std::memcpy(&id, st->values + at, 4);
            const uint32_t len = st->values[at + 5];
            if (at + 6 + len > st->value_bytes) break;
            act.values.v[id] = {std::string(reinterpret_cast<const char*>(st->values + at + 6), len),
                                (st->values[at + 4] & BTS_SCRIPT_VALUE_COMPUTED) != 0};
            at += 6 + len;
        }
    }
    {
        std::string line;
        if (!view) line = can ? tr("Open the Game View with its headless picture: the scripts come from its render engine.",
                                   "请打开游戏画面（无头渲染）：脚本来自它的渲染引擎。")
                              : why;
        else if (!g.note.empty()) line = g.note;
        else if (act.have) {
            char t[200];
            std::snprintf(t, sizeof t, tr("Activity of frame %lld (the Game View's picture). Orange: ran this frame; green: active; "
                                          "yellow pin: set; orange link: fired; violet link: waits out a delay.",
                                          "第 %lld 帧的活动（游戏画面的画面）。橙色：这一帧执行了；绿色：激活中；黄色接口：已触发；"
                                          "橙色连线：这一帧触发；紫色连线：等待延迟。"),
                          static_cast<long long>(act.frame));
            line = t;
            if (st && st->behavior_total > st->behavior_count) line += tr(" (too many behaviors open: some have no activity)", "（打开的行为太多：部分没有活动数据）");
            if (st && st->values_cut) line += tr(" (too many values: some are not shown)", "（参数值太多：部分没有显示）");
        } else if (!g.open.empty()) line = tr("Waiting for the Game View's picture of this frame…", "等待游戏画面这一帧的画面…");
        ImGui::TextColored(ui::col::vec(ui::col::faint), "%s", line.c_str());
    }

    requests(app, view);

    // the scripts, one node each; open, the graph's row and the nested graphs
    ImGui::BeginChild("##scripts_list", ImVec2(0, 0));
    std::set<uint32_t> open;
    if (!g.listed && view) ImGui::TextDisabled("%s", tr("Asking the render engine…", "正在询问渲染引擎…"));
    else if (g.listed && g.scripts.empty() && !g.list_failed)
        ImGui::TextDisabled("%s", g.object ? tr("No script owns this object or acts on it.", "没有脚本挂在这个物体上，也没有脚本作用于它。")
                                           : tr("No scripts.", "没有脚本。"));
    const std::string filter = g.filter;
    for (const Script& s : g.scripts) {
        if (!filter.empty() && s.name.find(filter) == std::string::npos && s.owner.find(filter) == std::string::npos) continue;
        const Graph* gr = nullptr;
        if (auto it = g.graphs.find(s.id); it != g.graphs.end()) gr = it->second.get();
        const bts_view_script_behavior* bs = nullptr;
        if (auto it = act.b.find(s.id); it != act.b.end()) bs = &it->second;
        // (a script of the object picked: its own, or acting on it, named)
        const std::string relation = s.relation == "targets" ? std::string(tr("  (acts on ", "（作用于 ")) + g.object_name + tr(")", "）")
                                     : s.relation == "own"   ? std::string(tr("  (", "（")) + g.object_name + tr("'s)", " 的）")
                                                             : std::string();
        char label[400];
        std::snprintf(label, sizeof label, "%s  ·  %s%s", s.name.c_str(), s.owner.c_str(), relation.c_str());
        ImGui::PushStyleColor(ImGuiCol_Text, ui::col::vec(bs && (bs->flags & BTS_SCRIPT_EXECUTED) ? kRan
                                                          : s.active ? ui::col::text : ui::col::dim));
        const bool node_open = ImGui::TreeNodeEx(reinterpret_cast<void*>(uintptr_t(s.id)), ImGuiTreeNodeFlags_SpanAvailWidth, "%s", label);
        ImGui::PopStyleColor();
        ImGui::SameLine();
        ImGui::TextDisabled(tr("%d behaviors", "%d 个行为"), s.behaviors);
        if (!node_open) continue;
        if (open.size() < BTS_VIEW_SCRIPT_WATCHES) open.insert(s.id);
        if (auto e = g.graph_errors.find(s.id); e != g.graph_errors.end()) ImGui::TextColored(ui::col::vec(ui::col::error), "%s", e->second.c_str());
        else if (!gr) ImGui::TextDisabled("%s", tr("Reading the graph…", "正在读取行为图…"));
        else {
            graph_tree(*g.graphs[s.id], 0, act, act.have ? &act.values : nullptr, true);
        }
        ImGui::TreePop();
    }
    ImGui::EndChild();
    g.open = open;
    if (view) {
        std::vector<uint32_t> w(open.begin(), open.end());
        bts_view_set_script_watch(view, w.data(), int32_t(w.size()));
    }
}
