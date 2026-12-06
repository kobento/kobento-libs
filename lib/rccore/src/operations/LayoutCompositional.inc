// ═════════════════════════════════════════════════════════════════════════════════════════
// COMPOSITIONAL_MEASURE — measure policy 5, androidx's default (LayoutManager.
// DEFAULT_MEASURE_TYPE) since "Make COMPOSITIONAL_MEASURE the default".
//
// A port of layout/managers/policies/CompositionalMeasurePolicy.java and
// CompositionalLinearMeasure.java, with the containers' measureInnerCompositional /
// placeChildrenCompositional / computeInnerIntrinsicCompositional overrides (BoxLayout,
// RowLayout, ColumnLayout, Collapsible*, FlowLayout, FitBoxLayout, CoreText/TextLayout,
// StateLayout). Each modifier wraps the inner measurement in declaration order; the chain is
// evaluated in two passes (constraints forward, sizes and coordinator frames backward), and
// the containers place their children during measure, as the reference does.
//
// Included by LayoutOperations.cpp (it uses that file's static helpers). The engine is picked
// per document by its measure version (FEATURE_MEASURE_VERSION, absent = 5): documents that
// declare 4 or below keep the earlier measure (measureLayoutManager / layoutManager).
// ═════════════════════════════════════════════════════════════════════════════════════════

static constexpr float kCmMax = std::numeric_limits<float>::max();
// CompositionalMeasurePolicy.UNBOUNDED_THRESHOLD: a max above it is Constraints.Infinity.
static constexpr float kCmUnbounded = kCmMax * 0.5f;

// CompositionalMeasurePolicy.isUnbounded
static bool cmIsUnbounded(float maxBound) { return maxBound >= kCmUnbounded; }
// CompositionalMeasurePolicy.sanitizeNonNegative
static float cmSanitize(float v) { return (v > 0.0f && v <= kCmMax) ? v : 0.0f; }
// CompositionalMeasurePolicy.clampAxis
static float cmClampAxis(float lo, float hi, float value) {
    float v = value > lo ? value : lo;
    if (!cmIsUnbounded(hi)) return v > hi ? hi : v;
    return v <= kCmMax ? v : lo;
}
// CompositionalMeasurePolicy.clampFillFraction: [0, 1], a plain NaN is 1.
static float cmClampFill(float v) { return v < 1.0f ? (v > 0.0f ? v : 0.0f) : 1.0f; }

// CompositionalMeasurePolicy.shrinkAxis
static void cmShrinkAxis(float out[2], float lo, float hi, float delta) {
    float d = delta > 0.0f ? delta : 0.0f;
    float mn = lo - d;
    mn = mn > 0.0f ? mn : 0.0f;
    if (cmIsUnbounded(hi)) {
        out[0] = mn;
        out[1] = kCmMax;
    } else {
        float mx = hi - d;
        mx = mx > 0.0f ? mx : 0.0f;
        out[0] = mn < mx ? mn : mx;
        out[1] = mx;
    }
}

// CompositionalMeasurePolicy.applyAxisConstraint
static void cmApplyAxisConstraint(float out[2], float lo, float hi, float cMin, float cMax,
                                  bool required) {
    bool hasMin = cMin >= 0.0f && cMin <= kCmMax;
    bool hasMax = cMax >= 0.0f && !cmIsUnbounded(cMax);
    if (required) {
        if (hasMin && hasMax) {
            float effHi = std::max(0.0f, cMax);
            out[0] = std::min(std::max(0.0f, cMin), effHi);
            out[1] = effHi;
        } else if (hasMin) {
            float effLo = std::max(0.0f, cMin);
            out[0] = effLo;
            out[1] = cmIsUnbounded(hi) ? kCmMax : std::max(effLo, hi);
        } else if (hasMax) {
            float effHi = std::max(0.0f, cMax);
            out[0] = std::min(lo, effHi);
            out[1] = effHi;
        } else {
            out[0] = lo;
            out[1] = hi;
        }
    } else {
        float effLo = hasMin ? cmClampAxis(lo, hi, cMin) : lo;
        float effHi = hasMax ? std::max(effLo, cmClampAxis(lo, hi, cMax)) : hi;
        out[0] = effLo;
        out[1] = effHi;
    }
}

// ── Modifier values, resolved to pixels ──────────────────────────────────────────────────

struct CmPad { float l = 0, t = 0, r = 0, b = 0; };
// PaddingModifierOperation.getLeft/Top/Right/Bottom: sanitized, in pixels.
static CmPad cmPadding(const Operation* op) {
    auto* p = static_cast<const ModifierPadding*>(op);
    return {cmSanitize(p->oLeft * gDpScale), cmSanitize(p->oTop * gDpScale),
            cmSanitize(p->oRight * gDpScale), cmSanitize(p->oBottom * gDpScale)};
}

static DimType cmDimType(const Operation* op) {
    return static_cast<DimType>(op->opcode() == 16 ? static_cast<const ModifierWidth*>(op)->type
                                                   : static_cast<const ModifierHeight*>(op)->type);
}
// DimensionModifierOperation.getValue: an exact size in pixels; a fill fraction or a weight
// (resolved when a variable, as the compositional updateVariables does), NaN for none.
static float cmDimValue(const Operation* op, RemoteContext& ctx) {
    DimType t = cmDimType(op);
    float raw = op->opcode() == 16 ? static_cast<const ModifierWidth*>(op)->width
                                   : static_cast<const ModifierHeight*>(op)->height;
    if (t == DimType::EXACT || t == DimType::EXACT_DP) return resolveVar(raw, ctx) * dimScale(t);
    if (Utils::isVariable(raw)) return ctx.getFloat(Utils::idFromNan(raw));
    return raw;
}
static bool cmIsExact(const Operation* dim) {
    if (!dim) return false;
    DimType t = cmDimType(dim);
    return t == DimType::EXACT || t == DimType::EXACT_DP;
}

// WidthIn / HeightIn / DimensionConstraints (DimensionInModifierOperation): the axis, whether
// it is a required* constraint, and min / max in pixels (-1 for none).
struct CmDimIn { bool w = false, h = false, required = false; float mn = -1, mx = -1; };
static bool cmDimIn(const Operation* op, RemoteContext& ctx, CmDimIn& d) {
    switch (op->opcode()) {
        case 231: {
            auto* m = static_cast<const ModifierWidthIn*>(op);
            d.w = true; d.mn = dimInScale(m->oMin); d.mx = dimInScale(m->oMax);
            return true;
        }
        case 232: {
            auto* m = static_cast<const ModifierHeightIn*>(op);
            d.h = true; d.mn = dimInScale(m->oMin); d.mx = dimInScale(m->oMax);
            return true;
        }
        case 243: {
            auto* m = static_cast<const ModifierDimensionConstraints*>(op);
            int t = m->constraintType;
            d.w = t == ModifierDimensionConstraints::HORIZONTAL
                  || t == ModifierDimensionConstraints::REQUIRED_HORIZONTAL;
            d.h = !d.w;
            d.required = t == ModifierDimensionConstraints::REQUIRED_HORIZONTAL
                         || t == ModifierDimensionConstraints::REQUIRED_VERTICAL;
            d.mn = dimInScale(resolveVar(m->minVal, ctx));
            d.mx = dimInScale(resolveVar(m->maxVal, ctx));
            return true;
        }
        default:
            return false;
    }
}

// OffsetModifierOperation.getResolvedX / getResolvedY.
static void cmOffset(const Operation* op, RemoteContext& ctx, float& ox, float& oy) {
    auto* mo = static_cast<const ModifierOffset*>(op);
    auto res = [&](float v) { return std::isnan(v) ? ctx.getFloat(Utils::idFromNan(v)) : v; };
    ox = res(mo->x) * gDpScale;
    oy = res(mo->y) * gDpScale;
}

// ComponentModifiers.getContentLiveOrigin: the content origin plus every offset.
static void cmContentLiveOrigin(const LayoutState& ls, RemoteContext& ctx, float& ox, float& oy) {
    ox = ls.contentOX;
    oy = ls.contentOY;
    for (auto* op : ls.mods) {
        if (op->opcode() != 221) continue;
        float dx, dy;
        cmOffset(op, ctx, dx, dy);
        ox += dx;
        oy += dy;
    }
}

static int cmChildCount(const LayoutState& ls) { return (int) ls.layoutChildren.size(); }

// Component.getMeasureVisibility: the visibility the component's modifier schedules (or the
// one it keeps while a BEFORE exit holds its place), without any override.
static int cmScheduledVisibility(Operation* op, RemoteContext& ctx);
static int cmHeldVisibility(Operation* op, RemoteContext& ctx, int scheduled);
static int cmMeasureVisibility(Operation* op, RemoteContext& ctx, MeasurePass& measure) {
    (void) measure;
    auto& ls = getLS(ctx, op);
    inflateLayout(op, ls);
    if (ls.visibilityId < 0) return VIS_VISIBLE;
    return cmHeldVisibility(op, ctx, cmScheduledVisibility(op, ctx));
}
// The base visibility of a component the measure itself sets (no StateLayout carry-over).
static int cmOwnVisibility(Operation* op, RemoteContext& ctx, MeasurePass& measure) {
    auto& ls = getLS(ctx, op);
    inflateLayout(op, ls);
    if (ls.visibilityId < 0) return VIS_VISIBLE;
    return cmMeasureVisibility(op, ctx, measure);
}

static bool cmIsText(const Operation* op) { return op->opcode() == 208 || op->opcode() == 239; }

// The text's last measured size (CoreText / TextLayout mTextW, mTextH): what
// minIntrinsicWidth / minIntrinsicHeight return. Kept across passes, as the fields are.
static std::pair<float, float>& cmTextSize(RemoteContext& ctx, Operation* op) {
    return cacheFor(ctx).textSize[op];
}

// ── Intrinsics ────────────────────────────────────────────────────────────────────────────

static float cmComputeIntrinsic(Operation* op, PaintContext* pc, RemoteContext& ctx,
                                MeasurePass& measure, bool horizontal, bool isMax,
                                float crossAvailable);

// LayoutComponent.computeModifierDefinedWidth / Height (isMin), compositional: the paddings
// before the first size modifier on the axis, plus its exact value (a fill: 0 when isMin).
static float cmModifierDefined(LayoutState& ls, RemoteContext& ctx, bool horizontal, bool isMin) {
    float s = 0.0f, w = 0.0f;
    for (auto* op : ls.mods) {
        if (op->opcode() == (horizontal ? 16 : 67)) {
            DimType t = cmDimType(op);
            if (t == DimType::EXACT || t == DimType::EXACT_DP) {
                w = cmDimValue(op, ctx);
            } else if (t == DimType::FILL
                       || t == (horizontal ? DimType::FILL_PARENT_MAX_WIDTH
                                           : DimType::FILL_PARENT_MAX_HEIGHT)) {
                w = isMin ? 0.0f : kCmMax;
            }
            break;
        }
        if (op->opcode() == 58) {
            CmPad p = cmPadding(op);
            s += horizontal ? p.l + p.r : p.t + p.b;
        }
    }
    return s + w;
}

// CollapsiblePriority.getPriority: the child's first priority modifier for the orientation,
// else Float.MAX_VALUE.
static float cmCollapsePriority(Operation* child, RemoteContext& ctx, int orientation) {
    auto& cls = getLS(ctx, child);
    inflateLayout(child, cls);
    for (auto* op : cls.mods) {
        if (op->opcode() != 235) continue;
        auto* cp = static_cast<ModifierCollapsiblePriority*>(op);
        if (cp->orientation == orientation) return cp->priority;
    }
    return std::numeric_limits<float>::max();
}

// Component.minIntrinsicWidth / minIntrinsicHeight with the compositional overrides
// (LayoutManager, RowLayout, ColumnLayout, Collapsible*, CoreText / TextLayout): the size the
// modifiers define, an exact size alone, else at least the children's (summed along a row's
// or column's axis, the one that stays last for a collapsible).
static float cmMinIntrinsic(Operation* op, RemoteContext& ctx, bool horizontal) {
    if (cmIsText(op)) {
        auto& ts = cmTextSize(ctx, op);
        return horizontal ? ts.first : ts.second;
    }
    auto& ls = getLS(ctx, op);
    inflateLayout(op, ls);
    float base = cmModifierDefined(ls, ctx, horizontal, true);
    bool exact = cmIsExact(horizontal ? ls.firstWidthMod : ls.firstHeightMod);
    int oc = op->opcode();
    if (oc == 230 || oc == 233) {
        // CollapsibleRow/ColumnLayout.minIntrinsic*: plus CollapsiblePriority.findLastStanding.
        if (exact) return base;
        int orientation = oc == 230 ? 0 : 1;
        Operation* best = nullptr;
        float maxP = 0.0f;
        for (auto* c : ls.layoutChildren) {
            float p = cmCollapsePriority(c, ctx, orientation);
            if (!best || p > maxP) { best = c; maxP = p; }
        }
        return base + (best ? cmMinIntrinsic(best, ctx, horizontal) : 0.0f);
    }
    if (exact) return base;
    bool sum = horizontal ? (oc == 203 || oc == 240) : (oc == 204);
    float agg = 0.0f;
    for (auto* c : ls.layoutChildren) {
        float v = cmMinIntrinsic(c, ctx, horizontal);
        agg = sum ? agg + v : std::max(agg, v);
    }
    return std::max(base, agg);
}

