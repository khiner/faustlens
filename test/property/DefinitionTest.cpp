// Check that names lead to the definitions that evaluation uses, for every name in the corpus.
#include "query/Definition.h"
#include "eval/Expand.h"
#include "property/Corpus.h"

#include "doctest.h"

#include <format>
#include <optional>
#include <string>
#include <vector>

using namespace faustlens;
using namespace faustlens::test;

namespace {

struct Counts {
    size_t Defined = 0, Bound = 0, Refused = 0, Evaluated = 0, Outside = 0;
    std::string Failure;
};

const Binding *Visible(const Evaluator &e, EnvId env, StrId name) {
    for (; env != NilEnv; env = e.Envs.Parent(env))
        if (const Binding *b = e.Envs.LookupLocal(env, name)) return b;
    return nullptr;
}

Counts Compare(const CorpusFile &file) {
    Counts out;
    Session s;
    s.AddSearchPath(file.Path.parent_path());
    s.SetBuffer(file.Path.string(), file.Text);
    const ParsedFile &f = s.TermsOf(file.Path.string());
    if (!f.Ok()) return out;
    Evaluator e{s, f.Path};
    for (RefId r = 0; r < f.Refs.Refs.size(); ++r) {
        const ValueId v = f.Refs.Refs[r].ValueId;
        const Kind kind = s.Terms.KindOf(v);
        if (kind != Kind::Ident && kind != Kind::NegIdent && kind != Kind::Access) continue;
        auto env = ContextAt(e, f, r);
        if (!env) {
            ++out.Outside;
            continue;
        }
        if (kind == Kind::Access) {
            const BoxId owner = e.Eval(s.Terms.Child(v, 0), *env);
            if (e.Boxes.KindOf(owner) != BoxKind::Closure) {
                ++out.Outside;
                continue;
            }
            env = e.Boxes.Get(owner).Aux;
        }
        const StrId name = s.Terms.Get(v).Payload;
        const Binding *binding = Visible(e, *env, name);
        const auto found = DefinitionOf(s, Place{&f, r});
        const auto fail = [&](const std::string &why) {
            out.Failure = std::format("{} at {}: {} {}", file.Relative, f.Refs.Refs[r].SpanBegin, s.Terms.Str(name), why);
        };
        if (!found) {
            const std::string_view why = found.error();
            const bool unknown = why == "nothing defines this name";
            if (binding != nullptr && why == "only evaluation can tell what this names") ++out.Evaluated;
            else if (unknown != (binding == nullptr)) fail(std::format("is refused because {}", why));
            else if (
                binding != nullptr && binding->Kind != BindKind::Value && s.Terms.KindOf(binding->Id) != Kind::Case && why != "this is defined more than once"
            )
                fail(std::format("has a definition, but {}", why));
            else ++(binding != nullptr && binding->Kind == BindKind::Value ? out.Bound : out.Refused);
        } else if (binding == nullptr || (binding->Kind != BindKind::Definition && binding->Kind != BindKind::Closure)) {
            fail("is not a definition in evaluation");
        } else {
            // Evaluation nests one function per parameter around the body.
            ValueId body = binding->Id;
            while (s.Terms.KindOf(body) == Kind::Lambda) body = s.Terms.Children(body).back();
            if (body == found->Term()) ++out.Defined;
            else fail("leads to a different definition");
        }
        if (!out.Failure.empty()) break;
    }
    return out;
}

} // namespace

TEST_CASE("a name leads to the definition that evaluation uses") {
    Counts total;
    for (const Counts &c : MapEach<Counts>(WholeCorpus(), Compare)) {
        if (!c.Failure.empty()) FAIL_CHECK(c.Failure);
        total.Defined += c.Defined;
        total.Bound += c.Bound;
        total.Refused += c.Refused;
        total.Evaluated += c.Evaluated;
        total.Outside += c.Outside;
    }
    MESSAGE(total.Defined, " definitions, ", total.Bound, " parameters, ", total.Refused, " refused, ", total.Outside, " without a context");
    CHECK(total.Defined > 38000);
    CHECK(total.Bound > 200000);
    CHECK(total.Evaluated == 1); // a member of an environment passed to a function
}
