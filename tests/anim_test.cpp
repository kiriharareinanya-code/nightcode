#include <cassert>
#include <cmath>
#include <cstdio>

#include "anim.hpp"

int main() {
    // Easing bounds and monotonicity
    assert(std::fabs(nc::easeOutCubic(0.0f) - 0.0f) < 1e-5f);
    assert(std::fabs(nc::easeOutCubic(1.0f) - 1.0f) < 1e-5f);
    assert(nc::easeOutCubic(0.5f) > 0.8f);  // fast start, gentle finish
    assert(std::fabs(nc::easeOutCubic(-0.2f) - 0.0f) < 1e-5f);
    assert(std::fabs(nc::easeOutCubic(1.5f) - 1.0f) < 1e-5f);

    assert(std::fabs(nc::easeOutQuad(0.0f) - 0.0f) < 1e-5f);
    assert(std::fabs(nc::easeOutQuad(1.0f) - 1.0f) < 1e-5f);
    assert(std::fabs(nc::easeOutQuad(0.5f) - 0.75f) < 1e-5f);

    // Color interpolation
    nc::Rgba a{0, 100, 200, 0};
    nc::Rgba b{200, 200, 100, 255};
    nc::Rgba mid = nc::lerpColor(a, b, 0.5f);
    assert(mid.r == 100 && mid.g == 150 && mid.b == 150 && mid.a == 128);
    nc::Rgba start = nc::lerpColor(a, b, -1.0f);
    assert(start.r == a.r && start.g == a.g && start.b == a.b && start.a == a.a);
    nc::Rgba end = nc::lerpColor(a, b, 2.0f);
    assert(end.r == b.r && end.g == b.g && end.b == b.b && end.a == b.a);

    // Tween progression and settling
    nc::setAnimationsEnabled(true);
    nc::Tween tw;
    tw.snap(0.0f);
    assert(!tw.active && std::fabs(tw.value) < 1e-5f);
    tw.start(10.0f, 100, 1000);
    assert(tw.active);
    assert(tw.step(1050));
    assert(tw.value > 8.0f && tw.value < 10.0f);
    assert(tw.step(1100));
    assert(!tw.active && std::fabs(tw.value - 10.0f) < 1e-5f);
    assert(!tw.step(1120));

    // Disabled animations snap immediately
    nc::setAnimationsEnabled(false);
    tw.start(2.0f, 150, 2000);
    assert(!tw.active && std::fabs(tw.value - 2.0f) < 1e-5f);
    nc::setAnimationsEnabled(true);

    // SmoothScrollState convergence and clamping
    nc::SmoothScrollState sc;
    sc.addDelta(6.0, 10, 50, 1000);
    assert(sc.active);
    int pos = 10;
    uint64_t t = 1000;
    for (int i = 0; i < 30 && sc.active; ++i) {
        t += 16;
        pos += sc.step(t, pos, 50);
    }
    assert(!sc.active);
    assert(pos == 16);

    // Clamping to [0, max]
    sc.reset();
    sc.addDelta(100.0, 40, 50, 2000);
    pos = 40;
    t = 2000;
    for (int i = 0; i < 40 && sc.active; ++i) {
        t += 16;
        pos += sc.step(t, pos, 50);
    }
    assert(!sc.active);
    assert(pos == 50);

    std::puts("anim_test: all checks passed");
    return 0;
}