// Linear containers: their orientation, main / cross positioning and resolved spacedBy.
struct CmLinear { bool horizontal = true; int mainPos = 0, crossPos = 0; float spacedBy = 0; };
static bool cmLinearOf(Operation* op, RemoteContext& ctx, CmLinear& l) {
    switch (op->opcode()) {
        case 203: { auto* r = static_cast<LayoutRow*>(op);
            l = {true, r->horizontal, r->vertical, r->oSpacedBy}; break; }
        case 240: { auto* r = static_cast<LayoutFlow*>(op);
            l = {true, r->horizontal, r->vertical, r->oSpacedBy}; break; }
        case 230: { auto* r = static_cast<CollapsibleRowLayout*>(op);
            l = {true, r->horizontal, r->vertical, resolveVar(r->spacedBy, ctx)}; break; }
        case 204: { auto* c = static_cast<LayoutColumn*>(op);
            l = {false, c->vertical, c->horizontal, c->oSpacedBy}; break; }
        case 233: { auto* c = static_cast<CollapsibleColumnLayout*>(op);
            l = {false, c->vertical, c->horizontal, resolveVar(c->spacedBy, ctx)}; break; }
        default: return false;
    }
    // CompositionalLinearMeasure.resolveSpacedBy: sanitized.
    l.spacedBy = cmSanitize(l.spacedBy);
    return true;
}

// CompositionalLinearMeasure.isSpaceArrangement
static bool cmIsSpaceArrangement(int pos) {
    return pos == POS_SPACE_BETWEEN || pos == POS_SPACE_EVENLY || pos == POS_SPACE_AROUND;
}
// CompositionalLinearMeasure.effectiveMeasureSpacing: none under SPACE_*, in pixels.
static float cmEffectiveSpacing(int mainPos, float rawSpacedBy) {
    if (cmIsSpaceArrangement(mainPos) || !(rawSpacedBy > 0.0f)) return 0.0f;
    float sp = rawSpacedBy * gDpScale;
    return sp <= kCmMax ? sp : 0.0f;
}

// CompositionalLinearMeasure.getMainWeight: the child's weight on the main axis, else 0.
static float cmMainWeight(Operation* c, RemoteContext& ctx, bool horizontal) {
    auto& cls = getLS(ctx, c);
    inflateLayout(c, cls);
    Operation* dim = horizontal ? cls.firstWidthMod : cls.firstHeightMod;
    if (dim && cmDimType(dim) == DimType::WEIGHT) return cmSanitize(cmDimValue(dim, ctx));
    return 0.0f;
}

static bool cmIsGoneVis(Operation* c, RemoteContext& ctx, MeasurePass& measure) {
    return visIsGone(cmMeasureVisibility(c, ctx, measure));
}

// CompositionalLinearMeasure.computeLinearIntrinsic (IntrinsicMeasureBlocks.kt).
static float cmLinearIntrinsic(const CmLinear& lin, const std::vector<Operation*>& children,
                               PaintContext* pc, RemoteContext& ctx, MeasurePass& measure,
                               bool queryHoriz, bool isMax, float crossAvailable) {
    float sp = cmEffectiveSpacing(lin.mainPos, lin.spacedBy);
    if (lin.horizontal == queryHoriz) {
        float fixedMain = 0.0f, weightUnitSpace = 0.0f, totalWeight = 0.0f;
        int activeCount = 0;
        for (auto* c : children) {
            if (cmIsGoneVis(c, ctx, measure)) continue;
            activeCount++;
            float wt = cmMainWeight(c, ctx, lin.horizontal);
            float childMain = cmComputeIntrinsic(c, pc, ctx, measure, queryHoriz, isMax, crossAvailable);
            if (wt > 0.0f) {
                totalWeight += wt;
                weightUnitSpace = std::max(weightUnitSpace, childMain / wt);
            } else {
                fixedMain += childMain;
            }
        }
        float gaps = activeCount > 1 ? sp * (activeCount - 1) : 0.0f;
        return fixedMain + weightUnitSpace * totalWeight + gaps;
    }
    float fixedMain = 0.0f, maxCross = 0.0f, totalWeight = 0.0f;
    int fixedActiveCount = 0, weightedCount = 0;
    for (auto* c : children) {
        if (cmIsGoneVis(c, ctx, measure)) continue;
        float wt = cmMainWeight(c, ctx, lin.horizontal);
        if (wt > 0.0f) { totalWeight += wt; weightedCount++; continue; }
        float childMain = cmComputeIntrinsic(c, pc, ctx, measure, lin.horizontal, isMax, kCmMax);
        fixedMain += childMain;
        fixedActiveCount++;
        float childCross = cmComputeIntrinsic(c, pc, ctx, measure, queryHoriz, isMax, childMain);
        maxCross = std::max(maxCross, childCross);
    }
    if (weightedCount > 0) {
        int totalActive = fixedActiveCount + weightedCount;
        float gaps = totalActive > 1 ? sp * (totalActive - 1) : 0.0f;
        bool unbounded = cmIsUnbounded(crossAvailable);
        float remForWeights = unbounded ? kCmMax : std::max(0.0f, crossAvailable - fixedMain - gaps);
        for (auto* c : children) {
            if (cmIsGoneVis(c, ctx, measure)) continue;
            float wt = cmMainWeight(c, ctx, lin.horizontal);
            if (wt <= 0.0f) continue;
            float alloc = unbounded ? kCmMax : (totalWeight > 0.0f ? (wt * remForWeights) / totalWeight : 0.0f);
            maxCross = std::max(maxCross, cmComputeIntrinsic(c, pc, ctx, measure, queryHoriz, isMax, alloc));
        }
    }
    return maxCross;
}

static void measureTextContentEx(Operation* op, PaintContext* pc, RemoteContext& ctx, LayoutState& ls,
                                 float contentMaxW, float contentMaxH, float& outW, float& outH,
                                 float* maxWordW);

// computeInnerIntrinsicCompositional of each container.
static float cmInnerIntrinsic(Operation* op, PaintContext* pc, RemoteContext& ctx, MeasurePass& measure,
                              bool horizontal, bool isMax, float crossAvailable) {
    auto& ls = getLS(ctx, op);
    inflateLayout(op, ls);
    CmLinear lin;
    if (cmLinearOf(op, ctx, lin)) {
        // RowLayout / ColumnLayout (and the collapsibles and FlowLayout, which extend them).
        return cmLinearIntrinsic(lin, ls.layoutChildren, pc, ctx, measure, horizontal, isMax, crossAvailable);
    }
    if (cmIsText(op)) {
        // CoreText / TextLayout.computeInnerIntrinsicCompositional: the widest word for a
        // wrapping text's min width, else the text laid out with the cross axis as the bound.
        // (The measure's own records — unwrapped width, ascent, autosize — are kept.)
        float savedTextW = ls.lastTextW, savedAscent = ls.textAscent, savedAuto = ls.autoFontSize;
        int maxLines = op->opcode() == 208 ? static_cast<LayoutText*>(op)->maxLines
                                           : static_cast<CoreTextOp*>(op)->maxLines;
        if (maxLines <= 0) maxLines = INT32_MAX;
        float w = 0, h = 0, word = 0;
        if (horizontal && !isMax && maxLines > 1 && op->opcode() == 239) {
            measureTextContentEx(op, pc, ctx, ls, kCmMax, kCmMax, w, h, &word);
            ls.lastTextW = savedTextW; ls.textAscent = savedAscent; ls.autoFontSize = savedAuto;
            return cmSanitize(word);
        }
        float maxW = horizontal ? kCmMax : crossAvailable;
        float maxH = horizontal ? crossAvailable : kCmMax;
        measureTextContentEx(op, pc, ctx, ls, maxW, maxH, w, h, nullptr);
        ls.lastTextW = savedTextW; ls.textAscent = savedAscent; ls.autoFontSize = savedAuto;
        return cmSanitize(horizontal ? w : h);
    }
    if (op->opcode() == 234) {
        // ImageLayout.computeInnerIntrinsicCompositional: the bitmap's size.
        auto* d = ctx.getBitmapDim(static_cast<LayoutImage*>(op)->imageId);
        return d ? (horizontal ? (float) d->width : (float) d->height) : 0.0f;
    }
    if (op->opcode() == 217) {
        // StateLayout: the current state's.
        if (ls.layoutChildren.empty()) return 0.0f;
        auto* sl = static_cast<StateLayout*>(op);
        int idx = sl->currentIndex;
        if (idx < 0 || idx >= (int) ls.layoutChildren.size()) idx = 0;
        return cmComputeIntrinsic(ls.layoutChildren[idx], pc, ctx, measure, horizontal, isMax, crossAvailable);
    }
    // LayoutManager.computeInnerIntrinsicCompositional: the largest child's.
    float mx = 0.0f;
    for (auto* c : ls.layoutChildren)
        mx = std::max(mx, cmComputeIntrinsic(c, pc, ctx, measure, horizontal, isMax, crossAvailable));
    return mx;
}

// CompositionalMeasurePolicy.evalIntrinsicChain
static float cmEvalIntrinsicChain(Operation* op, PaintContext* pc, RemoteContext& ctx, MeasurePass& measure,
                                  const std::vector<Operation*>& list, size_t index, bool horizontal,
                                  bool isMax, float crossAvailable) {
    if (index >= list.size())
        return cmSanitize(cmInnerIntrinsic(op, pc, ctx, measure, horizontal, isMax, crossAvailable));
    Operation* mod = list[index];
    int oc = mod->opcode();
    if (oc == 58) {
        CmPad p = cmPadding(mod);
        float padMain = horizontal ? p.l + p.r : p.t + p.b;
        float padCross = horizontal ? p.t + p.b : p.l + p.r;
        float nextCross = cmIsUnbounded(crossAvailable) ? kCmMax : std::max(0.0f, crossAvailable - padCross);
        return cmEvalIntrinsicChain(op, pc, ctx, measure, list, index + 1, horizontal, isMax, nextCross) + padMain;
    }
    if (oc == 16 || oc == 67) {
        bool opHoriz = oc == 16;
        DimType type = cmDimType(mod);
        if (opHoriz == horizontal) {
            if (type == DimType::EXACT || type == DimType::EXACT_DP) return cmSanitize(cmDimValue(mod, ctx));
            if (type == DimType::INTRINSIC_MIN || type == DimType::INTRINSIC_MAX)
                return cmEvalIntrinsicChain(op, pc, ctx, measure, list, index + 1, horizontal,
                                            type == DimType::INTRINSIC_MAX, crossAvailable);
            return cmEvalIntrinsicChain(op, pc, ctx, measure, list, index + 1, horizontal, isMax, crossAvailable);
        }
        float nextCross = crossAvailable;
        if (type == DimType::EXACT || type == DimType::EXACT_DP) {
            float fixedCross = cmSanitize(cmDimValue(mod, ctx));
            nextCross = cmIsUnbounded(crossAvailable) ? fixedCross : std::min(crossAvailable, fixedCross);
        }
        return cmEvalIntrinsicChain(op, pc, ctx, measure, list, index + 1, horizontal, isMax, nextCross);
    }
    CmDimIn d;
    if (cmDimIn(mod, ctx, d)) {
        bool hasMin = d.mn >= 0.0f && d.mn <= kCmMax;
        bool hasMax = d.mx >= 0.0f && !cmIsUnbounded(d.mx);
        bool sameAxis = (horizontal && d.w) || (!horizontal && d.h);
        if (sameAxis) {
            float inner = cmEvalIntrinsicChain(op, pc, ctx, measure, list, index + 1, horizontal, isMax, crossAvailable);
            float res = hasMin ? std::max(inner, d.mn) : inner;
            if (hasMax) res = std::min(res, hasMin ? std::max(d.mn, d.mx) : d.mx);
            return cmSanitize(res);
        }
        float nextCross = crossAvailable;
        if (hasMax) {
            nextCross = d.required || cmIsUnbounded(nextCross) ? std::max(0.0f, d.mx)
                                                               : std::min(nextCross, std::max(0.0f, d.mx));
        }
        return cmEvalIntrinsicChain(op, pc, ctx, measure, list, index + 1, horizontal, isMax, nextCross);
    }
    return cmEvalIntrinsicChain(op, pc, ctx, measure, list, index + 1, horizontal, isMax, crossAvailable);
}

// CompositionalMeasurePolicy.computeIntrinsic
static float cmComputeIntrinsic(Operation* op, PaintContext* pc, RemoteContext& ctx,
                                MeasurePass& measure, bool horizontal, bool isMax,
                                float crossAvailable) {
    if (cmIsGoneVis(op, ctx, measure)) return 0.0f;
    auto& ls = getLS(ctx, op);
    inflateLayout(op, ls);
    return cmEvalIntrinsicChain(op, pc, ctx, measure, ls.mods, 0, horizontal, isMax, crossAvailable);
}

// ── The modifier chain ────────────────────────────────────────────────────────────────────

static float gViewportW = -1.0f, gViewportH = -1.0f;   // RemoteContext.mViewportWidth / Height

static void cmMeasureInner(Operation* op, PaintContext* pc, RemoteContext& ctx, float minW, float maxW,
                           float minH, float maxH, MeasurePass& measure, float& outW, float& outH);
static void cmPlaceChildren(Operation* op, PaintContext* pc, RemoteContext& ctx, MeasurePass& measure,
                            float innerW, float innerH);

