// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Heuristic multi-start OBB fitting, restricted to yaw/pitch (no roll).

#include "polaris/enhanced/lighting/probe_fit.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <numbers>

namespace openrac::lighting {
namespace {
// Radians per degree.
constexpr double kRadians = std::numbers::pi / 180;
using Angles = std::array<double, 3>;

Angles canonical(Angles a, bool pitch, bool roll = false) {
    a[2] = roll ? std::remainder(a[2], 180.) : 0;

    // With roll, yaw and pitch only wrap to one turn.
    if (roll) {
        a[0] = std::remainder(a[0], 360.);
        a[1] = pitch ? std::remainder(a[1], 360.) : 0;
        return a;
    }

    a[0] = std::remainder(a[0], 360.);
    a[1] = pitch ? std::remainder(a[1], 180.) : 0;

    // Fold low yaw up half a turn and flip the pitch.
    if (a[0] < -90) {
        a[0] += 180;
        a[1] = -a[1];
    }

    // Fold high yaw down half a turn and flip the pitch.
    if (a[0] >= 90) {
        a[0] -= 180;
        a[1] = -a[1];
    }

    return a;
}

ProbeFrame frame(Angles a) {
    return {
        {float(std::cos(a[0] * kRadians)), float(std::sin(a[0] * kRadians))},
        {float(std::cos(a[1] * kRadians)), float(std::sin(a[1] * kRadians))},
        {float(std::cos(a[2] * kRadians)), float(std::sin(a[2] * kRadians))}
    };
}

Angles angles(ProbeFrame f) {
    return {
        std::atan2(f.axis[1], f.axis[0]) / kRadians,
        std::atan2(f.pitch[1], f.pitch[0]) / kRadians,
        std::atan2(f.roll[1], f.roll[0]) / kRadians
    };
}

double cross(Float3 a, Float3 b, Float3 c) {
    return double(b[0] - a[0]) * (c[1] - a[1]) - double(b[1] - a[1]) * (c[0] - a[0]);
}

// A 3x3 matrix of doubles, row-major.
using Matrix = std::array<std::array<double, 3>, 3>;

// Returns the covariance of `points` about their mean. Centred doubles keep translation and
// distant world origins from altering the guess.
Matrix covariance_of(std::span<const Float3> points) {
    std::array<double, 3> mean{};
    Matrix covariance{};

    // The mean point.
    for (auto p : points) {
        // Per axis.
        for (unsigned a = 0; a < 3; ++a) {
            mean[a] += double(p[a]) / double(points.size());
        }
    }

    // The covariance.
    for (auto p : points) {
        // Per row.
        for (unsigned a = 0; a < 3; ++a) {
            // Per column.
            for (unsigned b = 0; b < 3; ++b) {
                covariance[a][b] += (p[a] - mean[a]) * (p[b] - mean[b]);
            }
        }
    }

    return covariance;
}

// Returns the row and column of the largest off-diagonal entry above the diagonal.
std::pair<unsigned, unsigned> largest_off_diagonal(const Matrix& covariance) {
    unsigned a = 0;
    unsigned b = 1;

    // Each row.
    for (unsigned i = 0; i < 3; ++i) {
        // Each later column.
        for (unsigned j = i + 1; j < 3; ++j) {
            // Keep the largest.
            if (std::abs(covariance[i][j]) > std::abs(covariance[a][b])) {
                a = i;
                b = j;
            }
        }
    }

    return {a, b};
}

// Returns the principal directions of `covariance` as columns, by up to 24 Jacobi rotations.
Matrix principal_directions(Matrix covariance) {
    Matrix vectors{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};

    // Jacobi rotations, up to 24.
    for (unsigned n = 0; n < 24; ++n) {
        const auto [a, b] = largest_off_diagonal(covariance);

        // Stop when it is almost zero.
        if (std::abs(covariance[a][b]) < 1e-12) {
            break;
        }

        const double theta =
            .5 * std::atan2(2 * covariance[a][b], covariance[b][b] - covariance[a][a]);
        const double c = std::cos(theta);
        const double s = std::sin(theta);

        // Rotate the columns.
        for (unsigned k = 0; k < 3; ++k) {
            const double x = covariance[k][a];
            const double y = covariance[k][b];

            covariance[k][a] = c * x - s * y;
            covariance[k][b] = s * x + c * y;
            const double vx = vectors[k][a];
            const double vy = vectors[k][b];

            vectors[k][a] = c * vx - s * vy;
            vectors[k][b] = s * vx + c * vy;
        }

        // Rotate the rows.
        for (unsigned k = 0; k < 3; ++k) {
            const double x = covariance[a][k];
            const double y = covariance[b][k];

            covariance[a][k] = c * x - s * y;
            covariance[b][k] = s * x + c * y;
        }
    }

    return vectors;
}

// Returns the point of `points` farthest from `from`, the first of equals.
Float3 farthest(std::span<const Float3> points, Float3 from) {
    auto best = points.front();
    double distance = -1;

    // Find the farthest point.
    for (auto p : points) {
        double d = 0;

        // Squared distance.
        for (unsigned a = 0; a < 3; ++a) {
            d += double(p[a] - from[a]) * (p[a] - from[a]);
        }

        // Keep the farthest.
        if (d > distance) {
            distance = d;
            best = p;
        }
    }

    return best;
}

// Returns the monotone-chain XY hull of `points`. Repeated XY floor and ceiling columns keep their
// lowest Z.
std::vector<Float3> xy_hull(std::span<const Float3> points) {
    std::vector<Float3> sorted(points.begin(), points.end());

    std::sort(sorted.begin(), sorted.end());
    sorted.erase(
        std::unique(
            sorted.begin(),
            sorted.end(),
            [](auto a, auto b) { return a[0] == b[0] && a[1] == b[1]; }
        ),
        sorted.end()
    );
    std::vector<Float3> hull;

    // The lower hull.
    for (auto p : sorted) {
        // Drop turns that are not to the left.
        while (hull.size() > 1 && cross(hull[hull.size() - 2], hull.back(), p) <= 0) {
            hull.pop_back();
        }

        hull.push_back(p);
    }

    const auto lower = hull.size();

    // The upper hull.
    for (auto i = sorted.rbegin() + 1; i != sorted.rend(); ++i) {
        // Drop turns that are not to the left.
        while (hull.size() > lower && cross(hull[hull.size() - 2], hull.back(), *i) <= 0) {
            hull.pop_back();
        }

        hull.push_back(*i);
    }

    return hull;
}

// Returns each edge of `hull` with its squared XY length, longest first, equals in hull order.
std::vector<std::pair<double, Float3>> hull_edges(const std::vector<Float3>& hull) {
    std::vector<std::pair<double, Float3>> edges;

    // Each hull edge.
    for (unsigned i = 1; i < hull.size(); ++i) {
        Float3 d{
            hull[i][0] - hull[i - 1][0], hull[i][1] - hull[i - 1][1], hull[i][2] - hull[i - 1][2]
        };
        edges.push_back({double(d[0]) * d[0] + double(d[1]) * d[1], d});
    }

    std::stable_sort(edges.begin(), edges.end(), [](auto a, auto b) { return a.first > b.first; });

    return edges;
}

std::vector<Angles> guesses(std::span<const Float3> points) {
    std::vector<Angles> result;

    const auto direction = [&](Float3 d) {
        // A non-zero direction gives a guess.
        if (double(d[0]) * d[0] + double(d[1]) * d[1] + double(d[2]) * d[2] > 1e-10) {
            const double yaw = std::atan2(d[1], d[0]) / kRadians;

            result.push_back({yaw, std::atan2(d[2], std::hypot(d[0], d[1])) / kRadians});
            result.push_back({yaw, 0});
        }
    };

    // One point gives no more guesses.
    if (points.size() < 2) {
        return result;
    }

    // Jacobi supplies all principal directions.
    const auto vectors = principal_directions(covariance_of(points));

    // Each eigenvector is a guess.
    for (unsigned a = 0; a < 3; ++a) {
        direction({float(vectors[0][a]), float(vectors[1][a]), float(vectors[2][a])});
    }

    // An approximate diameter is a useful independent seed on curved or uneven
    // corridors where covariance is biased by sample density.
    const auto a = farthest(points, points.front());
    const auto b = farthest(points, a);

    direction({b[0] - a[0], b[1] - a[1], b[2] - a[2]});
    // Hull boundary directions are better guesses than a sampled angular grid.
    const auto edges = hull_edges(xy_hull(points));

    // The 16 longest edges are guesses.
    for (unsigned i = 0; i < std::min<std::size_t>(16, edges.size()); ++i) {
        direction(edges[i].second);
    }

    return result;
}

// One scored rotation.
struct Trial {
    Angles angles;  // Yaw, pitch and roll in degrees.
    double value;   // Its score; lower is better.
};

// A step of the pattern search: -1, 0 or 1 in yaw, pitch and roll.
using Move = std::array<int, 3>;

// The rotation search: every scored rotation, their cached scores and the best so far.
class FrameSearch {
public:
    // Searches with `score`, turning in pitch and roll when allowed.
    FrameSearch(const std::function<double(ProbeFrame)>& score, bool allow_pitch, bool allow_roll)
        : m_score(score),
          m_pitch(allow_pitch),
          m_roll(allow_roll) {
        // Each move, roll fastest, skipping the axes not allowed and staying put.
        for (int i = 0; i < 27; ++i) {
            const Move move{i / 9 - 1, i / 3 % 3 - 1, i % 3 - 1};

            // Only allowed, real moves.
            if ((move[1] == 0 || m_pitch) && (move[2] == 0 || m_roll)
                && (move[0] || move[1] || move[2])) {
                m_moves.push_back(move);
            }
        }
    }

