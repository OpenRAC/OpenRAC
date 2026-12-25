// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The shader lint: reads a module's functions and blocks, then follows writes and uneven values
// through them.
#include "tools/shader_compiler/shader_lint.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string_view>

namespace openrac::shader_compiler {
namespace {
using Id = std::uint32_t;
using Ids = std::set<Id>;

// The SPIR-V numbers the lint reads (SPIR-V specification, section 3).
enum Op : std::uint32_t {
    kName = 5,
    kExtInst = 12,
    kEntryPoint = 15,
    kTypeArray = 28,
    kTypePointer = 32,
    kFunction = 54,
    kFunctionParameter = 55,
    kFunctionEnd = 56,
    kFunctionCall = 57,
    kVariable = 59,
    kLoad = 61,
    kStore = 62,
    kCopyMemory = 63,
    kAccessChain = 65,
    kInBoundsAccessChain = 66,
    kDecorate = 71,
    kImageSampleImplicitLod = 87,
    kImageSampleExplicitLod = 88,
    kImageGather = 96,
    kImageDrefGather = 97,
    kDPdx = 207,
    kFwidthCoarse = 215,
    kPhi = 245,
    kLoopMerge = 246,
    kSelectionMerge = 247,
    kLabel = 248,
    kBranch = 249,
    kBranchConditional = 250,
    kSwitch = 251,
    kReturn = 253,
    kReturnValue = 254,
};

constexpr Id kStorageInput = 1;
constexpr Id kStorageOutput = 3;
constexpr Id kExecutionFragment = 4;
constexpr Id kDecorationBuiltIn = 11;
constexpr Id kDecorationFlat = 14;
constexpr Id kBuiltInFrontFacing = 17;
constexpr std::size_t kHeaderWords = 5;
constexpr unsigned kOpBits = 16;

// One instruction; its operands borrow the module's words.
struct Instruction {
    std::uint32_t op;
    std::span<const std::uint32_t> args;
};

// A straight run of instructions and the blocks it can go on to.
struct Block {
    std::vector<Instruction> code;
    std::vector<std::size_t> next;
    std::vector<bool> always_after;  // The blocks every path from here to the end goes through.
};

// A function of the module; its first block is its entry.
struct Function {
    Id id = 0;
    std::vector<Id> params;
    std::vector<Block> blocks;
    std::map<Id, std::size_t> places;  // Block labels to their places in `blocks`.
};

bool is_sample(std::uint32_t op) {
    return op >= kImageSampleImplicitLod && op <= kImageDrefGather;
}

// Implicit and explicit forms take turns, and the implicit ones have the odd numbers up to 93.
bool takes_level_from_derivative(std::uint32_t op) {
    constexpr std::uint32_t kLastImplicit = 93;

    return is_sample(op) && op <= kLastImplicit && op % 2 == 1;
}

bool is_derivative(std::uint32_t op) {
    return op >= kDPdx && op <= kFwidthCoarse;
}

// Reads a string packed four characters to a word.
std::string text_of(std::span<const std::uint32_t> words) {
    std::string text(words.size_bytes(), '\0');

    std::memcpy(text.data(), words.data(), words.size_bytes());

    return text.substr(0, text.find('\0'));
}

// A SPIR-V module, split into functions and blocks.
class Module {
public:
    explicit Module(std::span<const std::uint32_t> code) {
        Function* function = nullptr;

        // Every instruction starts with its word count and number.
        for (std::size_t at = kHeaderWords; at < code.size();) {
            const std::size_t words = code[at] >> kOpBits;

            // A count of zero, or past the end, would never finish.
            if (words == 0 || words > code.size() - at) {
                throw std::runtime_error("shader lint: malformed SPIR-V");
            }

            const Instruction instruction{
                code[at] & ((1U << kOpBits) - 1), code.subspan(at + 1, words - 1)
            };

            at += words;
            read(instruction, function);
        }

        // The blocks' order is only known once a function is whole.
        for (auto& [id, body] : functions) {
            connect(body);
        }
    }

    // Returns the variable a pointer points into.
    Id variable(Id pointer) const {
        const auto found = m_bases.find(pointer);

        return found == m_bases.end() ? pointer : found->second;
    }

    // Returns the name the source gave `id`; a function's without its parameters.
    std::string name(Id id) const {
        const auto found = m_names.find(id);

        // Temporaries have no name.
        if (found == m_names.end() || found->second.empty()) {
            return "?";
        }

        return found->second.substr(0, found->second.find('('));
    }

    // Returns whether every pixel of a triangle's quad has the same value of an input.
    bool is_even_input(Id id) const { return m_even.contains(id); }

