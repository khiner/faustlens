#include "signal/Plan.h"

#include "signal/Simplify.h"
#include "signal/Type.h"
#include "signal/Ui.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>

namespace faustlens {

namespace {

using Clause = std::vector<SigId>; // sorted conjunction of atoms
using Dnf = std::vector<Clause>; // sorted disjunction of clauses; empty means true

Clause SetUnion(const Clause &a, const Clause &b) {
    Clause r;
    std::set_union(a.begin(), a.end(), b.begin(), b.end(), std::back_inserter(r));
    return r;
}

Clause SetIntersection(const Clause &a, const Clause &b) {
    Clause r;
    std::set_intersection(a.begin(), a.end(), b.begin(), b.end(), std::back_inserter(r));
    return r;
}

void AddClause(Dnf &d, const Clause &c) {
    const auto at = std::ranges::lower_bound(d, c);
    if (at == d.end() || *at != c) d.insert(at, c);
}

struct Conditions {
    std::vector<Dnf> Table;
    std::map<Dnf, uint32_t> Ids;

    Conditions() { Table.emplace_back(); }

    uint32_t Atom(SigId c) { return Intern(Dnf{Clause{c}}); }

    uint32_t Or(uint32_t x, uint32_t y) {
        if (x == 0 || y == 0) return 0;
        Dnf a = Table[x], b = Table[y];
        // Keep the more general clause, such as a instead of a & b.
        for (Clause &ai : a)
            for (Clause &bj : b) {
                const Clause ii = SetIntersection(ai, bj);
                if (bj == ii) ai = bj;
                else if (ai == ii) bj = ai;
            }
        Dnf out;
        for (const Clause &c : a) AddClause(out, c);
        for (const Clause &c : b) AddClause(out, c);
        return Intern(std::move(out));
    }

    uint32_t And(uint32_t x, uint32_t y) {
        if (x == 0) return y;
        if (y == 0) return x;
        std::vector<Clause> a;
        for (const Clause &ai : Table[x])
            for (const Clause &bj : Table[y]) a.push_back(SetUnion(ai, bj));
        for (size_t i = 0; i < a.size(); ++i)
            for (size_t j = i + 1; j < a.size(); ++j) {
                const Clause ii = SetIntersection(a[i], a[j]);
                if (a[j] == ii) a[i] = a[j];
                else if (a[i] == ii) a[j] = a[i];
            }
        Dnf out;
        for (const Clause &c : a) AddClause(out, c);
        return Intern(std::move(out));
    }

    const Dnf &At(uint32_t i) const { return Table[i]; }

    uint32_t Intern(Dnf d) {
        if (const auto it = Ids.find(d); it != Ids.end()) return it->second;
        const uint32_t id = uint32_t(Table.size());
        Ids.emplace(d, id);
        Table.push_back(std::move(d));
        return id;
    }
};

// Allocate separate registers for shared nodes emitted in distinct scopes.
struct Scope {
    std::vector<Instr> *Target[3] = {nullptr, nullptr, nullptr};
    uint32_t Loop = NoLoop;

    FlatMap<SigId, Reg> Val;
    FlatMap<SigId, uint32_t> Line, Perm, Table, Widget;
    FlatMap<SigId, uint8_t> Rec;
    // Nodes being emitted, groups being emitted, and producers to emit once no group is in flight.
    FlatMap<SigId, bool> Active;
    uint32_t InFlight = 0;
    std::vector<SigId> Deferred;
    bool Flushing = false;
    FlatMap<int32_t, Reg> Ints;
    FlatMap<uint32_t, Reg> GuardReg;
    std::vector<int32_t> Maxd;
    uint32_t Iota = NoField;
    Reg IotaReg = NoReg;
    uint32_t Guard = 0;

    struct Epilogue {
        enum class Kind : uint8_t { Shift, Iota, WaveIndex };
        Kind Kind = Kind::Shift;
        uint32_t Field = NoField;
        uint32_t Size = 0;
        int32_t MaxDelay = 0;
        uint32_t Cond = 0;
    };
    std::vector<Epilogue> Epilogues;
};

struct Slot {
    uint32_t Field = NoField;
    Reg At = NoReg;
    uint32_t Cond = 0;
};

struct Lowering {
    const Signals &Sigs;
    std::span<const SigId> Roots;
    const std::vector<Nature> &Nat;
    const std::vector<Variability> &Var;
    const std::vector<Interval> &Iv;
    Plan Plan;

    Conditions Conds;
    static constexpr uint32_t Unreached = 0xFFFFFFFFu;
    std::vector<uint32_t> CondAt = std::vector<uint32_t>(Sigs.Size(), Unreached);
    IdSet Reached{Sigs.Size()};
    // Projections by group and member.
    FlatMap<uint64_t, SigId> ProjAt;
    static uint64_t MemberKey(SigId rec, uint32_t i) { return (uint64_t(rec) << 32) | i; }
    Scope *Sc = nullptr;