    // Scores the rotation `a`, once per rotation to a ten-thousandth of a degree.
    Trial evaluate(Angles a) {
        a = canonical(a, m_pitch, m_roll);
        const std::array<int, 3> key{
            int(std::lround(a[0] * 10000)),
            int(std::lround(a[1] * 10000)),
            int(std::lround(a[2] * 10000))
        };

        // Reuse a cached trial.
        if (const auto found = m_cache.find(key); found != m_cache.end()) {
            return Trial{a, found->second};
        }

        const double value = m_score(frame(a));

        m_cache.emplace(key, value);
        const Trial trial{a, value};

        m_trials.push_back(trial);

        // Keep a better one.
        if (value < m_best.value - 1e-9) {
            m_best = trial;
        }

        return trial;
    }

    // Scores the world frame, the seeds, the guesses and a grid of yaws and pitches.
    void sweep(std::span<const ProbeFrame> seeds, const std::vector<Angles>& heuristic_guesses) {
        evaluate({0, 0});

        // Try each seed.
        for (auto seed : seeds) {
            evaluate(angles(seed));
        }

        // Try each guess.
        for (auto guess : heuristic_guesses) {
            evaluate(guess);
        }

        // Try a grid of yaws.
        for (int yaw = -90; yaw < 90; yaw += 15) {
            // And pitches when allowed.
            for (int pitch = m_pitch ? -90 : 0; pitch <= (m_pitch ? 75 : 0); pitch += 15) {
                evaluate({double(yaw), double(pitch)});
            }
        }
    }

