#include "eval/Expand.h"

#include "eval/Eval.h"
#include "eval/Lift.h"
#include "query/Snapshot.h"

#include <algorithm>
#include <expected>
#include <unordered_set>
#include <vector>

namespace faustlens {
namespace {

std::expected<EnvId, const char *> ContextAt(Evaluator &e, const FileView &f, RefId at) {
    if (at >= f.Refs.Refs.size()) return std::unexpected("nothing is selected");
    if (e.Session.TermsOf(f.Path).Text != f.Text) return std::unexpected("the source changed; wait for the current diagram");
    EditContext refs{e.Terms, f.Refs};
    std::vector<RefId> ancestors;
    for (RefId r{at}; r != NoRef; r = refs.Parent(r)) ancestors.push_back(r);
    std::ranges::reverse(ancestors);
    EnvId env{e.Layer(f.Path).value_or(NilEnv)};
    for (size_t i{0}; i + 1 < ancestors.size(); ++i) {
        const RefId r{ancestors[i]}, child{ancestors[i + 1]};
        const ValueId v{refs.ValueOf(r)};
        const auto children{f.Refs.Children(r)};
        switch (e.Terms.KindOf(v)) {
            case Kind::Definition:
                if (children.size() != 1) return std::unexpected("select a call to choose a pattern clause");
                break;
            case Kind::Clause:
            case Kind::Lambda: {
                if (child != children.back()) return std::unexpected("select the function body or a call");
                std::vector<ValueId> params;
                for (size_t k{0}; k + 1 < children.size(); ++k) {
                    const ValueId param{refs.ValueOf(children[k])};
                    const Kind kind{e.Terms.KindOf(param)};
                    if (kind != Kind::Ident && kind != Kind::Str) return std::unexpected("select a call to supply the pattern arguments");
                    const ValueId name{e.Terms.MakeLeaf(Kind::Str, e.Terms.Get(param).Payload)};
                    if (std::ranges::contains(params, name)) return std::unexpected("select a call to supply the pattern arguments");
                    params.push_back(name);
                }
                ValueId lambda{e.NestLambda(params, refs.ValueOf(child))};
                for (size_t k{0}; k < params.size(); ++k) {
                    env = e.SymbolicEnvironment(lambda, env);
                    lambda = e.Terms.Child(lambda, 1);
                }
                break;
            }
            case Kind::With:
            case Kind::Environment: {
                const auto defs{e.Terms.Children(v).subspan(e.Terms.KindOf(v) == Kind::With)};
                env = e.Envs.Push(env, e.BindingsFromDefs(defs, v, BindKind::Definition, NilEnv));
                break;
            }
            case Kind::Iterate:
                if (child == children.back()) return std::unexpected("select the iteration to include all its instances");
                break;
            case Kind::LetRec: return std::unexpected("select the recursive expression to preserve its bindings");
            case Kind::Rule: return std::unexpected("select a call to supply the pattern arguments");
            default: break;
        }
    }
    return env;
}

std::vector<SlotName> VisibleSlots(const Evaluator &e, EnvId env) {
    std::unordered_set<StrId> names;
    std::vector<SlotName> slots;
    for (EnvId at{env}; at != NilEnv; at = e.Envs.Parent(at))
        for (const Binding &b : e.Envs.Bindings(at)) {
            if (!names.insert(b.Name).second || b.Kind != BindKind::Value || e.Boxes.KindOf(b.Id) != BoxKind::Slot) continue;
            slots.push_back({e.Boxes.Get(b.Id).Aux, b.Name});
        }
    return slots;
}

} // namespace

Edit Expand(Session &session, const FileView &f, RefId at) {
    Evaluator e{session, f.Path};
    const auto context{ContextAt(e, f, at)};
    if (!context) return {NoRef, NoTerm, context.error()};
    const ValueId value{f.Refs.Refs[at].ValueId};
    if (!IsExpression(e.Terms.KindOf(value))) return {NoRef, NoTerm, "select an expression"};
    const BoxId box{e.ToSymbolic(e.Eval(value, *context))};
    const Lifted lifted{Lift(e.Terms, e.Boxes, box, VisibleSlots(e, *context))};
    return lifted ? Edit{at, lifted.Term} : Edit{NoRef, NoTerm, lifted.Declined};
}

} // namespace faustlens