    // Returns whether a local variable is an array: a loop fills those, which the lint cannot
    // follow.
    bool is_array(Id variable) const { return m_arrays.contains(variable); }

    std::map<Id, Function> functions;
    std::map<Id, Id> globals;  // Module variables and their storage classes.
    Id entry = 0;
    bool fragment = false;

private:
    // Files one instruction; `function` is the one being read, null between functions.
    void read(const Instruction& instruction, Function*& function) {
        const auto args = instruction.args;

        // Names, types and functions are kept; everything else is a variable or a body.
        switch (instruction.op) {
            case kName:
                m_names[args[0]] = text_of(args.subspan(1));
                return;
            case kEntryPoint:
                fragment = args[0] == kExecutionFragment;
                entry = args[1];
                return;
            case kDecorate:
                // A flat input is the triangle's, and so is the side it shows.
                if (args[1] == kDecorationFlat
                    || (args[1] == kDecorationBuiltIn && args[2] == kBuiltInFrontFacing)) {
                    m_even.insert(args[0]);
                }

                return;
            case kTypeArray:
                m_array_types.insert(args[0]);
                return;
            case kTypePointer:
                m_pointed[args[0]] = args[2];
                return;
            case kFunction:
                function = &functions[args[1]];
                function->id = args[1];
                return;
            case kFunctionEnd:
                function = nullptr;
                return;
            default:
                break;
        }

        // Outside a function only the variables matter from here on.
        if (function == nullptr) {
            // A function's own variables are found with its code.
            if (instruction.op == kVariable) {
                globals[args[1]] = args[2];
            }

            return;
        }

        read_body(instruction, *function);
    }

    // Files one instruction of a function's body.
    void read_body(const Instruction& instruction, Function& function) {
        const auto args = instruction.args;

        // Parameters come before the first block.
        if (instruction.op == kFunctionParameter) {
            function.params.push_back(args[1]);
            return;
        }

        // A label opens a block.
        if (instruction.op == kLabel) {
            function.places[args[0]] = function.blocks.size();
            function.blocks.emplace_back();
            return;
        }

        // Writing a part of a variable counts as writing the variable.
        if (instruction.op == kAccessChain || instruction.op == kInBoundsAccessChain) {
            m_bases[args[1]] = variable(args[2]);
        }

        // Arrays are remembered by name: reads of them are not judged.
        if (instruction.op == kVariable && m_array_types.contains(m_pointed[args[0]])) {
            m_arrays.insert(args[1]);
        }

        function.blocks.back().code.push_back(instruction);
    }

    // Finds each block's next blocks, and those that every path from it goes through.
    static void connect(Function& function) {
        const std::size_t count = function.blocks.size();

        // The last instruction of a block says where it goes.
        for (auto& block : function.blocks) {
            const auto& last = block.code.back();

            const auto go = [&](Id label) {
                block.next.push_back(function.places.at(label));
            };

            // A return or a discard goes nowhere.
            switch (last.op) {
                case kBranch:
                    go(last.args[0]);
                    break;
                case kBranchConditional:
                    go(last.args[1]);
                    go(last.args[2]);
                    break;
                case kSwitch:
                    go(last.args[1]);

                    // Pairs of a value and its label follow the default label.
                    for (std::size_t n = 3; n < last.args.size(); n += 2) {
                        go(last.args[n]);
                    }

                    break;
                default:
                    break;
            }

            block.always_after.assign(count, true);
        }

        // Start from "all of them" and drop blocks until nothing changes.
        for (bool changed = true; changed;) {
            changed = false;

            // From the end backwards, most functions settle in one round.
            for (std::size_t at = count; at-- > 0;) {
                auto& block = function.blocks[at];
                std::vector<bool> after(count, !block.next.empty());

                // Only what follows on every way out always follows.
                for (const auto next : block.next) {
                    // A block stays only when it follows this way too.
                    for (std::size_t n = 0; n < count; ++n) {
                        after[n] = after[n] && function.blocks[next].always_after[n];
                    }
                }

                after[at] = true;

                // A smaller set may shrink those before it.
                if (after != block.always_after) {
                    block.always_after = std::move(after);
                    changed = true;
                }
            }
        }
    }

    std::map<Id, std::string> m_names;
    std::map<Id, Id> m_bases;    // Pointers into a variable, to that variable.
    std::map<Id, Id> m_pointed;  // Pointer types to what they point to.
    Ids m_array_types;
    Ids m_arrays;  // Local variables that are arrays.
    Ids m_even;
};

// Each place once, in the order it was found.
class Faults {
public:
    void add(ShaderRule rule, std::string place) {
        ShaderFault fault{rule, std::move(place)};

        // A shader repeats most of its places in many blocks.
        if (std::ranges::find(m_found, fault) == m_found.end()) {
            m_found.push_back(std::move(fault));
        }
    }

