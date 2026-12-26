#include "signal/Propagate.h"

#include "signal/Simplify.h"

#include <algorithm>
#include <utility>

namespace faustlens {
namespace {

constexpr std::pair<Prim, BinOpCode> BinOps[] = {
    {Prim::Add, BinOpCode::Add}, {Prim::Sub, BinOpCode::Sub},       {Prim::Mul, BinOpCode::Mul},        {Prim::Div, BinOpCode::Div},
    {Prim::Mod, BinOpCode::Rem}, {Prim::Lsh, BinOpCode::LeftShift}, {Prim::Rsh, BinOpCode::RightShift}, {Prim::And, BinOpCode::AND},
    {Prim::Or, BinOpCode::OR},   {Prim::Xor, BinOpCode::XOR},       {Prim::Lt, BinOpCode::LT},          {Prim::Le, BinOpCode::LE},
    {Prim::Gt, BinOpCode::GT},   {Prim::Ge, BinOpCode::GE},         {Prim::Eq, BinOpCode::EQ},          {Prim::Ne, BinOpCode::NE},
};

BinOpCode BinOpFor(Prim p) {
    for (const auto &[q, b] : BinOps)
        if (q == p) return b;
    return BinOpCode::Count_;
}

constexpr std::pair<Prim, Ext> Exts[] = {
    {Prim::Abs, Ext::Abs},
    {Prim::Acos, Ext::Acos},
    {Prim::Asin, Ext::Asin},
    {Prim::Atan, Ext::Atan},
    {Prim::Atan2, Ext::Atan2},
    {Prim::Cos, Ext::Cos},
    {Prim::Sin, Ext::Sin},
    {Prim::Tan, Ext::Tan},
    {Prim::Exp, Ext::Exp},
    {Prim::Log, Ext::Log},
    {Prim::Log10, Ext::Log10},
    {Prim::Pow, Ext::Pow},
    {Prim::Sqrt, Ext::Sqrt},
    {Prim::Min, Ext::Min},
    {Prim::Max, Ext::Max},
    {Prim::Fmod, Ext::Fmod},
    {Prim::Remainder, Ext::Remainder},
    {Prim::Floor, Ext::Floor},
    {Prim::Ceil, Ext::Ceil},
    {Prim::Rint, Ext::Rint},
    {Prim::Round, Ext::Round},
    {Prim::AssertBounds, Ext::AssertBounds},
    {Prim::Lowest, Ext::Lowest},
    {Prim::Highest, Ext::Highest},
};

Ext ExtFor(Prim p) {
    for (const auto &[q, e] : Exts)
        if (q == p) return e;
    return Ext::Count_;
}

} // namespace

uint32_t Propagator::Stacks::Push(uint32_t parent, uint32_t key, uint32_t value) {
    const Frame frame{parent, key, value};
    const uint64_t h = Mix(Mix(parent, key), value);
    if (const uint32_t known = Index.Find(h, [&](uint32_t i) { return Frames[i] == frame; }); known != HashIndex::None) return known;
    const auto id = uint32_t(Frames.size());
    Frames.push_back(frame);
    Index.Insert(h, id);
    return id;
}

// Resolve label group paths and store interned text innermost first and UI paths outermost first.
uint32_t Propagator::Widget(CircuitId widget, UiKind kind, double init, double min, double max, double step) {
    UiItem w{.Path = Groups, .Kind = kind, .Init = init, .Min = min, .Max = max, .Step = step, .Circuit = widget};
    Follow(w.Path, Circuits.Str(Circuits.Get(widget).Payload));
    w.Label = Sigs.InternStr(PathText(w.Path));
    Ui.push_back(std::move(w));
    return Ui.back().Label;
}

SigId Propagator::Bin(BinOpCode b, SigId x, SigId y) {
    if ((IsNum(Sigs, x) && IsNum(Sigs, y)) || (b == BinOpCode::Rem && IsZeroNum(Sigs, y))) return SimpBinOp(Sigs, b, x, y);
    return Sigs.MakeBin(b, x, y);
}

SigId Propagator::Delay(SigId x, SigId d) {
    if (IsNum(Sigs, x) && IsNum(Sigs, d)) return SimpDelay(Sigs, x, d);
    return Sigs.Make(SigKind::Delay, {x, d});
}

SigId Propagator::Delay1(SigId x) {
    if (IsNum(Sigs, x)) return SimpDelay1(Sigs, x);
    return Sigs.Make(SigKind::Delay1, {x});
}

SigId Propagator::Select2(SigId sel, SigId a, SigId b) { return Sigs.Make(SigKind::Select2, {sel, a, b}); }

std::vector<SigId> Propagator::Run(CircuitId circuit) {
    std::vector<SigId> in;
    for (int32_t i = 0; i < Circuits.ArityOf(circuit).Ins; ++i) in.push_back(Sigs.MakeLeaf(SigKind::Input, uint32_t(i)));
    return Propagate(circuit, std::move(in));
}

std::vector<SigId> Propagator::Propagate(CircuitId circuit, std::vector<SigId> in) {
    uint64_t h = Mix(Mix(Mix(0x9e3779b9ull, circuit), SlotsNow), PathNow);
    for (const SigId s : in) h = Mix(h, s);
    const uint32_t known = Memo.Find(h, [&](uint32_t i) {
        const Result &r = Results[i];
        return r.Circuit == circuit && r.Slots == SlotsNow && r.Path == PathNow && r.InCount == in.size() &&
            std::equal(in.begin(), in.end(), Pool.begin() + r.In);
    });
    if (known != HashIndex::None) {
        const auto out = Pool.begin() + Results[known].Out;
        return {out, out + Results[known].OutCount};
    }
    Result result{circuit, SlotsNow, PathNow, uint32_t(Pool.size()), uint32_t(in.size())};
    Pool.insert(Pool.end(), in.begin(), in.end());
    std::vector<SigId> out = Real(circuit, in);
    result.Out = uint32_t(Pool.size());
    result.OutCount = uint32_t(out.size());
    Pool.insert(Pool.end(), out.begin(), out.end());
    Memo.Insert(h, uint32_t(Results.size()));
    Results.push_back(result);
    return out;
}

std::vector<SigId> Propagator::Real(CircuitId circuit, std::vector<SigId> &in) {
    const Node &n = Circuits.Get(circuit);
    const auto kids = Circuits.Children(circuit);
    const auto one = [&](SigId s) { return std::vector<SigId>{s}; };

    switch (Circuits.KindOf(circuit)) {
        case CircuitKind::Int: return one(Sigs.MakeInt(Circuits.IntValue(circuit)));
        case CircuitKind::Real: return one(Sigs.MakeReal(Circuits.RealValue(circuit)));

        case CircuitKind::Waveform: {
            std::vector<double> samples;
            for (const CircuitId k : kids) samples.push_back(Circuits.NumberOf(k));
            const bool integral = std::ranges::all_of(kids, [&](CircuitId k) { return Circuits.KindOf(k) == CircuitKind::Int; });
            return {Sigs.MakeInt(int32_t(kids.size())), Sigs.Make(SigKind::Waveform, integral ? 0 : 1, 0, Sigs.AddWaveform(std::move(samples)), {})};
        }

        // Preserve the declared type in Form.
        case CircuitKind::FConst: return one(Sigs.Make(SigKind::FConst, n.Form, Sigs.InternStr(Circuits.Str(n.Payload)), 0, {}));
        case CircuitKind::FVar: return one(Sigs.Make(SigKind::FVar, n.Form, Sigs.InternStr(Circuits.Str(n.Payload)), 0, {}));

        case CircuitKind::Cut: return {};
        case CircuitKind::Wire: return in;

        case CircuitKind::Slot: {
            for (uint32_t i = SlotsNow; i != 0; i = Slots.Frames[i].Parent)
                if (Slots.Frames[i].Key == circuit) return one(Slots.Frames[i].Value);
            // A constant can be part of a function, whose parameter is then an input like any other.
            return one(Sigs.MakeLeaf(SigKind::Input, 10000 + circuit));
        }

        case CircuitKind::Symbolic: {
            const uint32_t outer = std::exchange(SlotsNow, Slots.Push(SlotsNow, kids[0], in[0]));
            std::vector<SigId> rest(in.begin() + 1, in.end());
            std::vector<SigId> out = Propagate(kids[1], std::move(rest));
            SlotsNow = outer;
            return out;
        }

        case CircuitKind::Prim: {
            const Prim p = Prim(n.Payload);
            if (p == Prim::Mem) return one(Delay1(in[0]));
            if (p == Prim::FDelay) return one(Delay(in[0], in[1]));
            if (p == Prim::Prefix) return one(Sigs.Make(SigKind::Prefix, {in[0], in[1]}));
            if (p == Prim::IntCast) return one(SimpIntCast(Sigs, in[0]));
            if (p == Prim::FloatCast) return one(SimpFloatCast(Sigs, in[0]));
            if (p == Prim::Select2) return one(Select2(in[0], in[1], in[2]));
            if (p == Prim::Select3) {
                const SigId is0 = Bin(BinOpCode::EQ, in[0], Sigs.MakeInt(0));
                const SigId is1 = Bin(BinOpCode::EQ, in[0], Sigs.MakeInt(1));
                return one(Select2(is0, Select2(is1, in[3], in[2]), in[1]));
            }
            if (p == Prim::Attach) return one(Sigs.Make(SigKind::Attach, in));
            if (p == Prim::Enable || p == Prim::Control) {
                const SigId zero = Sigs.MakeReal(0.0);
                const SigId cond = Bin(BinOpCode::NE, in[1], zero);
                const SigId x = p == Prim::Enable ? Bin(BinOpCode::Mul, in[0], in[1]) : in[0];
                return one(Sigs.Make(SigKind::Control, {x, cond}));
            }
            if (p == Prim::RdTable || p == Prim::RwTable) {
                const bool rw = p == Prim::RwTable;
                const SigId gen = Sigs.Make(SigKind::Gen, {in[1]});
                const SigId tbl = rw ? Sigs.Make(SigKind::WRTbl, {in[0], gen, in[2], in[3]}) : Sigs.Make(SigKind::WRTbl, {in[0], gen});
                return one(Sigs.Make(SigKind::RDTbl, {tbl, rw ? in[4] : in[2]}));
            }
            if (const BinOpCode b = BinOpFor(p); b != BinOpCode::Count_) return one(Bin(b, in[0], in[1]));
            // Rewrite extended primitives during propagation, including nonconstant arguments.
            return one(SimpExtended(Sigs, ExtFor(p), in));
        }

        case CircuitKind::FFun: {
            const std::string &args{Circuits.Signatures[n.Aux].Args};
            const auto name{Circuits.Str(n.Payload)};
            if (Math == MathBindings::Builtin && FType(n.Form) == FType::Float && args.size() == 1 && FType(args[0]) == FType::Float)
                for (const Ext op : BuiltinMath)
                    if (name == ExtName(op)) {
                        RequiredMath |= uint64_t{1} << uint8_t(op);
                        return one(SimpExtended(Sigs, op, in));
                    }
            return one(Sigs.Make(SigKind::FFun, n.Form, Sigs.InternStr(name), Sigs.InternStr(args), in));
        }

        case CircuitKind::Button: return one(Sigs.MakeLeaf(SigKind::Button, Widget(circuit, UiKind::Button)));
        case CircuitKind::Checkbox: return one(Sigs.MakeLeaf(SigKind::Checkbox, Widget(circuit, UiKind::Checkbox)));

        // Represent bounds as real-valued child signals.
        case CircuitKind::NumericWidget: {
            static constexpr std::pair<SigKind, UiKind> ByForm[] = {
                {SigKind::VSlider, UiKind::VSlider}, {SigKind::HSlider, UiKind::HSlider}, {SigKind::NumEntry, UiKind::NumEntry}
            };
            const auto [kind, ui] = ByForm[n.Form];
            const auto bound = [&](size_t i) { return Circuits.RealValue(kids[i]); };
            const uint32_t path = Widget(circuit, ui, bound(0), bound(1), bound(2), bound(3));
            return one(Sigs.Make(kind, 0, path, 0, {Sigs.MakeReal(bound(0)), Sigs.MakeReal(bound(1)), Sigs.MakeReal(bound(2)), Sigs.MakeReal(bound(3))}));
        }
        case CircuitKind::Bargraph: {
            const bool vertical = n.Form == 0;
            const double min = Circuits.RealValue(kids[0]), max = Circuits.RealValue(kids[1]);
            const uint32_t path = Widget(circuit, vertical ? UiKind::VBargraph : UiKind::HBargraph, 0, min, max);
            return one(Sigs.Make(vertical ? SigKind::VBargraph : SigKind::HBargraph, 0, path, 0, {Sigs.MakeReal(min), Sigs.MakeReal(max), in[0]}));
        }

        // Emit the read clamp here to preserve it in the signal graph.
        case CircuitKind::Soundfile: {
            const uint32_t chans = n.Aux;
            const SigId sf = Sigs.MakeLeaf(SigKind::Soundfile, Widget(circuit, UiKind::Soundfile), chans);
            const SigId part = in[0];
            const SigId len = Sigs.Make(SigKind::SoundfileLength, {sf, part});
            const SigId rate = Sigs.Make(SigKind::SoundfileRate, {sf, part});
            const SigId last = Bin(BinOpCode::Sub, len, Sigs.MakeInt(1));
            const SigId lo = SimpExtended(Sigs, Ext::Min, {in[1], last});
            const SigId ridx = SimpExtended(Sigs, Ext::Max, {Sigs.MakeInt(0), lo});
            std::vector<SigId> out{len, rate};
            for (uint32_t c = 0; c < chans; ++c) out.push_back(Sigs.Make(SigKind::SoundfileBuffer, {sf, Sigs.MakeInt(int32_t(c)), part, ridx}));
            return out;
        }

        case CircuitKind::Group: {
            const uint32_t outer = std::exchange(PathNow, Paths.Push(PathNow, n.Payload, n.Form));
            Groups.push_back({std::string(Circuits.Str(n.Payload)), n.Form});
            std::vector<SigId> out = Propagate(kids[0], in);
            Groups.pop_back();
            PathNow = outer;
            return out;
        }

        case CircuitKind::Par: {
            const auto left = in.begin() + Circuits.ArityOf(kids[0]).Ins;
            std::vector<SigId> out = Propagate(kids[0], {in.begin(), left});
            out.append_range(Propagate(kids[1], {left, in.end()}));
            return out;
        }

        case CircuitKind::Seq:
        case CircuitKind::Split:
        case CircuitKind::Merge: {
            const std::vector<SigId> outs = Propagate(kids[0], in);
            std::vector<SigId> ins(size_t(Circuits.ArityOf(kids[1]).Ins), NoSig);
            ForEachWire(outs.size(), ins.size(), [&](size_t o, size_t i) { ins[i] = ins[i] == NoSig ? outs[o] : Bin(BinOpCode::Add, ins[i], outs[o]); });
            return Propagate(kids[1], std::move(ins));
        }

        // Delay recursive feedback by one sample and expose group outputs at the current sample.
        case CircuitKind::Rec: {
            const int32_t out1 = Circuits.ArityOf(kids[0]).Outs;
            const int32_t in2 = Circuits.ArityOf(kids[1]).Ins;
            const SigId g = Sigs.OpenRec();

            std::vector<SigId> back(static_cast<size_t>(in2));
            for (int32_t i = 0; i < in2; ++i) back[i] = Delay1(Sigs.MakeProj(g, uint32_t(i)));

            std::vector<SigId> l1 = Propagate(kids[1], std::move(back));
            l1.insert(l1.end(), in.begin(), in.end());
            const std::vector<SigId> body = Propagate(kids[0], std::move(l1));

            std::vector<uint8_t> closed(static_cast<size_t>(out1), 0);
            if (Constants) {
                for (int32_t p = 0; p < out1; ++p) {
                    bool reads = false;
                    FlatSet<SigId> seen;
                    std::vector<SigId> stack{body[p]};
                    Walk(Sigs, stack, [&](SigId id) {
                        reads = reads || id == g;
                        return !reads && seen.Insert(id);
                    });
                    closed[p] = !reads;
                }
            }

            const SigId group = Sigs.CloseRec(g, body);
            std::vector<SigId> out(static_cast<size_t>(out1));
            for (int32_t p = 0; p < out1; ++p) out[p] = closed[p] ? body[p] : Delay(Sigs.MakeProj(group, uint32_t(p)), Sigs.MakeInt(0));
            return out;
        }

        case CircuitKind::Route: {
            const auto [ins, outs] = Circuits.ArityOf(circuit);
            const SigId zero = Sigs.MakeInt(0);
            std::vector<SigId> out(size_t(outs), zero);
            const std::vector<int32_t> pairs = Circuits.RoutePairs(circuit);
            for (size_t i = 0; i < pairs.size(); i += 2) {
                const int32_t src = pairs[i], dst = pairs[i + 1];
                if (dst <= 0 || dst > outs || src <= 0 || src > ins) continue;
                // Replace the initial zero to avoid adding redundant sum nodes.
                const SigId acc = out[dst - 1], add = in[src - 1];
                out[dst - 1] = acc == zero ? add : add == zero ? acc : SimpBinOp(Sigs, BinOpCode::Add, acc, add);
            }
            return out;
        }

        case CircuitKind::Count_: break;
    }
    std::unreachable();
}

} // namespace faustlens