// ComponentModifiers.setLayoutFrame / shiftLayoutFramesAfter
static void cmSetFrame(LayoutState& ls, size_t i, float ox, float oy, float w, float h) {
    ls.frames[i * 4] = ox; ls.frames[i * 4 + 1] = oy; ls.frames[i * 4 + 2] = w; ls.frames[i * 4 + 3] = h;
}
static void cmShiftFramesAfter(LayoutState& ls, size_t index, float dx, float dy) {
    if (dx == 0.0f && dy == 0.0f) return;
    for (size_t j = index + 1; j < ls.mods.size(); j++) {
        ls.frames[j * 4] += dx;
        ls.frames[j * 4 + 1] += dy;
    }
}

// CompositionalMeasurePolicy.ChainState
struct CmChain {
    float w = 0, h = 0, contentW = 0, contentH = 0, contentOX = 0, contentOY = 0;
    float preMinW = 0, preMaxW = kCmMax, preMinH = 0, preMaxH = kCmMax;
    float accumPadW = 0, accumPadH = 0;
};

// CompositionalMeasurePolicy.narrowPreW / narrowPreH
static void cmNarrowPre(float& preMin, float& preMax, float accumPad, float lo, float hi) {
    float outerLo = cmClampAxis(preMin, preMax, lo + accumPad);
    float outerHi = cmIsUnbounded(hi) ? preMax : cmClampAxis(preMin, preMax, hi + accumPad);
    preMin = outerLo;
    preMax = std::max(outerLo, outerHi);
}

// CompositionalMeasurePolicy.clampAndCenterFrame: Compose's Placeable coercion and
// apparentToRealOffset centring.
static void cmClampAndCenterFrame(LayoutState& ls, CmChain& out, size_t index, float minW, float maxW,
                                  float minH, float maxH) {
    float visW = cmClampAxis(minW, maxW, out.w);
    float visH = cmClampAxis(minH, maxH, out.h);
    float ox = (visW - out.w) * 0.5f;
    float oy = (visH - out.h) * 0.5f;
    cmSetFrame(ls, index, 0.0f, 0.0f, visW, visH);
    if (ox != 0.0f || oy != 0.0f) {
        cmShiftFramesAfter(ls, index, ox, oy);
        out.contentOX += ox;
        out.contentOY += oy;
    }
    out.w = visW;
    out.h = visH;
}

enum : uint8_t { CM_KIND_PASS = 0, CM_KIND_PADDING = 1, CM_KIND_DIMENSION = 2, CM_KIND_SCROLL = 3 };

// CompositionalMeasurePolicy.evalChain: a forward pass narrows the constraints modifier by
// modifier (recording what each received), the content is measured once under the final
// constraints, and a backward pass applies each modifier's size coercion and frame from the
// innermost out, as a recursive evaluation unwinds.
static void cmEvalChain(Operation* op, LayoutState& ls, PaintContext* pc, RemoteContext& ctx,
                        MeasurePass& measure, ComponentMeasure& self, CmChain& out,
                        float minW, float maxW, float minH, float maxH, float vpW, float vpH) {
    const auto& list = ls.mods;
    size_t n = list.size();
    std::vector<uint8_t> kinds(n, CM_KIND_PASS);
    std::vector<float> inc(n * 8, 0.0f);
    float wb[2], hb[2];

    // ---- forward: narrow constraints ----
    for (size_t i = 0; i < n; i++) {
        size_t b = i * 8;
        inc[b] = minW; inc[b + 1] = maxW; inc[b + 2] = minH; inc[b + 3] = maxH;
        inc[b + 4] = vpW; inc[b + 5] = vpH;
        Operation* mod = list[i];
        int oc = mod->opcode();
        CmDimIn d;
        if (oc == 58) {
            kinds[i] = CM_KIND_PADDING;
            CmPad p = cmPadding(mod);
            cmShrinkAxis(wb, minW, maxW, p.l + p.r);
            cmShrinkAxis(hb, minH, maxH, p.t + p.b);
            minW = wb[0]; maxW = wb[1]; minH = hb[0]; maxH = hb[1];
            vpW = vpW >= 0.0f ? std::max(0.0f, vpW - (p.l + p.r)) : -1.0f;
            vpH = vpH >= 0.0f ? std::max(0.0f, vpH - (p.t + p.b)) : -1.0f;
            out.accumPadW += p.l + p.r;
            out.accumPadH += p.t + p.b;
        } else if (oc == 16 || oc == 67) {
            kinds[i] = CM_KIND_DIMENSION;
            bool horiz = oc == 16;
            float axisMin = horiz ? minW : minH;
            float axisMax = horiz ? maxW : maxH;
            float axisVp = horiz ? vpW : vpH;
            float nextMin = axisMin, nextMax = axisMax;
            DimType type = cmDimType(mod);
            if (type == DimType::EXACT || type == DimType::EXACT_DP) {
                float target = cmClampAxis(axisMin, axisMax, cmDimValue(mod, ctx));
                nextMin = target; nextMax = target;
            } else if (type == DimType::FILL) {
                if (!cmIsUnbounded(axisMax)) {
                    float f = cmClampFill(cmDimValue(mod, ctx));
                    float target = cmClampAxis(axisMin, axisMax, axisMax * f);
                    nextMin = target; nextMax = target;
                }
            } else if (type == (horiz ? DimType::FILL_PARENT_MAX_WIDTH : DimType::FILL_PARENT_MAX_HEIGHT)) {
                float f = cmClampFill(cmDimValue(mod, ctx));
                float basis = axisVp >= 0.0f ? axisVp : (!cmIsUnbounded(axisMax) ? axisMax : -1.0f);
                if (basis >= 0.0f) {
                    float target = cmClampAxis(axisMin, axisMax, basis * f);
                    nextMin = target; nextMax = target;
                }
            } else if (type == DimType::INTRINSIC_MIN || type == DimType::INTRINSIC_MAX) {
                bool isMax = type == DimType::INTRINSIC_MAX;
                float crossMax = horiz ? maxH : maxW;
                float intr = cmEvalIntrinsicChain(op, pc, ctx, measure, list, i + 1, horiz, isMax, crossMax);
                float target = cmClampAxis(axisMin, axisMax, intr);
                nextMin = target; nextMax = target;
            }
            if (horiz) {
                minW = nextMin; maxW = nextMax;
                cmNarrowPre(out.preMinW, out.preMaxW, out.accumPadW, minW, maxW);
            } else {
                minH = nextMin; maxH = nextMax;
                cmNarrowPre(out.preMinH, out.preMaxH, out.accumPadH, minH, maxH);
            }
        } else if (cmDimIn(mod, ctx, d)) {
            kinds[i] = CM_KIND_DIMENSION;
            if (d.w) {
                cmApplyAxisConstraint(wb, minW, maxW, d.mn, d.mx, d.required);
                minW = wb[0]; maxW = wb[1];
                cmNarrowPre(out.preMinW, out.preMaxW, out.accumPadW, minW, maxW);
            }
            if (d.h) {
                cmApplyAxisConstraint(hb, minH, maxH, d.mn, d.mx, d.required);
                minH = hb[0]; maxH = hb[1];
                cmNarrowPre(out.preMinH, out.preMaxH, out.accumPadH, minH, maxH);
            }
        } else if (oc == 226) {
            kinds[i] = CM_KIND_SCROLL;
            bool horiz = static_cast<ModifierScroll*>(mod)->direction != 0;
            inc[b + 6] = gViewportW;
            inc[b + 7] = gViewportH;
            if (horiz) {
                if (!cmIsUnbounded(maxW)) { vpW = maxW; gViewportW = maxW; }
                maxW = kCmMax;
            } else {
                if (!cmIsUnbounded(maxH)) { vpH = maxH; gViewportH = maxH; }
                maxH = kCmMax;
            }
        } else {
            kinds[i] = CM_KIND_PASS;
        }
    }

    // ---- inner content under the final constraints ----
    if (!cmIsUnbounded(maxW) && minW == maxW) self.w = maxW;
    if (!cmIsUnbounded(maxH) && minH == maxH) self.h = maxH;
    float innerW = 0.0f, innerH = 0.0f;
    cmMeasureInner(op, pc, ctx, minW, maxW, minH, maxH, measure, innerW, innerH);
    innerW = std::max(0.0f, innerW);
    innerH = std::max(0.0f, innerH);
    float cw = cmClampAxis(minW, maxW, innerW);
    float ch = cmClampAxis(minH, maxH, innerH);
    out.contentW = cw;
    out.contentH = ch;
    out.contentOX = (cw - innerW) * 0.5f;
    out.contentOY = (ch - innerH) * 0.5f;
    out.w = cw;
    out.h = ch;

    // ---- backward: coerce sizes and bind frames, innermost first ----
    for (size_t k = n; k-- > 0;) {
        size_t b = k * 8;
        float iMinW = inc[b], iMaxW = inc[b + 1], iMinH = inc[b + 2], iMaxH = inc[b + 3];
        switch (kinds[k]) {
            case CM_KIND_PADDING: {
                CmPad p = cmPadding(list[k]);
                float outerW = cmClampAxis(iMinW, iMaxW, out.w + p.l + p.r);
                float outerH = cmClampAxis(iMinH, iMaxH, out.h + p.t + p.b);
                cmSetFrame(ls, k, 0.0f, 0.0f, outerW, outerH);
                cmShiftFramesAfter(ls, k, p.l, p.t);
                out.contentOX += p.l;
                out.contentOY += p.t;
                out.w = outerW;
                out.h = outerH;
                break;
            }
            case CM_KIND_DIMENSION:
                cmClampAndCenterFrame(ls, out, k, iMinW, iMaxW, iMinH, iMaxH);
                break;
            case CM_KIND_SCROLL: {
                auto* so = static_cast<ModifierScroll*>(list[k]);
                bool horiz = so->direction != 0;
                gViewportW = inc[b + 6];
                gViewportH = inc[b + 7];
                float contentDimW = out.w, contentDimH = out.h;
                float hostW = cmClampAxis(iMinW, iMaxW, contentDimW);
                float hostH = cmClampAxis(iMinH, iMaxH, contentDimH);
                // ScrollModifierOperation.setHorizontal/VerticalScrollDimension
                ls.scrollHostDimension = horiz ? hostW : hostH;
                ls.scrollContentDimension = horiz ? contentDimW : contentDimH;
                cmSetFrame(ls, k, 0.0f, 0.0f, hostW, hostH);
                out.w = hostW;
                out.h = hostH;
                break;
            }
            default:
                // Decorators, offset (resolved live at paint and hit time), click, zIndex...:
                // the constraints pass through and the frame is the size downstream.
                cmSetFrame(ls, k, 0.0f, 0.0f, out.w, out.h);
                break;
        }
    }
}

// CompositionalMeasurePolicy.measure
static void cmMeasure(Operation* op, PaintContext* pc, RemoteContext& ctx, float minWidth, float maxWidth,
                      float minHeight, float maxHeight, MeasurePass& measure) {
    int cid = getComponentId(op);
    auto& ls = getLS(ctx, op);
    inflateLayout(op, ls);

    // Normalize the incoming bounds so 0 <= min <= max (no NaN or infinity leaking).
    float inMinW = cmSanitize(minWidth);
    float inMaxW = cmIsUnbounded(maxWidth) ? kCmMax : std::max(inMinW, cmSanitize(maxWidth));
    float inMinH = cmSanitize(minHeight);
    float inMaxH = cmIsUnbounded(maxHeight) ? kCmMax : std::max(inMinH, cmSanitize(maxHeight));

    // ComponentModifiers.prepareLayoutFrames
    ls.frames.assign(ls.mods.size() * 4, 0.0f);
    ls.hasFrames = true;
    float vpW = gViewportW > 0.0f ? gViewportW : -1.0f;
    float vpH = gViewportH > 0.0f ? gViewportH : -1.0f;
    float savedVpW = gViewportW, savedVpH = gViewportH;

    ComponentMeasure& self = measure.get(cid);
    self.selfHidden = false;
    self.clearVisibilityOverride();

    CmChain chain;
    chain.preMinW = inMinW; chain.preMaxW = inMaxW;
    chain.preMinH = inMinH; chain.preMaxH = inMaxH;
    cmEvalChain(op, ls, pc, ctx, measure, self, chain, inMinW, inMaxW, inMinH, inMaxH, vpW, vpH);

    gViewportW = savedVpW;
    gViewportH = savedVpH;

    float finalW = chain.w, finalH = chain.h;
    // ComponentModifiers.setLayoutContentFrame
    ls.contentOX = chain.contentOX;
    ls.contentOY = chain.contentOY;
    ls.contentW = chain.contentW;
    ls.contentH = chain.contentH;

    self.w = finalW;
    self.h = finalH;
    // Visibility: the component's own, with OVERRIDE_GONE when it hid itself. (The override
    // stays on the measure only: once space grows back it is measured visible again.)
    int baseVis = visClearOverride(cmOwnVisibility(op, ctx, measure));
    self.visibility = self.selfHidden ? (baseVis | VIS_OVERRIDE_GONE) : baseVis;

    cmPlaceChildren(op, pc, ctx, measure, chain.contentW, chain.contentH);
}

// ── Measuring and placing children ────────────────────────────────────────────────────────

static bool cmHasComputedLayout(Operation* c, RemoteContext& ctx) {
    auto& cls = getLS(ctx, c);
    inflateLayout(c, cls);
    return !cls.measureComputes.empty() || !cls.positionComputes.empty();
}

