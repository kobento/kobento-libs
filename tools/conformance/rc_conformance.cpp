// rc_conformance: this engine behind the RemoteCompose conformance runner.
//
// The runner (kobento-ts/conformance/run.mjs --driver <this binary>) plays the AndroidX
// conformance corpus: it owns the timeline and compares every check. This process owns one
// document at a time and answers requests, one per line on stdin, one JSON line on stdout:
//
//   font <path>                         every text run in this font (the corpus' Ahem)
//   open <w> <h> <density> <base64>     load a document; w/h 0 = the document's size
//   paint <frames> <anim 0|1|-1> <seconds|nan>
//   resize <w> <h> <frames> <anim 0|1|-1>
//   time <seconds>                      set the animation time, paint once
//   advance <millis>                    move time on, paint twice
//   frame <millis> <n>                  frame n of a sequence: set the time, paint once
//   theme <code>                        -3 light, -2 dark, -1 unspecified; paint once
//   clock <epochMillis>                 rebuild the document against a frozen clock, paint twice
//   gesture <kind> <x> <y> <dx> <dy> <repaint 0|1>   → {"handled": bool}
//   ops                                 every operation: opcode, component id, depth, bounds
//   value <float|int|color|text|matrix|list|data> <id>
//   named <name>                        the id and type of a named variable
//   particles                           the first particle system's particles
//   actions                             the host actions received so far
//   drawlog                             the last frame's drawing calls (draw_log vocabulary)
//   raster                              the frame: {"width","height","rgba": base64}
//
// Errors answer {"error": "..."}. Time is the harness's own: milliseconds from the document's
// first paint, which is both the animation time and (offset from a fixed date) the clock.

#include "rccore/Compression.h"
#include "rccore/CoreDocument.h"
#include "rccore/RemoteContext.h"
#include "rccore/WireBuffer.h"
#include "rccore/operations/AdvancedOperations.h"
#include "rccore/operations/DrawOperations.h"
#include "rccore/operations/LayoutOperations.h"
#include "rcskia/SkiaPaintContext.h"

#include "include/core/SkCanvas.h"
#include "include/core/SkImageInfo.h"
#include "include/core/SkSurface.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace rccore { void setLayoutAnimationEnabled(bool enabled); }

namespace {

// 2025-01-01T12:00:00Z: the clock's date when a gold does not freeze one.
constexpr int64_t kBaseEpochMs = 1735732800000LL;

std::string b64encode(const uint8_t* data, size_t n) {
    static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((n + 2) / 3 * 4);
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = data[i] << 16;
        if (i + 1 < n) v |= data[i + 1] << 8;
        if (i + 2 < n) v |= data[i + 2];
        out += t[(v >> 18) & 63];
        out += t[(v >> 12) & 63];
        out += i + 1 < n ? t[(v >> 6) & 63] : '=';
        out += i + 2 < n ? t[v & 63] : '=';
    }
    return out;
}

std::vector<uint8_t> b64decode(const std::string& s) {
    auto val = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    std::vector<uint8_t> out;
    uint32_t acc = 0;
    int bits = 0;
    for (char c : s) {
        int v = val(c);
        if (v < 0) continue;
        acc = (acc << 6) | v;
        bits += 6;
        if (bits >= 8) { bits -= 8; out.push_back((acc >> bits) & 0xFF); }
    }
    return out;
}

std::string jstr(const std::string& s) {
    std::string o = "\"";
    for (unsigned char c : s) {
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\r': o += "\\r"; break;
            case '\t': o += "\\t"; break;
            default:
                if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); o += b; }
                else o += static_cast<char>(c);
        }
    }
    return o + "\"";
}

std::string jnum(double v) {
    if (std::isnan(v)) return "\"NaN\"";
    if (std::isinf(v)) return v > 0 ? "\"Infinity\"" : "\"-Infinity\"";
    char b[64];
    std::snprintf(b, sizeof b, "%.9g", v);
    return b;
}

