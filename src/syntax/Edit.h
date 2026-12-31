#pragma once

#include "syntax/Term.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace faustlens {

struct SourceLink {
    std::vector<uint32_t> Path; // child indices from the replacement root
    RefId Source = NoRef;
};

struct Edit {
    RefId Target = NoRef;
    ValueId Value = NoTerm;
    // User-facing refusal reason when Target is NoRef.
    const char *Declined = nullptr;
    std::vector<SourceLink> Links;
    std::string Spelling; // the text to write for the value as it is: what a person typed, or the call that Extract writes
    RefId Into = NoRef; // of an extraction: the `with` that gets the new definition, or the definition or `case` rule that gets a `with` for it

    explicit operator bool() const { return Target != NoRef; }
};

enum class Side : uint8_t { Before, After };

constexpr bool IsComposition(Kind k) { return k >= Kind::Seq && k <= Kind::RecComp; }

// Exclude statements, and the parts of an expression that are not one.
constexpr bool IsExpression(Kind k) { return k >= Kind::Seq && k != Kind::Rule && k != Kind::Modulator && k != Kind::Hole && k != Kind::Str; }

// Retext labels through their containing widget node.
constexpr bool IsLabelled(Kind k) { return k >= Kind::Button && k <= Kind::SoundfileBox; }

struct EditContext {
    Terms &Terms;
    const RefTree &Refs;

    RefId Parent(RefId r) const {
        const auto path = Refs.PathTo(r);
        return path.size() < 2 ? NoRef : path[path.size() - 2];
    }

    // Combine the selection and stage under a connective, using the parent to avoid redundant grouping.
    Edit Compose(RefId sel, Kind comp, uint8_t form, Side, ValueId stage = NoTerm);

    // Replace the containing composition with the selection's sibling.
    Edit Delete(RefId sel);

    // Replace the selection with the expression that the text spells, written as the text writes it.
    Edit Retext(RefId sel, std::string_view text);

    // Replace the selection with a call of a new identifier, and define the identifier as the selection in the nearest `with` around it.
    // A definition or a `case` rule that is nearer gets a `with` of its own.
    // A lambda parameter or an iteration index that the selection uses, and that is bound nearer than that `with`, is a parameter of the new definition.
    Edit Extract(RefId sel, std::string_view identifier);

    // Return the child indices from the root of the refs to the part of an edit's value that no source gives, such as the stage that Compose adds.
    // They lead to that part in a parse of the edited text. Empty when a source gives every part.
    std::vector<uint32_t> Added(const Edit &) const;

    // Add or remove one pair of 1-based source channels.
    Edit Connect(RefId route, uint32_t in, uint32_t out) { return Rewire(route, in, out, true); }
    Edit Disconnect(RefId route, uint32_t in, uint32_t out) { return Rewire(route, in, out, false); }

    ValueId ValueOf(RefId r) const { return Refs.Refs[r].ValueId; }
    Kind KindAt(RefId r) const { return Terms.KindOf(ValueOf(r)); }
    Edit Rewire(RefId route, uint32_t in, uint32_t out, bool connect);
    std::vector<RefId> EntryRefs(RefId route) const;
};

// Return valid 1-based route channels and pairs, excluding entries that cannot be rewired.
struct Wiring {
    uint32_t Ins = 0, Outs = 0;
    std::vector<std::pair<uint32_t, uint32_t>> Pairs;

    bool Drawable() const { return Ins > 0 && Outs > 0; }
};
Wiring RouteWiring(const Terms &, ValueId);

} // namespace faustlens