    std::vector<ShaderFault> take() { return std::move(m_found); }

private:
    std::vector<ShaderFault> m_found;
};

// Follows which variables are written on every path.
class Writes {
public:
    Writes(const Module& module, Faults& faults) : m_module(module), m_faults(faults) {}

    // Returns what `id` has written whenever it returns; nothing when it never does.
    std::optional<Ids> of(Id id) {
        const auto [found, inserted] = m_done.try_emplace(id);

        // SPIR-V has no recursion: a function met again is finished.
        if (!inserted) {
            return found->second;
        }

        const auto& function = m_module.functions.at(id);
        std::vector<std::optional<Ids>> before(function.blocks.size());
        std::vector<std::size_t> work{0};

        before[0].emplace();

        // A block runs again whenever a path into it wrote less than the paths before.
        while (!work.empty()) {
            const auto at = work.back();

            work.pop_back();
            const auto after = run(function, at, *before[at], false);

            // Each way out passes on what is written so far.
            for (const auto next : function.blocks[at].next) {
                // Less than before: that block has to run again.
                if (narrow(before[next], after)) {
                    work.push_back(next);
                }
            }
        }

        std::optional<Ids> written;

        // Blocks no path reaches have no state.
        for (std::size_t at = 0; at < function.blocks.size(); ++at) {
            // A block after a discard, for one.
            if (!before[at]) {
                continue;
            }

            const auto after = run(function, at, *before[at], true);
            const auto last = function.blocks[at].code.back().op;

            // Only a return comes back to the caller.
            if (last == kReturn || last == kReturnValue) {
                narrow(written, after);
            }
        }

        return m_done[id] = written;
    }

private:
    // Keeps in `state` only what `other` has too; true when that changed it.
    static bool narrow(std::optional<Ids>& state, const Ids& other) {
        // The first path in brings all it wrote.
        if (!state) {
            state = other;
            return true;
        }

        return std::erase_if(*state, [&](Id id) { return !other.contains(id); }) != 0;
    }

    // Returns what is written after a block that starts with `written`.
    Ids run(const Function& function, std::size_t at, Ids written, bool report) {
        // Reads and writes, in the order they run.
        for (const auto& [op, args] : function.blocks[at].code) {
            // Only memory matters here.
            switch (op) {
                case kVariable: {
                    constexpr std::size_t kWithInitialiser = 4;

                    m_locals.insert(args[1]);

                    // An initialiser is a write.
                    if (args.size() >= kWithInitialiser) {
                        written.insert(args[1]);
                    }

                    break;
                }
                case kStore:
                case kCopyMemory:
                    written.insert(m_module.variable(args[0]));
                    break;
                case kFunctionCall: {
                    const auto called = of(args[2]);

                    // A function that never returns ends the path.
                    if (called) {
                        written.insert(called->begin(), called->end());
                    }

                    // A variable that is passed on counts as written: `out` is the usual reason.
                    for (const auto argument : args.subspan(3)) {
                        written.insert(m_module.variable(argument));
                    }

                    break;
                }
                case kLoad: {
                    const auto read = m_module.variable(args[2]);

                    // Nothing wrote it on at least one path.
                    if (report && m_locals.contains(read) && !written.contains(read)
                        && !m_module.is_array(read)) {
                        m_faults.add(
                            ShaderRule::UnwrittenRead,
                            m_module.name(function.id) + ":" + m_module.name(read)
                        );
                    }

                    break;
                }
                default:
                    break;
            }
        }

        return written;
    }

    const Module& m_module;
    Faults& m_faults;
    std::map<Id, std::optional<Ids>> m_done;
    Ids m_locals;  // Every function's own variables.
};

// Follows the values that differ between neighbouring pixels, and the code that only some of a
// quad's pixels run because of them.
class Evenness {
public:
    explicit Evenness(const Module& module) : m_module(module) {
        // The inputs that change across a triangle start it all.
        for (const auto& [id, storage] : module.globals) {
            // Everything else is the draw's or the triangle's.
            if (storage == kStorageInput && !module.is_even_input(id)) {
                m_uneven.insert(id);
            }
        }

        // At first every pixel runs every block.
        for (const auto& [id, function] : module.functions) {
            m_blocks[id].assign(function.blocks.size(), false);
        }

        // Values flow through variables and calls in any order, so go round until nothing changes.
        do {
            m_changed = false;

            // One round over the whole module.
            for (const auto& [id, function] : module.functions) {
                // In the order the source has them.
                for (std::size_t at = 0; at < function.blocks.size(); ++at) {
                    visit(function, at);
                }
            }
        } while (m_changed);
    }