// The Skia context, with each drawing call logged in the corpus' draw-log vocabulary
// (draw_log:commands). The log holds the last frame's calls.
class RecordingPaintContext : public rcskia::SkiaPaintContext {
public:
    using rcskia::SkiaPaintContext::SkiaPaintContext;
    std::vector<std::string> log;
    void drawRect(float l, float t, float r, float b) override {
        log.push_back("drawRect");
        if (std::getenv("RC_CONFORMANCE_TRACE")) std::fprintf(stderr, "drawRect %g %g %g %g\n", l, t, r, b);
        SkiaPaintContext::drawRect(l, t, r, b);
    }
    void drawCircle(float x, float y, float rad) override { log.push_back("drawCircle"); SkiaPaintContext::drawCircle(x, y, rad); }
    void drawLine(float a, float b, float c, float d) override { log.push_back("drawLine"); SkiaPaintContext::drawLine(a, b, c, d); }
    void drawOval(float l, float t, float r, float b) override { log.push_back("drawOval"); SkiaPaintContext::drawOval(l, t, r, b); }
    void drawArc(float l, float t, float r, float b, float s0, float sw) override { log.push_back("drawArc"); SkiaPaintContext::drawArc(l, t, r, b, s0, sw); }
    void drawRoundRect(float l, float t, float r, float b, float rx, float ry) override { log.push_back("drawRoundRect"); SkiaPaintContext::drawRoundRect(l, t, r, b, rx, ry); }
    void drawSector(float l, float t, float r, float b, float s0, float sw) override { log.push_back("drawSector"); SkiaPaintContext::drawSector(l, t, r, b, s0, sw); }
    void drawPath(int id, float s0, float e) override { log.push_back("drawPath"); SkiaPaintContext::drawPath(id, s0, e); }
    void drawBitmap(int id, float l, float t, float r, float b) override { log.push_back("drawBitmapScaled"); SkiaPaintContext::drawBitmap(id, l, t, r, b); }
    void drawBitmapInt(int id, int a, int b, int c, int d, int e, int f, int g, int h, int cd) override { log.push_back("drawBitmapScaled"); SkiaPaintContext::drawBitmapInt(id, a, b, c, d, e, f, g, h, cd); }
    void applyPaint(const rccore::PaintBundle& bundle) override { log.push_back("paint"); SkiaPaintContext::applyPaint(bundle); }
    void matrixSave() override { log.push_back("save"); SkiaPaintContext::matrixSave(); }
    void matrixRestore() override { log.push_back("restore"); SkiaPaintContext::matrixRestore(); }
    void matrixScale(float a, float b, float c, float d) override { log.push_back("scale"); SkiaPaintContext::matrixScale(a, b, c, d); }
    void matrixTranslate(float a, float b) override { log.push_back("translate"); SkiaPaintContext::matrixTranslate(a, b); }
    void matrixRotate(float a, float b, float c) override { log.push_back("rotate"); SkiaPaintContext::matrixRotate(a, b, c); }
    void matrixSkew(float a, float b) override { log.push_back("skew"); SkiaPaintContext::matrixSkew(a, b); }
    void clipRect(float l, float t, float r, float b) override { log.push_back("clipRect"); SkiaPaintContext::clipRect(l, t, r, b); }
    void clipPath(int id, int op) override { log.push_back("clipPath"); SkiaPaintContext::clipPath(id, op); }
};

struct Player {
    std::vector<uint8_t> bytes;
    std::unique_ptr<rccore::CoreDocument> doc;
    std::unique_ptr<rccore::RemoteContext> ctx;
    std::unique_ptr<RecordingPaintContext> pc;
    sk_sp<SkSurface> surface;
    int W = 0, H = 0;
    float density = 1;
    int theme = -1;
    double timeMs = 0;
    int64_t clockBase = kBaseEpochMs;
    std::vector<std::pair<std::string, std::string>> actions;

