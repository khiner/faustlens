#include "eval/Expand.h"

#include "eval/Lift.h"

#include <algorithm>
#include <expected>
#include <unordered_set>
#include <vector>

namespace faustlens {

std::expected<ScopeId, const char *> ContextAt(Evaluator &e, const ParsedFile &f, RefId at) {
    if (at >= f.Refs.Refs.size()) return std::unexpected("nothing is selected");
    const auto ancestors{f.Refs.PathTo(at)};
    ScopeId scope{e.Layer(f.Path).value_or(NoScope)};
    for (size_t i{0}; i + 1 < ancestors.size(); ++i) {
        const RefId r{ancestors[i]}, child{ancestors[i + 1]};
        const ValueId v{f.Refs.Refs[r].ValueId};
        const auto children{f.Refs.Children(r)};
        switch (e.Terms.KindOf(v)) {
            case Kind::Definition:
                if (children.size() != 1) return std::unexpected("select a call to choose a pattern clause");
                break;
            case Kind::Clause:
            case Kind::Lambda: {
                if (child != children.back()) return std::unexpected("select the function body or a call");
                const auto params{ParamsOf(e.Terms, v)};
                if (!params) return std::unexpected("select a call to supply the pattern arguments");
                ValueId lambda{e.NestLambda(*params, f.Refs.Refs[child].ValueId)};
                for (size_t k{0}; k < params->size(); ++k) {
                    scope = e.SymbolicScope(lambda, scope);
                    lambda = e.Terms.Child(lambda, 1);
                }
                break;
            }
            case Kind::With: scope = e.WithScope(v, scope); break;
            case Kind::Environment: scope = e.EnvironmentLayer(v, scope); break;
            case Kind::Iterate:
                if (child == children.back()) return std::unexpected("select the iteration to include all its instances");
                break;
            case Kind::LetRec: return std::unexpected("select the recursive expression to preserve its bindings");
            case Kind::Rule: return std::unexpected("select a call to supply the pattern arguments");
            default: break;
        }
    }
    return scope;
}

namespace {

std::vector<SlotName> VisibleSlots(const Evaluator &e, ScopeId scope) {
    std::unordered_set<StrId> names;
    std::vector<SlotName> slots;
    for (ScopeId at{scope}; at != NoScope; at = e.Scopes.Parent(at))
        for (const Binding &b : e.Scopes.Bindings(at)) {
            const Evaluator::Result value{b.Id};
            if (!names.insert(b.Name).second || b.Kind != BindKind::Value || value.IsFunction() || e.Circuits.KindOf(b.Id) != CircuitKind::Slot) continue;
            slots.push_back({e.Circuits.Get(b.Id).Aux, b.Name});
        }
    return slots;
}

} // namespace

Edit Expand(Session &session, const std::string &path, RefId at) {
    const ParsedFile &f{session.TermsOf(path)};
    Evaluator e{session, path};
    const auto context{ContextAt(e, f, at)};
    if (!context) return {NoRef, NoTerm, context.error()};
    const ValueId value{f.Refs.Refs[at].ValueId};
    if (!IsExpression(e.Terms.KindOf(value))) return {NoRef, NoTerm, "select an expression"};
    const CircuitId circuit{e.Finish(e.Eval(value, *context))};
    if (circuit == NoCircuit) return {NoRef, NoTerm, "the program does not compile here"};
    const Lifted lifted{Lift(e.Terms, e.Circuits, circuit, VisibleSlots(e, *context))};
    return lifted ? Edit{at, lifted.Term} : Edit{NoRef, NoTerm, lifted.Declined};
}

} // namespace faustlens
