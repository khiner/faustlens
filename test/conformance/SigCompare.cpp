#include "conformance/SigCompare.h"

#include <format>
#include <map>

namespace faustlens::test {
namespace {

// Return the reference spelling used for node comparison.
std::string OpName(const Signals &s, SigId id) {
    const SigNode &n = s.Get(id);
    switch (s.KindOf(id)) {
        case SigKind::BinOp: return std::string(BinOpName(BinOpCode(n.Form)));
        case SigKind::Extended: return std::string(ExtName(Ext(n.Form)));
        case SigKind::Delay1: return "'";
        case SigKind::Delay: return "@";
        case SigKind::Prefix: return "prefix";
        case SigKind::IntCast: return "int";
        case SigKind::FloatCast: return "float";
        case SigKind::BitCast: return "bit";
        case SigKind::Select2: return "select2";
        case SigKind::Select3: return "select3";
        case SigKind::RDTbl: return "sigRDTbl";
        case SigKind::WRTbl: return n.ChildCount == 2 ? "WRTbl2p" : "sigWRTbl4p";
        case SigKind::Gen: return "sigGen";
        case SigKind::Button: return "button";
        case SigKind::Checkbox: return "checkbox";
        case SigKind::VSlider: return "vslider";
        case SigKind::HSlider: return "hslider";
        case SigKind::NumEntry: return "nentry";
        case SigKind::VBargraph: return "vbargraph";
        case SigKind::HBargraph: return "hbargraph";
        case SigKind::Soundfile: return "soundfile";
        case SigKind::SoundfileLength: return "length";
        case SigKind::SoundfileRate: return "rate";
        case SigKind::SoundfileBuffer: return "buffer";
        case SigKind::Attach: return "attach";
        case SigKind::Control: return "control";
        case SigKind::Enable: return "enable";
        case SigKind::FFun: return std::string(s.Str(n.Payload));
        case SigKind::Proj: return std::format("proj{}", n.Payload);
        case SigKind::Rec: return "letrec";
        default: return std::string(SigKindName(s.KindOf(id)));
    }
}

struct Comparer {
    using Key = std::pair<SigId, const SigTerm *>;

    const Signals &S;
    const SigFile &F;
    std::map<Key, bool> Memo;
    // Map Wn to letrec for references emitted before the group declaration.
    std::map<int64_t, const SigTerm *> Binder;
    // Each compiler orders a group's members by its own creation order,
    // so a group pair matches up to one consistent pairing of their members.
    struct Pairing {
        std::map<uint32_t, uint32_t> Ours, Theirs;
    };
    std::map<Key, Pairing> Members;
    std::vector<std::string> Path;

    Comparer(const Signals &sigs, const SigFile &file) : S(sigs), F(file) {
        for (const SigTerm &d : F.Defs)
            if (d.Kind == SigTerm::Kind::Op && d.Text == "letrec" && !d.Args.empty()) Binder[d.Args[0].I] = &d;
    }

    std::string Why;

    bool Equal(SigId a, const SigTerm &b) {
        const SigTerm &t = Resolve(b);
        const Key key{a, &t};
        if (const auto it = Memo.find(key); it != Memo.end()) return it->second;
        Memo[key] = true;
        const bool r = Compare(a, t);
        Memo[key] = r;
        return r;
    }

    struct Step {
        Comparer &C;
        Step(Comparer &owner, std::string label) : C(owner) { C.Path.push_back(std::move(label)); }
        ~Step() { C.Path.pop_back(); }
    };

    std::string PathText() const {
        std::string out;
        for (const std::string &seg : Path) out += "/" + seg;
        return out.empty() ? "/" : out;
    }

    const SigTerm &Resolve(const SigTerm &t) const { return t.Kind == SigTerm::Kind::Id ? F.Defs[t.I] : t; }

    bool No(SigId a, const SigTerm &b, std::string_view what) {
        if (Why.empty()) {
            const std::string mine = a == NoSig ? "?" : OpName(S, a);
            std::string theirs;
            switch (b.Kind) {
                case SigTerm::Kind::Op: theirs = b.Text; break;
                case SigTerm::Kind::Int: theirs = "int"; break;
                case SigTerm::Kind::Real: theirs = "real"; break;
                case SigTerm::Kind::Input: theirs = "IN"; break;
                case SigTerm::Kind::RecVar: theirs = "W"; break;
                case SigTerm::Kind::Waveform: theirs = "waveform"; break;
                case SigTerm::Kind::Name: theirs = b.Text; break;
                default: theirs = "?"; break;
            }
            Why = std::format("{} [{} vs {}] at {}: ours is {}, theirs is {}", what, mine, theirs, PathText(), PrintSig(S, a), PrintSigTerm(b));
        }
        return false;
    }

    bool Children(SigId a, const SigTerm &t, size_t first_arg, size_t first_child) {
        const auto kids = S.Children(a);
        if (t.Args.size() - first_arg != kids.size() - first_child) return No(a, t, "operand count");
        for (size_t i = 0; i + first_child < kids.size(); ++i) {
            Step const step(*this, std::format("{}.{}", OpName(S, a), i + first_child));
            if (!Equal(kids[i + first_child], t.Args[i + first_arg])) return false;
        }
        return true;
    }