    void build(int w, int h) {
        doc = std::make_unique<rccore::CoreDocument>();
        std::vector<uint8_t> data = bytes;
        rccore::decompressInPlace(data);
        bytes = data;
        rccore::WireBuffer buffer(bytes.data(), bytes.size());
        if (!doc->initFromBuffer(buffer)) throw std::runtime_error("the document does not parse");
        W = w > 0 ? w : doc->getWidth();
        H = h > 0 ? h : doc->getHeight();
        if (W <= 0) W = 400;
        if (H <= 0) H = 400;
        surface = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(W, H));
        ctx = std::make_unique<rccore::RemoteContext>();
        pc = std::make_unique<RecordingPaintContext>(*ctx, surface->getCanvas());
        ctx->setPaintContext(pc.get());
        ctx->setDocument(doc.get());
        ctx->mWidth = static_cast<float>(W);
        ctx->mHeight = static_cast<float>(H);
        ctx->mDensity = density;
        ctx->hostNamedAction = [this](const std::string& name, int, const std::string& value) {
            actions.emplace_back(name, value);
        };
        doc->registerListeners(*ctx);
        doc->setCalendarAtLoadOnly(true);
        doc->setFixedTimeMs(clockBase + static_cast<int64_t>(timeMs));
        doc->resetAnimationClock();
        doc->applyDataOperations(*ctx, theme);
    }

    void frame() {
        doc->setFixedTimeMs(clockBase + static_cast<int64_t>(std::llround(timeMs)));
        surface->getCanvas()->clear(SK_ColorTRANSPARENT);
        pc->log.clear();
        doc->paint(*ctx, theme);
    }

    void resize(int w, int h) {
        W = w; H = h;
        surface = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(W, H));
        pc->setCanvas(surface->getCanvas());
        ctx->mWidth = static_cast<float>(W);
        ctx->mHeight = static_cast<float>(H);
        ctx->loadFloat(rccore::RemoteContext::ID_WINDOW_WIDTH, static_cast<float>(W));
        ctx->loadFloat(rccore::RemoteContext::ID_WINDOW_HEIGHT, static_cast<float>(H));
    }
};

constexpr double kFrameMs = 1000.0 / 60.0;

void setAnim(int a) {
    if (a >= 0) rccore::setLayoutAnimationEnabled(a != 0);
}

void walkOps(const std::vector<std::unique_ptr<rccore::Operation>>& ops, int depth, const rccore::RemoteContext& ctx,
             std::string& out, bool& first) {
    const auto& dims = ctx.getComponentDimensions();
    for (const auto& op : ops) {
        if (!first) out += ",";
        first = false;
        out += "{\"op\":" + std::to_string(op->opcode()) + ",\"name\":" + jstr(op->name()) + ",\"depth\":" + std::to_string(depth);
        int cid = op->getOpComponentId();
        if (cid != -1) {
            out += ",\"id\":" + std::to_string(cid);
            auto it = dims.find(cid);
            if (it != dims.end()) {
                const auto& d = it->second;
                out += ",\"x\":" + jnum(d.x) + ",\"y\":" + jnum(d.y) + ",\"w\":" + jnum(d.w) + ",\"h\":" + jnum(d.h) +
                       ",\"visible\":" + (d.visible ? "true" : "false") +
                       ",\"layoutVisibility\":" + std::to_string(d.layoutVisibility);
            }
        }
        out += "}";
        if (!op->mChildren.empty()) walkOps(op->mChildren, depth + 1, ctx, out, first);
    }
}

rccore::Operation* findOp(const std::vector<std::unique_ptr<rccore::Operation>>& ops, int opcode) {
    for (const auto& op : ops) {
        if (op->opcode() == opcode) return op.get();
        if (auto* f = findOp(op->mChildren, opcode)) return f;
    }
    return nullptr;
}

const rccore::NamedVariable* findNamed(const std::vector<std::unique_ptr<rccore::Operation>>& ops, const std::string& name) {
    for (const auto& op : ops) {
        if (auto* nv = dynamic_cast<const rccore::NamedVariable*>(op.get()); nv && nv->varName == name) return nv;
        if (auto* f = findNamed(op->mChildren, name)) return f;
    }
    return nullptr;
}

