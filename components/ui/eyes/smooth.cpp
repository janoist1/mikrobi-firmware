#include "smooth.hpp"

#include "motion.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>

// Each smooth shape is a function that tells for a point how deep it lies inside, in 1/16 pixel,
// or as a negative number how far outside. It never tells more than the true distance. So one look
// at a pixel decides over all pixels as far as that distance reaches, and a row costs about ten
// looks. Only a pixel on the edge is blended with what is below it.
namespace mikrobi::ui {
namespace {

struct Point {
    int x;
    int y;
};

int root(int value) noexcept {
    if (value <= 0) {
        return 0;
    }
    const int bits = 32 - __builtin_clz(static_cast<unsigned>(value));
    int guess = 1 << (bits + 1) / 2; // Less than twice the root, and never below it.
    for (;;) {                       // Newton, from above.
        const int next = (guess + value / guess) / 2;
        if (next >= guess) {
            return guess;
        }
        guess = next;
    }
}

int length(int x, int y) noexcept { return root(x * x + y * y); }

// Which of the 1024 directions, clockwise from the right.
int direction(int x, int y) noexcept {
    const int wide = std::abs(x);
    const int high = std::abs(y);
    const int most = std::max(wide, high);
    if (most == 0) {
        return 0;
    }
    const int ratio = std::min(wide, high) * 256 / most;
    const int octant = ratio * (128 * 256 + 44 * (256 - ratio)) / 65536;
    const int quadrant = high > wide ? 256 - octant : octant;
    const int half = x < 0 ? 512 - quadrant : quadrant;
    return y < 0 ? 1024 - half : half;
}

class Lens {
  public:
    explicit Lens(const Fine &fine) noexcept
        : half_{fine.width / 2, fine.height / 2},
          radius_(std::clamp<int>(fine.radius, 0, std::min(half_.x, half_.y))),
          upper_(fine.upper - half_.y), lower_(half_.y - fine.lower),
          curve_(std::min<int>(fine.lower, fine.height * 11 / 64)),
          slope_(fine.tilt * 1024 / std::max(1, half_.x)),
          level_(1024 * 1024 / std::max(1024, length(1024, slope_))),
          lids_{fine.upper != 0 || fine.tilt != 0, fine.lower != 0} {}

    int depth(Point p) const noexcept {
        const int x = std::abs(p.x) - half_.x + radius_;
        const int y = std::abs(p.y) - half_.y + radius_;
        int depth = radius_ - (x > 0 && y > 0 ? length(x, y) : std::max(x, y));
        if (lids_[0]) {
            depth = std::min(depth, (p.y - upper_ + p.x * slope_ / 1024) * level_ / 1024);
        }
        if (lids_[1]) {
            const int side = std::min(std::abs(p.x), half_.x) * 64 / std::max(1, half_.x);
            const int edge = lower_ + curve_ * side * side / 4096;
            depth = std::min(depth, (edge - p.y) * 3 / 4); // The curve rises by less than 1.
        }
        return depth;
    }

  private:
    Point half_;
    int radius_;
    int upper_, lower_; // Where the lids end in the middle.
    int curve_;
    int slope_, level_;
    std::array<bool, 2> lids_;
};

// Heart and drop: a round lobe whose outline runs into the tip along a wider circle. Both halves
// are alike. All in 1/1024 of the width, with the tip at the bottom.
struct Outline {
    Point lobe;
    int lobe_radius;
    Point wide;
    int wide_radius;
    int notch; // Where the lobes of both halves meet.
    int height;
};
constexpr Outline heart{{236, -159}, 276, {-395, -454}, 973, -302, 870};
constexpr Outline drop{{0, -461}, 512, {-1215, -274}, 1741, -973, 1946};

class Pointed {
  public:
    Pointed(const Fine &fine, const Outline &outline, bool upright) noexcept
        : lobe_{scaled(outline.lobe.x, fine), scaled(outline.lobe.y, fine)},
          wide_{scaled(outline.wide.x, fine), scaled(outline.wide.y, fine)},
          lobe_radius_(scaled(outline.lobe_radius, fine)),
          wide_radius_(scaled(outline.wide_radius, fine)), notch_(scaled(outline.notch, fine)),
          squash_(
              std::clamp(fine.height * 256 / std::max(1, scaled(outline.height, fine)), 16, 256)),
          sign_(upright ? -1 : 1) {}

