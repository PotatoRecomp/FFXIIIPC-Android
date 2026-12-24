#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

/* How many frames LSFG adds after each frame of the game to reach a target FPS.
 * Fixed modes (2x, 3x, 4x) always add the same number, unless that would be more than the target.
 *
 * The number follows the FPS measured while LSFG runs, so its own cost is part of the measurement. The fraction is
 * carried over: 0.5 means one added frame after every second frame of the game. Plain arithmetic, tested on a PC. */
namespace ff13 {

class AdaptiveRate {
public:
    void setMode(double target, int maxGen, bool fixed) {
        if (target == m_target && maxGen == m_maxGen && fixed == m_fixed) return;
        *this = AdaptiveRate();
        m_target = target;
        m_maxGen = maxGen;
        m_fixed  = fixed;
        if (fixed) {
            m_resting = false;
            m_gen     = maxGen;
            m_delay   = maxGen / (maxGen + 1.0);
        }
    }

    double target() const { return m_target; }
    double gameFps() const { return 1.0 / m_interval; }
    /* The game reaches the target alone, LSFG can rest. */
    bool   resting() const { return m_resting; }

    /* One frame of the game took `dt` seconds. Returns the frames to generate until the next one, 0..maxGen. */
    int next(double dt) {
        if (!(dt > 0.0) || dt > 0.25) return m_fixed ? m_maxGen : 0;   // loading, a pause, or the first frame
        m_interval += (dt - m_interval) * (1.0 - std::exp(-dt / 0.4));
        const double fps = gameFps();

        const bool wantSwitch = m_resting ? fps < 0.90 * m_target : fps >= 0.92 * m_target;
        m_switchTime = wantSwitch && !m_fixed ? m_switchTime + dt : 0.0;
        if (m_switchTime > (m_resting ? 0.4 : 1.0)) {
            m_resting = !m_resting;
            m_switchTime = 0.0;
            m_gen = m_carry = m_delay = 0.0;
        }
        if (m_resting) return 0;

        /* Every added frame costs GPU time and lowers the FPS of the game. Without this limit a target that is out
         * of reach would end at 4x with a few real frames: 1 added frame up to 25 FPS, 3 from 40 FPS. */
        const double limit = m_fixed ? m_maxGen : std::clamp(1.0 + (fps - 25.0) * (2.0 / 15.0), 1.0, (double)m_maxGen);
        const double most  = m_target / fps - 1.0;
        double want = most;
        if (m_target > 100.0) {
            /* In a light scene 60 x 2 and 40 x 3 both give 120, because every added frame costs about as much as a frame
             * of the game. Going down slowly to 98 % of the target finds the way with the most real frames. */
            const double least = 0.98 * m_target / fps - 1.0;
            want = std::ceil(least) <= most ? std::ceil(least) : least;
        }
        want = std::clamp(want, 0.0, limit);
        m_gen += std::clamp(want - m_gen, (m_gen > most ? -3.0 : -0.5) * dt, 1.5 * dt);

        /* Frames of the game are shown this part of a frame late, so that the frames before them fit in. It moves
         * slowly: a jump would be a visible hitch. */
        const double peak = this->peak();
        m_delay += (peak / (peak + 1.0) - m_delay) * std::min(1.0, 4.0 * dt);

        m_carry += m_gen;
        const int n = std::clamp((int)(m_carry + 1e-6), 0, m_maxGen);
        m_carry -= n;
        return n;
    }

    /* The most frames between two frames of the game at the moment, for the length of a step. */
    int peak() const { return std::min((int)std::ceil(m_gen - 1e-6), m_maxGen); }

    /* When to show image `k` of `count` generated ones, in parts of a frame of the game after it is handed over.
     * k == count is the frame of the game itself. Every image keeps the same distance to its moment in the game. */
    double showAt(int k, int count) const {
        return std::max(0.0, m_delay - (1.0 - (double)(k + 1) / (double)(count + 1)));
    }

private:
    double m_target     = 0.0;
    double m_interval   = 1.0 / 30.0;
    double m_gen        = 0.0;
    double m_carry      = 0.0;
    double m_delay      = 0.0;
    double m_switchTime = 0.0;
    int    m_maxGen     = 3;
    bool   m_fixed      = false;
    bool   m_resting    = true;
};

/* Counts what really went to the screen, and keeps it below a limit over every second. AdaptiveRate needs a moment
 * when the game suddenly gets faster. Only generated images are left out, never a frame of the game. */
class ShownFps {
public:
    void clear() { m_count = 0; }

    /* A frame of the game was shown at `t` seconds, `images` counts it and the generated ones before it. */
    void add(double t, int images) {
        if (m_count > 0 && t - m_time[(m_count - 1) % kSize] > 0.25) clear();   // loading or a pause
        m_total += images;
        m_time[m_count % kSize]   = t;
        m_images[m_count % kSize] = m_total;
        ++m_count;
    }

    /* Images of the last second, 0 until there is one. */
    double fps() const {
        if (m_count == 0) return 0.0;
        const double t = m_time[(m_count - 1) % kSize];
        return t - m_time[oldest() % kSize] >= 1.0 ? (double)m_total - before(t - 1.0) : 0.0;
    }

    /* How many of `images` may be shown until `t`. Shorter times than a second have a limit too, with some room for uneven
     * frames: after a burst the frames of the game alone could exceed the limit of the second. */
    int fit(int images, double t, double maxFps) const {
        if (m_count == 0 || t - m_time[(m_count - 1) % kSize] > 0.25) return images;
        double room = images;
        if (t - m_time[oldest() % kSize] >= 1.0) room = std::min(room, maxFps + 0.4 - ((double)m_total - before(t - 1.0)));
        for (uint64_t i = m_count; i-- > oldest();) {
            const double age = t - m_time[i % kSize];
            if (age >= 1.0) break;
            if (age >= 0.25 || i == oldest()) room = std::min(room, maxFps * age + 0.4 + 3.0 * (1.0 - age) - (double)(m_total - m_images[i % kSize]));
        }
        return std::clamp((int)std::floor(room), 0, images);
    }

private:
    static constexpr uint64_t kSize = 256;

    uint64_t oldest() const { return m_count > kSize ? m_count - kSize : 0; }

    /* Images shown up to `t`. Between two frames of the game they count as evenly spread. */
    double before(double t) const {
        uint64_t i = m_count - 1;
        while (i > oldest() && m_time[i % kSize] > t) --i;
        const double t0 = m_time[i % kSize], n0 = (double)m_images[i % kSize];
        if (i + 1 >= m_count || t <= t0) return n0;
        return n0 + ((double)m_images[(i + 1) % kSize] - n0) * (t - t0) / (m_time[(i + 1) % kSize] - t0);
    }

    double   m_time[kSize]{};
    uint64_t m_images[kSize]{};
    uint64_t m_total = 0;
    uint64_t m_count = 0;
};

} // namespace ff13