// LayoutComponent.applyComputedLayout(TYPE_MEASURE / TYPE_POSITION): whether it changed the
// bounds it computes.
static bool cmApplyComputed(Operation* c, RemoteContext& ctx, int type, ComponentMeasure& m,
                            const ComponentMeasure& parent) {
    auto& cls = getLS(ctx, c);
    const auto& list = type == 0 ? cls.measureComputes : cls.positionComputes;
    bool changed = false;
    for (auto& lci : list) {
        float x = m.x, y = m.y, w = m.w, h = m.h;
        applyLayoutCompute(lci, ctx, m, parent);
        changed |= x != m.x || y != m.y || w != m.w || h != m.h;
    }
    return changed;
}

// CompositionalLinearMeasure.measureChildOnAxis (also Box's child measure): a computed size
// re-measures the child at exactly that size.
static void cmMeasureChild(Operation* c, PaintContext* pc, RemoteContext& ctx, MeasurePass& measure,
                           float minW, float maxW, float minH, float maxH, int parentId) {
    measureComponent(c, pc, ctx, minW, maxW, minH, maxH, measure);
    if (cmHasComputedLayout(c, ctx)) {
        auto& cm = measure.get(getComponentId(c));
        ComponentMeasure parent = measure.get(parentId);
        if (cmApplyComputed(c, ctx, 0, cm, parent)) {
            float w = cm.w, h = cm.h;
            measureComponent(c, pc, ctx, w, w, h, h, measure);
        }
    }
}

// BoxLayout.computeWrapSize / computeSize (compositional): every child not GONE measured in
// the box (a GONE one takes no room: 0 x 0), the wrap size the largest.
static void cmMeasureBoxChildren(Operation* op, PaintContext* pc, RemoteContext& ctx, MeasurePass& measure,
                                 float maxW, float maxH, float& wrapW, float& wrapH) {
    auto& ls = getLS(ctx, op);
    int cid = getComponentId(op);
    wrapW = 0.0f; wrapH = 0.0f;
    for (auto* c : ls.layoutChildren) {
        int vis = cmMeasureVisibility(c, ctx, measure);
        auto& gm = measure.get(getComponentId(c));
        if (visIsGone(vis)) {
            gm.visibility = vis;
            gm.w = 0.0f; gm.h = 0.0f;
            continue;
        }
        cmMeasureChild(c, pc, ctx, measure, 0.0f, maxW, 0.0f, maxH, cid);
        auto& m = measure.get(getComponentId(c));
        if (!m.isGone()) {
            wrapW = std::max(wrapW, m.w);
            wrapH = std::max(wrapH, m.h);
        }
    }
}

// CompositionalLinearMeasure.isChildGone
static bool cmIsChildGone(Operation* c, RemoteContext& ctx, MeasurePass& measure, bool honorExisting) {
    int ccid = getComponentId(c);
    // (MeasurePass.contains: the honoring callers — the collapsible and flow measures — have
    // touched every child's measure already.)
    if (honorExisting && measure.contains(ccid)) return measure.get(ccid).isGone();
    return cmIsGoneVis(c, ctx, measure);
}

// Component.hasMainFillInSubtree: a FILL, WEIGHT or FILL_PARENT_MAX on the axis, anywhere in it.
static bool cmHasMainFillInSubtree(Operation* c, RemoteContext& ctx, bool horizontal) {
    auto& cls = getLS(ctx, c);
    inflateLayout(c, cls);
    for (auto* mod : cls.mods) {
        if (mod->opcode() != (horizontal ? 16 : 67)) continue;
        DimType t = cmDimType(mod);
        if (t == DimType::FILL || t == DimType::WEIGHT
            || t == (horizontal ? DimType::FILL_PARENT_MAX_WIDTH : DimType::FILL_PARENT_MAX_HEIGHT))
            return true;
    }
    for (auto* k : cls.layoutChildren)
        if (cmHasMainFillInSubtree(k, ctx, horizontal)) return true;
    return false;
}

static bool cmIsSameAxisCollapsible(const Operation* c, bool horizontal) {
    return horizontal ? c->opcode() == 230 : c->opcode() == 233;
}

// CompositionalLinearMeasure.canReuseMeasuredFixedChild
static bool cmCanReuseMeasuredFixedChild(Operation* c, RemoteContext& ctx, bool horizontal, MeasurePass& measure) {
    if (!measure.contains(getComponentId(c))) return false;
    if (cmIsSameAxisCollapsible(c, horizontal)) return true;
    return !cmHasComputedLayout(c, ctx) && !hasChildWithComputedLayout(c, ctx)
           && !cmHasMainFillInSubtree(c, ctx, horizontal);
}

// The child's alignBy value (AlignByModifierOperation.getValue → getAlignValue): a text's
// baseline (its ascent, CoreText.mBaseline), a variable's value, a literal; 0 for the rest.
static bool cmAlignBy(Operation* c, RemoteContext& ctx, float& value) {
    auto& cls = getLS(ctx, c);
    if (!cls.hasAlignBy) return false;
    float line = cls.alignByLine;
    if (std::isnan(line)) {
        int id = Utils::idFromNan(line);
        if (id == 1 || id == 2) value = cmIsText(c) ? cls.textAscent : 0.0f;
        else if (Utils::isVariable(line)) value = cmIsText(c) ? ctx.getFloat(id) : 0.0f;
        else value = 0.0f;
        return true;
    }
    value = cmIsText(c) ? line : 0.0f;
    return true;
}

static float cmMain(const ComponentMeasure& m, bool horizontal) { return horizontal ? m.w : m.h; }
static float cmCross(const ComponentMeasure& m, bool horizontal) { return horizontal ? m.h : m.w; }

// CompositionalLinearMeasure.measureLinear: the fixed children measured once in what is left,
// then the weighted ones share what remains (Compose RowColumnMeasurePolicy), alignBy spans.
static void cmMeasureLinear(Operation* parent, const CmLinear& lin, const std::vector<Operation*>& children,
                            PaintContext* pc, RemoteContext& ctx, float minW, float maxW, float minH,
                            float maxH, MeasurePass& measure, float& outW, float& outH,
                            bool honorExistingOverride) {
    bool horizontal = lin.horizontal;
    int pid = getComponentId(parent);
    float mainMin = horizontal ? minW : minH;
    float mainMax = horizontal ? maxW : maxH;
    float crossMin = horizontal ? minH : minW;
    float crossMax = horizontal ? maxH : maxW;
    float sp = cmEffectiveSpacing(lin.mainPos, lin.spacedBy);

    auto measureOnAxis = [&](Operation* c, float mMin, float mMax, float cMin, float cMax) {
        if (horizontal) cmMeasureChild(c, pc, ctx, measure, mMin, mMax, cMin, cMax, pid);
        else cmMeasureChild(c, pc, ctx, measure, cMin, cMax, mMin, mMax, pid);
    };

    // Pass 1: the active weighted children counted, every fixed one measured once.
    float totalWeight = 0.0f, fixedMain = 0.0f, remainingMain = mainMax;
    int weightedCount = 0, fixedActiveCount = 0;
    bool unboundedMain = cmIsUnbounded(mainMax);
    for (auto* c : children) {
        if (cmIsChildGone(c, ctx, measure, honorExistingOverride)) {
            if (!honorExistingOverride) measure.get(getComponentId(c)).visibility = cmMeasureVisibility(c, ctx, measure);
            continue;
        }
        float wt = cmMainWeight(c, ctx, horizontal);
        if (wt > 0.0f) { totalWeight += wt; weightedCount++; continue; }
        bool reuse = honorExistingOverride && cmCanReuseMeasuredFixedChild(c, ctx, horizontal, measure);
        if (!reuse) {
            float childMainMax = unboundedMain ? kCmMax : std::max(0.0f, remainingMain);
            measureOnAxis(c, 0.0f, childMainMax, 0.0f, crossMax);
        }
        auto& cm = measure.get(getComponentId(c));
        if (!cm.isGone()) {
            float cmMainV = std::max(0.0f, cmMain(cm, horizontal));
            fixedMain += cmMainV;
            fixedActiveCount++;
            if (!unboundedMain) remainingMain = std::max(0.0f, remainingMain - cmMainV - sp);
        }
    }

    // Pass 2: the weighted children, once (RowColumnMeasurePolicy.kt: the target space is the
    // max when bounded, else the min).
    if (weightedCount > 0) {
        int totalActive = fixedActiveCount + weightedCount;
        float gaps = totalActive > 1 ? sp * (totalActive - 1) : 0.0f;
        float targetSpace = unboundedMain ? mainMin : mainMax;
        float remForWeights = std::max(0.0f, targetSpace - fixedMain - gaps);
        for (auto* c : children) {
            if (cmIsChildGone(c, ctx, measure, honorExistingOverride)) continue;
            float wt = cmMainWeight(c, ctx, horizontal);
            if (wt <= 0.0f) continue;
            float alloc = totalWeight > 0.0f ? (wt * remForWeights) / totalWeight : 0.0f;
            measureOnAxis(c, alloc, alloc, 0.0f, crossMax);
        }
    }

    // The main sum, the unaligned cross max and the alignBy span.
    float sumMain = 0.0f, maxUnalignedCross = 0.0f, alignedBefore = 0.0f, alignedAfter = 0.0f;
    int activeCount = 0;
    bool hasAlignBy = false;
    for (auto* c : children) {
        auto& cm = measure.get(getComponentId(c));
        if (cm.isGone()) continue;
        float cmMainV = std::max(0.0f, cmMain(cm, horizontal));
        float cmCrossV = std::max(0.0f, cmCross(cm, horizontal));
        sumMain += cmMainV;
        activeCount++;
        float bv = 0.0f;
        if (cmAlignBy(c, ctx, bv)) {
            if (!hasAlignBy) {
                hasAlignBy = true;
                alignedBefore = bv;
                alignedAfter = cmCrossV - bv;
            } else {
                alignedBefore = std::max(alignedBefore, bv);
                alignedAfter = std::max(alignedAfter, cmCrossV - bv);
            }
        } else {
            maxUnalignedCross = std::max(maxUnalignedCross, cmCrossV);
        }
    }
    float totalGaps = activeCount > 1 ? sp * (activeCount - 1) : 0.0f;
    float alignedSpan = hasAlignBy ? std::max(0.0f, alignedBefore + alignedAfter) : 0.0f;
    float finalMain = cmClampAxis(mainMin, mainMax, sumMain + totalGaps);
    float finalCross = cmClampAxis(crossMin, crossMax, std::max(maxUnalignedCross, alignedSpan));
    outW = horizontal ? finalMain : finalCross;
    outH = horizontal ? finalCross : finalMain;
}

// CompositionalLinearMeasure.placeLinear (Compose Arrangement.kt, Row.kt / Column.kt):
// SpaceBetween with one child starts it, overflow gaps are never negative, alignBy wins over
// the cross positioning.
static void cmPlaceLinear(Operation* parent, const CmLinear& lin, const std::vector<Operation*>& children,
                          RemoteContext& ctx, float selfW, float selfH, float offsetX, float offsetY,
                          MeasurePass& measure) {
    bool horizontal = lin.horizontal;
    int pid = getComponentId(parent);
    float selfMain = horizontal ? selfW : selfH;
    float selfCross = horizontal ? selfH : selfW;
    float sp = cmEffectiveSpacing(lin.mainPos, lin.spacedBy);
    int mainPos = lin.mainPos, crossPos = lin.crossPos;

    float sumMain = 0.0f, alignedBefore = 0.0f;
    int activeCount = 0;
    bool hasAlignBy = false;
    for (auto* c : children) {
        auto& cm = measure.get(getComponentId(c));
        if (cm.isGone()) continue;
        sumMain += std::max(0.0f, cmMain(cm, horizontal));
        activeCount++;
        float bv = 0.0f;
        if (cmAlignBy(c, ctx, bv)) {
            alignedBefore = hasAlignBy ? std::max(alignedBefore, bv) : bv;
            hasAlignBy = true;
        }
    }
    float freeSpace = std::max(0.0f, selfMain - sumMain);
    float startM = 0.0f, stepGap = sp;
    float gaps = activeCount > 1 ? sp * (activeCount - 1) : 0.0f;
    if (mainPos == POS_START || mainPos == POS_TOP) {
        startM = 0.0f;
    } else if (mainPos == POS_CENTER) {
        startM = (selfMain - (sumMain + gaps)) * 0.5f;
    } else if (mainPos == POS_END || mainPos == POS_BOTTOM) {
        startM = selfMain - (sumMain + gaps);
    } else if (mainPos == POS_SPACE_BETWEEN) {
        startM = 0.0f;
        stepGap = activeCount > 1 ? freeSpace / (activeCount - 1) : 0.0f;
    } else if (mainPos == POS_SPACE_EVENLY) {
        float g = freeSpace / (activeCount + 1);
        startM = g;
        stepGap = g;
    } else if (mainPos == POS_SPACE_AROUND) {
        if (activeCount > 0) {
            float g = freeSpace / activeCount;
            startM = g * 0.5f;
            stepGap = g;
        } else {
            startM = 0.0f;
            stepGap = 0.0f;
        }
    }

    float curM = startM;
    for (auto* c : children) {
        auto& cm = measure.get(getComponentId(c));
        if (cm.isGone()) continue;
        float cmMainV = std::max(0.0f, cmMain(cm, horizontal));
        float cmCrossV = std::max(0.0f, cmCross(cm, horizontal));
        float posC;
        float bv = 0.0f;
        if (hasAlignBy && cmAlignBy(c, ctx, bv)) {
            posC = alignedBefore - bv;
        } else if (crossPos == POS_CENTER) {
            posC = (selfCross - cmCrossV) * 0.5f;
        } else if (crossPos == POS_END || crossPos == POS_BOTTOM) {
            posC = selfCross - cmCrossV;
        } else {
            posC = 0.0f;
        }
        if (horizontal) {
            cm.x = offsetX + curM;
            cm.y = offsetY + posC;
        } else {
            cm.x = offsetX + posC;
            cm.y = offsetY + curM;
        }
        if (cmHasComputedLayout(c, ctx)) {
            ComponentMeasure parentM = measure.get(pid);
            cmApplyComputed(c, ctx, 1, cm, parentM);
        }
        curM += cmMainV + stepGap;
    }
}

