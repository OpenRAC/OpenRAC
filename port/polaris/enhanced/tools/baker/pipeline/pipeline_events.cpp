// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Weighted launcher progress, per-level native transcripts and a recoverable complete-run summary.

#include <algorithm>
#include <array>
#include <format>
#include <sstream>
#include <stdexcept>

#include "common/build_info.h"
#include "common/env.h"
#include "polaris/enhanced/tools/baker/pipeline/bake_json.h"
#include "polaris/enhanced/tools/baker/pipeline/coordinator_protocol.h"
#include "polaris/enhanced/tools/baker/pipeline/pipeline_internal.h"

namespace openrac::lighting::pipeline {
namespace {
// Compiled identity stays accurate when an installer has neither Git nor a build stamp.
std::string build_context() {
    return "Probe build context: {\"baker_version\":" + coordinator_string(build_info::version())
           + ",\"baker_commit\":" + coordinator_string(build_info::commit())
           + ",\"launcher_version\":"
           + coordinator_string(env::value(env::Var::LauncherVersion).value_or("unknown (CLI)"))
           + "}";
}

struct Stage {
    std::string_view diagnostic;
    std::string_view title;
    double fraction;
};

// The aggregate bar reserves time for both transport passes, reflections and publication.
// The exact relative cost varies by level; these are milestone estimates, not timing promises.
constexpr std::array kStages{
    Stage{"Bake stage: Prepare sources", "Preparing level data", .01},
    Stage{"Bake stage: Infer interior lighting", "Analysing interior lighting", .03},
    Stage{"Probe batch ready", "Scene ready", .06},
    Stage{"Baking sparse.orpg", "Baking sparse GI", .08},
    Stage{"Kept sparse.orpg", "Reusing sparse GI", .20},
    Stage{"Bake stage: Place free probes", "Placing GI probes", .22},
    Stage{"Baking environment probes after GI", "Baking reflections", .82},
    Stage{"Probe batch complete", "", .96},
    Stage{"Bake stage: Compress exported assets", "Compressing lighting assets", .98},
};

const Stage* stage(std::string_view text) {
    const auto found = std::ranges::find(kStages, text, &Stage::diagnostic);

    return found == kStages.end() ? nullptr : &*found;
}

struct Counter {
    std::uint64_t done, total;
};

std::optional<Counter> counter(std::string_view text, std::string_view prefix) {
    if (!text.starts_with(prefix)) {
        return {};
    }

    std::istringstream stream(std::string{text.substr(prefix.size())});
    Counter value{};
    char separator = 0;

    if (stream >> value.done >> separator >> value.total && separator == '/' && value.total
        && value.done <= value.total) {
        return value;
    }

    return {};
}
}  // namespace

Events::Events(const Options& options, const std::vector<Level>& levels, std::ostream& output)
    : m_options(options),
      m_levels(levels),
      m_output(output),
      m_log(options.output / "probe-bake.log", std::ios::app),
      m_fractions(levels.size(), 0),
      m_inspection(levels.size(), false),
      m_launcher(env::value(env::Var::LauncherVersion).has_value()) {
    // A failed transcript open must stop before any level is admitted.
    if (!m_log) {
        throw std::runtime_error("cannot write probe-bake.log");
    }

    // Initial summary rows distinguish unfinished levels from prior run failures.
    for (const auto& level : levels) {
        m_results.push_back(
            parsed("{\"level\":" + coordinator_string(level.label) + ",\"verified\":false}")
        );
    }

    if (m_launcher) {
        write(
            std::format(
                "Enhanced lighting | {} {} | {} CPU workers | {} concurrent",
                levels.size(),
                levels.size() == 1 ? "level" : "levels",
                options.threads,
                std::min<std::size_t>(options.jobs, levels.size())
            )
        );
    } else {
        write("Native enhanced bake started");
    }

    write(build_context());
    summary();
    progress();
}

void Events::write(const std::string& text) {
    console(text);
    transcript(text);
}

void Events::console(std::string_view text) {
    m_output << text << '\n' << std::flush;

    if (!m_output) {
        throw std::runtime_error("cannot write bake output");
    }
}

void Events::transcript(std::string_view text) {
    m_log << text << '\n' << std::flush;

    // Log failures cannot silently produce a successful preparation report.
    if (!m_log) {
        throw std::runtime_error("cannot write bake transcript");
    }
}

void Events::progress() {
    double total = 0;
    double completed = 0;

    // Export size weights keep aggregate progress comparable across large and small levels.
    for (std::size_t index = 0; index < m_levels.size(); ++index) {
        const double weight =
            static_cast<double>(std::max(std::uint64_t{1}, m_levels[index].bytes));
        total += weight;
        completed += weight * m_fractions[index];
    }

    const double percent = 100 * completed / total;

    // Half-percent updates keep progress output bounded during tracing.
    if (percent - m_shown >= .5 || m_finished == m_levels.size()) {
        write(std::format("Lighting {:.1f}%", percent));
        m_shown = percent;
    }
}

void Events::line(unsigned id, const std::string& text) {
    const std::lock_guard lock(m_mutex);

    transcript(text);

    if (m_launcher) {
        present(id, text);
    } else {
        console(text);
    }

    update_progress(id, text);
}

void Events::update_progress(unsigned id, const std::string& text) {
    double fraction = m_fractions.at(id);

    if (const auto* milestone = stage(text)) {
        fraction = milestone->fraction;
    } else if (const auto sparse = counter(text, "Probes ")) {
        fraction = .08 + .12 * double(sparse->done) / double(sparse->total);
    } else if (const auto free = counter(text, "Free probes ")) {
        fraction = .28 + .50 * double(free->done) / double(free->total);
    } else if (text.starts_with("Verified environment probes ")) {
        fraction = .94;
    } else if (text.starts_with("Reflection photographs: ")) {
        fraction = .88;
    }

    if (fraction > m_fractions.at(id)) {
        m_fractions.at(id) = fraction;
        progress();
    }
}

void Events::present(unsigned id, const std::string& text) {
    const auto show = [&](std::string_view message) {
        if (!message.empty()) {
            console(std::format("{} | {}", m_levels.at(id).label, message));
        }
    };

    // Error records must be forwarded verbatim for the launcher's failure notice.
    if (text.starts_with("openrac-bake-error: ")) {
        console(text);
        return;
    }

    if (text.starts_with("probe_format_version ")) {
        m_inspection.at(id) = true;
        return;
    }

    if (text == "Probe batch ready") {
        m_inspection.at(id) = false;
    }

    if (const auto* milestone = stage(text)) {
        show(milestone->title);
        return;
    }

    if (m_inspection.at(id) || text.empty()) {
        return;
    }

    if (const auto free = counter(text, "Free probes ")) {
        if (!free->done) {
            show(std::format("Baking free GI | {} probes", free->total));
        }

        return;
    }

    if (text.starts_with("{\"placement\":\"free\"")) {
        json::Value report;
        std::string error;

        if (json::parse(text, report, error) && report["probes"].is_number()) {
            show(std::format("GI ready | {:.0f} probes", report["probes"].number()));
            return;
        }
    }

    if (text.starts_with("Verified environment probes ")) {
        std::istringstream stream(
            text.substr(std::string_view{"Verified environment probes "}.size())
        );
        unsigned captures = 0;

        if (stream >> captures) {
            show(std::format("Reflections ready | {} captures", captures));
            return;
        }

        show("Reflections ready");
        return;
    }

    // The complete measurements remain in probe-bake.log and each level's batch.log.
    constexpr std::array hidden{
        std::string_view{"Loading extracted level "},
        std::string_view{"Emission audit: 0 "},
        std::string_view{"interior_area_emitters "},
        std::string_view{"Probe batch probes "},
        std::string_view{"Probes "},
        std::string_view{"Terrain centroid coverage "},
        std::string_view{"Upward terrain coverage "},
        std::string_view{"Fallbacks attributable to probe classification "},
        std::string_view{"Verified sparse.orpg"},
        std::string_view{"Environment spaces:"},
        std::string_view{"Reflection coverage regions:"},
        std::string_view{"Reflection photographs:"},
        std::string_view{"Environment capture merges:"},
        std::string_view{"Environment coverage:"},
        std::string_view{"Reflection surface audit deferred"},
        std::string_view{"Reflection surfaces:"},
    };

    if (!std::ranges::any_of(hidden, [&](auto prefix) { return text.starts_with(prefix); })) {
        show(text);
    }
}

void Events::summary() {
    std::string records = "[";

    // Summary rows remain in stable numeric level order.
    for (const auto& record : m_results) {
        // JSON separators belong between result records only.
        if (records.size() > 1) {
            records += ',';
        }

        records += bake_json::json_text(record);
    }

    save(
        m_options.output / "bake-all-result.json",
        parsed(
            "{\"version\":1,\"levels_dir\":" + coordinator_string(m_options.levels.string())
            + ",\"levels\":" + records + "]}"
        )
    );
}

void Events::finish(unsigned id, const json::Value& result) {
    const std::lock_guard lock(m_mutex);

    m_results.at(id) = result;
    m_fractions.at(id) = 1;
    summary();
    ++m_finished;
    std::string status = "failed";

    // Verification and publication distinguish a retained cache from a newly completed bake.
    if (result["verified"].boolean()) {
        status = result["kept"].boolean() ? "up to date" : "baked";
    }

    auto message =
        std::format("[{}/{}] {}: {}", m_finished, m_levels.size(), m_levels.at(id).label, status);

    if (m_launcher) {
        message += std::format(" ({:.1f} s)", result["elapsed_seconds"].number());
    }

    write(message);
    progress();

    if (m_launcher && m_finished == m_levels.size()) {
        const auto verified = std::ranges::count_if(m_results, [](const auto& value) {
            return value["verified"].boolean();
        });
        const auto kept = std::ranges::count_if(m_results, [](const auto& value) {
            return value["verified"].boolean() && value["kept"].boolean();
        });
        const auto failed = m_results.size() - static_cast<std::size_t>(verified);
        std::string recap = failed ? "Lighting finished" : "Lighting ready";

        if (verified > kept) {
            recap += std::format(" | {} baked", verified - kept);
        }

        if (kept) {
            recap += std::format(" | {} reused", kept);
        }

        if (failed) {
            recap += std::format(" | {} failed", failed);
        }

        const auto elapsed =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - m_started).count();
        write(recap + std::format(" | {:.1f} s", elapsed));
    }
}

