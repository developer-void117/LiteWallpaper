#include "mood.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace {

constexpr int kBins = 24;

using Plane = std::vector<std::array<float, 3>>;

// Three box blurs in a row look like one smooth Gaussian blur.
void Blur(Plane& pixels, int width, int height, int radius) {
    Plane line(static_cast<size_t>(std::max(width, height)));
    const auto pass = [&](size_t start, size_t step, int count) {
        std::array<float, 3> sum{};
        const auto at = [&](int i) -> std::array<float, 3>& {
            return pixels[start + step * static_cast<size_t>(std::clamp(i, 0, count - 1))];
        };
        for (int i = -radius; i <= radius; ++i) {
            for (int c = 0; c < 3; ++c) sum[c] += at(i)[c];
        }
        for (int i = 0; i < count; ++i) {
            for (int c = 0; c < 3; ++c) {
                line[i][c] = sum[c] / static_cast<float>(2 * radius + 1);
                sum[c] += at(i + radius + 1)[c] - at(i - radius)[c];
            }
        }
        for (int i = 0; i < count; ++i) at(i) = line[i];
    };
    for (int n = 0; n < 3; ++n) {
        for (int y = 0; y < height; ++y) pass(static_cast<size_t>(y) * width, 1, width);
        for (int x = 0; x < width; ++x) pass(static_cast<size_t>(x), static_cast<size_t>(width), height);
    }
}

}  // namespace

Mood ReadMood(const std::vector<BYTE>& bgra, UINT width, UINT height) {
    Mood mood;
    if (bgra.size() < static_cast<size_t>(width) * height * 4 || !width || !height) return mood;
    const auto pixel = [&](UINT x, UINT y) { return &bgra[(static_cast<size_t>(y) * width + x) * 4]; };

    // How much vivid color there is of each hue.
    std::array<float, kBins> weight{};
    float total = 0, samples = 0;
    for (UINT y = 0; y < height; y += 4) {
        for (UINT x = 0; x < width; x += 4) {
            const BYTE* p = pixel(x, y);
            const float b = p[0] / 255.0f, g = p[1] / 255.0f, r = p[2] / 255.0f;
            const float high = std::max({r, g, b}), low = std::min({r, g, b}), range = high - low;
            ++samples;
            if (range < 0.12f) continue;
            float hue = high == r ? (g - b) / range : high == g ? 2 + (b - r) / range : 4 + (r - g) / range;
            hue = hue < 0 ? hue / 6 + 1 : hue / 6;
            const float vivid = range / high * high * high;
            weight[static_cast<size_t>(hue * kBins) % kBins] += vivid;
            total += vivid;
        }
    }
    const auto strongest = [&](int away, int from) {
        int best = -1;
        for (int i = 0; i < kBins; ++i) {
            const int gap = std::min(std::abs(i - from), kBins - std::abs(i - from));
            if (from >= 0 && (gap < away || gap > kBins / 3)) continue;
            if (best < 0 || weight[i] > weight[best]) best = i;
        }
        return best;
    };
    if (total > samples * 0.02f) {
        const int first = strongest(0, -1), second = strongest(2, first);
        mood.colorful = true;
        mood.hue = (first + 0.5f) / kBins;
        mood.hue2 = second >= 0 && weight[second] > weight[first] * 0.12f ? (second + 0.5f) / kBins
                                                                       : std::fmod(mood.hue + 0.1f, 1.0f);
    }

    Plane small(Mood::kWidth * Mood::kHeight);
    for (UINT y = 0; y < Mood::kHeight; ++y) {
        for (UINT x = 0; x < Mood::kWidth; ++x) {
            const BYTE* p = pixel(x * width / Mood::kWidth, y * height / Mood::kHeight);
            small[y * Mood::kWidth + x] = {float(p[0]), float(p[1]), float(p[2])};
        }
    }
    Blur(small, Mood::kWidth, Mood::kHeight, 9);
    mood.blurred.resize(small.size() * 4);
    for (size_t i = 0; i < small.size(); ++i) {
        for (size_t c = 0; c < 3; ++c) mood.blurred[i * 4 + c] = static_cast<BYTE>(std::clamp(small[i][c], 0.0f, 255.0f));
        mood.blurred[i * 4 + 3] = 255;
    }
    return mood;
}

UINT32 HslToRgb(float hue, float saturation, float lightness) {
    const auto channel = [&](float offset) {
        const float k = std::fmod(offset + hue * 12, 12.0f);
        const float a = saturation * std::min(lightness, 1 - lightness);
        const float v = lightness - a * std::max(-1.0f, std::min({k - 3, 9 - k, 1.0f}));
        return static_cast<UINT32>(std::lround(v * 255));
    };
    return channel(0) << 16 | channel(8) << 8 | channel(4);
}