    void Run();

    [[noreturn]] void Fail(std::string_view what, SigId id) const {
        throw std::runtime_error(std::format("{}: {} #{}", what, SigKindName(Sigs.KindOf(id)), id));
    }

    void Reach(SigId);
    void Annotate(SigId, uint32_t nc);
    uint32_t CondOf(SigId id) const { return CondAt[id] == Unreached ? 0 : CondAt[id]; }
    Band BandOf(SigId id) const { return Var[id] == Variability::Konst ? Band::Init : Var[id] == Variability::Block ? Band::Control : Band::Sample; }
    uint32_t GuardOf(SigId id) const { return BandOf(id) == Band::Sample ? CondOf(id) : 0; }

    Reg NewReg() { return Plan.Regs++; }
    void Push(Band b, Instr i, std::span<const Reg> args) {
        i.Args = uint32_t(Plan.Operands.size());
        i.ArgCount = uint32_t(args.size());
        Plan.Operands.insert(Plan.Operands.end(), args.begin(), args.end());
        Sc->Target[size_t(b)]->push_back(i);
    }
    void Push(Band b, Op op, Reg dst, uint32_t imm, std::initializer_list<Reg> args = {}, uint8_t form = 0) {
        Instr i;
        i.Op = uint8_t(op);
        i.Form = form;
        i.Dst = dst;
        i.Imm = imm;
        i.Nature = op == Op::LoadField ? Plan.Fields[imm].Nature : Nature::Int;
        Push(b, i, std::span(args.begin(), args.size()));
    }
    Reg Load(Band b, uint32_t field, std::initializer_list<Reg> at = {}) {
        const Reg r = NewReg();
        Push(b, Op::LoadField, r, field, at);
        return r;
    }
    Reg Bin(BinOpCode op, Reg a, Reg b) {
        const Reg r = NewReg();
        Push(Band::Sample, Op::BinOp, r, 0, {a, b}, uint8_t(op));
        return r;
    }

    uint32_t AddField(FieldKind, SigId, Nature, uint32_t extent);
    uint32_t WidgetField(SigId, uint32_t label);
    uint32_t SoundfileDescOf(SigId);
    uint32_t ForeignDescOf(ForeignKind, uint32_t name, uint8_t ftype, std::span<const SigId> args, std::string_view types = {});
    uint32_t LineOf(SigId);
    uint32_t IotaField();

    Reg IntReg(int32_t);
    Reg IotaReg();
    Reg WriteIndex(uint32_t field);
    // A literal-zero ring delay reads at the write index.
    Reg ReadIndex(uint32_t field, Reg delay, bool zero);

    Reg GuardReg(uint32_t cond);
    void SetGuard(uint32_t cond);

    Slot Open(SigId);
    Reg Close(SigId, const Slot &, Reg dst);
    Reg LoadValue(SigId, uint32_t field, std::initializer_list<Reg> at = {});