// CompositionalLinearMeasure.computeExplicitMinCost: the main-axis room a child asks for
// explicitly — its widthIn / heightIn / required* minimum and its padding outside it.
static float cmExplicitMinCost(Operation* c, RemoteContext& ctx, bool horizontal) {
    auto& cls = getLS(ctx, c);
    inflateLayout(c, cls);
    float minDim = 0.0f;
    for (size_t k = cls.mods.size(); k-- > 0;) {
        Operation* mod = cls.mods[k];
        if (mod->opcode() == 58) {
            CmPad p = cmPadding(mod);
            minDim += horizontal ? p.l + p.r : p.t + p.b;
            continue;
        }
        CmDimIn d;
        if (cmDimIn(mod, ctx, d) && (horizontal ? d.w : d.h)) {
            if (d.mn >= 0.0f && d.mn <= kCmMax) minDim = std::max(minDim, d.mn);
        }
    }
    return minDim;
}

// CollapsiblePriority.sortInto (float compare): a stable sort, highest priority first.
static std::vector<Operation*> cmPriorityOrdered(const std::vector<Operation*>& children,
                                                 RemoteContext& ctx, int orientation) {
    std::vector<Operation*> dest = children;
    std::vector<float> pr(dest.size());
    for (size_t i = 0; i < dest.size(); i++) pr[i] = cmCollapsePriority(dest[i], ctx, orientation);
    for (size_t i = 1; i < dest.size(); i++) {
        Operation* key = dest[i];
        float kp = pr[i];
        size_t j = i;
        while (j > 0 && kp > pr[j - 1]) {
            dest[j] = dest[j - 1];
            pr[j] = pr[j - 1];
            j--;
        }
        dest[j] = key;
        pr[j] = kp;
    }
    return dest;
}

// CompositionalLinearMeasure.measureCollapsible: the children probed in priority order, the
// ones that do not fit OVERRIDE_GONE (INVISIBLE survivors stay INVISIBLE), the container
// hiding itself when none fits; then one linear measure of the survivors.
static void cmMeasureCollapsible(Operation* parent, const CmLinear& lin, PaintContext* pc, RemoteContext& ctx,
                                 float minW, float maxW, float minH, float maxH, MeasurePass& measure,
                                 float& outW, float& outH) {
    auto& ls = getLS(ctx, parent);
    bool horizontal = lin.horizontal;
    int pid = getComponentId(parent);
    {
        auto& self = measure.get(pid);
        self.clearVisibilityOverride();
        self.selfHidden = false;
    }
    float mainMax = horizontal ? maxW : maxH;
    float crossMax = horizontal ? maxH : maxW;
    float sp = cmEffectiveSpacing(lin.mainPos, lin.spacedBy);
    int orientation = horizontal ? 0 : 1;

    // Each child's own base visibility first (INVISIBLE survivors keep it).
    for (auto* c : ls.layoutChildren) {
        int vis = cmMeasureVisibility(c, ctx, measure);
        auto& cm = measure.get(getComponentId(c));
        cm.clearVisibilityOverride();
        cm.visibility = vis;
    }
    std::vector<Operation*> ordered = cmPriorityOrdered(ls.layoutChildren, ctx, orientation);

    float used = 0.0f;
    int kept = 0;
    bool overflow = false;
    bool unboundedMain = cmIsUnbounded(mainMax);
    auto measureOnAxis = [&](Operation* c, float mMin, float mMax, float cMin, float cMax) {
        if (horizontal) cmMeasureChild(c, pc, ctx, measure, mMin, mMax, cMin, cMax, pid);
        else cmMeasureChild(c, pc, ctx, measure, cMin, cMax, mMin, mMax, pid);
    };
    for (auto* child : ordered) {
        auto& cm = measure.get(getComponentId(child));
        if (visIsGone(cm.visibility)) continue;
        if (overflow) { cm.addVisibilityOverride(VIS_OVERRIDE_GONE); continue; }
        float gap = kept > 0 ? sp : 0.0f;
        float remainingMain = unboundedMain ? kCmMax : std::max(0.0f, mainMax - used - gap);
        float cost;
        if (cmMainWeight(child, ctx, horizontal) > 0.0f) {
            cost = cmExplicitMinCost(child, ctx, horizontal);
        } else if (cmIsSameAxisCollapsible(child, horizontal)) {
            // A nested collapsible on the same axis gets the room left, so it shows as many of
            // its own items as fit instead of collapsing all or none.
            measureOnAxis(child, 0.0f, remainingMain, 0.0f, crossMax);
            if (cm.selfHidden || cm.isGone()) {
                cm.addVisibilityOverride(VIS_OVERRIDE_GONE);
                overflow = true;
                continue;
            }
            cost = std::max(0.0f, cmMain(cm, horizontal));
        } else {
            measureOnAxis(child, 0.0f, kCmMax, 0.0f, crossMax);
            if (cm.isGone()) {
                cm.addVisibilityOverride(VIS_OVERRIDE_GONE);
                continue;
            }
            cost = std::max(0.0f, cmMain(cm, horizontal));
        }
        float nextUsed = used + gap + cost;
        if (!unboundedMain && nextUsed > mainMax) {
            cm.addVisibilityOverride(VIS_OVERRIDE_GONE);
            overflow = true;
        } else {
            used = nextUsed;
            kept++;
        }
    }

    auto& self = measure.get(pid);
    if (kept == 0) {
        self.selfHidden = true;
        self.addVisibilityOverride(VIS_OVERRIDE_GONE);
        outW = 0.0f;
        outH = 0.0f;
        return;
    }
    self.selfHidden = false;
    cmMeasureLinear(parent, lin, ls.layoutChildren, pc, ctx, minW, maxW, minH, maxH, measure, outW, outH,
                    /* honorExistingOverride= */ true);
}

static std::unordered_map<Operation*, CmFlowRows>& cmFlowRows(RemoteContext& ctx) {
    return cacheFor(ctx).flowRows;
}

// FlowLayout.segmentComponentsCompositional
static void cmSegmentFlow(Operation* op, const CmLinear& lin, PaintContext* pc, RemoteContext& ctx,
                          float maxWidth, float maxHeight, MeasurePass& measure, CmFlowRows& fr) {
    auto& ls = getLS(ctx, op);
    auto* flow = static_cast<LayoutFlow*>(op);
    // mMaxItemsInEachRow / mMaxLines (Integer.MAX_VALUE when the document gives none).
    const int maxItems = flow->maxItemsInEachRow;
    const int maxLines = flow->maxLines;
    float gap = cmEffectiveSpacing(lin.mainPos, lin.spacedBy);
    bool unboundedW = cmIsUnbounded(maxWidth), unboundedH = cmIsUnbounded(maxHeight);
    fr.rows.clear();
    fr.rows.emplace_back();
    int rowCount = 1;
    float currentWidth = 0.0f, currentRowMaxHeight = 0.0f, currentTotalHeight = 0.0f;
    bool overflow = false;
    int fid = getComponentId(op);
    for (auto* c : ls.layoutChildren) {
        auto& cm = measure.get(getComponentId(c));
        cm.clearVisibilityOverride();
        int baseVis = cmMeasureVisibility(c, ctx, measure);
        cm.visibility = baseVis;
        if (visIsGone(baseVis)) continue;
        if (overflow) { cm.addVisibilityOverride(VIS_OVERRIDE_GONE); continue; }
        float componentWidth, componentHeight;
        if (cmMainWeight(c, ctx, true) > 0.0f) {
            // hasWeight: its widthIn minimum and its min intrinsic size, not measured.
            auto& cls = getLS(ctx, c);
            float minW = 0.0f;
            for (auto* mod : cls.mods) {
                CmDimIn d;
                if (cmDimIn(mod, ctx, d) && mod->opcode() == 231) { minW = cmSanitize(d.mn); break; }
            }
            componentWidth = std::max(minW, cmSanitize(cmMinIntrinsic(c, ctx, true)));
            componentHeight = cmSanitize(cmMinIntrinsic(c, ctx, false));
        } else {
            cmMeasureChild(c, pc, ctx, measure, 0.0f, maxWidth, 0.0f, maxHeight, fid);
            if (cm.isGone()) continue;
            componentWidth = cm.w;
            componentHeight = cm.h;
        }
        auto* currentRow = &fr.rows.back();
        float candidateWidth = currentRow->empty() ? componentWidth : currentWidth + gap + componentWidth;
        bool needsWrap = !currentRow->empty()
                         && ((!unboundedW && candidateWidth > maxWidth) || (int) currentRow->size() >= maxItems);
        if (needsWrap) {
            bool exceedsVertical = !unboundedH
                                   && (currentTotalHeight + currentRowMaxHeight + componentHeight > maxHeight);
            if (rowCount >= maxLines || exceedsVertical) {
                overflow = true;
                cm.addVisibilityOverride(VIS_OVERRIDE_GONE);
                continue;
            }
            currentTotalHeight += currentRowMaxHeight;
            fr.rows.emplace_back();
            currentRow = &fr.rows.back();
            rowCount++;
            currentWidth = 0.0f;
            currentRowMaxHeight = 0.0f;
        } else if (currentRow->empty()
                   && (maxLines <= 0 || maxItems <= 0
                       || (!unboundedH && currentTotalHeight + componentHeight > maxHeight))) {
            overflow = true;
            cm.addVisibilityOverride(VIS_OVERRIDE_GONE);
            continue;
        }
        currentWidth = currentRow->empty() ? componentWidth : currentWidth + gap + componentWidth;
        currentRow->push_back(c);
        currentRowMaxHeight = std::max(currentRowMaxHeight, componentHeight);
    }
}

// FlowLayout.measureSegmentedRows: each row measured as a row.
static void cmMeasureFlowRows(Operation* op, const CmLinear& lin, PaintContext* pc, RemoteContext& ctx,
                              float minRowWidth, float maxRowWidth, float maxRowHeight,
                              MeasurePass& measure, CmFlowRows& fr, float* outW, float* outH) {
    cmSegmentFlow(op, lin, pc, ctx, maxRowWidth, maxRowHeight, measure, fr);
    fr.heights.assign(fr.rows.size(), 0.0f);
    float totalW = 0.0f, totalH = 0.0f;
    for (size_t i = 0; i < fr.rows.size(); i++) {
        if (fr.rows[i].empty()) continue;
        float rw = 0.0f, rh = 0.0f;
        cmMeasureLinear(op, lin, fr.rows[i], pc, ctx, minRowWidth, maxRowWidth, 0.0f, maxRowHeight,
                        measure, rw, rh, /* honorExistingOverride= */ true);
        fr.heights[i] = rh;
        totalW = std::max(totalW, rw);
        totalH += rh;
    }
    if (outW) *outW = totalW;
    if (outH) *outH = totalH;
}