    int depth(Point p) const noexcept {
        const int x = std::abs(p.x);
        const int y = sign_ * p.y * 256 / squash_;
        const bool side = (lobe_.x - wide_.x) * (y - wide_.y) > (lobe_.y - wide_.y) * (x - wide_.x);
        const int depth =
            side ? std::min(wide_radius_ - length(x - wide_.x, y - wide_.y), length(x, y - notch_))
                 : lobe_radius_ - length(x - lobe_.x, y - lobe_.y);
        return depth * squash_ / 256;
    }

  private:
    static int scaled(int share, const Fine &fine) noexcept { return share * fine.width / 1024; }
    Point lobe_, wide_;
    int lobe_radius_, wide_radius_, notch_;
    int squash_;
    int sign_;
};

class Star {
  public:
    explicit Star(const Fine &fine) noexcept
        : tip_(fine.width / 2), waist_(tip_ / 5),
          norm_(std::max(1, length(waist_, tip_ - waist_))) {}
    int depth(Point p) const noexcept {
        const int far = std::max(std::abs(p.x), std::abs(p.y));
        const int near = std::min(std::abs(p.x), std::abs(p.y));
        return ((tip_ - far) * waist_ - near * (tip_ - waist_)) / norm_;
    }

  private:
    int tip_, waist_, norm_;
};

class Spiral {
  public:
    explicit Spiral(const Fine &fine) noexcept
        : stroke_(fine.radius / 2), start_(fine.width / 25), growth_(fine.width / 2 - start_),
          squash_(std::clamp(fine.height * 256 / std::max<int>(1, fine.width), 16, 256)),
          end_{(start_ + growth_) * cosine(whole) / 1024, (start_ + growth_) * sine(whole) / 1024} {
    }
    int depth(Point p) const noexcept {
        const int y = p.y * 256 / squash_;
        const int from_center = length(p.x, y);
        const int angle = direction(p.x, y);
        // The nearest of the arms in this direction.
        const int arm = (from_center - start_) * whole / std::max(1, growth_) - angle;
        const int along = angle + 1024 * std::clamp((arm + 512) / 1024, 0, (whole - angle) / 1024);
        int near = std::abs(from_center - start_ - growth_ * along / whole);
        if (along < 1024) { // Beside the ends there is no arm, so they count too.
            near = std::min(near, length(p.x - start_, y));
        } else if (along > whole - 1024) {
            near = std::min(near, length(p.x - end_.x, y - end_.y));
        }
        // An arm is not quite a circle, so the distance is a little shorter.
        return (stroke_ - near) * squash_ / 256 * 7 / 8;
    }