    // Scores the guesses and the six best trials so far at a sweep of rolls.
    void sweep_rolls(std::vector<Angles> rolls) {
        auto ranked = m_trials;

        std::stable_sort(ranked.begin(), ranked.end(), [](auto a, auto b) {
            return a.value < b.value;
        });

        // Use the six best so far.
        for (unsigned i = 0; i < std::min<std::size_t>(6, ranked.size()); ++i) {
            rolls.push_back(ranked[i].angles);
        }

        // Try each.
        for (auto a : rolls) {
            // At each roll.
            for (int r = -90; r < 90; r += 15) {
                a[2] = r;
                evaluate(a);
            }
        }
    }

    // Returns up to six finite trials, best first, each at least ten degrees from the others.
    std::vector<Trial> starts() {
        std::stable_sort(m_trials.begin(), m_trials.end(), [](auto a, auto b) {
            return a.value < b.value;
        });
        std::vector<Trial> result;

        // Pick up to six diverse starts.
        for (auto trial : m_trials) {
            // Non-finite trials are skipped.
            if (!std::isfinite(trial.value)) {
                continue;
            }

            const bool diverse = std::none_of(result.begin(), result.end(), [&](auto start) {
                auto d = canonical(
                    {trial.angles[0] - start.angles[0],
                     trial.angles[1] - start.angles[1],
                     trial.angles[2] - start.angles[2]},
                    m_pitch,
                    m_roll
                );
                return std::hypot(d[0], d[1], d[2]) < 10;
            });

            // Keep the diverse ones.
            if (diverse) {
                result.push_back(trial);
            }

            // Stop at six.
            if (result.size() == 6) {
                break;
            }
        }

        return result;
    }