// LayoutManager.measureInnerCompositional and its overrides: the content measured under the
// constraints the modifier chain left.
static void cmMeasureInner(Operation* op, PaintContext* pc, RemoteContext& ctx, float minW, float maxW,
                           float minH, float maxH, MeasurePass& measure, float& outW, float& outH) {
    auto& ls = getLS(ctx, op);
    int oc = op->opcode();
    int cid = getComponentId(op);
    bool fixedW = minW == maxW && !cmIsUnbounded(maxW);
    bool fixedH = minH == maxH && !cmIsUnbounded(maxH);
    CmLinear lin;
    if (cmLinearOf(op, ctx, lin)) {
        if (oc == 230 || oc == 233) {
            cmMeasureCollapsible(op, lin, pc, ctx, minW, maxW, minH, maxH, measure, outW, outH);
        } else if (oc == 240) {
            // FlowLayout.measureInnerCompositional
            auto& fr = cmFlowRows(ctx)[op];
            float w = 0, h = 0;
            cmMeasureFlowRows(op, lin, pc, ctx, 0.0f, maxW, maxH, measure, fr, &w, &h);
            outW = cmClampAxis(minW, maxW, w);
            outH = cmClampAxis(minH, maxH, h);
            fr.w = outW;
            fr.h = outH;
        } else {
            cmMeasureLinear(op, lin, ls.layoutChildren, pc, ctx, minW, maxW, minH, maxH, measure, outW, outH,
                            /* honorExistingOverride= */ false);
        }
        return;
    }
    if (oc == 176) {
        // FitBoxLayout.measureInnerCompositional: the first child, in order, whose minimum fits
        // and which, measured from it, fits (content frame included); the others OVERRIDE_GONE.
        bool found = false;
        {
            auto& self = measure.get(cid);
            self.clearVisibilityOverride();
            self.selfHidden = false;
        }
        bool unboundedW = cmIsUnbounded(maxW), unboundedH = cmIsUnbounded(maxH);
        for (auto* c : ls.layoutChildren) {
            int ccid = getComponentId(c);
            int baseVis = cmMeasureVisibility(c, ctx, measure);
            {
                auto& m = measure.get(ccid);
                m.clearVisibilityOverride();
                m.visibility = baseVis;
            }
            if (visIsGone(baseVis)) continue;
            if (!found) {
                float childMinW = std::max(0.0f, cmMinIntrinsic(c, ctx, true));
                float childMinH = std::max(0.0f, cmMinIntrinsic(c, ctx, false));
                childMinW = std::max(childMinW, cmExplicitMinCost(c, ctx, true));
                childMinH = std::max(childMinH, cmExplicitMinCost(c, ctx, false));
                bool minFits = (unboundedW || childMinW <= maxW) && (unboundedH || childMinH <= maxH);
                if (minFits) {
                    measureComponent(c, pc, ctx, childMinW, maxW, childMinH, maxH, measure);
                    auto& m = measure.get(ccid);
                    auto& cls = getLS(ctx, c);
                    bool hasContentFrame = cls.hasFrames;
                    bool hScroll = cls.hasScroll && cls.scrollDirection != 0;
                    bool vScroll = cls.hasScroll && cls.scrollDirection == 0;
                    bool contentFitsW = unboundedW || !hasContentFrame || hScroll || cls.contentW <= maxW;
                    bool contentFitsH = unboundedH || !hasContentFrame || vScroll || cls.contentH <= maxH;
                    bool fits = !m.selfHidden && !m.isGone() && (unboundedW || m.w <= maxW)
                                && (unboundedH || m.h <= maxH) && contentFitsW && contentFitsH;
                    if (fits) {
                        found = true;
                        outW = cmClampAxis(minW, maxW, m.w);
                        outH = cmClampAxis(minH, maxH, m.h);
                        continue;
                    }
                }
            }
            measure.get(ccid).addVisibilityOverride(VIS_OVERRIDE_GONE);
        }
        if (!found) {
            measure.get(cid).selfHidden = true;
            outW = 0.0f;
            outH = 0.0f;
        }
        if (found) gFitBoxNeed.erase(cid);
        return;
    }
    if (cmIsText(op)) {
        // LayoutManager.measureInnerCompositional over CoreText / TextLayout.computeWrapSize
        // (computeSize measures the text too, then takes the fixed size).
        float tw = 0.0f, th = 0.0f;
        measureTextContent(op, pc, ctx, ls, maxW, maxH, tw, th);
        auto& ts = cmTextSize(ctx, op);
        ts.first = ls.textMeasuredW >= 0 ? ls.textMeasuredW : tw;
        ts.second = ls.textMeasuredH >= 0 ? ls.textMeasuredH : th;
        outW = fixedW ? maxW : cmClampAxis(minW, maxW, tw);
        outH = fixedH ? maxH : cmClampAxis(minH, maxH, th);
        return;
    }
    if (oc == 234) {
        // ImageLayout: computeSize when both axes are fixed, else computeWrapSize, the bitmap's
        // own size.
        float bw = 0.0f, bh = 0.0f;
        if (auto* d = ctx.getBitmapDim(static_cast<LayoutImage*>(op)->imageId)) { bw = d->width; bh = d->height; }
        if (fixedW && fixedH) {
            outW = maxW;
            outH = maxH;
        } else {
            outW = cmClampAxis(minW, maxW, bw);
            outH = cmClampAxis(minH, maxH, bh);
        }
        return;
    }
    // LayoutManager.measureInnerCompositional over BoxLayout (and CanvasLayout, the text
    // input box, a custom component): computeSize when both axes are fixed, else the wrap size.
    float wrapW = 0.0f, wrapH = 0.0f;
    cmMeasureBoxChildren(op, pc, ctx, measure, maxW, maxH, wrapW, wrapH);
    if (fixedW && fixedH) {
        outW = maxW;
        outH = maxH;
    } else {
        outW = cmClampAxis(minW, maxW, wrapW);
        outH = cmClampAxis(minH, maxH, wrapH);
    }
    // A self override GONE left by the content hides the component (selfHidden).
    auto& selfM = measure.get(cid);
    if (selfM.isGone() && (selfM.visibility >> 4) > 0) selfM.selfHidden = true;
}

// BoxLayout.placeChildren(skipGone), FitBoxLayout and CanvasLayout.placeChildrenCompositional,
// and the linear containers' placeLinear.
static void cmPlaceChildren(Operation* op, PaintContext* pc, RemoteContext& ctx, MeasurePass& measure,
                            float innerW, float innerH) {
    auto& ls = getLS(ctx, op);
    int oc = op->opcode();
    int cid = getComponentId(op);
    if (ls.layoutChildren.empty()) return;
    CmLinear lin;
    if (cmLinearOf(op, ctx, lin)) {
        if (oc == 240) {
            // FlowLayout.placeChildrenCompositional: the rows of the measure when the size is
            // the one they were measured for, else segmented again at this width.
            auto& fr = cmFlowRows(ctx)[op];
            if (fr.rows.empty() || fr.w != innerW || fr.h != innerH)
                cmMeasureFlowRows(op, lin, pc, ctx, innerW, innerW, innerH, measure, fr, nullptr, nullptr);
            float rowsHeight = 0.0f;
            for (float h : fr.heights) rowsHeight += h;
            float posY = 0.0f;
            if (lin.crossPos == POS_CENTER) posY = (innerH - rowsHeight) * 0.5f;
            else if (lin.crossPos == POS_BOTTOM) posY = innerH - rowsHeight;
            for (size_t i = 0; i < fr.rows.size(); i++) {
                if (fr.rows[i].empty()) continue;
                float rowHeight = fr.heights[i];
                cmPlaceLinear(op, lin, fr.rows[i], ctx, innerW, rowHeight, 0.0f, posY, measure);
                posY += rowHeight;
            }
            return;
        }
        cmPlaceLinear(op, lin, ls.layoutChildren, ctx, innerW, innerH, 0.0f, 0.0f, measure);
        return;
    }
    if (cmIsText(op)) return;
    int hPos = 0, vPos = 0;
    if (oc == 202) {
        hPos = static_cast<LayoutBox*>(op)->horizontal;
        vPos = static_cast<LayoutBox*>(op)->vertical;
    } else if (oc == 60) {
        hPos = POS_START;   // TextInputLayout is a BoxLayout(START, TOP)
        vPos = POS_TOP;
    } else if (oc == 176) {
        hPos = static_cast<FitBoxLayout*>(op)->horizontal;
        vPos = static_cast<FitBoxLayout*>(op)->vertical;
    }
    for (auto* child : ls.layoutChildren) {
        auto& m = measure.get(getComponentId(child));
        if (m.isGone()) continue;
        float tx = 0.0f, ty = 0.0f;
        switch (vPos) {
            case POS_CENTER: ty = (innerH - m.h) / 2.0f; break;
            case POS_BOTTOM: ty = innerH - m.h; break;
            default: ty = 0.0f; break;
        }
        switch (hPos) {
            case POS_CENTER: tx = (innerW - m.w) / 2.0f; break;
            case POS_END: tx = innerW - m.w; break;
            default: tx = 0.0f; break;
        }
        m.x = tx;
        m.y = ty;
        if (oc != 176 && cmHasComputedLayout(child, ctx)) {
            ComponentMeasure selfM = measure.get(cid);
            cmApplyComputed(child, ctx, 1, m, selfM);
        }
    }
}

// LayoutManager.layout under COMPOSITIONAL_MEASURE: the children were placed by the measure;
// a GONE container does not lay out its (unmeasured) children. The visibility each one keeps
// is the one it shows (an override resolved).
static void cmLayout(Operation* op, RemoteContext& ctx, MeasurePass& measure) {
    int cid = getComponentId(op);
    auto& ls = getLS(ctx, op);
    auto& m = measure.get(cid);
    m.visibility = visEffective(m.visibility);
    // ScrollModifierOperation.layout: the scroll range, and the max / notch variables.
    if (ls.hasScroll) {
        float maxScroll = std::max(0.0f, ls.scrollContentDimension - ls.scrollHostDimension);
        if (ls.scrollOp) {
            auto* so = static_cast<ModifierScroll*>(ls.scrollOp);
            so->maxScroll = maxScroll;
            so->scrollOffset = std::max(0.0f, std::min(so->scrollOffset, maxScroll));
        }
        if (Utils::isVariable(ls.scrollMaxNan)) ctx.loadFloat(Utils::idFromNan(ls.scrollMaxNan), maxScroll);
        if (Utils::isVariable(ls.scrollNotchNan))
            ctx.loadFloat(Utils::idFromNan(ls.scrollNotchNan), ls.scrollContentDimension);
    }
    if (m.isGone()) return;
    for (auto* child : ls.layoutChildren) layoutComponent(child, ctx, measure);
}

// ═════════════════════════════════════════════════════════════════════════════════════════
// Compositional layout animation: Component.applyCompositionalLayout /
// tickAnimationsCompositional / applyCompositionalAnimationAsNeeded and
// layout/animation/ComponentAnimation.java. The layout a measure produces is the
// authoritative box (mLayoutX/Y/Width/Height/Visibility), never touched by the animation;
// what is shown (mX/Y/Width/Height, mVisibility) follows a geometry track and an orthogonal
// presence (opacity) track. Kept per component across passes, as the reference keeps them on
// its Component objects.
// ═════════════════════════════════════════════════════════════════════════════════════════

// AnimationSpec values (AnimationSpec.DEFAULT when the component and its parent have none).
struct CmSpec {
    bool enabled = true;
    float motionDuration = 300.0f, visibilityDuration = 300.0f;   // ms
    int motionEasing = Easing::CUBIC_STANDARD, visibilityEasing = Easing::CUBIC_STANDARD;
    int enter = 0 /* FADE_IN */, exit = 1 /* FADE_OUT */;
    int enterSeq = 0, exitSeq = 0;   // SEQUENCE: 0 CONCURRENT, 1 BEFORE, 2 AFTER
    int enterFn = -1, exitFn = -1;
};
static CmSpec cmSpecOf(const AnimationSpec* as) {
    CmSpec s;
    if (!as) return s;
    s.enabled = as->animationId != 0;   // AnimationSpec.isAnimationEnabled (DISABLED is id 0)
    s.motionDuration = as->motionDuration;
    s.motionEasing = as->motionEasingType;
    s.visibilityDuration = as->visibilityDuration;
    s.visibilityEasing = as->visibilityEasingType;
    s.enter = as->enterAnimation & 0xFF;
    s.exit = as->exitAnimation & 0xFF;
    s.enterSeq = (as->enterAnimation >> 8) & 0xFF;
    s.exitSeq = (as->exitAnimation >> 8) & 0xFF;
    s.enterFn = as->enterFunctionId;
    s.exitFn = as->exitFunctionId;
    return s;
}

enum { CM_SLIDE_LEFT = 2, CM_SLIDE_RIGHT = 3, CM_SLIDE_TOP = 4, CM_SLIDE_BOTTOM = 5, CM_ROTATE = 6,
       CM_PARTICLE = 7, CM_CUSTOM = 8 };

// ComponentAnimation.getEasing → FloatAnimation(type, 1) from 0 to 1.
static float cmEase(int type, float x) {
    switch (type) {
        case Easing::CUBIC_ACCELERATE: case Easing::CUBIC_DECELERATE: case Easing::CUBIC_LINEAR:
        case Easing::CUBIC_ANTICIPATE: case Easing::CUBIC_OVERSHOOT: {
            CubicEasing e(type);
            return e.get(x);
        }
        case Easing::EASE_OUT_BOUNCE: { BounceCurve b(Easing::EASE_OUT_BOUNCE); return b.get(x); }
        case Easing::EASE_OUT_ELASTIC: { ElasticOutCurve e; return e.get(x); }
        default: { CubicEasing e(Easing::CUBIC_STANDARD); return e.get(x); }
    }
}

static float cmVisTargetAlpha(int vis) { return visIsVisible(vis) ? 1.0f : 0.0f; }
static float cmClamp01(float v) { return v > 0.0f ? (v < 1.0f ? v : 1.0f) : 0.0f; }
static float cmSanitizeDuration(float v) { return (v > 0.0f && v <= kCmMax) ? v : 0.0f; }

// ComponentAnimation.evalTrackProgress
static float cmTrackProgress(int easing, bool hasEasing, float durationMs, int64_t elapsedMs) {
    if (durationMs <= 0.0f) return elapsedMs < 0 ? 0.0f : 1.0f;
    if (elapsedMs <= 0) return 0.0f;
    if (elapsedMs >= durationMs) return 1.0f;
    float t = elapsedMs / durationMs;
    if (!hasEasing) return t;
    float v = cmEase(easing, t);
    return std::isnan(v) ? t : v;
}

// ComponentAnimation.hasAnimatableChange
static bool cmHasAnimatableChange(float ox, float oy, float ow, float oh, int ov,
                                  float nx, float ny, float nw, float nh, int nv) {
    if (cmVisTargetAlpha(ov) != cmVisTargetAlpha(nv)) return true;
    return !visIsGone(ov) && !visIsGone(nv) && (ox != nx || oy != ny || ow != nw || oh != nh);
}

static CmAnimState& cmAnimState(RemoteContext& ctx, Operation* op) { return cacheFor(ctx).cmAnims[op]; }

