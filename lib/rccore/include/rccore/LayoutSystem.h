#pragma once
#include <unordered_map>
#include <vector>
#include <algorithm>
#include <cmath>

namespace rccore {

class Operation;
class RemoteContext;
class PaintContext;

// ── Dimension types (matching Java DimensionModifierOperation.Type) ─
enum class DimType {
    EXACT = 0,
    FILL = 1,
    WRAP = 2,
    WEIGHT = 3,
    INTRINSIC_MIN = 4,
    INTRINSIC_MAX = 5,
    EXACT_DP = 6,
    FILL_PARENT_MAX_WIDTH = 7,
    FILL_PARENT_MAX_HEIGHT = 8,
};

// ── Positioning constants ────────────────────────────────────────────
constexpr int POS_START = 1;
constexpr int POS_CENTER = 2;
constexpr int POS_END = 3;
constexpr int POS_TOP = 4;
constexpr int POS_BOTTOM = 5;
constexpr int POS_SPACE_BETWEEN = 6;
constexpr int POS_SPACE_EVENLY = 7;
constexpr int POS_SPACE_AROUND = 8;

// ── Visibility constants ─────────────────────────────────────────────
constexpr int VIS_GONE = 0;
constexpr int VIS_VISIBLE = 1;
constexpr int VIS_INVISIBLE = 2;
// Component.Visibility overrides, set on top of the base value by a parent under
// COMPOSITIONAL_MEASURE (a collapsible or fitBox dropping a child): they win over it.
constexpr int VIS_OVERRIDE_GONE = 16;
constexpr int VIS_OVERRIDE_VISIBLE = 32;
constexpr int VIS_OVERRIDE_INVISIBLE = 64;
// Component.Visibility.isGone / isVisible / isInvisible / clearOverride.
inline bool visIsGone(int v) { return (v >> 4) > 0 ? (v & VIS_OVERRIDE_GONE) != 0 : v == VIS_GONE; }
inline bool visIsVisible(int v) { return (v >> 4) > 0 ? (v & VIS_OVERRIDE_VISIBLE) != 0 : v == VIS_VISIBLE; }
inline bool visIsInvisible(int v) { return (v >> 4) > 0 ? (v & VIS_OVERRIDE_INVISIBLE) != 0 : v == VIS_INVISIBLE; }
inline int visClearOverride(int v) { return v & 15; }
// The value a component shows: its override if it has one, else its own.
inline int visEffective(int v) { return visIsGone(v) ? VIS_GONE : visIsInvisible(v) ? VIS_INVISIBLE : visIsVisible(v) ? VIS_VISIBLE : (v & 15); }

// ── ComponentMeasure ─────────────────────────────────────────────────
struct ComponentMeasure {
    int id = -1;
    float x = 0, y = 0, w = 0, h = 0;
    int visibility = VIS_VISIBLE;
    // Opacity applied at paint time. Driven by the layout-animation subsystem
    // (enter/exit fades); 1.0 for everything not currently fading.
    float alpha = 1.0f;
    // The enter/exit effect drawn this frame (AnimateMeasure.paint): a translation (slides),
    // a rotation and scale about the centre (ROTATE), or a custom visibility function run
    // with this progress (customFn != -1). Paint-time only, like alpha.
    float effTx = 0.0f, effTy = 0.0f, effRot = 0.0f, effScale = 1.0f;
    int customFn = -1;
    // An exit drawn as ParticleAnimation (PARTICLE, and any exit effect AnimateMeasure.paint
    // has no case for): its visibility progress, -1 when not.
    float particle = -1.0f;
    float customProgress = 0.0f;

    // The measure cache (Java ComponentMeasure.setCachedConstraints / hasCachedConstraints):
    // the constraints of the last measure in pass `cachePass`. A measure asking again in the
    // same pass with exactly the same constraints keeps the result (COMPOSITIONAL_MEASURE
    // allows no loose match: allowLooseConstraintCache).
    uint64_t cachePass = 0;
    float cMinW = -1, cMaxW = -1, cMinH = -1, cMaxH = -1;
    void setCachedConstraints(uint64_t pass, float minW, float maxW, float minH, float maxH) {
        cachePass = pass; cMinW = minW; cMaxW = maxW; cMinH = minH; cMaxH = maxH;
    }
    bool hasCachedConstraints(uint64_t pass, float minW, float maxW, float minH, float maxH) const {
        return cachePass == pass
            && cMinW == minW && cMaxW == maxW && cMinH == minH && cMaxH == maxH;
    }

    // COMPOSITIONAL_MEASURE: the component hid itself in its last measure (a collapsible none
    // of whose children fit, a fitBox none of whose children fit): ComponentMeasure.mSelfHidden.
    bool selfHidden = false;

