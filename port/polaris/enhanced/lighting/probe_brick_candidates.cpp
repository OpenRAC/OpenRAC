// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Select and prune brick candidates using receiver visibility and lighting error.

#include <algorithm>
#include <limits>
#include <numeric>
#include <set>

#include "polaris/enhanced/lighting/probe_brick_layout.h"

namespace openrac::lighting::brick_detail {

// The actual shader weight available before visibility. Normals come from baked receivers.
float receiver_weight(const BrickProbe& probe, const BrickReceiver& receiver) {
    Float3 delta{};
    float distance_squared = 0, side = 0;

    for (unsigned axis = 0; axis < 3; ++axis) {
        delta[axis] = probe.position[axis] - receiver.position[axis];
        distance_squared += delta[axis] * delta[axis];
        side += delta[axis] * receiver.normal[axis];
    }

    const float distance = std::sqrt(distance_squared);

    if (side <= .05f || distance >= .85f * probe.radius) {
        return 0;
    }

    const float radial = 1 - distance / probe.radius;
    const float wrap = std::max(.05f, (1 + side / distance) * .5f);

    return radial * radial * wrap * wrap;
}

// Maximize visible receiver coverage first, then improve the retained weight at those receivers.
std::vector<Word> visible_candidates(
    std::span<const BrickProbe> probes,
    std::span<const Word> candidates,
    std::span<const BrickReceiver* const> receivers,
    const BrickSelection& selection
) {
    struct Contribution {
        std::size_t index;
        float weight;
    };

    std::vector<std::vector<Contribution>> by_probe(candidates.size());
    std::vector<unsigned> priority(receivers.size(), 1);

    for (std::size_t receiver_id = 0; receiver_id < receivers.size(); ++receiver_id) {
        const auto& receiver = *receivers[receiver_id];

        // A witness near several faces needs the same support in more than one list. Prioritize
        // these shared edge/corner samples so candidate selection agrees across the transition.
        for (float axis : receiver.position) {
            const float local = axis - std::floor(axis / kCellSize) * kCellSize;

            if (std::min(local, kCellSize - local) < .375f) {
                priority[receiver_id] *= 4;
            }
        }

        std::vector<Contribution> ranked;

        for (std::size_t i = 0; i < candidates.size(); ++i) {
            const float weight = receiver_weight(probes[candidates[i]], receiver);

            if (weight > 0) {
                ranked.push_back({i, weight});
            }
        }

        const auto stronger = [](const Contribution& a, const Contribution& b) {
            return a.weight != b.weight ? a.weight > b.weight : a.index < b.index;
        };
        const auto shortlist = std::min<std::size_t>(ranked.size(), 32);

        std::partial_sort(ranked.begin(), ranked.begin() + shortlist, ranked.end(), stronger);
        unsigned accepted = 0;
        float best = 0;

        for (std::size_t i = 0; i < ranked.size() && accepted < 8; ++i) {
            if (i == shortlist) {
                // Only inspect weaker candidates when the shortlist could not reach this receiver.
                if (accepted) {
                    break;
                }

                std::ranges::sort(std::span(ranked).subspan(i), stronger);
            }

            const auto [id, weight] = ranked[i];

            if (!selection.visible(probes[candidates[id]], receiver)) {
                continue;
            }

            if (accepted++ == 0) {
                best = weight;
            }

            by_probe[id].push_back({receiver_id, weight / best});
        }
    }

    std::vector<float> best_weight(receivers.size());
    std::vector<Word> selected;

    selected.reserve(kMaxBrickCandidates);

    while (selected.size() < kMaxBrickCandidates) {
        std::size_t winner = candidates.size();
        std::size_t most_new = 0;
        float most_weight = 0;

        for (std::size_t i = 0; i < candidates.size(); ++i) {
            std::size_t newly_covered = 0;
            float improvement = 0;

            for (const auto& [receiver, weight] : by_probe[i]) {
                if (best_weight[receiver] == 0) {
                    newly_covered += priority[receiver];
                }

                improvement +=
                    float(priority[receiver]) * std::max(0.f, weight - best_weight[receiver]);
            }

            if (newly_covered > most_new
                || (newly_covered == most_new && improvement > most_weight)) {
                winner = i;
                most_new = newly_covered;
                most_weight = improvement;
            }
        }

        if (winner == candidates.size()) {
            break;
        }

        selected.push_back(candidates[winner]);

        for (const auto& [receiver, weight] : by_probe[winner]) {
            best_weight[receiver] = std::max(best_weight[receiver], weight);
        }

        by_probe[winner].clear();
    }

    return selected;
}

// Estimate the shader's radial weight across the entire leaf. Round-robin the strongest
// candidates at each corner and the centre so one crowded part cannot consume the whole list.
std::vector<Word> select_candidates(
    std::span<const BrickProbe> probes,
    std::span<const Word> candidates,
    Cell cell,
    std::span<const BrickReceiver* const> receivers,
    const BrickSelection& selection
) {
    if (candidates.size() <= kMaxBrickCandidates) {
        return {candidates.begin(), candidates.end()};
    }

    auto selected = receivers.empty()
                        ? std::vector<Word>{}
                        : visible_candidates(probes, candidates, receivers, selection);

    if (selected.size() == kMaxBrickCandidates) {
        std::ranges::sort(selected);
        return selected;
    }

    struct Ranked {
        Word id;
        float weight;
        float distance;
    };

    std::array<std::vector<Ranked>, 9> ranked;

    for (unsigned anchor = 0; anchor < ranked.size(); ++anchor) {
        Float3 point{};

        for (unsigned axis = 0; axis < 3; ++axis) {
            const float offset = anchor == 8 ? .5f : float((anchor >> axis) & 1u);

            point[axis] = (float(cell[axis]) + offset) * kCellSize;
        }

        auto& list = ranked[anchor];

        list.reserve(candidates.size());

        for (const Word id : candidates) {
            const auto& probe = probes[id];
            float distance_squared = 0;

            for (unsigned axis = 0; axis < 3; ++axis) {
                const float delta = probe.position[axis] - point[axis];

                distance_squared += delta * delta;
            }

            const float radial = std::max(0.f, 1 - std::sqrt(distance_squared) / probe.radius);

            list.push_back({id, radial * radial, distance_squared});
        }

        const auto stronger = [](const Ranked& a, const Ranked& b) {
            if (a.weight != b.weight) {
                return a.weight > b.weight;
            }

            if (a.distance != b.distance) {
                return a.distance < b.distance;
            }

            return a.id < b.id;
        };
        std::partial_sort(list.begin(), list.begin() + kMaxBrickCandidates, list.end(), stronger);
        list.resize(kMaxBrickCandidates);
    }

    selected.reserve(kMaxBrickCandidates);

    for (const bool positive_only : {true, false}) {
        for (std::size_t rank = 0; rank < kMaxBrickCandidates; ++rank) {
            // Prefer the centre on the first tie, then retain strong candidates around the corners.
            for (unsigned step = 0; step < ranked.size(); ++step) {
                const auto& candidate = ranked[(step + 8) % ranked.size()][rank];

                if (positive_only && candidate.weight <= 0) {
                    continue;
                }

                if (std::ranges::find(selected, candidate.id) == selected.end()) {
                    selected.push_back(candidate.id);

                    if (selected.size() == kMaxBrickCandidates) {
                        std::ranges::sort(selected);
                        return selected;
                    }
                }
            }
        }
    }

    std::ranges::sort(selected);

    return selected;
}

// Preserve cumulative lighting, including the visibility fade, when removing a tap.
float lighting_visibility(const BrickLightingContribution& sample) {
    if (sample.weight <= 0 || sample.facing_support <= 0) {
        return 0;
    }

    const float t = std::clamp(10 * sample.weight / sample.facing_support, 0.f, 1.f);

    return t * t * (3 - 2 * t);
}

bool acceptable_lighting(
    const BrickLightingContribution& reference, const BrickLightingContribution& sample
) {
    if (reference.weight <= 0) {
        return true;
    }

    if (sample.weight < reference.weight * .5f) {
        return false;
    }

    const float original_visibility = lighting_visibility(reference);
    const float visibility = lighting_visibility(sample);

    if (std::abs(visibility - original_visibility) > .02f) {
        return false;
    }

    for (unsigned c = 0; c < 3; ++c) {
        const float a = reference.irradiance[c] / reference.weight;
        const float b = sample.irradiance[c] / sample.weight;
        const float original = a * a * original_visibility;
        const float actual = b * b * visibility;

        if (std::abs(actual - original) > .003f + .03f * original) {
            return false;
        }
    }

    return true;
}

// Evaluate a bounded set of surface witnesses and volume corners, then greedily
// remove the least influential taps against the original, unclipped lighting sums.
std::vector<Word> prune_lighting_candidates(
    std::span<const BrickProbe> probes,
    const std::vector<Word>& selected,
    Cell cell,
    float size,
    std::span<const BrickReceiver* const> receivers,
    const BrickSelection& selection
) {
    if (selected.size() < 8 || receivers.empty()) {
        return selected;
    }

    std::vector<BrickReceiver> witnesses;
    const auto surface_count = std::min<std::size_t>(12, receivers.size());

    for (std::size_t i = 0; i < surface_count; ++i) {
        witnesses.push_back(*receivers[i * receivers.size() / surface_count]);
    }

    // Dynamic receivers can face any direction. Check the whole apron, including
    // empty space, independently of the sampled render surfaces.
    for (unsigned anchor = 0; anchor < 9; ++anchor) {
        Float3 point{};

        for (unsigned axis = 0; axis < 3; ++axis) {
            point[axis] = float(cell[axis]) * size
                          + (anchor == 8               ? size * .5f
                             : (anchor & (1u << axis)) ? size + kBlendApron
                                                       : -kBlendApron);
        }

        for (unsigned axis = 0; axis < 3; ++axis) {
            for (float sign : {-1.f, 1.f}) {
                Float3 normal{};

                normal[axis] = sign;
                witnesses.push_back({point, normal});
            }
        }
    }

    const auto count = witnesses.size();
    std::vector<BrickLightingContribution> taps(selected.size() * count), reference(count);
    std::vector<float> importance(selected.size());
    std::vector<bool> protected_probe(selected.size());

    for (std::size_t r = 0; r < count; ++r) {
        for (std::size_t i = 0; i < selected.size(); ++i) {
            auto& tap = taps[i * count + r];

            tap = selection.lighting(probes[selected[i]], witnesses[r]);
            reference[r].weight += tap.weight;
            reference[r].facing_support += tap.facing_support;

            for (unsigned c = 0; c < 3; ++c) {
                reference[r].irradiance[c] += tap.irradiance[c];
            }
        }

        for (std::size_t i = 0; i < selected.size(); ++i) {
            if (reference[r].weight > 0) {
                importance[i] += taps[i * count + r].weight / reference[r].weight;
            }
        }

        if (r < surface_count) {
            // Preserve at least one genuinely visible, useful contributor for every surface witness.
            std::vector<std::size_t> ranking(selected.size());

            std::iota(ranking.begin(), ranking.end(), 0);
            std::ranges::stable_sort(ranking, [&](auto a, auto b) {
                return receiver_weight(probes[selected[a]], witnesses[r])
                       > receiver_weight(probes[selected[b]], witnesses[r]);
            });

            for (auto i : ranking) {
                if (receiver_weight(probes[selected[i]], witnesses[r]) <= 0) {
                    break;
                }

                if (selection.visible(probes[selected[i]], witnesses[r])) {
                    protected_probe[i] = true;
                    break;
                }
            }
        }
    }

    auto sums = reference;
    std::vector<std::size_t> order(selected.size());

    std::iota(order.begin(), order.end(), 0);
    std::ranges::stable_sort(order, [&](auto a, auto b) { return importance[a] < importance[b]; });
    std::vector<bool> removed(selected.size());
    std::size_t remaining = selected.size();
    std::vector<BrickLightingContribution> trial(count);

    for (auto i : order) {
        if (remaining <= 4) {
            break;
        }

        if (protected_probe[i]) {
            continue;
        }

        bool acceptable = true;

        for (std::size_t r = 0; r < count; ++r) {
            const auto& tap = taps[i * count + r];
            auto& next = trial[r];

            next.weight = std::max(0.f, sums[r].weight - tap.weight);
            next.facing_support = std::max(0.f, sums[r].facing_support - tap.facing_support);

            for (unsigned c = 0; c < 3; ++c) {
                next.irradiance[c] = std::max(0.f, sums[r].irradiance[c] - tap.irradiance[c]);
            }

            if (!acceptable_lighting(reference[r], next)) {
                acceptable = false;
                break;
            }
        }

        if (acceptable) {
            sums.swap(trial);
            removed[i] = true;
            --remaining;
        }
    }

    // Avoid paying for boundary interpolation when only one or two taps could be saved.
    if (selected.size() - remaining < std::max<std::size_t>(2, (selected.size() + 3) / 4)) {
        return selected;
    }

    std::vector<Word> result;

    result.reserve(remaining);

    for (std::size_t i = 0; i < selected.size(); ++i) {
        if (!removed[i]) {
            result.push_back(selected[i]);
        }
    }

    // The shortlist was scored on representative samples. Validate every real
    // surface witness before publishing the reduced candidate list.
    for (const auto* witness : receivers) {
        BrickLightingContribution original, remaining_light;
        bool originally_visible = false, still_visible = false;

        for (std::size_t i = 0; i < selected.size(); ++i) {
            const auto& probe = probes[selected[i]];
            const auto tap = selection.lighting(probe, *witness);

            original.weight += tap.weight;
            original.facing_support += tap.facing_support;

            for (unsigned c = 0; c < 3; ++c) {
                original.irradiance[c] += tap.irradiance[c];
            }

            if (!removed[i]) {
                remaining_light.weight += tap.weight;
                remaining_light.facing_support += tap.facing_support;

                for (unsigned c = 0; c < 3; ++c) {
                    remaining_light.irradiance[c] += tap.irradiance[c];
                }

                if (!still_visible) {
                    still_visible = selection.visible(probe, *witness);
                }
            } else if (!originally_visible) {
                originally_visible = selection.visible(probe, *witness);
            }
        }

        if ((originally_visible && !still_visible)
            || !acceptable_lighting(original, remaining_light)) {
            return selected;
        }
    }

    return result;
}

}  // namespace openrac::lighting::brick_detail
