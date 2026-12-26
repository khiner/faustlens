#include "eval/Expand.h"

#include "eval/Lift.h"

#include <algorithm>
#include <expected>
#include <unordered_set>
#include <vector>

namespace faustlens {

std::expected<EnvId, const char *> ContextAt(Evaluator &e, const ParsedFile &f, RefId at) {
    if (at >= f.Refs.Refs.size()) return std::unexpected("nothing is selected");
    const auto ancestors{f.Refs.PathTo(at)};
    EnvId env{e.Layer(f.Path).value_or(NilEnv)};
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
                std::vector<ValueId> params;
                for (size_t k{0}; k + 1 < children.size(); ++k) {
                    const ValueId param{f.Refs.Refs[children[k]].ValueId};
                    const Kind kind{e.Terms.KindOf(param)};
                    if (kind != Kind::Ident && kind != Kind::Str) return std::unexpected("select a call to supply the pattern arguments");
                    const ValueId name{e.Terms.MakeLeaf(Kind::Str, e.Terms.Get(param).Payload)};
                    if (std::ranges::contains(params, name)) return std::unexpected("select a call to supply the pattern arguments");
                    params.push_back(name);
                }
                ValueId lambda{e.NestLambda(params, f.Refs.Refs[child].ValueId)};
                for (size_t k{0}; k < params.size(); ++k) {
                    env = e.SymbolicEnvironment(lambda, env);
                    lambda = e.Terms.Child(lambda, 1);
                }
                break;
            }
            case Kind::With: {
                const auto kids{e.TermKids(v)};
                env = e.Envs.Push(env, e.BindingsFromDefs(std::span{kids}.subspan(1), v, BindKind::Definition, NilEnv));
                break;
            }
            case Kind::Environment: env = e.EnvironmentLayer(v, env); break;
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

namespace {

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

Edit Expand(Session &session, const std::string &path, RefId at) {
    const ParsedFile &f{session.TermsOf(path)};
    Evaluator e{session, path};
    const auto context{ContextAt(e, f, at)};
    if (!context) return {NoRef, NoTerm, context.error()};
    const ValueId value{f.Refs.Refs[at].ValueId};
    if (!IsExpression(e.Terms.KindOf(value))) return {NoRef, NoTerm, "select an expression"};
    const BoxId box{e.ToSymbolic(e.Eval(value, *context))};
    const Lifted lifted{Lift(e.Terms, e.Boxes, box, VisibleSlots(e, *context))};
    return lifted ? Edit{at, lifted.Term} : Edit{NoRef, NoTerm, lifted.Declined};
}

} // namespace faustlens
