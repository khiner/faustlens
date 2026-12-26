#include "eval/Lift.h"

#include <cmath>
#include <format>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace faustlens {
namespace {

struct Lifter {
    Terms &Terms;
    const Circuits &Circuits;
    std::unordered_map<uint64_t, ValueId> Memo;
    std::unordered_map<uint32_t, StrId> Names;
    std::unordered_set<StrId> UsedNames;
    uint32_t Scope = 0, NextScope = 0;
    const char *Why = nullptr;
    CircuitId At = NoCircuit;
    uint32_t Depth = 0;

    Lifted Run(CircuitId c) {
        const ValueId v = Go(c);
        if (v != NoTerm) return {v, nullptr, NoCircuit};
        return {NoTerm, Why, At};
    }

    ValueId Decline(CircuitId c, const char *reason) {
        if (Why == nullptr) {
            Why = reason;
            At = c;
        }
        return NoTerm;
    }

    StrId Text(StrId id) { return Terms.InternStr(Circuits.Str(id)); }
    StrId Label(CircuitId c) { return Terms.InternStr(std::format("\"{}\"", Circuits.Str(Circuits.Get(c).Payload))); }
    ValueId Str(std::string_view lexeme) { return Terms.MakeLeaf(Kind::Str, Terms.InternStr(lexeme)); }
    ValueId Int(int32_t n) { return Terms.MakeLeaf(Kind::Int, Terms.InternStr(std::to_string(n))); }

    bool Kids(CircuitId c, std::vector<ValueId> &out) {
        for (const CircuitId k : Circuits.Children(c)) {
            const ValueId v = Go(k);
            if (v == NoTerm) return false;
            out.push_back(v);
        }
        return true;
    }

    ValueId Go(CircuitId c);
    ValueId Build(CircuitId c);
};

ValueId Lifter::Go(CircuitId c) {
    if (Why != nullptr) return NoTerm;
    const uint64_t key = (uint64_t(Scope) << 32) | c;
    if (const auto it = Memo.find(key); it != Memo.end()) return it->second;
    if (Depth >= MaxTermDepth) return Decline(c, "the evaluated graph is too deep to write");
    ++Depth;
    const ValueId v = Build(c);
    --Depth;
    if (v != NoTerm) Memo.emplace(key, v);
    return v;
}

ValueId Lifter::Build(CircuitId c) {
    const Node n = Circuits.Get(c);
    const CircuitKind kind = Circuits.KindOf(c);
    std::vector<ValueId> kids;
    const auto whole = [&](Kind as, StrId label = 0) { return Kids(c, kids) ? Terms.Make(as, n.Form, label, 0, kids) : NoTerm; };
    switch (kind) {
        case CircuitKind::Int: return Int(Circuits.IntValue(c));
        case CircuitKind::Real: {
            const double v = Circuits.RealValue(c);
            if (!std::isfinite(v)) return Decline(c, "a number the grammar cannot write");
            // The shortest spelling that reads back as this number, and as a Float.
            std::string s = std::format("{}", v);
            if (s.find_first_of(".eE") == std::string::npos) s += ".0";
            return Terms.MakeLeaf(Kind::Real, Terms.InternStr(s));
        }
        case CircuitKind::Wire: return Terms.MakePrim(Prim::Wire);
        case CircuitKind::Cut: return Terms.MakePrim(Prim::Cut);
        case CircuitKind::Prim: {
            // Use pow for nullary power because ^ is infix-only.
            const auto p = Prim(n.Payload);
            const auto form = uint8_t(p == Prim::Pow ? PowSpelling::Fun : PowSpelling::Caret);
            return Terms.Make(Kind::Prim, form, n.Payload, 0, {});
        }

        case CircuitKind::Seq: return whole(Kind::Seq);
        case CircuitKind::Par: return whole(Kind::Par);
        case CircuitKind::Split: return whole(Kind::Split);
        case CircuitKind::Merge: return whole(Kind::Merge);
        case CircuitKind::Rec: return whole(Kind::RecComp);
        case CircuitKind::Route: return whole(Kind::Route);
        case CircuitKind::Waveform: return whole(Kind::Waveform);

        case CircuitKind::Button: return whole(Kind::Button, Label(c));
        case CircuitKind::Checkbox: return whole(Kind::Checkbox, Label(c));
        case CircuitKind::NumericWidget: return whole(Kind::NumericWidget, Label(c));
        case CircuitKind::Bargraph: return whole(Kind::Bargraph, Label(c));
        case CircuitKind::Group: return whole(Kind::Group, Label(c));
        case CircuitKind::Soundfile: return Terms.Make(Kind::SoundfileBox, 0, Label(c), 0, {Int(int32_t(n.Aux))});

        case CircuitKind::FConst: return Terms.Make(Kind::FConst, n.Form, Text(n.Payload), 0, {Str(Circuits.Str(n.Aux))});
        case CircuitKind::FVar: return Terms.Make(Kind::FVar, n.Form, Text(n.Payload), 0, {Str(Circuits.Str(n.Aux))});
        case CircuitKind::FFun: {
            // Preserve the foreign name selected by build precision.
            const Signature &sig = Circuits.Signatures[n.Aux];
            static constexpr std::string_view Types[] = {"int", "float", "any"};
            kids = {Str(Types[n.Form]), Str(Circuits.Str(n.Payload))};
            for (const char a : sig.Args) kids.push_back(Str(Types[size_t(a)]));
            kids.push_back(Str(Circuits.Str(sig.Include)));
            kids.push_back(Str(Circuits.Str(sig.Library)));
            return Terms.Make(Kind::FFun, 1, 0, 0, kids);
        }

        case CircuitKind::Slot: {
            const auto it = Names.find(n.Aux);
            return it == Names.end() ? Decline(c, "the evaluated expression has a free parameter outside this scope") : Terms.MakeLeaf(Kind::Ident, it->second);
        }
        case CircuitKind::Symbolic: {
            const uint32_t slot = Circuits.Get(Circuits.Child(c, 0)).Aux;
            StrId name = Terms.InternStr(std::format("fl_slot{}", slot));
            for (uint32_t suffix = 1; UsedNames.contains(name); ++suffix) name = Terms.InternStr(std::format("fl_slot{}_{}", slot, suffix));
            UsedNames.insert(name);
            const auto previous = Names.find(slot);
            const std::optional<StrId> saved = previous == Names.end() ? std::nullopt : std::optional(previous->second);
            Names[slot] = name;
            const uint32_t outer = Scope;
            Scope = ++NextScope;
            const ValueId body = Go(Circuits.Child(c, 1));
            Scope = outer;
            if (saved) Names[slot] = *saved;
            else Names.erase(slot);
            if (body == NoTerm) return NoTerm;
            return Terms.Make(Kind::Lambda, {Terms.MakeLeaf(Kind::Str, name), body});
        }

        case CircuitKind::Count_: break;
    }
    std::unreachable();
}

} // namespace

Lifted Lift(Terms &terms, const Circuits &circuits, CircuitId c, std::span<const SlotName> ambient) {
    Lifter lifter{terms, circuits};
    for (const SlotName &slot : ambient) {
        lifter.Names.emplace(slot.Slot, slot.Name);
        lifter.UsedNames.insert(slot.Name);
    }
    return lifter.Run(c);
}

} // namespace faustlens