  private:
    static constexpr int whole = 2662; // 2.6 turns.
    int stroke_, start_, growth_, squash_;
    Point end_;
};

// Lines between points in 1/64 of half the size, with round ends.
struct Path {
    std::array<std::array<std::int8_t, 2>, 9> points{};
    std::size_t size{};
};
constexpr Path arch{{{{-64, 64},
                      {-48, 8},
                      {-32, -32},
                      {-16, -56},
                      {0, -64},
                      {16, -56},
                      {32, -32},
                      {48, 8},
                      {64, 64}}},
                    9};
constexpr Path chevron{{{{-64, -64}, {64, 0}, {-64, 64}}}, 3};
constexpr Path zed{{{{-64, -64}, {64, -64}, {-64, 64}, {64, 64}}}, 4};
constexpr Path hook{{{{-64, -13},
                      {-51, -46},
                      {0, -64},
                      {51, -46},
                      {64, -13},
                      {54, 23},
                      {26, 39},
                      {6, 49},
                      {0, 64}}},
                    9};
constexpr Path ear{{{{-64, -64}, {31, -34}, {64, 0}, {31, 34}, {-64, 64}}}, 5};

class Stroke {
  public:
    Stroke(const Fine &fine, const Path &path) noexcept : stroke_(fine.radius / 2) {
        for (std::size_t i = 0; i < path.size; ++i) {
            const Point at{path.points[i][0] * fine.width / 128,
                           path.points[i][1] * fine.height / 128};
            if (i == 0) {
                first_ = at;
            } else {
                steps_[size_++] = {at.x - before_.x, at.y - before_.y};
            }
            before_ = at;
        }
    }
    int depth(Point p) const noexcept {
        int nearest = INT32_MAX;
        Point from{p.x - first_.x, p.y - first_.y};
        for (std::size_t i = 0; i < size_; ++i) {
            const auto step = steps_[i];
            const int whole = step.x * step.x + step.y * step.y;
            const int along = from.x * step.x + from.y * step.y;
            const Point rest{from.x - step.x, from.y - step.y};
            Point away = from;
            if (along >= whole) {
                away = rest;
            } else if (along > 0) {
                const int share = whole < 65536 ? along * 256 / whole : along / (whole / 256);
                away = {from.x - step.x * share / 256, from.y - step.y * share / 256};
            }
            nearest = std::min(nearest, away.x * away.x + away.y * away.y);
            from = rest;
        }
        return stroke_ - root(nearest);
    }

  private:
    int stroke_;
    Point first_{}, before_{};
    std::array<Point, 8> steps_{};
    std::size_t size_{};
};

template <class Form> void fill(const Strip &strip, const Shape &shape, const Form &form) noexcept {
    const auto &box = shape.box;
    const int left = std::max(0, box.x);
    const int right = std::min<int>(strip.width, box.x + box.width);
    const int first = std::max<int>(strip.y, box.y);
    const int last = std::min<int>(strip.y + strip.rows, box.y + box.height);
    const int cosine_ = cosine(shape.fine.turn);
    const int sine_ = sine(shape.fine.turn);
    for (int y = first; y < last; ++y) {
        auto *line = strip.pixels + static_cast<std::size_t>(y - strip.y) * strip.width;
        const int down = 16 * (y - box.y) + 8 - shape.fine.y;
        for (int x = left; x < right;) {
            const int across = 16 * (x - box.x) + 8 - shape.fine.x;
            const int depth =
                form.depth(shape.fine.turn == 0 ? Point{across, down}
                                                : Point{(across * cosine_ + down * sine_) / 1024,
                                                        (down * cosine_ - across * sine_) / 1024});
            const int run = std::min(right - x, std::max(1, 1 + (std::abs(depth) - 12) / 16));
            if (depth >= 8) {
                std::fill_n(line + x, run, shape.color);
            } else if (depth > -8) {
                line[x] = blend(line[x], shape.color, static_cast<unsigned>(2 * (depth + 8)));
            }
            x += run;
        }
    }
}

} // namespace

void paint_smooth(const Strip &strip, const Shape &shape) noexcept {
    const auto &fine = shape.fine;
    switch (shape.kind) {
    case Kind::eye:
        return fill(strip, shape, Lens(fine));
    case Kind::heart:
        return fill(strip, shape, Pointed(fine, heart, false));
    case Kind::drop:
        return fill(strip, shape, Pointed(fine, drop, true));
    case Kind::star:
        return fill(strip, shape, Star(fine));
    case Kind::spiral:
        return fill(strip, shape, Spiral(fine));
    case Kind::arch:
        return fill(strip, shape, Stroke(fine, arch));
    case Kind::chevron:
        return fill(strip, shape, Stroke(fine, chevron));
    case Kind::zed:
        return fill(strip, shape, Stroke(fine, zed));
    case Kind::hook:
        return fill(strip, shape, Stroke(fine, hook));
    case Kind::ear:
        return fill(strip, shape, Stroke(fine, ear));
    default:
        return;
    }
}

} // namespace mikrobi::ui
