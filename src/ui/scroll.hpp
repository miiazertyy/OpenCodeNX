// scroll.hpp — scrolling that feels like a phone, shared by every scrollable
// area of the console UI (chat, lists, dialogs). No SDL here, so the unit
// tests can drive it.
//
// Units are pixels and seconds. `pos` is how far the content is scrolled
// (0 = top); the content moves opposite to `pos`.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace oc::ui {

struct Scroller {
    float pos = 0;     // px from the top of the content
    float vel = 0;     // px/s, positive scrolls down (fling)
    float max = 0;     // largest in-bounds pos
    bool held = false; // a finger is on it

    static constexpr float kFriction = 2.6f;    // fling decay per second (e^-k)
    static constexpr float kSpring = 18.0f;     // how fast an overscroll settles
    static constexpr float kResist = 0.4f;      // finger movement past an end
    static constexpr float kMaxOver = 90.0f;    // furthest past an end
    static constexpr float kMinVel = 12.0f;     // slower than this stops

    void set_max(float m) {
        max = std::max(0.0f, m);
        if (!held && vel == 0.0f) pos = std::clamp(pos, 0.0f, max);
    }
    bool out_of_bounds() const { return pos < 0.0f || pos > max; }
    bool moving() const { return vel != 0.0f || (!held && out_of_bounds()); }

    // A finger touched the area: stop any fling and follow the finger.
    // Returns true when it caught a moving list (that touch is not a tap).
    bool grab() {
        bool caught = std::fabs(vel) > 60.0f;
        vel = 0;
        held = true;
        return caught;
    }
    // The finger moved by dy (positive = down): the content follows it.
    void drag(float dy) {
        float d = -dy;
        if ((pos <= 0.0f && d < 0.0f) || (pos >= max && d > 0.0f)) d *= kResist;
        pos = std::clamp(pos + d, -kMaxOver, max + kMaxOver);
    }
    // The finger lifted while moving at finger_vy px/s (positive = down).
    void release(float finger_vy) {
        held = false;
        vel = out_of_bounds() ? 0.0f : -finger_vy;
        if (std::fabs(vel) < kMinVel * 4) vel = 0;
        vel = std::clamp(vel, -9000.0f, 9000.0f);
    }
    // An immediate scroll (wheel, buttons, stick); stops a fling.
    void by(float px) {
        vel = 0;
        pos = std::clamp(pos + px, 0.0f, max);
    }
    void to(float p) {
        vel = 0;
        pos = std::clamp(p, 0.0f, max);
    }
    // Keeps [top, top + h) inside a view of view_h pixels.
    void reveal(float top, float h, float view_h) {
        vel = 0;
        if (top < pos) pos = top;
        else if (top + h > pos + view_h) pos = top + h - view_h;
        pos = std::clamp(pos, 0.0f, max);
    }
    // Advances a fling or an overscroll; true while still moving.
    bool step(float dt) {
        if (held || dt <= 0.0f) return false;
        dt = std::min(dt, 0.1f);
        if (vel != 0.0f) {
            pos += vel * dt;
            float decay = out_of_bounds() ? 28.0f : kFriction;
            vel *= std::exp(-decay * dt);
            if (pos < -kMaxOver || pos > max + kMaxOver) vel = 0;
            if (std::fabs(vel) < kMinVel) vel = 0;
            pos = std::clamp(pos, -kMaxOver, max + kMaxOver);
        }
        if (vel == 0.0f && out_of_bounds()) {
            float target = pos < 0.0f ? 0.0f : max;
            pos += (target - pos) * (1.0f - std::exp(-kSpring * dt));
            if (std::fabs(target - pos) < 0.5f) pos = target;
        }
        return moving();
    }
};

// Finger velocity from recent moves (px/s), smoothed like TomoToolNX's: a
// finger that stopped before lifting does not fling.
struct VelocityTracker {
    float vy = 0;
    int64_t last_ms = 0;
    void reset(int64_t now) { vy = 0; last_ms = now; }
    void add(float dy, int64_t now) {
        int64_t dt = now - last_ms;
        if (dt <= 0) return;
        float inst = dy * 1000.0f / (float)dt;
        vy = vy * 0.6f + inst * 0.4f;
        last_ms = now;
    }
    float at_release(int64_t now) const { return now - last_ms > 80 ? 0.0f : vy; }
};

// Analog stick (-1..1) → scroll speed in px/s: a dead zone, then a curve so a
// small push is slow and precise and a full push is fast.
inline float stick_speed(float v, float max_px_s = 1800.0f) {
    const float dead = 0.15f;
    float a = std::fabs(v);
    if (a < dead) return 0.0f;
    float k = (a - dead) / (1.0f - dead);
    return (v < 0 ? -1.0f : 1.0f) * k * k * max_px_s;
}

// Analog stick → menu steps, like holding the d-pad: one step when pushed,
// then repeats after a pause, faster the further it is pushed (about 4 to
// 14 rows a second).
struct StickStepper {
    int dir = 0;          // -1, 0, 1
    int64_t next_ms = 0;
    bool repeat = false;  // the last step was a repeat (not the first push)
    static constexpr float kOn = 0.45f;     // push needed to start
    static constexpr float kOff = 0.30f;    // release below this
    static constexpr int kFirstDelay = 340; // ms before repeating
    // Returns -1/+1 when a step should happen now, else 0.
    int update(float v, int64_t now) {
        float a = std::fabs(v);
        int d = v < 0 ? -1 : 1;
        if (dir == 0 || a < kOff || d != dir) {
            if (a >= kOn) {
                dir = d;
                next_ms = now + kFirstDelay;
                repeat = false;
                return dir;
            }
            dir = 0;
            return 0;
        }
        if (now >= next_ms) {
            float k = std::clamp((a - kOn) / (1.0f - kOn), 0.0f, 1.0f);
            next_ms = now + (int64_t)(260.0f - 190.0f * k);
            repeat = true;
            return dir;
        }
        return 0;
    }
};

}  // namespace oc::ui