    // Returns whether a neighbouring pixel may skip this block.
    bool is_uneven(const Function& function, std::size_t at) const {
        return m_functions.contains(function.id) || m_blocks.at(function.id)[at];
    }

private:
    bool uneven(Id id) const {
        return m_uneven.contains(id) || m_uneven.contains(m_module.variable(id));
    }

    bool any_uneven(std::span<const std::uint32_t> ids) const {
        return std::ranges::any_of(ids, [this](Id id) { return m_uneven.contains(id); });
    }

    void mark(Id id) { m_changed |= m_uneven.insert(id).second; }

    // Marks what only some of the pixels run after `at` branches on an uneven value.
    void mark_branch(const Function& function, std::size_t at) {
        auto& blocks = m_blocks.at(function.id);
        const auto& from = function.blocks[at];

        // Each way out is run by some of the pixels.
        for (const auto next : from.next) {
            const auto& after = function.blocks[next].always_after;

            // What follows the branch either way is even again; a loop's own head is not.
            for (std::size_t n = 0; n < after.size(); ++n) {
                // New ones only, so that the rounds come to an end.
                if (after[n] && (!from.always_after[n] || n == at) && !blocks[n]) {
                    blocks[n] = true;
                    m_changed = true;
                }
            }
        }
    }

    // Passes unevenness through a call: in by its arguments, out by its parameters and result.
    void visit_call(const Instruction& call, bool uneven_block) {
        const auto& called = m_module.functions.at(call.args[2]);
        const auto arguments = call.args.subspan(3);

        // Arguments and parameters come in the same order.
        for (std::size_t n = 0; n < arguments.size(); ++n) {
            // In: the function sees an uneven value.
            if (uneven(arguments[n])) {
                mark(called.params[n]);
            }

            // Out: the function wrote an uneven value.
            if (m_uneven.contains(called.params[n])) {
                mark(m_module.variable(arguments[n]));
            }
        }

        // A call some pixels skip makes the whole function uneven.
        if (uneven_block) {
            m_changed |= m_functions.insert(called.id).second;
        }

        // The result is the last thing to pass on.
        if (m_uneven.contains(called.id)) {
            mark(call.args[1]);
        }
    }

    // A value picked by the path taken is uneven when the path is.
    void visit_phi(const Function& function, const Instruction& phi) {
        // Pairs of a value and the block it comes from follow the type and the result.
        for (std::size_t n = 2; n + 1 < phi.args.size(); n += 2) {
            // Either the value is uneven or the choice of it.
            if (m_uneven.contains(phi.args[n])
                || m_blocks.at(function.id)[function.places.at(phi.args[n + 1])]) {
                mark(phi.args[1]);
            }
        }
    }

    // Passes unevenness through one block's instructions.
    void visit(const Function& function, std::size_t at) {
        const bool uneven_block = is_uneven(function, at);

        // In the order they run.
        for (const auto& instruction : function.blocks[at].code) {
            const auto& [op, args] = instruction;

            // Memory, calls and branches pass unevenness on in their own ways.
            switch (op) {
                case kStore:
                case kCopyMemory:
                    // What only some pixels write differs, whatever they write.
                    if (uneven_block || uneven(args[1])) {
                        mark(m_module.variable(args[0]));
                    }

                    break;
                case kLoad:
                    // A read is as uneven as what it reads.
                    if (uneven(args[2])) {
                        mark(args[1]);
                    }

                    break;
                case kFunctionCall:
                    visit_call(instruction, uneven_block);
                    break;
                case kReturnValue:
                    // The function stands for its own result.
                    if (uneven_block || m_uneven.contains(args[0])) {
                        mark(function.id);
                    }

                    break;
                case kPhi:
                    visit_phi(function, instruction);
                    break;
                case kBranchConditional:
                case kSwitch:
                    // Only an uneven choice parts the pixels.
                    if (m_uneven.contains(args[0])) {
                        mark_branch(function, at);
                    }

                    break;
                case kVariable:
                case kLoopMerge:
                case kSelectionMerge:
                case kBranch:
                case kReturn:
                    break;
                default:
                    visit_value(instruction);
                    break;
            }
        }
    }