void holdParticles(const std::vector<std::unique_ptr<rccore::Operation>>& ops, bool hold) {
    for (const auto& op : ops) {
        if (auto* pc = dynamic_cast<rccore::ParticlesCreateOp*>(op.get())) pc->mHoldSeed = hold;
        holdParticles(op->mChildren, hold);
    }
}

std::string handle(Player& p, const std::string& line) {
    std::istringstream in(line);
    std::string cmd;
    in >> cmd;
    if (cmd == "font") {
        std::string path;
        in >> path;
        return rcskia::SkiaPaintContext::forceTypefaceFromFile(path.c_str()) ? "{\"ok\":true}" : "{\"error\":\"the font does not load\"}";
    }
    if (cmd == "open") {
        int w, h;
        float density;
        std::string b64;
        in >> w >> h >> density >> b64;
        p.bytes = b64decode(b64);
        p.density = density > 0 ? density : 1;
        p.theme = -1;
        p.timeMs = 0;
        p.clockBase = kBaseEpochMs;
        p.actions.clear();
        rccore::setLayoutAnimationEnabled(true);
        p.build(w, h);
        return "{\"ok\":true,\"width\":" + std::to_string(p.W) + ",\"height\":" + std::to_string(p.H) + "}";
    }
    if (!p.doc) return "{\"error\":\"no document\"}";
    if (cmd == "paint") {
        int frames, anim;
        std::string secs;
        in >> frames >> anim >> secs;
        setAnim(anim);
        if (secs != "nan") p.timeMs = std::atof(secs.c_str()) * 1000.0;
        for (int f = 0; f < frames; f++) {
            if (f > 0) p.timeMs += kFrameMs;
            p.frame();
        }
        return "{\"ok\":true}";
    }
    if (cmd == "resize") {
        int w, h, frames, anim;
        in >> w >> h >> frames >> anim;
        setAnim(anim);
        p.resize(w, h);
        for (int f = 0; f < frames; f++) {
            if (f > 0) p.timeMs += kFrameMs;
            p.frame();
        }
        return "{\"ok\":true}";
    }
    if (cmd == "time") {
        double v;
        in >> v;
        p.timeMs = v * 1000.0;
        p.frame();
        return "{\"ok\":true}";
    }
    if (cmd == "frame") {
        // A frame of a sequence. Particle systems are seeded by the first and stepped by the
        // rest: the corpus records a sequence's particles as simulation steps.
        double ms;
        int n;
        in >> ms >> n;
        p.timeMs = ms;
        rccore::setLayoutAnimationEnabled(true);
        holdParticles(p.doc->getOperations(), n > 0);
        p.frame();
        return "{\"ok\":true}";
    }
    if (cmd == "advance") {
        double ms;
        in >> ms;
        p.timeMs += ms;
        p.frame();
        p.frame();
        return "{\"ok\":true}";
    }
    if (cmd == "theme") {
        in >> p.theme;
        p.frame();
        return "{\"ok\":true}";
    }
    if (cmd == "clock") {
        long long epoch;
        in >> epoch;
        p.clockBase = epoch - static_cast<int64_t>(p.timeMs);
        p.build(p.W, p.H);
        p.frame();
        p.frame();
        return "{\"ok\":true}";
    }
    if (cmd == "gesture") {
        std::string kind;
        float x, y, dx, dy;
        int repaint;
        in >> kind >> x >> y >> dx >> dy >> repaint;
        bool handled = false;
        if (kind == "click" || kind == "longPress" || kind == "doubleClick") handled = p.doc->onClick(*p.ctx, x, y);
        else if (kind == "touch_down") { p.doc->touchDown(*p.ctx, x, y); handled = true; }
        else if (kind == "touch_drag") { p.doc->touchDrag(*p.ctx, x, y); handled = true; }
        else if (kind == "touch_up") { p.doc->touchUp(*p.ctx, x, y, dx, dy); handled = true; }
        else return "{\"error\":\"unknown gesture " + kind + "\"}";
        if (repaint) { p.frame(); p.frame(); }
        return std::string("{\"handled\":") + (handled ? "true" : "false") + "}";
    }
    if (cmd == "ops") {
        std::string out = "{\"ops\":[";
        bool first = true;
        walkOps(p.doc->getOperations(), 0, *p.ctx, out, first);
        return out + "]}";
    }
    if (cmd == "named") {
        std::string name;
        std::getline(in >> std::ws, name);
        auto* nv = findNamed(p.doc->getOperations(), name);
        if (!nv) return "{\"error\":" + jstr("no variable named \"" + name + "\"") + "}";
        return "{\"id\":" + std::to_string(nv->varId) + ",\"type\":" + std::to_string(nv->varType) + "}";
    }
    if (cmd == "value") {
        std::string kind;
        int id;
        in >> kind >> id;
        const auto& c = *p.ctx;
        if (kind == "float") return "{\"value\":" + jnum(c.getFloat(id)) + "}";
        if (kind == "int") return "{\"value\":" + std::to_string(c.getInteger(id)) + "}";
        if (kind == "color") return "{\"value\":" + std::to_string(static_cast<uint32_t>(c.getColor(id))) + "}";
        if (kind == "text") return "{\"value\":" + jstr(c.getText(id)) + "}";
        const std::vector<float>* v = nullptr;
        if (kind == "matrix") v = c.getObjectMatrix(id);
        else if (kind == "list" || kind == "data") v = c.getFloatList(id);
        if (!v) return "{\"value\":null}";
        std::string out = "{\"value\":[";
        for (size_t i = 0; i < v->size(); i++) out += (i ? "," : "") + jnum((*v)[i]);
        return out + "]}";
    }
    if (cmd == "particles") {
        auto* op = dynamic_cast<rccore::ParticlesCreateOp*>(findOp(p.doc->getOperations(), 161));
        if (!op) return "{\"error\":\"no particle system in the document\"}";
        std::string out = "{\"value\":[";
        const auto& parts = op->getParticles();
        for (size_t i = 0; i < parts.size(); i++) {
            out += i ? ",[" : "[";
            for (size_t j = 0; j < parts[i].size(); j++) out += (j ? "," : "") + jnum(parts[i][j]);
            out += "]";
        }
        return out + "]}";
    }
    if (cmd == "drawlog") {
        std::string out = "{\"value\":[";
        for (size_t i = 0; i < p.pc->log.size(); i++) out += (i ? "," : "") + jstr(p.pc->log[i]);
        return out + "]}";
    }
    if (cmd == "actions") {
        std::string out = "{\"value\":[";
        for (size_t i = 0; i < p.actions.size(); i++)
            out += (i ? "," : "") + std::string("{\"name\":") + jstr(p.actions[i].first) + ",\"value\":" + jstr(p.actions[i].second) + "}";
        return out + "]}";
    }
    if (cmd == "raster") {
        SkImageInfo info = SkImageInfo::Make(p.W, p.H, kRGBA_8888_SkColorType, kUnpremul_SkAlphaType);
        std::vector<uint8_t> px(static_cast<size_t>(p.W) * p.H * 4);
        if (!p.surface->readPixels(info, px.data(), p.W * 4, 0, 0)) return "{\"error\":\"readPixels failed\"}";
        return "{\"width\":" + std::to_string(p.W) + ",\"height\":" + std::to_string(p.H) + ",\"rgba\":\"" + b64encode(px.data(), px.size()) + "\"}";
    }
    return "{\"error\":" + jstr("unknown request " + cmd) + "}";
}

}  // namespace

int main() {
    setenv("TZ", "UTC", 1);
    tzset();
    std::ios::sync_with_stdio(false);
    Player p;
    std::string line;
    while (std::getline(std::cin, line)) {
        std::string reply;
        try {
            reply = handle(p, line);
        } catch (const std::exception& e) {
            reply = "{\"error\":" + jstr(e.what()) + "}";
        } catch (...) {
            reply = "{\"error\":\"crash\"}";
        }
        std::cout << reply << "\n";
        std::cout.flush();
    }
    return 0;
}