// ComponentAnimation.resetFromComponent
static void cmAnimReset(CmAnimation& a, const CmAnimState& c) {
    a = CmAnimation{};
    a.px = c.lx; a.py = c.ly; a.pw = c.lw; a.ph = c.lh;
    a.targetVisibility = c.lvis;
    a.alpha = cmVisTargetAlpha(c.lvis);
    a.startAlpha = a.alpha;
    a.targetAlpha = a.alpha;
}

// ComponentAnimation.evaluate
static void cmAnimEvaluate(CmAnimation& a, const CmAnimState& c, int64_t now) {
    if (a.hasGeom) {
        float p = cmTrackProgress(a.geomEasing, a.geomHasEasing, a.geomDuration, now - a.geomStart);
        a.px = a.sx + (a.tx - a.sx) * p;
        a.py = a.sy + (a.ty - a.sy) * p;
        a.pw = a.sw + (a.tw - a.sw) * p;
        a.ph = a.sh + (a.th - a.sh) * p;
    } else if (a.hasExitBox) {
        a.px = a.ex; a.py = a.ey; a.pw = a.ew; a.ph = a.eh;
    } else {
        a.px = c.lx; a.py = c.ly; a.pw = c.lw; a.ph = c.lh;
    }
    if (a.hasPresence) {
        int64_t el = now - a.presenceStart;
        if (a.frozenDelay > 0.0f && el < a.frozenDelay) {
            a.inFrozenDelay = true;
            a.presenceProgress = 0.0f;
            a.alpha = cmClamp01(a.startAlpha);
        } else {
            a.inFrozenDelay = false;
            int64_t fadeElapsed = (int64_t) std::max(0.0f, el - a.frozenDelay);
            float vp = cmTrackProgress(a.presenceEasing, a.presenceHasEasing, a.presenceDuration, fadeElapsed);
            a.presenceProgress = vp;
            a.alpha = cmClamp01(a.startAlpha + (a.targetAlpha - a.startAlpha) * vp);
        }
    } else {
        a.inFrozenDelay = false;
        a.presenceProgress = 1.0f;
        a.alpha = cmClamp01(a.targetAlpha);
    }
}

// ComponentAnimation.onLayoutChanged: retargets the tracks (C0-continuous); true while one runs.
static bool cmAnimOnLayoutChanged(CmAnimation& a, const CmAnimState& c, float oldX, float oldY,
                                  float oldW, float oldH, int oldVis, float newX, float newY,
                                  float newW, float newH, int newVis, const CmSpec& spec,
                                  bool holdingLayout, int64_t now) {
    cmAnimEvaluate(a, c, now);
    a.enterPreset = spec.enter; a.exitPreset = spec.exit;
    a.enterFn = spec.enterFn; a.exitFn = spec.exitFn;
    bool oldGone = visIsGone(oldVis), newGone = visIsGone(newVis);
    bool geomChanged = !oldGone && !newGone && (oldX != newX || oldY != newY || oldW != newW || oldH != newH);
    bool visChanged = cmVisTargetAlpha(oldVis) != cmVisTargetAlpha(newVis);

    // 1. The geometry track, independently of the presence track.
    if (newGone) {
        if (a.hasPresence || visChanged) {
            a.ex = a.hasGeom ? a.px : (a.hasExitBox ? a.ex : oldX);
            a.ey = a.hasGeom ? a.py : (a.hasExitBox ? a.ey : oldY);
            a.ew = a.hasGeom ? a.pw : (a.hasExitBox ? a.ew : oldW);
            a.eh = a.hasGeom ? a.ph : (a.hasExitBox ? a.eh : oldH);
            a.hasExitBox = true;
        }
        a.hasGeom = false;
    } else {
        a.hasExitBox = false;
        if (oldGone) {
            // Entering from GONE: straight at the new box (no fly-in from 0).
            a.hasGeom = false;
            a.px = newX; a.py = newY; a.pw = newW; a.ph = newH;
        } else if (geomChanged) {
            float dur = cmSanitizeDuration(spec.motionDuration);
            a.sx = a.hasGeom ? a.px : oldX;
            a.sy = a.hasGeom ? a.py : oldY;
            a.sw = a.hasGeom ? a.pw : oldW;
            a.sh = a.hasGeom ? a.ph : oldH;
            a.tx = newX; a.ty = newY; a.tw = newW; a.th = newH;
            a.geomStart = now;
            a.geomDuration = dur;
            a.geomHasEasing = dur > 0.0f;
            a.geomEasing = spec.motionEasing;
            a.hasGeom = true;
        }
    }

    // 2. The presence track, only when the target alpha changes.
    a.targetVisibility = newVis;
    if (visChanged) {
        float curAlpha = a.hasPresence ? a.alpha : cmVisTargetAlpha(oldVis);
        float tgtAlpha = cmVisTargetAlpha(newVis);
        if (curAlpha == tgtAlpha) {
            // Hidden <-> hidden (GONE <-> INVISIBLE): silent.
            a.hasPresence = false;
            a.startAlpha = a.targetAlpha = a.alpha = tgtAlpha;
            a.holdingLayout = false;
        } else {
            bool entering = tgtAlpha > curAlpha;
            int seq = entering ? spec.enterSeq : spec.exitSeq;
            float frozenDelay = 0.0f;
            if (seq == 2 /* AFTER */) {
                if (a.hasGeom && !a.isGeomDone(now)) {
                    int64_t elapsed = std::max<int64_t>(0, now - a.geomStart);
                    frozenDelay = cmSanitizeDuration(a.geomDuration - elapsed);
                } else {
                    frozenDelay = cmSanitizeDuration(spec.motionDuration);
                }
            }
            float visDur = cmSanitizeDuration(spec.visibilityDuration);
            a.startAlpha = curAlpha;
            a.targetAlpha = tgtAlpha;
            a.presenceStart = now;
            a.frozenDelay = frozenDelay;
            a.presenceDuration = visDur;
            a.presenceHasEasing = visDur > 0.0f;
            a.presenceEasing = spec.visibilityEasing;
            a.hasPresence = true;
            a.holdingLayout = holdingLayout;
        }
    } else if (!a.hasPresence) {
        float tgtAlpha = cmVisTargetAlpha(newVis);
        a.startAlpha = a.targetAlpha = a.alpha = tgtAlpha;
        a.holdingLayout = false;
    }
    cmAnimEvaluate(a, c, now);
    return a.isActive(now);
}

static bool gCmRelayout = false;   // an animation is running, or ended needing a new layout

// Component.snapToAuthoritativeLayout
static void cmSnap(CmAnimState& st, bool triggerLayout) {
    st.hasAnim = false;
    st.x = st.lx; st.y = st.ly; st.w = st.lw; st.h = st.lh;
    st.vis = st.lvis;
    if (triggerLayout) gCmRelayout = true;
}

// The animation spec a component plays: its own, else the one its parent hands to children
// without one (LayoutComponent.inflate), else AnimationSpec.DEFAULT.
static CmSpec cmSpecFor(RemoteContext& ctx, Operation* op, Operation* parent) {
    auto& ls = getLS(ctx, op);
    inflateLayout(op, ls);
    const AnimationSpec* as = static_cast<AnimationSpec*>(ls.animSpec);
    if (!as && parent) as = static_cast<AnimationSpec*>(getLS(ctx, parent).animSpec);
    cmAnimState(ctx, op).spec = as;
    return cmSpecOf(as);
}

// Component.isHoldingLayoutForBeforeAnimation (compositional): a BEFORE exit keeps the space
// until it ends, and so does a BEFORE enter from INVISIBLE.
static bool cmIsHoldingBefore(const CmAnimState& st, int scheduled, const CmSpec& spec) {
    if (st.firstLayout || !gLayoutAnimationEnabled || !spec.enabled) return false;
    if (st.vis != scheduled) {
        if (visIsVisible(st.vis) && (visIsGone(scheduled) || visIsInvisible(scheduled)))
            return spec.exitSeq == 1;
        if (visIsInvisible(st.vis) && visIsVisible(scheduled)) return spec.enterSeq == 1;
    }
    return false;
}

// The component's scheduled visibility (mScheduledVisibility: its visibility modifier, VISIBLE
// without one; anything unresolved GONE, as ComponentVisibilityOperation reads it).
static int cmScheduledVisibility(Operation* op, RemoteContext& ctx) {
    auto& ls = getLS(ctx, op);
    inflateLayout(op, ls);
    if (ls.visibilityId < 0) return VIS_VISIBLE;
    int v = ctx.getInteger(ls.visibilityId);
    return v == VIS_VISIBLE ? VIS_VISIBLE : v == VIS_INVISIBLE ? VIS_INVISIBLE : VIS_GONE;
}

static void cmPrepareSubtreeForAncestorEnter(RemoteContext& ctx, Operation* op) {
    for (auto* c : getLS(ctx, op).layoutChildren) {
        auto& st = cmAnimState(ctx, c);
        st.hasAnim = false;   // recycleComponentAnimation
        st.firstLayout = true;
        cmPrepareSubtreeForAncestorEnter(ctx, c);
    }
}

// Component.applyCompositionalLayout, then (LayoutManager.layout) the children — none under a
// GONE container, and a container entering from GONE has its subtree snap into place.
// Component.applyCompositionalLayout for one component: its new layout bounds and visibility,
// snapped or animated from the old ones by its spec; the presented bounds follow.
static void cmApplyLayoutSelf(CmAnimState& st, const CmSpec& spec, float x, float y, float w, float h,
                              int targetVisibility, bool selfHidden, bool holdingBefore, int64_t now) {
    float oldX = st.lx, oldY = st.ly, oldW = st.lw, oldH = st.lh;
    int oldVis = st.lvis;
    st.lx = x; st.ly = y; st.lw = w; st.lh = h;
    st.lvis = targetVisibility;
    st.lSelfHidden = selfHidden;

    bool canAnimate = !st.firstLayout && gLayoutAnimationEnabled && spec.enabled;
    if (!canAnimate) {
        cmSnap(st, false);
    } else {
        bool proceed = true;
        if (!st.hasAnim) {
            if (!cmHasAnimatableChange(oldX, oldY, oldW, oldH, oldVis, st.lx, st.ly, st.lw, st.lh,
                                       targetVisibility)) {
                cmSnap(st, false);
                proceed = false;
            } else {
                cmAnimReset(st.anim, st);
                st.hasAnim = true;
            }
        }
        if (proceed) {
            bool active = cmAnimOnLayoutChanged(st.anim, st, oldX, oldY, oldW, oldH, oldVis, st.lx, st.ly,
                                                st.lw, st.lh, st.lvis, spec, holdingBefore, now);
            if (active) {
                st.x = st.anim.px; st.y = st.anim.py; st.w = st.anim.pw; st.h = st.anim.ph;
                // An exit keeps the component VISIBLE so its children paint in the exit layer;
                // anything else shows its new visibility at once.
                if (!st.anim.isExiting()) st.vis = st.lvis;
                gCmRelayout = true;
            } else {
                cmSnap(st, st.anim.holdingLayout);
            }
        }
    }
    st.firstLayout = false;
}

// RootLayoutComponent.layout under COMPOSITIONAL_MEASURE: the root takes the window size
// through its own Component.layout, which animates a resize as any bounds change, with the
// root's spec (AnimationSpec.DEFAULT). Then its tick: the size it presents (and reports).
static void cmApplyRootLayout(RemoteContext& ctx, Operation* root, float w, float h, int64_t now,
                              float& outW, float& outH) {
    auto& st = cmAnimState(ctx, root);
    cmApplyLayoutSelf(st, cmSpecOf(nullptr), 0.0f, 0.0f, w, h, VIS_VISIBLE, false, false, now);
    if (st.hasAnim) {
        cmAnimEvaluate(st.anim, st, now);
        st.x = st.anim.px; st.y = st.anim.py; st.w = st.anim.pw; st.h = st.anim.ph;
        if (st.anim.isDone(now)) cmSnap(st, st.anim.holdingLayout);
        else gCmRelayout = true;
    }
    outW = st.w;
    outH = st.h;
}

