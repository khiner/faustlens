#include "circuit/Label.h"
#include "eval/Eval.h"

#include <algorithm>
#include <format>
#include <ranges>
#include <span>
#include <string>

namespace faustlens {
namespace {

// Return the names on a label's path, innermost first, without metadata or empty names.
std::vector<std::string> LabelPath(std::string_view label) {
    std::vector<PathSeg> path;
    Follow(path, label);
    std::vector<std::string> names;
    for (const PathSeg &seg : path | std::views::reverse)
        if (std::string name = LabelOnly(seg.Name); !name.empty()) names.push_back(std::move(name));
    return names;
}

// Return the names in a modulation target, innermost first.
std::vector<std::string> TargetToPath(std::string_view target) {
    std::vector<std::string> path;
    for (const auto name : std::views::split(target, '/'))
        if (!name.empty()) path.emplace_back(std::string_view(name));
    std::ranges::reverse(path);
    return path;
}

// Match partial paths as ordered subsequences.
bool PathMatchesLabel(std::span<const std::string> path, std::span<const std::string> label) {
    size_t j = 0;
    for (const std::string &s : path) {
        while (j < label.size() && label[j] != s) ++j;
        if (j == label.size()) return false;
        ++j;
    }
    return true;
}

} // namespace

Evaluator::Result Evaluator::Apply(Result fun, std::span<const Result> args) {
    if (args.empty()) return fun;
    if (!fun || std::ranges::contains(args, Result())) return {};

    if (fun.IsFunction()) {
        const Node f = Functions.Get(fun.Function());
        switch (FunctionKind(f.Kind)) {
            case FunctionKind::Lambda: {
                const Result arg = Reduce(args[0]);
                if (!arg) return {};
                const std::vector<ValueId> kids = TermKids(f.Payload);
                const ScopeId inside = Scopes.PushValue(f.Aux, Terms.Get(kids[0]).Payload, arg.Id);
                if (Terms.KindOf(kids[1]) != Kind::Lambda) Enter(KeyNow, inside);
                return Apply(Eval(kids[1], inside), args.subspan(1));
            }
            case FunctionKind::Component: {
                const Result process = Eval(f.Payload, f.Aux);
                Enter(KeyNow, InsideOf(Key(f.Payload, f.Aux)));
                return Apply(process, args);
            }
            case FunctionKind::Environment: return Fail(Code::EvalNotApplicable, "an environment is not a function");
            case FunctionKind::Case: return Apply(ApplyCase(fun.Function(), args[0]), args.subspan(1));
            case FunctionKind::Variable:
            case FunctionKind::Operator: break;
        }
    }

    // Apply a circuit F as `(a, b, ...) : F`, padding unused inputs with wires.
    std::vector<Result> list(args.begin(), args.end());
    if (const CircuitId circuit = Finish(fun); circuit != NoCircuit) {
        const int32_t ins = Circuits.ArityOf(circuit).Ins;
        int32_t outs = 0;
        for (const Result a : args) {
            const CircuitId c = Finish(a);
            outs += c == NoCircuit ? 1 : Circuits.ArityOf(c).Outs;
        }
        if (outs > ins) return Fail(Code::EvalArityMismatch, std::format("{} arguments against {}", outs, ins));
        const bool right = outs == 1 && !fun.IsFunction() && Circuits.KindOf(circuit) == CircuitKind::Prim && TakesSecond(Prim(Circuits.Get(circuit).Payload));
        list.insert(right ? list.begin() : list.end(), size_t(ins - outs), Circuits.MakeLeaf(CircuitKind::Wire));
    }
    Result all = list.back();
    for (size_t i = list.size() - 1; i-- > 0;) all = Compose(CircuitKind::Par, list[i], all);
    return Compose(CircuitKind::Seq, all, fun);
}

Evaluator::Operation Evaluator::OperationOf(Result r) const {
    const auto operation = [](CircuitKind kind, std::span<const uint32_t> children) {
        return IsComposition(kind) || kind == CircuitKind::Route ? Operation{kind, {children.begin(), children.end()}} : Operation();
    };
    if (!r) return {};
    if (!r.IsFunction()) return operation(Circuits.KindOf(r.Id), Circuits.Children(r.Id));
    const FunctionId f = r.Function();
    return Functions.KindOf(f) == FunctionKind::Operator ? operation(CircuitKind(Functions.Get(f).Form), Functions.Children(f)) : Operation();
}

Evaluator::Result Evaluator::Simplify(Result r) {
    r = Reduce(r);
    const Operation whole = OperationOf(r);
    if (whole.Kind == CircuitKind::Count_) return r;
    std::vector<Result> operands;
    for (const Result part : whole.Operands) operands.push_back(Simplify(part));
    return Join(whole.Kind, operands);
}

bool Evaluator::Matches(Result pattern, Result arg, ScopeId &scope) {
    // A finished pattern binds nothing, and equal circuits have one id.
    if (!pattern.IsFunction()) return pattern == arg;
    const Node f = Functions.Get(pattern.Function());
    if (FunctionKind(f.Kind) == FunctionKind::Variable) {
        if (const Binding *b = Scopes.LookupMatched(scope, f.Payload)) return b->Id == arg.Id;
        scope = Scopes.PushValue(scope, f.Payload, arg.Id);
        return true;
    }
    const Operation p = OperationOf(pattern), a = OperationOf(arg);
    if (p.Kind == CircuitKind::Count_) return pattern == arg;
    return p.Kind == a.Kind && std::ranges::equal(p.Operands, a.Operands, [&](Result x, Result y) { return Matches(x, y, scope); });
}

Evaluator::Result Evaluator::ApplyCase(FunctionId f, Result arg) {
    const uint32_t index = Functions.Get(f).Payload;
    const Rules &rules = Cases[index];
    std::vector<uint32_t> args(Functions.Children(f).begin(), Functions.Children(f).end());
    const size_t at = args.size();

    // The rules that accept the arguments so far, with the names that each binds.
    std::vector<std::pair<uint32_t, ScopeId>> live;
    for (uint32_t r = 0; r < rules.Patterns.size(); ++r) {
        const std::vector<Result> &patterns = rules.Patterns[r];
        ScopeId scope = rules.Scope;
        if (at >= patterns.size()) continue;
        if (std::ranges::equal(std::span(patterns).first(at), args, [&](Result p, uint32_t a) { return Matches(p, a, scope); })) live.emplace_back(r, scope);
    }
    // A numeric pattern requires a concrete value.
    if (std::ranges::any_of(live, [&](const auto &l) { return IsNumber(rules.Patterns[l.first][at]); })) arg = Simplify(arg);
    std::erase_if(live, [&](auto &l) { return !Matches(rules.Patterns[l.first][at], arg, l.second); });
    if (live.empty()) return Fail(Code::EvalNoMatchingRule);

    if (at + 1 == rules.Patterns[0].size()) {
        const auto [rule, scope] = live.front();
        return Eval(Terms.Children(Terms.Child(rules.Term, rule)).back(), scope);
    }
    args.push_back(arg.Id);
    return MakeFunction(FunctionKind::Case, index, 0, args);
}

CircuitId Evaluator::Finish(Result r) {
    if (!r.IsFunction()) return r.Id;
    const FunctionId id = r.Function();
    if (const CircuitId *known = Finished.Find(id)) return *known;
    const About about(SubjectNow, Functions.Sources[id]);
    const Node f = Functions.Get(id);

    // Apply a function to a slot.
    const auto symbolic = [&](CircuitId slot, Result body) -> Result {
        const CircuitId c = Finish(body);
        return c == NoCircuit ? Result() : Circuits.Make(CircuitKind::Symbolic, {slot, c});
    };
    Result out;
    switch (FunctionKind(f.Kind)) {
        case FunctionKind::Lambda: {
            const std::vector<ValueId> kids = TermKids(f.Payload);
            const ScopeId inner = SymbolicScope(f.Payload, f.Aux);
            const CircuitId slot = Scopes.LookupLocal(inner, Terms.Get(kids[0]).Payload)->Id;
            out = symbolic(slot, Eval(kids[1], inner));
            break;
        }
        case FunctionKind::Component: out = Finish(Eval(f.Payload, f.Aux)); break;
        case FunctionKind::Environment: out = NoChannels(); break;
        case FunctionKind::Case: {
            const CircuitId slot = Circuits.NewSlot("PM");
            out = symbolic(slot, ApplyCase(id, slot));
            break;
        }
        case FunctionKind::Variable: break;
        case FunctionKind::Operator: {
            const std::vector<uint32_t> operands(Functions.Children(id).begin(), Functions.Children(id).end());
            std::vector<Result> finished;
            for (const uint32_t o : operands) finished.push_back(Finish(o));
            out = Join(CircuitKind(f.Form), finished, f.Payload, uint8_t(f.Aux));
            break;
        }
    }
    return Finished[id] = out.Id;
}

ScopeId Evaluator::SymbolicScope(ValueId lambda, ScopeId scope) {
    const uint64_t key = Key(lambda, scope);
    if (const ScopeId *known = SymbolicScopes.Find(key)) return *known;
    const StrId name = Terms.Get(Terms.Child(lambda, 0)).Payload;
    return SymbolicScopes[key] = Scopes.PushValue(scope, name, Circuits.NewSlot(Terms.Str(name)));
}

CircuitId Evaluator::NoChannels() {
    const CircuitId zero = Circuits.MakeInt(0);
    return Circuits.Make(CircuitKind::Route, {zero, zero, Circuits.Make(CircuitKind::Par, {zero, zero})});
}

Evaluator::Result Evaluator::Iterate(IterKind kind, StrId var, int32_t n, ValueId body, ScopeId scope, bool pattern) {
    const auto at = [&](int32_t i) {
        const ScopeId inner = Scopes.PushValue(scope, var, Circuits.MakeInt(i));
        if (i == 0) Enter(KeyNow, inner);
        return pattern ? EvalInPattern(body, inner) : Eval(body, inner);
    };

    if (n == 0) {
        if (kind != IterKind::Seq) return NoChannels();
        const CircuitId first = Finish(at(0));
        if (first == NoCircuit) return pattern ? Fail(Code::EvalInvalidPattern, "the channels of a pattern variable") : Result();
        const Arity a = Circuits.ArityOf(first);
        if (a.Ins != a.Outs) return Fail(Code::EvalArityMismatch, "seq's body must have as many inputs as outputs");
        if (a.Outs == 0) return NoChannels();
        const CircuitId wire = Circuits.MakeLeaf(CircuitKind::Wire);
        CircuitId bus = wire;
        for (int32_t j = 1; j < a.Outs; ++j) bus = Circuits.Make(CircuitKind::Par, {bus, wire});
        return bus;
    }

    if (kind == IterKind::Sum || kind == IterKind::Prod) {
        const CircuitId op = Circuits.MakePrim(kind == IterKind::Sum ? Prim::Add : Prim::Mul);
        Result out = at(0); // Preserve the sum chain.
        for (int32_t i = 1; i < n; ++i) out = Compose(CircuitKind::Seq, Compose(CircuitKind::Par, out, at(i)), op, /*fold=*/false);
        return out;
    }
    const CircuitKind k = kind == IterKind::Par ? CircuitKind::Par : CircuitKind::Seq;
    Result out = at(n - 1);
    for (int32_t i = n - 2; i >= 0; --i) out = Compose(k, at(i), out, /*fold=*/false);
    return out;
}

Evaluator::Result Evaluator::Modulate(ValueId modulator, ValueId body, ScopeId scope) {
    const std::string label(Circuits.Str(EvalLabel(Terms.Get(modulator).Payload, scope)));

    // An omitted modulation circuit defaults to the two-input `*`.
    const std::vector<ValueId> entries = TermKids(modulator);
    const CircuitId circuit = entries.empty() ? Circuits.MakePrim(Prim::Mul) : Finish(Eval(entries[0], scope));
    if (circuit == NoCircuit) return {};
    const Arity a = Circuits.ArityOf(circuit);
    if (a.Ins > 2 || a.Outs != 1) return Fail(Code::EvalBadModulationCircuit, "a modulation circuit takes at most 2 inputs and produces exactly 1 output");

    const CircuitId slot = a.Ins == 2 ? Circuits.NewSlot(label) : NoCircuit;
    const CircuitId evaluated = Finish(Eval(body, scope));
    if (evaluated == NoCircuit) return {};

    bool matched = false;
    const CircuitId rewritten = Implant(evaluated, TargetToPath(label), slot, circuit, matched);
    if (!matched) Raise(Code::EvalNoModulationTarget, label, Severity::Warning);
    // Bind the additional input of a two-input circuit during propagation.
    return slot == NoCircuit || rewritten == NoCircuit ? rewritten : Circuits.Make(CircuitKind::Symbolic, {slot, rewritten});
}

CircuitId Evaluator::Implant(CircuitId c, std::span<const std::string> path, CircuitId slot, CircuitId circuit, bool &matched) {
    const Node n = Circuits.Get(c);
    const CircuitKind kind = Circuits.KindOf(c);
    if (kind >= CircuitKind::Button && kind <= CircuitKind::Bargraph) {
        if (!PathMatchesLabel(path, LabelPath(Circuits.Str(n.Payload)))) return c;
        matched = true;
        if (Circuits.ArityOf(circuit).Ins == 0) return circuit;
        return Compose(CircuitKind::Seq, slot == NoCircuit ? c : Compose(CircuitKind::Par, c, slot), circuit, /*fold=*/false).Id;
    }
    if (kind != CircuitKind::Group && kind != CircuitKind::Symbolic && !IsComposition(kind)) return c;

    if (kind == CircuitKind::Group)
        if (const auto group = LabelPath(Circuits.Str(n.Payload)); std::ranges::ends_with(path, group)) path = path.first(path.size() - group.size());
    std::vector<Result> operands;
    for (uint32_t i = 0; i < n.ChildCount; ++i) operands.push_back(Implant(Circuits.Child(c, i), path, slot, circuit, matched));
    return Join(kind, operands, n.Payload, n.Form).Id;
}

} // namespace faustlens