    Reg Emit(SigId);
    Reg EmitNode(SigId);
    void EmitRec(SigId rec);
    void EmitMembers(SigId rec);
    bool ReadsInFlight(SigId) const;
    void EmitDeferred();
    uint32_t EmitTable(SigId wrtbl);
    void EmitEpilogue();
};

uint32_t Lowering::AddField(FieldKind k, SigId sig, Nature n, uint32_t extent) {
    Field f;
    f.Kind = k;
    f.Sig = sig;
    f.Nature = n;
    f.Extent = extent;
    f.Loop = Sc->Loop;
    if (sig != NoSig && !Iv[sig].IsEmpty()) {
        f.Lo = Iv[sig].Lo;
        f.Hi = Iv[sig].Hi;
    }
    Plan.Fields.push_back(f);
    return uint32_t(Plan.Fields.size() - 1);
}

uint32_t Lowering::WidgetField(SigId id, uint32_t label) {
    if (const uint32_t *known = Sc->Widget.Find(id)) return *known;
    const uint32_t f = AddField(FieldKind::Widget, id, Nat[id], 1);
    Plan.Fields[f].Label = label;
    return Sc->Widget[id] = f;
}

uint32_t Lowering::SoundfileDescOf(SigId id) {
    const Node n = Sigs.Get(id);
    SoundfileDesc d;
    d.Label = n.Payload;
    d.Channels = n.Aux;

    const std::string_view path = Sigs.Str(n.Payload);
    const size_t slash = path.find('/');
    std::string label;
    std::map<std::string, std::set<std::string>> meta;
    // Read URL metadata from the innermost label segment.
    ExtractMetadata(path.substr(0, slash == std::string_view::npos ? path.size() : slash), label, meta);
    const auto url = meta.find("url");
    if (url != meta.end())
        for (const std::string &v : url->second) {
            // Match parseMenuList2: semicolon-separated quoted URLs in braces, or one unparsed URL.
            std::vector<std::string> names;
            const char *p = v.c_str();
            const auto blank = [&] {
                while (*p && std::isspace(static_cast<unsigned char>(*p))) ++p;
            };
            bool list = false;
            blank();
            if (*p == '{') {
                ++p;
                for (;;) {
                    blank();
                    if (*p != '\'') break;
                    const char *a = ++p;
                    while (*p && *p != '\'') ++p;
                    if (*p != '\'') break;
                    names.emplace_back(a, p++);
                    blank();
                    if (*p == ';') {
                        ++p;
                        continue;
                    }
                    list = *p == '}';
                    break;
                }
            }
            if (list) d.Urls.insert(d.Urls.end(), names.begin(), names.end());
            else d.Urls.push_back(v);
        }

    for (size_t i = 0; i < Plan.Soundfiles.size(); ++i)
        if (Plan.Soundfiles[i].Label == d.Label) return uint32_t(i);
    Plan.Soundfiles.push_back(std::move(d));
    return uint32_t(Plan.Soundfiles.size() - 1);
}

uint32_t Lowering::ForeignDescOf(ForeignKind kind, uint32_t name, uint8_t ftype, std::span<const SigId> args, std::string_view types) {
    ForeignDesc d;
    d.Kind = kind;
    d.Name = Sigs.Str(name);
    d.Result = FType(ftype) == FType::Int ? Nature::Int : Nature::Real;
    for (size_t k = 0; k < args.size(); ++k) d.Args.push_back(types[k] == 2 ? Nat[args[k]] : FType(types[k]) == FType::Int ? Nature::Int : Nature::Real);
    const auto at = std::ranges::find(Plan.Foreign, d);
    const uint32_t i = uint32_t(at - Plan.Foreign.begin());
    if (at == Plan.Foreign.end()) Plan.Foreign.push_back(std::move(d));
    return i;
}

uint32_t Lowering::LineOf(SigId id) {
    if (const uint32_t *known = Sc->Line.Find(id)) return *known;
    const DelayLine l = LineFor(Sigs, id, Sc->Maxd[id]);
    if (l.Extent == 0) return Sc->Line[id] = NoField;
    const uint32_t f = AddField(FieldKind::Delay, id, Nat[id], l.Extent);
    Plan.Fields[f].Ring = l.Ring;
    Plan.Fields[f].MaxDelay = l.MaxDelay;
    if (l.Ring) IotaField();
    else Sc->Epilogues.push_back({Scope::Epilogue::Kind::Shift, f, 0, l.MaxDelay, GuardOf(id)});
    return Sc->Line[id] = f;
}

uint32_t Lowering::IotaField() {
    if (Sc->Iota == NoField) {
        Sc->Iota = AddField(FieldKind::Perm, NoSig, Nature::Int, 1);
        Sc->Epilogues.push_back({Scope::Epilogue::Kind::Iota, Sc->Iota, 0, 0, 0});
    }
    return Sc->Iota;
}

Reg Lowering::IntReg(int32_t v) {
    if (const Reg *known = Sc->Ints.Find(v)) return *known;
    SetGuard(0);
    const Reg r = NewReg();
    Push(Band::Sample, Op::ConstInt, r, BitsOf(v));
    return Sc->Ints[v] = r;
}

Reg Lowering::IotaReg() {
    if (Sc->IotaReg != NoReg) return Sc->IotaReg;
    const uint32_t f = IotaField();
    SetGuard(0);
    return Sc->IotaReg = Load(Band::Sample, f);
}

Reg Lowering::WriteIndex(uint32_t field) {
    if (!Plan.Fields[field].Ring) return IntReg(0);
    const int32_t mask = int32_t(Plan.Fields[field].Extent) - 1;
    const Reg iota = IotaReg(); // Copy before field allocation.
    return Bin(BinOpCode::AND, iota, IntReg(mask));
}

Reg Lowering::ReadIndex(uint32_t field, Reg delay, bool zero) {
    if (!Plan.Fields[field].Ring) return delay;
    const int32_t mask = int32_t(Plan.Fields[field].Extent) - 1;
    const Reg iota = IotaReg();
    return Bin(BinOpCode::AND, zero ? iota : Bin(BinOpCode::Sub, iota, delay), IntReg(mask));
}

void Lowering::Reach(SigId t) {
    if (!Reached.Insert(t)) return;
    if (Sigs.KindOf(t) == SigKind::Proj) {
        const SigId rec = Sigs.Child(t, 0);
        const uint32_t i = Sigs.Get(t).Payload;
        if (i >= Sigs.Get(rec).ChildCount) return;
        ProjAt[MemberKey(rec, i)] = t;
        Reach(Sigs.Child(rec, i));
        return;
    }
    for (const SigId c : Sigs.Children(t)) Reach(c);
}

void Lowering::Annotate(SigId t, uint32_t nc) {
    if (CondAt[t] != Unreached) {
        nc = Conds.Or(CondAt[t], nc);
        if (nc == CondAt[t]) return;
    }
    CondAt[t] = nc;
    // Conjoin a Control condition onto its value operand only.
    if (Sigs.KindOf(t) == SigKind::Control) {
        const SigId x = Sigs.Child(t, 0), y = Sigs.Child(t, 1);
        Annotate(y, nc);
        Annotate(x, Conds.And(nc, Conds.Atom(y)));
        return;
    }
    if (Sigs.KindOf(t) == SigKind::Gen) return;
    for (uint32_t i = 0; i < Sigs.Get(t).ChildCount; ++i) Annotate(Sigs.Child(t, i), nc);
}

Reg Lowering::GuardReg(uint32_t cond) {
    if (const Reg *known = Sc->GuardReg.Find(cond)) return *known;
    // Emit condition atoms under their guards and combining instructions outside guards.
    std::vector<std::vector<Reg>> atoms;
    for (const Clause &c : Conds.At(cond)) {
        atoms.emplace_back();
        for (const SigId a : c) atoms.back().push_back(Emit(a));
    }
    SetGuard(0);
    const auto fold = [&](BinOpCode op, std::span<const Reg> in) {
        Reg acc = in[0];
        for (size_t i = 1; i < in.size(); ++i) acc = Bin(op, acc, in[i]);
        return acc;
    };
    std::vector<Reg> clauses;
    clauses.reserve(atoms.size());
    for (const std::vector<Reg> &c : atoms) clauses.push_back(fold(BinOpCode::AND, c));
    return Sc->GuardReg[cond] = fold(BinOpCode::OR, clauses);
}

void Lowering::SetGuard(uint32_t cond) {
    // The condition itself is computed outside of any guard.
    const Reg g = cond ? GuardReg(cond) : NoReg;
    if (Sc->Guard == cond) return;
    if (Sc->Guard != 0) Push(Band::Sample, Op::GuardEnd, NoReg, 0);
    Sc->Guard = cond;
    if (cond != 0) Push(Band::Sample, Op::GuardBegin, NoReg, 0, {g});
}

Slot Lowering::Open(SigId id) {
    // Compute the state slot and condition before opening the instruction guard.
    Slot sl;
    sl.Field = LineOf(id);
    if (sl.Field != NoField) sl.At = WriteIndex(sl.Field);
    sl.Cond = GuardOf(id);
    SetGuard(sl.Cond);
    return sl;
}

Reg Lowering::Close(SigId id, const Slot &sl, Reg dst) {
    // Store history every sample even when the source is computed at block rate.
    if (sl.Field != NoField) Push(Band::Sample, Op::StoreField, NoReg, sl.Field, {sl.At, dst});
    if (sl.Cond == 0) return dst;

    // Load guarded values from state to preserve output across inactive frames.
    if (sl.Field != NoField) {
        SetGuard(0);
        return Load(Band::Sample, sl.Field, {sl.At});
    }
    const uint32_t perm = Sc->Perm.contains(id) ? Sc->Perm[id] : (Sc->Perm[id] = AddField(FieldKind::Perm, id, Nat[id], 1));
    Push(Band::Sample, Op::StoreField, NoReg, perm, {dst});
    SetGuard(0);
    return Load(Band::Sample, perm);
}

Reg Lowering::LoadValue(SigId id, uint32_t field, std::initializer_list<Reg> at) {
    if (const Reg *known = Sc->Val.Find(id)) return *known;
    const Slot sl = Open(id);
    return Sc->Val[id] = Close(id, sl, Load(BandOf(id), field, at));
}

uint32_t Lowering::EmitTable(SigId id) {
    if (const uint32_t *known = Sc->Table.Find(id)) return *known;
    const SigId size_sig = Sigs.Child(id, 0), gen = Sigs.Child(id, 1);
    if (!Sigs.IsInt(size_sig) || Sigs.IntValue(size_sig) <= 0) Fail("a table size that is not a folded positive constant", id);
    if (Sigs.KindOf(gen) != SigKind::Gen) Fail("a table whose contents are not a generator", id);
    const uint32_t size = uint32_t(Sigs.IntValue(size_sig));

    const uint32_t f = AddField(FieldKind::Table, id, Nat[id], size);
    Sc->Table[id] = f;

    const uint32_t loop = uint32_t(Sc->Target[0]->size());
    const Reg i = NewReg();
    Push(Band::Init, Op::LoopBegin, i, size);

    Scope inner;
    // Emit every generator band into the initialization loop.
    inner.Target[0] = inner.Target[1] = inner.Target[2] = Sc->Target[0];
    inner.Loop = loop;
    const std::array gen_roots{Sigs.Child(gen, 0)};
    const auto maxd = MaxDelays(Sigs, Iv, gen_roots);
    if (!maxd) Fail("a generator whose delay index is not bounded", id);
    inner.Maxd = *maxd;

    Scope *outer = Sc;
    Sc = &inner;
    const Reg v = Emit(gen_roots[0]);
    EmitDeferred();
    Push(Band::Init, Op::StoreField, NoReg, f, {i, v});
    EmitEpilogue();
    Sc = outer;
    Push(Band::Init, Op::LoopEnd, NoReg, 0);
    return f;
}

void Lowering::EmitRec(SigId rec) {
    if (Sc->Rec[rec] != 0) return;
    Sc->Rec[rec] = 1;
    ++Sc->InFlight;
    EmitMembers(rec);
    --Sc->InFlight;
    EmitDeferred();
}

// Return whether x reads, at the current sample, a projection of a group that is still being emitted.
// Such a value is not available yet, while the history of x is.
bool Lowering::ReadsInFlight(SigId x) const {
    if (Sc->InFlight == 0) return false;
    FlatSet<SigId> seen;
    std::vector<SigId> stack{x};
    while (!stack.empty()) {
        const SigId t = stack.back();
        stack.pop_back();
        if (!seen.Insert(t) || Sc->Val.contains(t)) continue;
        const auto kids = Sigs.Children(t);
        switch (Sigs.KindOf(t)) {
            case SigKind::Proj: {
                const uint8_t *known = Sc->Rec.Find(kids[0]);
                const uint8_t state = known ? *known : 0;
                if (state == 1) return true;
                if (state == 0) stack.insert(stack.end(), Sigs.Children(kids[0]).begin(), Sigs.Children(kids[0]).end());
                break;
            }
            // A history read does not depend on the current value of its producer.
            case SigKind::Delay1: break;
            case SigKind::Delay:
                stack.push_back(kids[1]);
                if (!(Iv[kids[1]].Lo >= 1)) stack.push_back(kids[0]);
                break;
            case SigKind::Prefix: stack.push_back(kids[0]); break;
            case SigKind::Gen: break;
            default: stack.insert(stack.end(), kids.begin(), kids.end()); break;
        }
    }
    return false;
}

void Lowering::EmitDeferred() {
    if (Sc->InFlight != 0 || Sc->Flushing) return;
    Sc->Flushing = true;
    // Use indices because emission can defer further producers.
    for (size_t i = 0; i < Sc->Deferred.size(); ++i) Emit(SigId(Sc->Deferred[i]));
    Sc->Deferred.clear();
    Sc->Flushing = false;
}

void Lowering::EmitMembers(SigId rec) {
    const uint32_t n = Sigs.Get(rec).ChildCount;
    std::vector<std::pair<SigId, SigId>> members; // projections with their definitions
    for (uint32_t i = 0; i < n; ++i)
        if (const SigId *proj = ProjAt.Find(MemberKey(rec, i))) members.emplace_back(*proj, Sigs.Child(rec, i));
    // Delay lines terminate traversal through recursive projections.
    for (const auto &[p, _] : members) LineOf(p);
    for (const auto &[p, definition] : members) {
        const Reg r = Emit(definition);
        Sc->Val[p] = Sc->Line[p] == NoField ? r : Close(p, Open(p), r);
    }
    Sc->Rec[rec] = 2;
}

Reg Lowering::Emit(SigId id) {
    if (const Reg *known = Sc->Val.Find(id)) return *known;
    Scope *const scope = Sc;
    const bool entered = !std::exchange(scope->Active[id], true);
    const Reg r = EmitNode(id);
    if (entered) scope->Active[id] = false;
    return r;
}

Reg Lowering::EmitNode(SigId id) {
    const Node &n = Sigs.Get(id);
    const SigKind k = SigKind(n.Kind);
    const Band b = BandOf(id);
    std::span<const SigId> kids = Sigs.Children(id);

    // Allocate delay lines on the producer through forwarding nodes.
    switch (k) {
        case SigKind::Rec: Fail("a group reached lowering other than through a projection", id);
        case SigKind::Gen: Fail("a generator reached lowering other than through a table", id);

        // Emit the attached operand to retain its side effects.
        case SigKind::Attach: {
            const Reg r = Emit(kids[0]);
            Emit(kids[1]);
            return Sc->Val[id] = LineOf(id) == NoField ? r : Close(id, Open(id), r);
        }
        case SigKind::Control: Emit(kids[1]); return Sc->Val[id] = Emit(kids[0]);
        case SigKind::Proj:
            EmitRec(kids[0]);
            if (const Reg *known = Sc->Val.Find(id)) return *known;
            Fail("a group's body reaches its own projection without a delay", id);
        case SigKind::Extended:
            // Asserted bounds apply during interval analysis.
            if (Ext(n.Form) == Ext::AssertBounds) return Sc->Val[id] = Emit(kids[2]);
            break;
        default: break;
    }

    switch (k) {
        // Host-written widget fields use bounds from the UI descriptor.
        case SigKind::Button:
        case SigKind::Checkbox:
        case SigKind::VSlider:
        case SigKind::HSlider:
        case SigKind::NumEntry: return LoadValue(id, WidgetField(id, n.Payload));
        case SigKind::Soundfile: {
            if (!Sc->Widget.contains(id)) {
                const uint32_t f = AddField(FieldKind::Soundfile, id, Nature::Real, 1);
                Plan.Fields[f].Desc = SoundfileDescOf(id);
                Sc->Widget[id] = f;
            }
            return Sc->Val[id] = NoReg;
        }
        case SigKind::WRTbl: {
            const uint32_t f = EmitTable(id);
            if (kids.size() == 4) {
                const Reg wi = Emit(kids[2]), ws = Emit(kids[3]);
                SetGuard(GuardOf(id));
                Push(b, Op::StoreField, NoReg, f, {wi, ws});
                SetGuard(0);
            }
            // Table dependencies order reads after writes.
            return Sc->Val[id] = NoReg;
        }
        case SigKind::RDTbl: {
            const SigId tbl = kids[0];
            if (Sigs.KindOf(tbl) != SigKind::WRTbl) Fail("a table read whose table is not a table", id);
            Emit(tbl);
            const uint32_t f = Sc->Table[tbl];
            const Reg ri = Emit(kids[1]);
            return LoadValue(id, f, {ri});
        }
        case SigKind::Waveform: {
            const std::vector<double> &w = Sigs.WaveformAt(n.Aux);
            const uint32_t f = AddField(FieldKind::Table, id, Nat[id], uint32_t(w.size()));
            Plan.Fields[f].Desc = uint32_t(Plan.Waves.size());
            Plan.Waves.push_back(w);
            const uint32_t idx = AddField(FieldKind::Perm, id, Nature::Int, 1);
            Plan.Fields[idx].Lo = 0;
            Plan.Fields[idx].Hi = double(w.size() - 1);
            Sc->Epilogues.push_back({Scope::Epilogue::Kind::WaveIndex, idx, uint32_t(w.size()), 0, GuardOf(id)});
            const Slot sl = Open(id);
            const Reg at = Load(b, idx);
            return Sc->Val[id] = Close(id, sl, Load(b, f, {at}));
        }
        case SigKind::Delay1:
        case SigKind::Delay: {
            const SigId x = kids[0];
            const Reg d = k == SigKind::Delay1 ? IntReg(1) : Emit(kids[1]);
            // Stop at projections of an in-flight group.
            if (Sigs.KindOf(x) == SigKind::Proj) {
                EmitRec(Sigs.Child(x, 0));
            } else if (!Sc->Line.contains(x)) {
                // A producer that reads an in-flight group at the current sample is emitted after that group.
                // A delay of at least one sample reads only its history, which is already stored.
                const bool history_only = k == SigKind::Delay1 || Iv[kids[1]].Lo >= 1;
                const bool active = Sc->Active[x];
                if (history_only && Sigs.KindOf(x) != SigKind::Prefix && (active || ReadsInFlight(x)) && LineOf(x) != NoField) {
                    if (!active) Sc->Deferred.push_back(x);
                } else {
                    Emit(x);
                }
            }
            const uint32_t *line = Sc->Line.Find(x);
            const uint32_t xf = line ? *line : NoField;
            if (xf == NoField) {
                // Reads with a nonzero delay require allocated history.
                const Reg *value = Sc->Val.Find(x);
                if (!value || Sc->Maxd[x] > 0) Fail("a delayed read of a signal that keeps no history", id);
                return Sc->Val[id] = Reg(*value);
            }
            if (const Reg *known = Sc->Val.Find(id)) return *known;
            const Reg ri = ReadIndex(xf, d, k == SigKind::Delay && Sigs.IsInt(kids[1]) && Sigs.IntValue(kids[1]) == 0);
            return LoadValue(id, xf, {ri});
        }
        // Load prefix state before storing y to preserve feedback causality.
        case SigKind::Prefix: {
            const uint32_t f = AddField(FieldKind::Perm, id, Nat[id], 1);
            Sc->Perm[id] = f;
            if (BandOf(kids[0]) != Band::Init) Fail("a prefix whose initial value is not constant", id);
            const Reg init = Emit(kids[0]);
            Push(Band::Init, Op::StoreField, NoReg, f, {init});
            const Reg v = Load(Band::Sample, f);
            Sc->Val[id] = v;
            const Reg next = Emit(kids[1]);
            SetGuard(GuardOf(id));
            Push(Band::Sample, Op::StoreField, NoReg, f, {next});
            SetGuard(0);
            return v;
        }
        default: break;
    }

    Instr in;
    in.Form = n.Form;
    in.Nature = Nat[id];
    switch (k) {
        case SigKind::Int:
            in.Op = uint8_t(Op::ConstInt);
            in.Imm = n.Payload;
            break;
        case SigKind::Real:
            in.Op = uint8_t(Op::ConstReal);
            in.Imm = n.Payload;
            in.Aux = n.Aux;
            break;
        case SigKind::Input:
            in.Op = uint8_t(Op::Input);
            in.Imm = n.Payload;
            break;
        // Store descriptor indices so execution is independent of Signals.
        case SigKind::FConst:
            in.Op = uint8_t(Op::FConst);
            in.Imm = ForeignDescOf(ForeignKind::Constant, n.Payload, n.Form, {});
            break;
        case SigKind::FVar:
            in.Op = uint8_t(Op::FVar);
            in.Imm = ForeignDescOf(ForeignKind::Variable, n.Payload, n.Form, {});
            break;
        case SigKind::FFun:
            in.Op = uint8_t(Op::FFun);
            in.Imm = ForeignDescOf(ForeignKind::Function, n.Payload, n.Form, kids, Sigs.Str(n.Aux));
            break;
        case SigKind::BinOp: in.Op = uint8_t(Op::BinOp); break;
        case SigKind::Extended: {
            in.Op = uint8_t(Op::Extended);
            const Ext e = Ext(n.Form);
            if (e != Ext::Lowest && e != Ext::Highest) break;
            // Interval queries are constants.
            const uint64_t bits = BitsOf(e == Ext::Lowest ? Iv[kids[0]].Lo : Iv[kids[0]].Hi);
            in = {uint8_t(Op::ConstReal), 0, Nature::Real, NoReg, uint32_t(bits), uint32_t(bits >> 32)};
            kids = {};
            break;
        }
        case SigKind::IntCast: in.Op = uint8_t(Op::IntCast); break;
        case SigKind::FloatCast: in.Op = uint8_t(Op::FloatCast); break;
        case SigKind::Select2: in.Op = uint8_t(Op::Select2); break;
        case SigKind::SoundfileLength: in.Op = uint8_t(Op::SoundfileLength); break;
        case SigKind::SoundfileRate: in.Op = uint8_t(Op::SoundfileRate); break;
        case SigKind::SoundfileBuffer: in.Op = uint8_t(Op::SoundfileRead); break;
        case SigKind::VBargraph:
        case SigKind::HBargraph: break;
        default: Fail("no lowering for this node", id);
    }

    if (IsBargraph(k)) {
        // Reload the bargraph field to preserve FAUSTFLOAT rounding.
        const Reg v = Emit(kids[2]);
        const uint32_t f = WidgetField(id, n.Payload);
        if (const Reg *known = Sc->Val.Find(id)) return *known;
        const Slot sl = Open(id);
        Push(b, Op::StoreField, NoReg, f, {v});
        return Sc->Val[id] = Close(id, sl, Load(b, f));
    }

    std::vector<Reg> args;
    if (k == SigKind::SoundfileLength || k == SigKind::SoundfileRate || k == SigKind::SoundfileBuffer) {
        Emit(kids[0]);
        in.Imm = Sc->Widget[kids[0]];
        kids = kids.subspan(1);
    }
    for (const SigId c : kids) args.push_back(Emit(c));
    if (const Reg *known = Sc->Val.Find(id)) return *known;

    const Slot sl = Open(id);
    const Reg dst = NewReg();
    in.Dst = dst;
    Push(b, in, args);
    if (k == SigKind::Int) Sc->Ints.Insert(Sigs.IntValue(id), dst);
    return Sc->Val[id] = Close(id, sl, dst);
}

void Lowering::EmitEpilogue() {
    SetGuard(0);
    // Use indices because emission can grow the vector.
    for (size_t e = 0; e < Sc->Epilogues.size(); ++e) {
        const Scope::Epilogue ep = Sc->Epilogues[e];
        SetGuard(ep.Cond);
        switch (ep.Kind) {
            case Scope::Epilogue::Kind::Shift:
                for (int32_t i = ep.MaxDelay; i >= 1; --i) {
                    const Reg from = IntReg(i - 1), to = IntReg(i);
                    SetGuard(ep.Cond); // IntReg closes the active guard.
                    const Reg r = Load(Band::Sample, ep.Field, {from});
                    Push(Band::Sample, Op::StoreField, NoReg, ep.Field, {to, r});
                }
                break;
            case Scope::Epilogue::Kind::Iota: {
                const Reg cur = Load(Band::Sample, ep.Field);
                const Reg nxt = Bin(BinOpCode::Add, cur, IntReg(1));
                Push(Band::Sample, Op::StoreField, NoReg, ep.Field, {nxt});
                break;
            }
            case Scope::Epilogue::Kind::WaveIndex: {
                const Reg cur = Load(Band::Sample, ep.Field);
                const Reg inc = Bin(BinOpCode::Add, IntReg(1), cur);
                const Reg nxt = Bin(BinOpCode::Rem, inc, IntReg(int32_t(ep.Size)));
                Push(Band::Sample, Op::StoreField, NoReg, ep.Field, {nxt});
                break;
            }
        }
    }
    SetGuard(0);
}

void Prune(Plan &p) {
    for (bool changed = true; changed;) {
        changed = false;
        std::vector<uint8_t> read(p.Regs, 0);
        for (const std::vector<Instr> &band : p.Bands)
            for (const Instr &i : band)
                for (uint32_t a = 0; a < i.ArgCount; ++a) read[p.Operands[i.Args + a]] = 1;
        // Preserve loop induction registers even when unused by value instructions.
        for (std::vector<Instr> &band : p.Bands) {
            const size_t was = band.size();
            std::erase_if(band, [&](const Instr &i) { return i.Dst != NoReg && !read[i.Dst] && Op(i.Op) != Op::LoopBegin; });
            changed = changed || band.size() != was;
        }
    }
}

void Lowering::Run() {
    Scope main;
    for (size_t b = 0; b < Plan.Bands.size(); ++b) main.Target[b] = &Plan.Bands[b];
    auto maxd = MaxDelays(Sigs, Iv, Roots);
    if (!maxd) throw std::runtime_error(maxd.error());
    main.Maxd = *std::move(maxd);
    Sc = &main;

    for (const SigId r : Roots) {
        Reach(r);
        Annotate(r, 0);
    }

    std::vector<Reg> outs;
    for (const SigId r : Roots) outs.push_back(Emit(r));
    EmitDeferred();
    SetGuard(0);
    for (size_t i = 0; i < outs.size(); ++i) Push(Band::Sample, Op::Output, NoReg, uint32_t(i), {outs[i]});
    EmitEpilogue();
    Plan.Outputs = int32_t(Roots.size());
    Prune(Plan);
}

} // namespace

std::expected<Plan, std::string> Lower(const Signals &sigs, Types &types, std::span<const SigId> roots) {
    Lowering lowering{sigs, roots, types.Natures(roots), types.Variabilities(roots), types.Intervals(roots), {}};
    try {
        lowering.Run();
    } catch (const std::runtime_error &e) { return std::unexpected(e.what()); }
    Plan out = std::move(lowering.Plan);
    for (const Field &f : out.Fields) {
        if (f.Kind != FieldKind::Widget) continue;
        if (out.Labels.size() <= f.Label) out.Labels.resize(f.Label + 1);
        out.Labels[f.Label] = std::string(sigs.Str(f.Label));
    }
    return out;
}

uint64_t Hash(const Plan &p) {
    uint64_t h = Mix(0xA0761D6478BD642Full, uint64_t(p.Inputs));
    h = Mix(h, uint64_t(p.Outputs));
    h = Mix(h, p.Regs);
    for (const Field &f : p.Fields) {
        h = Mix(h, uint64_t(f.Kind));
        h = Mix(h, uint64_t(f.Nature));
        h = Mix(h, f.Extent);
        h = Mix(h, f.Ring ? 1 : 0);
        h = Mix(h, uint64_t(f.MaxDelay));
        h = Mix(h, f.Label);
        h = Mix(h, f.Desc);
        h = Mix(h, f.Loop);
    }
    for (const std::vector<Instr> &band : p.Bands)
        for (const Instr &i : band) {
            h = Mix(h, uint64_t(i.Op));
            h = Mix(h, uint64_t(i.Form));
            h = Mix(h, uint64_t(i.Nature));
            h = Mix(h, i.Dst);
            h = Mix(h, i.Imm);
            h = Mix(h, i.Aux);
            for (const Reg r : p.Args(i)) h = Mix(h, r);
        }
    for (const std::vector<double> &w : p.Waves)
        for (const double v : w) h = Mix(h, BitsOf(v));
    for (const SoundfileDesc &d : p.Soundfiles) {
        h = Mix(h, d.Label);
        h = Mix(h, d.Channels);
        for (const std::string &u : d.Urls)
            for (const char c : u) h = Mix(h, uint8_t(c));
    }
    for (const ForeignDesc &d : p.Foreign) {
        h = Mix(h, uint64_t(d.Kind));
        h = Mix(h, uint64_t(d.Result));
        for (const char c : d.Name) h = Mix(h, uint8_t(c));
        for (const Nature n : d.Args) h = Mix(h, uint64_t(n));
    }
    return p.RequiredMath ? Mix(h, p.RequiredMath) : h;
}

} // namespace faustlens