static void cmApplyLayoutTree(Operation* op, Operation* parent, RemoteContext& ctx, MeasurePass& measure,
                              int64_t now) {
    int cid = getComponentId(op);
    if (cid == -1 || !measure.contains(cid)) return;
    auto& ls = getLS(ctx, op);
    inflateLayout(op, ls);
    auto& st = cmAnimState(ctx, op);
    ComponentMeasure& m = measure.get(cid);
    CmSpec spec = cmSpecFor(ctx, op, parent);
    bool wasLayoutGone = !st.firstLayout && visIsGone(st.lvis);

    int scheduled = cmScheduledVisibility(op, ctx);
    bool holdingBefore = ls.visibilityId >= 0 && cmIsHoldingBefore(st, scheduled, spec);
    int targetVisibility = holdingBefore ? scheduled : visEffective(m.visibility);
    cmApplyLayoutSelf(st, spec, m.x, m.y, m.w, m.h, targetVisibility, m.selfHidden, holdingBefore, now);

    if (op->opcode() == 217) sSawStateLayout = true;   // the index can flip at any paint
    if (m.isGone()) return;
    if (wasLayoutGone) cmPrepareSubtreeForAncestorEnter(ctx, op);
    if (op->opcode() == 217) {
        // StateLayout.layout: the current state; in a transition the previous state's tree
        // too, each component once (layoutPreviousTreeCompositional), shared ones included.
        auto* sl = static_cast<StateLayout*>(op);
        Operation* cur = stateAt(ls, sl->currentIndex);
        Operation* prev = sl->inTransition ? stateAt(ls, sl->previousIndex) : nullptr;
        if (cur) cmApplyLayoutTree(cur, op, ctx, measure, now);
        if (prev && prev != cur) {
            std::set<Operation*> laid;
            std::vector<Operation*> stack{cur};
            while (!stack.empty()) {
                Operation* o = stack.back(); stack.pop_back();
                if (!o) continue;
                laid.insert(o);
                for (auto* k : getLS(ctx, o).layoutChildren) stack.push_back(k);
            }
            // The shared slots (findAnimatedComponents): per animation id, the last component
            // of each state that carries it.
            std::unordered_map<int, std::vector<Operation*>> shared;
            for (size_t i = 0; i < ls.layoutChildren.size(); i++) {
                std::vector<Operation*> an;
                collectAnimated(ls.layoutChildren[i], ctx, an);
                for (auto* c : an) {
                    auto& v = shared[animationIdOf(c, ctx)];
                    if (v.empty()) v.assign(ls.layoutChildren.size(), nullptr);
                    v[i] = c;
                }
            }
            std::function<void(Operation*, Operation*)> previousTree = [&](Operation* parentOp, Operation* grand) {
                for (auto* child : getLS(ctx, parentOp).layoutChildren) {
                    int aid = animationIdOf(child, ctx);
                    if (aid != -1) {
                        for (auto* s2 : shared[aid]) {
                            if (!s2 || laid.count(s2)) continue;
                            laid.insert(s2);
                            cmApplyLayoutTree(s2, parentOp, ctx, measure, now);
                        }
                    }
                    int ccid = getComponentId(child);
                    if (!laid.count(child) && ccid != -1 && measure.contains(ccid)) {
                        laid.insert(child);
                        cmApplyLayoutTree(child, parentOp, ctx, measure, now);
                    }
                    previousTree(child, parentOp);
                }
                (void) grand;
            };
            previousTree(prev, op);
        }
        return;
    }
    for (auto* child : ls.layoutChildren) cmApplyLayoutTree(child, op, ctx, measure, now);
}

// StateLayout.isLayoutAnimating
static bool cmSubtreeAnimating(RemoteContext& ctx, Operation* op) {
    if (!op) return false;
    if (cmAnimState(ctx, op).hasAnim) return true;
    for (auto* c : getLS(ctx, op).layoutChildren)
        if (cmSubtreeAnimating(ctx, c)) return true;
    return false;
}

// Component.tickAnimationsCompositional, then what applyCompositionalAnimationAsNeeded /
// ComponentAnimation.paintPresented draw, written into the measure the paint reads: the
// presented bounds and visibility, the alpha, and the enter / exit effect.
// A state the StateLayout never laid out keeps the bounds its components were inflated with
// (whatever the shared-element recopy wrote into their measures), the pane hidden by inflate
// (StateLayout.hideLayoutsOtherThan): what its never laid out components present.
static void cmPresentNeverLaidOut(Operation* op, RemoteContext& ctx, MeasurePass& measure, bool pane) {
    int cid = getComponentId(op);
    if (cid == -1 || !cmAnimState(ctx, op).firstLayout) return;
    auto& ls = getLS(ctx, op);
    inflateLayout(op, ls);
    auto& m = measure.get(cid);
    auto exact = [](DimType t) { return t == DimType::EXACT || t == DimType::EXACT_DP; };
    float w = exact(ls.widthType) ? resolveVar(ls.widthValue, ctx) * dimScale(ls.widthType) : 0.0f;
    float h = exact(ls.heightType) ? resolveVar(ls.heightValue, ctx) * dimScale(ls.heightType) : 0.0f;
    m.x = 0; m.y = 0;
    m.w = ls.padBeforeWidth + w;
    m.h = ls.padBeforeHeight + h;
    if (pane) m.visibility = VIS_GONE;
    for (auto* child : ls.layoutChildren) cmPresentNeverLaidOut(child, ctx, measure, false);
}

static void cmTickTree(Operation* op, RemoteContext& ctx, MeasurePass& measure, int64_t now,
                       float parentW, float parentH) {
    int cid = getComponentId(op);
    if (cid == -1 || !measure.contains(cid)) return;
    auto& ls = getLS(ctx, op);
    auto& st = cmAnimState(ctx, op);
    ComponentMeasure& m = measure.get(cid);
    if (st.firstLayout) return;   // never laid out (a GONE container's child)
    if (st.hasAnim) {
        cmAnimEvaluate(st.anim, st, now);
        st.x = st.anim.px; st.y = st.anim.py; st.w = st.anim.pw; st.h = st.anim.ph;
        if (st.anim.isDone(now)) cmSnap(st, st.anim.holdingLayout);
        else gCmRelayout = true;
    }
    m.x = st.x; m.y = st.y; m.w = st.w; m.h = st.h;
    m.visibility = st.vis;
    m.alpha = 1.0f;
    m.effTx = m.effTy = m.effRot = 0.0f;
    m.effScale = 1.0f;
    m.customFn = -1;
    m.particle = -1.0f;
    m.holdExit = false;
    if (st.hasAnim && st.anim.hasPresence) {
        const CmAnimation& a = st.anim;
        bool entering = a.targetAlpha > a.startAlpha;
        int preset = entering ? a.enterPreset : a.exitPreset;
        if (!visIsVisible(m.visibility)) m.visibility = VIS_VISIBLE;   // painted while it animates
        if (a.inFrozenDelay) {
            m.alpha = a.alpha;
        } else if (preset == CM_CUSTOM) {
            int fn = entering ? a.enterFn : a.exitFn;
            if (fn != -1) { m.customFn = fn; m.customProgress = a.presenceProgress; }
        } else if (preset == CM_PARTICLE && !entering) {
            m.particle = a.presenceProgress;
        } else {
            m.alpha = a.alpha;
            float progress = entering ? a.alpha : 1.0f - a.alpha;
            float factor = entering ? 1.0f - progress : progress;
            if (preset == CM_SLIDE_LEFT) m.effTx = -factor * (a.px + a.pw);
            else if (preset == CM_SLIDE_RIGHT) m.effTx = factor * std::max(0.0f, parentW - a.px);
            else if (preset == CM_SLIDE_TOP) m.effTy = -factor * (a.py + a.ph);
            else if (preset == CM_SLIDE_BOTTOM) m.effTy = factor * std::max(0.0f, parentH - a.py);
            else if (preset == CM_ROTATE) {
                m.effRot = (1.0f - a.alpha) * 360.0f;
                m.effScale = std::max(0.0f, a.alpha);
            }
        }
    }
    if (op->opcode() == 217) {
        auto* sl = static_cast<StateLayout*>(op);
        Operation* cur = stateAt(ls, sl->currentIndex);
        Operation* prev = sl->inTransition ? stateAt(ls, sl->previousIndex) : nullptr;
        // StateLayout.paintStateContent: the states other than the current and the previous
        // are GONE, the current one shown.
        for (auto* pane : ls.layoutChildren) {
            if (pane == cur || pane == prev) continue;
            auto& pst = cmAnimState(ctx, pane);
            if (!pst.firstLayout) pst.vis = VIS_GONE;
            else cmPresentNeverLaidOut(pane, ctx, measure, true);
        }
        if (cur) {
            auto& cst = cmAnimState(ctx, cur);
            if (!visIsVisible(cst.vis)) cst.vis = VIS_VISIBLE;
        }
        if (prev && prev != cur) cmTickTree(prev, ctx, measure, now, st.w, st.h);
        if (cur) cmTickTree(cur, ctx, measure, now, st.w, st.h);
        // StateLayout.checkEndOfTransition: once nothing in the current or previous state
        // animates, the transition is over and the previous state goes.
        if (sl->inTransition) {
            if (!cmSubtreeAnimating(ctx, cur) && !cmSubtreeAnimating(ctx, prev)) {
                sl->inTransition = false;
                if (prev && prev != cur) {
                    auto& pst = cmAnimState(ctx, prev);
                    pst.vis = VIS_GONE;
                    int pid = getComponentId(prev);
                    if (pid != -1 && measure.contains(pid)) measure.get(pid).visibility = VIS_GONE;
                }
            } else {
                gCmRelayout = true;
            }
        }
        return;
    }
    for (auto* child : ls.layoutChildren) cmTickTree(child, ctx, measure, now, st.w, st.h);
}

// Component.getMeasureVisibility: the presented visibility while a BEFORE animation holds the
// layout, else the scheduled one.
static int cmHeldVisibility(Operation* op, RemoteContext& ctx, int scheduled) {
    auto& st = cmAnimState(ctx, op);
    if (cmIsHoldingBefore(st, scheduled, cmSpecOf(st.spec))) return st.vis;
    return scheduled;
}

// Component.seedCompositionalTransitionOrigin: the component of the new state starts where its
// counterpart in the previous state is shown.
static void cmSeedTransitionOrigin(RemoteContext& ctx, Operation* target, Operation* source, int64_t now) {
    auto& src = cmAnimState(ctx, source);
    float sx, sy, sw, sh;
    if (src.hasAnim) {
        cmAnimEvaluate(src.anim, src, now);
        sx = src.anim.px; sy = src.anim.py; sw = src.anim.pw; sh = src.anim.ph;
    } else {
        sx = src.lx; sy = src.ly; sw = src.lw; sh = src.lh;
    }
    auto& st = cmAnimState(ctx, target);
    st.hasAnim = false;   // recycleComponentAnimation
    st.firstLayout = false;
    st.lx = sx; st.ly = sy; st.lw = sw; st.lh = sh;
    st.lvis = src.lvis;
    st.x = sx; st.y = sy; st.w = sw; st.h = sh;
}

// StateLayout.markExitingComponentsCompositional: what the previous state shows and the new
// one has no counterpart for leaves at its layout box, GONE.
static void cmMarkExiting(RemoteContext& ctx, MeasurePass& measure, Operation* parent, int curPos,
                          const std::unordered_map<int, std::vector<Operation*>>& painted) {
    for (auto* child : getLS(ctx, parent).layoutChildren) {
        int cid = getComponentId(child);
        if (cid == -1) continue;
        Operation* sharedInNew = nullptr;
        int aid = animationIdOf(child, ctx);
        if (aid != -1 && curPos >= 0) {
            auto it = painted.find(aid);
            if (it != painted.end() && curPos < (int) it->second.size()) sharedInNew = it->second[curPos];
        }
        if (!sharedInNew) {
            auto& st = cmAnimState(ctx, child);
            auto& m = measure.get(cid);
            m.x = st.lx; m.y = st.ly; m.w = st.lw; m.h = st.lh;
            m.visibility = VIS_GONE;
        }
        if (sharedInNew != child) cmMarkExiting(ctx, measure, child, curPos, painted);
    }
}

static void cmStateLayoutMeasured(Operation* op, RemoteContext& ctx, MeasurePass& measure,
                                  const std::vector<Operation*>& panes, int curPos, int prevPos,
                                  const std::unordered_map<int, std::vector<Operation*>>& painted) {
    auto* sl = static_cast<StateLayout*>(op);
    const int64_t now = (int64_t) std::llround(ctx.getAnimationTime() * 1000.0);
    if (sl->measuredIndex != sl->currentIndex) cmAnimState(ctx, op).sharedRefreshed = true;
    // Seed the shared elements once, on the first measure of the new state.
    if (sl->inTransition && curPos != prevPos && prevPos >= 0 && curPos >= 0
        && sl->measuredIndex != sl->currentIndex) {
        for (const auto& kv : painted) {
            const auto& slots = kv.second;
            if (curPos >= (int) slots.size() || prevPos >= (int) slots.size()) continue;
            Operation* cur = slots[curPos];
            Operation* prev = slots[prevPos];
            if (cur && prev && cur != prev && !cmAnimState(ctx, prev).firstLayout)
                cmSeedTransitionOrigin(ctx, cur, prev, now);
        }
    }
    // "Recopy to animationIds the values": each animated component of the current state, in
    // the order collectAnimatedComponents finds them, gives its measure (as it is at that point:
    // an earlier copy may have written it) to every other component of its id's slots (the
    // last of each state, findAnimatedComponents), which is measured at exactly that size.
    if (curPos >= 0 && curPos < (int) panes.size()) {
        std::vector<Operation*> currentAnimated;
        collectAnimated(panes[curPos], ctx, currentAnimated);
        for (auto* c : currentAnimated) {
            auto& cm = measure.get(getComponentId(c));
            cm.visibility = VIS_VISIBLE;
            auto it = painted.find(animationIdOf(c, ctx));
            if (it == painted.end()) continue;
            for (Operation* ac : it->second) {
                if (!ac) continue;
                auto& m2 = measure.get(getComponentId(ac));
                if (ac != c) {
                    const ComponentMeasure copy = measure.get(getComponentId(c));
                    m2.x = copy.x; m2.y = copy.y; m2.w = copy.w; m2.h = copy.h;
                }
                m2.visibility = VIS_VISIBLE;
                if (ac != c) {
                    const ComponentMeasure copy = measure.get(getComponentId(c));
                    measureComponent(ac, ctx.getPaintContext(), ctx, copy.w, copy.w, copy.h, copy.h, measure);
                }
            }
        }
    }
    if (prevPos >= 0 && prevPos != curPos && prevPos < (int) panes.size())
        cmMarkExiting(ctx, measure, panes[prevPos], curPos, painted);
}