    // A computed value is as uneven as what it is made from; a picture's always is.
    void visit_value(const Instruction& instruction) {
        const auto& [op, args] = instruction;
        // The type and the result come first; an extended one then names its set and function.
        const std::size_t first = op == kExtInst ? 4 : 2;

        // OpKill and its like make no value.
        if (args.size() < 2) {
            return;
        }

        // A picture and a slope differ from pixel to pixel.
        if (is_sample(op) || is_derivative(op)
            || (args.size() > first && any_uneven(args.subspan(first)))) {
            mark(args[1]);
        }
    }

    const Module& m_module;
    Ids m_uneven;                              // Values, variables and functions' results.
    Ids m_functions;                           // Called where a neighbour may not call them.
    std::map<Id, std::vector<bool>> m_blocks;  // Each function's blocks a neighbour may skip.
    bool m_changed = false;
};

// Returns the name of the picture a sample reads.
std::string picture_name(const Module& module, const Block& block, Id sampled) {
    // The picture is loaded just before it is read.
    for (const auto& [op, args] : block.code) {
        // This load made the sampler.
        if (op == kLoad && args[1] == sampled) {
            return module.name(module.variable(args[2]));
        }
    }

    return "?";
}

// Reports derivatives in blocks that a neighbouring pixel may skip.
void check_derivatives(const Module& module, Faults& faults) {
    const Evenness evenness(module);

    // Functions the entry never calls are not in the module.
    for (const auto& [id, function] : module.functions) {
        // Block by block.
        for (std::size_t at = 0; at < function.blocks.size(); ++at) {
            // All four pixels of a quad are here: the derivative is sound.
            if (!evenness.is_uneven(function, at)) {
                continue;
            }

            const auto& block = function.blocks[at];

            // Both kinds, by name.
            for (const auto& [op, args] : block.code) {
                // A bare derivative has no picture to name.
                if (is_derivative(op)) {
                    faults.add(ShaderRule::UnevenDerivative, module.name(id));
                } else if (takes_level_from_derivative(op)) {
                    faults.add(
                        ShaderRule::UnevenDerivative,
                        module.name(id) + ":" + picture_name(module, block, args[2])
                    );
                }
            }
        }
    }
}

// A fault that was looked at, and why it does no harm.
struct Reviewed {
    ShaderRule rule;
    std::string_view place;
    std::string_view why;
};

constexpr std::array kReviewed{
    Reviewed{
        ShaderRule::UnevenDerivative,
        "effect_material",
        "Water. Its early returns are debug views; pixels off every body stay in the quad."
    },
    Reviewed{
        ShaderRule::UnevenDerivative,
        "probe_surface",
        "Only a pixel with no material to light has returned before it."
    },
    Reviewed{
        ShaderRule::UnevenDerivative,
        "foliage_normal",
        "Leaf materials are a whole draw's; before it only degenerate triangles return."
    },
    Reviewed{
        ShaderRule::UnevenDerivative,
        "fur_surface_data",
        "The hero's fur is a flat input; before it only degenerate triangles return."
    },
    Reviewed{
        ShaderRule::UnevenDerivative,
        "fill",
        "A touch button's edge width, held above zero: at most one soft pixel."
    },
    Reviewed{
        ShaderRule::UnevenDerivative,
        "sample_scaled_picture:tex_T0",
        "Both sides read the same picture, at a scale where its level is 0 or the quad's own."
    },
};
}  // namespace

std::vector<ShaderFault> lint_shader(std::span<const std::uint32_t> code) {
    const Module module(code);
    Faults faults;
    Writes writes(module, faults);
    const auto written = writes.of(module.entry);

    // Only a fragment shader has a target to leave unwritten, and neighbours to differ from.
    if (module.fragment) {
        // Every target the shader declares.
        for (const auto& [id, storage] : module.globals) {
            // With no way to the end at all, nothing is left unwritten.
            if (storage == kStorageOutput && written && !written->contains(id)) {
                faults.add(ShaderRule::UnwrittenOutput, module.name(id));
            }
        }

        check_derivatives(module, faults);
    }

    return faults.take();
}

bool is_reviewed(const ShaderFault& fault) {
    return std::ranges::any_of(kReviewed, [&](const Reviewed& reviewed) {
        return reviewed.rule == fault.rule && reviewed.place == fault.place;
    });
}

std::string describe(const ShaderFault& fault) {
    // One wording for each rule.
    switch (fault.rule) {
        case ShaderRule::UnwrittenOutput:
            return fault.place + " is not written on every path";
        case ShaderRule::UnwrittenRead:
            return fault.place + " may be read before it is written";
        case ShaderRule::UnevenDerivative:
            break;
    }

    return fault.place + " takes a derivative where a neighbouring pixel may not be";
}
}  // namespace openrac::shader_compiler