    // Pair the projected members, then compare their definitions.
    // A pair that is already recorded ends the recursion through its own group.
    bool Projection(SigId a, const SigTerm &t) {
        const SigId group = S.Child(a, 0);
        const SigTerm *theirs = &Resolve(t.Args[0]);
        if (theirs->Kind == SigTerm::Kind::RecVar) {
            const auto b = Binder.find(theirs->I);
            if (b == Binder.end()) return No(a, t, "a recursive variable with no letrec");
            theirs = b->second;
        }
        if (theirs->Kind != SigTerm::Kind::Op || theirs->Text != "letrec" || theirs->Args.size() != 2)
            return No(a, t, "a projection of something other than a group");
        const SigTerm &defs = theirs->Args[1];
        if (S.KindOf(group) != SigKind::Rec || S.Get(group).ChildCount != defs.Args.size()) return No(a, t, "recursive group size");
        const uint32_t i = S.Get(a).Payload, j = uint32_t(std::stoul(t.Text.substr(4)));
        if (j >= defs.Args.size()) return No(a, t, "projection index");

        Pairing &pairing = Members[{group, theirs}];
        const auto ours = pairing.Ours.find(i), other = pairing.Theirs.find(j);
        if (ours != pairing.Ours.end() || other != pairing.Theirs.end()) {
            if (ours != pairing.Ours.end() && ours->second == j) return true;
            return No(a, t, "group member pairing");
        }
        pairing.Ours[i] = j;
        pairing.Theirs[j] = i;
        Step const step(*this, std::format("proj{}.0/letrec.{}", i, i));
        return Equal(S.Child(group, i), defs.Args[j]);
    }

    bool Compare(SigId a, const SigTerm &t) {
        const SigNode &n = S.Get(a);
        const SigKind k = S.KindOf(a);

        switch (t.Kind) {
            case SigTerm::Kind::Int:
                if (k == SigKind::Int && S.IntValue(a) == t.I) return true;
                return No(a, t, "integer");
            case SigTerm::Kind::Real:
                // Compare full-precision literals exactly.
                if (k == SigKind::Real && S.RealValue(a) == t.D) return true;
                return No(a, t, "real");
            case SigTerm::Kind::Input:
                if (k == SigKind::Input && n.Payload == uint32_t(t.I)) return true;
                return No(a, t, "input");
            case SigTerm::Kind::Waveform:
                // Compare waveform shape because the dump omits samples.
                if (k == SigKind::Waveform) return true;
                return No(a, t, "waveform");
            case SigTerm::Kind::Name:
                if ((k == SigKind::FConst || k == SigKind::FVar) && S.Str(n.Payload) == t.Text) return true;
                return No(a, t, "foreign name");
            case SigTerm::Kind::RecVar: return No(a, t, "a recursive variable outside a projection");
            case SigTerm::Kind::String: return No(a, t, "a label outside a widget");
            case SigTerm::Kind::List: return No(a, t, "a list where a signal was expected");
            case SigTerm::Kind::Id:
            case SigTerm::Kind::Op: break;
        }

        // Treat prime syntax as either Delay1 or a delay with a constant-one index.
        if (t.Text == "'") {
            if (k == SigKind::Delay1) return Children(a, t, 0, 0);
            if (k == SigKind::Delay && S.IsInt(S.Child(a, 1)) && S.IntValue(S.Child(a, 1)) == 1) {
                Step const step(*this, "'.0");
                return Equal(S.Child(a, 0), t.Args[0]);
            }
            return No(a, t, "one-sample delay");
        }

        if (t.Text == "letrec") return No(a, t, "a recursive group outside a projection");
        if (k == SigKind::Proj && t.Text.starts_with("proj") && t.Args.size() == 1) return Projection(a, t);

        if (OpName(S, a) != t.Text) return No(a, t, "operation");

        if (IsLabelled(k)) {
            if (t.Args.empty() || t.Args[0].Kind != SigTerm::Kind::String) return No(a, t, "a widget without a label");
            if (S.Str(n.Payload) != t.Args[0].Text) return No(a, t, "label");
            // Exclude soundfile channel counts absent from signal dumps.
            if (k == SigKind::Soundfile) return true;
            return Children(a, t, 1, 0);
        }
        return Children(a, t, 0, 0);
    }
};

} // namespace

std::string PrintSig(const Signals &s, SigId id, int max_depth) {
    const SigNode &n = s.Get(id);
    std::string out;
    switch (s.KindOf(id)) {
        case SigKind::Int: return std::to_string(s.IntValue(id));
        case SigKind::Real: return std::to_string(s.RealValue(id));
        case SigKind::Input: return std::format("IN[{}]", n.Payload);
        case SigKind::FConst:
        case SigKind::FVar: return std::string(s.Str(n.Payload));
        case SigKind::Waveform: return "waveform";
        default: out = OpName(s, id); break;
    }
    if (IsLabelled(s.KindOf(id))) out += std::format("\"{}\"", s.Str(n.Payload));
    if (n.ChildCount == 0) return out;
    if (max_depth <= 0) return out + "(...)";
    out += "(";
    for (uint32_t i = 0; i < n.ChildCount; ++i) {
        if (i) out += ", ";
        out += PrintSig(s, s.Child(id, i), max_depth - 1);
    }
    return out + ")";
}

std::expected<void, std::string> SigIsomorphic(const Signals &s, std::span<const SigId> ours, const SigFile &theirs) {
    if (ours.size() != theirs.Outputs.Args.size()) return std::unexpected(std::format("{} outputs against {}", ours.size(), theirs.Outputs.Args.size()));
    Comparer c(s, theirs);
    for (size_t i = 0; i < ours.size(); ++i) {
        if (c.Equal(ours[i], theirs.Outputs.Args[i])) continue;
        return std::unexpected(std::format("output {}: {}", i, c.Why));
    }
    return {};
}

} // namespace faustlens::test