    // Pattern search from `current` with smaller and smaller steps, up to 16 moves each. It handles
    // non-differentiable hull supports and integer grid dimensions.
    void refine(Trial current) {
        // Refine with smaller steps.
        for (const double step : {5., 1., .2, .05}) {
            // Up to 16 moves each.
            for (unsigned iteration = 0; iteration < 16; ++iteration) {
                const auto next = best_move(current, step);

                // Stop when nothing improves.
                if (next.value >= current.value - 1e-9) {
                    break;
                }

                current = next;
            }
        }
    }

    // Returns the best rotation scored.
    [[nodiscard]] const Angles& best() const { return m_best.angles; }

private:
    // Returns the best trial one `step` from `current`, or `current` when none is better.
    Trial best_move(const Trial& current, double step) {
        auto next = current;

        // Each move.
        for (const auto& move : m_moves) {
            const auto trial = evaluate(
                {current.angles[0] + move[0] * step,
                 current.angles[1] + move[1] * step,
                 current.angles[2] + move[2] * step}
            );

            // Keep a better move.
            if (trial.value < next.value - 1e-9) {
                next = trial;
            }
        }

        return next;
    }

    const std::function<double(ProbeFrame)>& m_score;  // The caller's score of a frame.
    bool m_pitch;                                      // True when pitch may turn.
    bool m_roll;                                       // True when roll may turn.
    std::vector<Move> m_moves;                         // The pattern search's moves, in order.
    std::map<std::array<int, 3>, double> m_cache;      // Score of each rotation tried.
    std::vector<Trial> m_trials;                       // Every rotation scored, in order.
    Trial m_best{{0, 0}, INFINITY};                    // The best rotation so far.
};
}  // namespace

ProbeFrame search_probe_frame(
    std::span<const Float3> points,
    const std::function<double(ProbeFrame)>& score,
    std::span<const ProbeFrame> seeds,
    bool allow_pitch,
    bool allow_roll
) {
    FrameSearch search(score, allow_pitch, allow_roll);
    const auto heuristic_guesses = guesses(points);

    search.sweep(seeds, heuristic_guesses);

    // Roll adds its own trials.
    if (allow_roll) {
        search.sweep_rolls(heuristic_guesses);
    }

    // Multiple basins avoid committing to a single PCA or local guess.
    for (const auto& start : search.starts()) {
        search.refine(start);
    }

    return frame(search.best());
}

ProbeFrame fit_probe_frame(std::span<const Float3> points) {
    // Fewer than three points keep the default frame.
    if (points.size() < 3) {
        return {};
    }

    return search_probe_frame(points, [&](ProbeFrame f) {
        Float3 lo{INFINITY, INFINITY, INFINITY};
        Float3 hi{-INFINITY, -INFINITY, -INFINITY};

        // Points relative to the first.
        for (auto p : points) {
            // Per axis.
            for (unsigned a = 0; a < 3; ++a) {
                p[a] -= points.front()[a];
            }
            p = f.to_local(p);

            // Grow the bounds per axis.
            for (unsigned a = 0; a < 3; ++a) {
                lo[a] = std::min(lo[a], p[a]);
                hi[a] = std::max(hi[a], p[a]);
            }
        }
        return double(std::max(.1f, hi[0] - lo[0])) * std::max(.1f, hi[1] - lo[1])
               * std::max(.1f, hi[2] - lo[2]);
    });
}
}  // namespace openrac::lighting