    bool isGone() const { return visIsGone(visibility); }
    bool isVisible() const { return visIsVisible(visibility); }
    bool isInvisible() const { return visIsInvisible(visibility); }
    // ComponentMeasure.clearVisibilityOverride / addVisibilityOverride.
    void clearVisibilityOverride() { visibility = visClearOverride(visibility); }
    void addVisibilityOverride(int ov) { visibility = visClearOverride(visibility) | (ov & ~15); }
    // ComponentMeasure.clearCache.
    void clearCache() { cachePass = 0; }

    bool sameBounds(const ComponentMeasure& o) const {
        return x == o.x && y == o.y && w == o.w && h == o.h && visibility == o.visibility;
    }
};

// ── MeasurePass ──────────────────────────────────────────────────────
class MeasurePass {
public:
    void clear() { mMap.clear(); }

    ComponentMeasure& get(int componentId) {
        auto it = mMap.find(componentId);
        if (it == mMap.end()) {
            ComponentMeasure m;
            m.id = componentId;
            mMap[componentId] = m;
            return mMap[componentId];
        }
        return it->second;
    }

    bool contains(int id) const { return mMap.count(id) > 0; }

private:
    std::unordered_map<int, ComponentMeasure> mMap;
};

// ── LayoutCompute info (per-child modifier) ─────────────────────────
struct LayoutComputeInfo {
    int type = 0;        // 0 = TYPE_MEASURE, 1 = TYPE_POSITION
    int boundsId = 0;    // ID of DataDynamicListFloat
    Operation* op = nullptr;  // the LayoutCompute operation (has child expressions)
};

// ── LayoutState: common state for layout containers ──────────────────
struct LayoutState {
    // Sizing from modifiers
    DimType widthType = DimType::WRAP;
    float widthValue = 0;
    DimType heightType = DimType::WRAP;
    float heightValue = 0;

    // Accumulated padding from modifiers
    float paddingLeft = 0, paddingTop = 0, paddingRight = 0, paddingBottom = 0;
    // Padding declared *before* the size modifier — the only padding that adds to
    // an explicit width/height. The reference stops walking modifiers at the size
    // modifier, so `.width(200).padding(30)` is 200 wide with 140 of content while
    // `.padding(30).width(200)` is 260 wide. That is Compose's modifier-order rule.
    float padBeforeWidth = 0, padBeforeHeight = 0;
    // Id of the integer variable driving this component's visibility, or -1.
    // Resolved on every measure, as the reference does in
    // ComponentVisibilityOperation.evaluateInLayout — a value that is never
    // written resolves to GONE.
    int visibilityId = -1;

    // Background modifier (traced only)
    bool hasBg = false;

    // Offset modifier
    float offsetX = 0, offsetY = 0;
    bool hasOffset = false;
    Operation* ripple = nullptr;     // the component's ModifierRipple, if it has one
    Operation* animSpec = nullptr;   // its ANIMATION_SPEC modifier (14), if it has one
    // MODIFIER_COLLAPSIBLE_PRIORITY (235): how long it stays in a collapsible row/column.
    bool hasCollapsePriority = false;
    float collapsePriority = 0.0f;

    // GraphicsLayer opacity (attrId 11); may be a NaN-encoded expression variable.
    float glAlpha = 1.0f;
    bool hasGlAlpha = false;
    Operation* graphicsLayer = nullptr;   // its GraphicsLayerModifier (224), for the transform
    // GraphicsLayer blur render effect (attrId 17/18).
    float glBlurX = 0.0f, glBlurY = 0.0f;
    bool hasGlBlur = false;

    // Clip modifiers
    bool hasClipRect = false;
    bool hasRoundedClipRect = false;

    // Scroll modifier
    bool hasScroll = false;
    int scrollDirection = 0; // 0 = vertical, 1 = horizontal (matches Java)
    float scrollPosition = 0; // NaN-encoded variable reference
    float scrollMaxNan = 0;   // NaN-encoded ID for max scroll variable
    float scrollNotchNan = 0; // NaN-encoded ID for notch/content dimension variable
    Operation* scrollOp = nullptr; // the ModifierScroll (holds the drag offset)
    Operation* marqueeOp = nullptr; // its ModifierMarquee (a horizontal ScrollDelegate)
    // Computed during scroll-aware measurement
    float scrollContentDimension = 0;
    float scrollHostDimension = 0;

    // Extracted layout children
    std::vector<Operation*> layoutChildren;

    // Canvas draw operations (to run directly in PAINT mode)
    std::vector<Operation*> canvasOps;

    // CanvasContent component IDs (to inherit parent canvas dimensions)
    std::vector<int> canvasContentIds;
    std::vector<int> layoutContentIds;   // LayoutComponentContent ids: the full size

    // All data/expression operations (to run in DATA mode)
    std::vector<Operation*> dataOps;
    // The data operations at the component's own level (not in its content, not in a
    // modifier): Java's ComponentData in the component's list, which hasDynamicComputes reads.
    std::vector<Operation*> componentDataOps;
    // Measure-cache memos for this pass (the states are rebuilt every pass): -1 unknown.
    int dynamicMemo = -1, childComputedMemo = -1;