bool Events::passed() const {
    const std::lock_guard lock(m_mutex);

    return m_finished == m_results.size()
           && std::all_of(m_results.begin(), m_results.end(), [](const json::Value& value) {
                  return value["verified"].boolean();
              });
}

Output::Output(Events& events, unsigned id, const std::filesystem::path& directory)
    : m_events(events),
      m_id(id),
      m_log(directory / "batch.log", std::ios::app) {
    // A per-level log must exist before native tracing starts.
    if (!m_log) {
        throw std::runtime_error("cannot write native batch.log");
    }

    m_log << build_context() << '\n' << std::flush;
}

void Output::finish() {
    // A final diagnostic without a newline still belongs in the transcript.
    if (!m_pending.empty()) {
        m_events.line(m_id, m_pending);
        m_pending.clear();
    }

    m_log.flush();

    // Delayed log errors must propagate before installation.
    if (!m_log) {
        throw std::runtime_error("cannot flush native batch.log");
    }
}

std::streamsize Output::xsputn(const char* bytes, std::streamsize count) {
    m_log.write(bytes, count);

    // An unwritten batch log must stop native output processing.
    if (!m_log) {
        throw std::runtime_error("cannot write native batch.log");
    }

    // Complete lines allow progress reporting without retaining the full native transcript.
    for (std::streamsize index = 0; index < count; ++index) {
        // Only complete diagnostic lines are forwarded between controllers.
        if (bytes[index] == '\n') {
            m_events.line(m_id, m_pending);
            m_pending.clear();
        } else {
            m_pending += bytes[index];
        }

        // A malformed native diagnostic cannot grow memory without a bound.
        if (m_pending.size() > 128ull * 1024) {
            throw std::runtime_error("native diagnostic line exceeds 128 KiB");
        }
    }

    return count;
}

Output::int_type Output::overflow(int_type value) {
    // Stream EOF is a flush boundary, not a diagnostic byte.
    if (traits_type::eq_int_type(value, traits_type::eof())) {
        return traits_type::not_eof(value);
    }

    const char byte = traits_type::to_char_type(value);

    xsputn(&byte, 1);

    return value;
}
}  // namespace openrac::lighting::pipeline
