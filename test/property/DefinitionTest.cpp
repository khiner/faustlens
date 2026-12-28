// Check that names lead to the definitions that evaluation uses, for every name in the corpus,
// and that evaluation recorded the scope inside every stage that opens.
#include "query/Definition.h"
#include "eval/Expand.h"
#include "property/Corpus.h"
#include "syntax/Edit.h"
#include "syntax/Parser.h"

#include "doctest.h"

#include <algorithm>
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

const Binding *Visible(const Evaluator &e, ScopeId scope, StrId name) {
    for (; scope != NoScope; scope = e.Scopes.Parent(scope))
        if (const Binding *b = e.Scopes.LookupLocal(scope, name)) return b;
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
        auto scope = ContextAt(e, f, r);
        if (!scope) {
            ++out.Outside;
            continue;
        }
        if (kind == Kind::Access) {
            const Evaluator::Result owner = e.Eval(s.Terms.Child(v, 0), *scope);
            if (!owner.IsFunction() || e.Functions.KindOf(owner.Function()) > FunctionKind::Environment) {
                ++out.Outside;
                continue;
            }
            scope = e.Functions.Get(owner.Function()).Aux;
        }
        const StrId name = s.Terms.Get(v).Payload;
        const Binding *binding = Visible(e, *scope, name);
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

namespace {

struct Opened {
    size_t Programs = 0, Stages = 0, Inside = 0;
    std::vector<std::string> Missing;
};

// Visit every stage of a program as an editor would, then what each opens to.
Opened Open(const CorpusFile &file) {
    Opened out;
    Session s;
    s.AddSearchPath(file.Path.parent_path());
    s.SetBuffer(file.Path.string(), file.Text);
    const std::string path = file.Path.string();
    const Evaluation e = Evaluate(s, path);
    const auto process = DefinitionOf(s, path, "process");
    if (e.Process == NoCircuit || !process) return out;
    ++out.Programs;

    // A stage that only names a function has the scope that the call around it reached.
    const auto visit = [&](Place at, ScopeId scope, const ScopeId *reached, int depth, const auto &self) -> void {
        const uint64_t key = Evaluation::Key(at.Term(), scope);
        const Kind kind = s.Terms.KindOf(at.Term());
        const ScopeId *inside = e.Inside.Find(key);
        if (IsComposition(kind) && at.File->Refs.Children(at.Ref).size() == 2) {
            for (size_t i = 0; i < 2; ++i) self(at.Child(i), scope, nullptr, depth, self);
            return;
        }
        ++out.Stages;
        const std::string_view text = std::string_view(at.File->Text).substr(at.Source().SpanBegin, at.Source().SpanEnd - at.Source().SpanBegin);
        const auto missing = [&](const char *what) { out.Missing.push_back(std::format("{}: no {} for {}", file.Relative, what, text.substr(0, 60))); };
        if (!e.Results.contains(key)) return missing("result");
        if (kind == Kind::With) return inside ? self(at.Child(0), *inside, reached, depth, self) : missing("scope");
        if (depth == 0) return;
        const auto parts = Inside(s, at);
        if (!parts) return;
        const bool enters = DefinitionOf(s, at) || kind == Kind::Iterate || kind == Kind::LetRec;
        if (const ScopeId *called = e.Reached.Find(key)) reached = called;
        if (!inside) inside = reached;
        if (enters && !inside) return missing("scope");
        out.Inside += enters;
        for (const Place &part : *parts) self(part, enters && part == parts->back() ? *inside : scope, enters ? reached : nullptr, depth - 1, self);
    };
    visit(*process, e.Root, nullptr, 3, visit);
    return out;
}

} // namespace

TEST_CASE("evaluation records the scope inside every stage, and the result of what is there") {
    Opened total;
    for (const Opened &o : MapEach<Opened>(WholeCorpus(), Open)) {
        for (const std::string &missing : o.Missing) FAIL_CHECK(missing);
        total.Programs += o.Programs;
        total.Stages += o.Stages;
        total.Inside += o.Inside;
    }
    MESSAGE(total.Programs, " programs, ", total.Stages, " stages, ", total.Inside, " opened");
    CHECK(total.Programs > 100);
    CHECK(total.Inside > 3000);
}

namespace {

struct Retyped {
    size_t Stages = 0, Names = 0, Undefined = 0;
    std::string Failure;
};

// Write sampled expressions again in their places, and compare the names that are undefined there with those that the file leaves undefined under them.
Retyped Retype(const CorpusFile &file) {
    Retyped out;
    Session s;
    s.AddSearchPath(file.Path.parent_path());
    s.SetBuffer(file.Path.string(), file.Text);
    const ParsedFile &f = s.TermsOf(file.Path.string());
    if (!f.Ok()) return out;
    const auto kind = [&](RefId r) { return s.Terms.KindOf(f.Refs.Refs[r].ValueId); };
    // Return whether a name under the expression is undefined in the file. What a pattern binds is no use of a name.
    const auto expect = [&](RefId r, uint32_t base, std::vector<Span> &spans, const auto &self) -> bool {
        const Kind k = kind(r);
        const auto parts = f.Refs.Children(r);
        bool found = false;
        for (const RefId part : k == Kind::Clause || k == Kind::Rule || k == Kind::Lambda ? parts.last(1) : parts) found |= self(part, base, spans, self);
        if (found || (k != Kind::Ident && k != Kind::NegIdent && k != Kind::Access)) return found;
        ++out.Names;
        const auto definition = DefinitionOf(s, Place{&f, r});
        if (definition || std::string_view(definition.error()) != "nothing defines this name") return false;
        spans.push_back({f.Refs.Refs[r].SpanBegin - base, f.Refs.Refs[r].SpanEnd - base});
        return true;
    };
    const size_t stride = std::max<size_t>(1, f.Refs.Refs.size() / 96);
    for (RefId r = 0; r < f.Refs.Refs.size() && out.Failure.empty(); r += stride) {
        const TermRef &t = f.Refs.Refs[r];
        const std::string_view text = std::string_view(f.Text).substr(t.SpanBegin, t.SpanEnd - t.SpanBegin);
        if (!IsExpression(kind(r)) || ParseExpression(s.Terms, text).Root != t.ValueId) continue;
        std::vector<Span> expected;
        expect(r, t.SpanBegin, expected, expect);
        const std::vector<Span> found = UndefinedIn(s, {&f, r}, text);
        ++out.Stages;
        out.Undefined += found.size();
        if (!std::ranges::equal(found, expected, [](Span a, Span b) { return a.Begin == b.Begin && a.End == b.End; }))
            out.Failure = std::format("{} at {}: {} undefined names where the file has {}", file.Relative, t.SpanBegin, found.size(), expected.size());
    }
    return out;
}

} // namespace

TEST_CASE("an expression written again in its place has the undefined names that the file has under it") {
    Retyped total;
    for (const Retyped &r : MapEach<Retyped>(WholeCorpus(), Retype)) {
        if (!r.Failure.empty()) FAIL_CHECK(r.Failure);
        total.Stages += r.Stages;
        total.Names += r.Names;
        total.Undefined += r.Undefined;
    }
    MESSAGE(total.Stages, " expressions, ", total.Names, " names, ", total.Undefined, " undefined");
    CHECK(total.Stages == 31100);
    CHECK(total.Undefined == 1601);
}