    // LayoutCompute modifiers (expression-driven custom measure/position)
    std::vector<LayoutComputeInfo> measureComputes;   // TYPE_MEASURE (0)
    std::vector<LayoutComputeInfo> positionComputes;   // TYPE_POSITION (1)

    // AlignBy modifier (baseline alignment in Rows)
    float alignByLine = 0;  // NaN-encoded baseline ID or literal value
    bool hasAlignBy = false;

    // The text's ascent alone (CoreText.mBaseline), padding left out, captured during its
    // measure with the component's own typeface applied: an alignBy aligns on it.
    float textAscent = 0;

    // The modifiers that paint or move the canvas, in list order (padding, background,
    // border, clip, rounded clip, offset, ripple). ComponentModifiers.paint walks them in
    // order: each padding translates by its start/top and shrinks the size the later
    // decorators are laid out at, so a padding before a background is a margin.
    struct PaintMod {
        Operation* op = nullptr;
        float l = 0, t = 0, r = 0, b = 0;   // a padding's insets (px), else 0
    };
    std::vector<PaintMod> paintMods;

    float autoFontSize = -1;   // CoreText autosize: the size measure chose (paint uses it)
    // CoreText.mTextW / mTextH, the text's laid-out size before the bounds clamp it, when the
    // measure knows it (the closed-form model); -1 otherwise.
    float textMeasuredW = -1, textMeasuredH = -1;

    // ── COMPOSITIONAL_MEASURE (measure policy 5) ──
    // The component's modifiers in declaration order (ComponentModifiers.mList), and its first
    // width / height modifier (LayoutComponent.mWidthModifier / mHeightModifier).
    std::vector<Operation*> mods;
    Operation* firstWidthMod = nullptr;
    Operation* firstHeightMod = nullptr;
    // ComponentModifiers' layout frames: [originX, originY, width, height] per modifier, and the
    // inner content frame, set by the compositional measure (hasFrames).
    std::vector<float> frames;
    bool hasFrames = false;
    float contentOX = 0, contentOY = 0, contentW = 0, contentH = 0;

    bool inflated = false;
};

// Text the last paint could not fit (see paintTextLines): a renderer resets the counts
// before a frame and reports them after it.
struct TextOverflowCounts {
    int truncated = 0;    // lines lost to maxLines (no ellipsis)
    int clipped = 0;      // wider or taller than the box, cut at its edge or drawn past it
    int ellipsized = 0;   // ends in an ellipsis: overflow by design
    // The first few, so a report can name them: {kind, the text's start}.
    std::vector<std::pair<std::string, std::string>> examples;
    // Parallel to examples: the characters an ellipsized line kept, -1 when not ellipsized.
    std::vector<int> shown;
};
void resetTextOverflowCounts();
TextOverflowCounts textOverflowCounts();

// Children the last layout placed past their parent's content box (a drawing taller than
// the widget it sits in), distinct, with the first few named. Reset by the layout itself.
struct LayoutOverflowCounts {
    int components = 0;
    std::vector<std::string> examples;   // "Canvas#-12 88x88 at 14,14 in 332x80: 22 px below"
    // Visible children the settled layout gave no size (a weight next to a widthIn, a
    // collapsible that dropped everything), except ones asked to be 0 (a size: 0 canvas).
    int zeroSize = 0;
    std::vector<std::string> zeroSizeExamples;   // "CanvasLayout#-12 0x88 in Row#-5 (weight)"
    // Children a collapsible layout dropped for want of room (by priority, lowest first).
    int collapsed = 0;
    std::vector<std::string> collapsedExamples;  // "RowLayout#-9 in CollapsibleColumn#-5 (priority 2)"
    // Containers their own visibility hid, beside others like them (a row of a list).
    int hidden = 0;
    std::vector<std::string> hiddenExamples;     // "LAYOUT_COLUMN#-9 in LAYOUT_COLUMN#-5 (1 of 3 like it hidden)"
};
// COMPOSITIONAL_MEASURE hit testing: whether the component was laid out with modifier frames;
// a modifier's live frame [x, y, w, h] in the component's own coordinates (its offsets before
// it included: ComponentModifiers.getModifierLiveOrigin); whether a component-local point is in
// an interactive modifier's frame (ComponentModifiers.containsInteractiveFrame).
bool layoutHasModifierFrames(RemoteContext& ctx, const Operation* component);
// The component's evaluated z-index (LayoutComponent.getZIndex); false when it has none.
bool layoutZIndex(RemoteContext& ctx, const Operation* component, float& z);
bool layoutModifierFrame(RemoteContext& ctx, const Operation* component, const Operation* modifier,
                         float frame[4]);
bool layoutContainsInteractiveFrame(RemoteContext& ctx, const Operation* component, float lx, float ly);

// The animation id a layout component was declared with (-1 for none or not a component).
int layoutDeclaredAnimationId(const Operation* component);

LayoutOverflowCounts layoutOverflowCounts();
void resetLayoutOverflowCounts();

} // namespace rccore
