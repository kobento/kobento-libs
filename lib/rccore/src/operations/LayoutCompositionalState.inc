// COMPOSITIONAL_MEASURE animation state (see LayoutCompositional.inc), kept per component in
// the LayoutCache across passes.
#pragma once
// layout/animation/ComponentAnimation.java
struct CmAnimation {
    // geometry track (RectTrack)
    bool hasGeom = false;
    float sx = 0, sy = 0, sw = 0, sh = 0, tx = 0, ty = 0, tw = 0, th = 0;
    int64_t geomStart = 0;
    float geomDuration = 0;
    bool geomHasEasing = false;
    int geomEasing = 0;
    // presence track
    bool hasPresence = false;
    float startAlpha = 1, targetAlpha = 1;
    int64_t presenceStart = 0;
    float frozenDelay = 0, presenceDuration = 0;
    bool presenceHasEasing = false;
    int presenceEasing = 0;
    int targetVisibility = VIS_VISIBLE;
    int enterPreset = 0, exitPreset = 1, enterFn = -1, exitFn = -1;
    bool holdingLayout = false;
    // exit box
    bool hasExitBox = false;
    float ex = 0, ey = 0, ew = 0, eh = 0;
    // presented
    float px = 0, py = 0, pw = 0, ph = 0, alpha = 1, presenceProgress = 0;
    bool inFrozenDelay = false;

    bool isGeomDone(int64_t now) const { return !hasGeom || (now - geomStart) >= geomDuration; }
    bool isPresenceDone(int64_t now) const {
        return !hasPresence || (now - presenceStart) >= (frozenDelay + presenceDuration);
    }
    bool isActive(int64_t now) const { return !isGeomDone(now) || !isPresenceDone(now); }
    bool isDone(int64_t now) const { return isGeomDone(now) && isPresenceDone(now); }
    bool isExiting() const { return hasPresence && targetAlpha == 0.0f; }
};

// Component's compositional fields.
struct CmAnimState {
    bool firstLayout = true;
    float lx = 0, ly = 0, lw = 0, lh = 0;   // mLayoutX / Y / Width / Height
    int lvis = VIS_VISIBLE;                  // mLayoutVisibility
    bool lSelfHidden = false;
    float x = 0, y = 0, w = 0, h = 0;       // mX / mY / mWidth / mHeight (presented)
    int vis = VIS_VISIBLE;                   // mVisibility
    bool hasAnim = false;                    // mComponentAnimation != null
    const AnimationSpec* spec = nullptr;     // the spec it plays (its own or its parent's)
    // A StateLayout whose measured state changed at least once (StateLayout.
    // refreshSharedVisibility): its shared elements take their visibility from it since.
    bool sharedRefreshed = false;
    CmAnimation anim;
};
