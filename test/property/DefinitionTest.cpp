// Check that names lead to the definitions that evaluation uses, for every name in the corpus,
// and that evaluation recorded the scope inside every stage that opens.
#include "query/Definition.h"
#include "eval/Expand.h"
#include "property/Corpus.h"
#include "syntax/Edit.h"
#include "syntax/Parser.h"

#include "doctest.h"

#include <algorithm>
#include <cctype>
#include <format>
#include <optional>
#include <ranges>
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
            const bool unknown = why == "this is undefined";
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
    size_t Stages = 0, Names = 0, Undefined = 0, Members = 0, Imported = 0;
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
    // Return whether a name under the expression is undefined in the file, with `program` when it is set. A name bound by a pattern is not a use.
    const ParsedFile *program = nullptr;
    const auto expect = [&](RefId r, uint32_t base, std::vector<Span> &spans, const auto &self) -> bool {
        const Kind k = kind(r);
        const auto parts = f.Refs.Children(r);
        bool found = false;
        for (const RefId part : k == Kind::Clause || k == Kind::Rule || k == Kind::Lambda ? parts.last(1) : parts) found |= self(part, base, spans, self);
        if (found || (k != Kind::Ident && k != Kind::NegIdent && k != Kind::Access)) return found;
        ++out.Names;
        const auto definition = DefinitionOf(s, Place{&f, r}, program);
        if (definition || std::string_view(definition.error()) != "this is undefined") return false;
        spans.push_back({f.Refs.Refs[r].SpanBegin - base, f.Refs.Refs[r].SpanEnd - base});
        return true;
    };
    const auto same = [](Span a, Span b) { return a.Begin == b.Begin && a.End == b.End; };
    // The whole file leaves undefined what its root has undefined under it.
    std::vector<Span> all;
    expect(f.Refs.Root(), 0, all, expect);
    if (!std::ranges::equal(UndefinedIn(s, f), all, same))
        out.Failure = std::format("{}: the file does not have the {} undefined names that are under its root", file.Relative, all.size());
    // A program that imports the file and defines the first of those names leaves the others undefined in it.
    const auto letter = [](unsigned char c) { return std::isalnum(c) || c == '_'; };
    const auto word = std::ranges::find_if(all, [&](Span at) { return std::ranges::all_of(f.Text.substr(at.Begin, at.End - at.Begin), letter); });
    if (word != all.end()) {
        const std::string name = f.Text.substr(word->Begin, word->End - word->Begin), reads = file.Path.string() + ".reads.dsp";
        s.SetBuffer(reads, std::format("import(\"{}\");\n{} = 1;\n", file.Path.string(), name));
        program = &s.TermsOf(reads);
        std::vector<Span> others;
        expect(f.Refs.Root(), 0, others, expect);
        if (others.size() >= all.size() || !std::ranges::equal(UndefinedIn(s, f, program), others, same))
            out.Failure =
                std::format("{}: read by a program that defines `{}`, the file does not have the {} other undefined names", file.Relative, name, others.size());
        program = nullptr;
        ++out.Imported;
    }
    out.Names = 0;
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
        if (!std::ranges::equal(found, expected, same))
            out.Failure = std::format("{} at {}: {} undefined names where the file has {}", file.Relative, t.SpanBegin, found.size(), expected.size());
        if (out.Stages % 8 != 0) continue;

        // At each eighth place: a prefix leaves the names and the members that begin with it, and a member is one of what its qualifier names there.
        const Place at{&f, r};
        const auto fail = [&](std::string_view what, std::string_view of) {
            out.Failure = std::format("{} at {}: {} `{}`", file.Relative, t.SpanBegin, what, of);
        };
        const std::vector<std::string> names = NamesAt(s, at), members = MembersAt(s, at);
        // The first letters of a name, without the parameters that follow a short one.
        const auto letters = [](std::string_view head) { return head.substr(0, std::min<size_t>(2, head.find_first_of("( "))); };
        const std::string_view start = letters(names[names.size() / 2]);
        if (!std::ranges::equal(NamesAt(s, at, {}, start), names | std::views::filter([&](std::string_view head) { return head.starts_with(start); })))
            fail("the names in scope do not keep those that begin with", start);
        for (size_t i = 0; i < members.size(); i += std::max<size_t>(1, members.size() / 4)) {
            const std::string_view written = members[i], qualifier = written.substr(0, written.find('.')), member = written.substr(qualifier.size() + 1);
            const std::string_view prefix = letters(member);
            const auto begins = [&](std::string_view w) { return w.substr(w.find('.') + 1).starts_with(prefix); };
            ++out.Members;
            if (!std::ranges::contains(NamesAt(s, at, qualifier), member)) fail("its qualifier does not name the member", written);
            if (!std::ranges::equal(MembersAt(s, at, prefix), members | std::views::filter(begins)))
                fail("the members do not keep those that begin with", prefix);
        }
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
        total.Members += r.Members;
        total.Imported += r.Imported;
    }
    MESSAGE(
        total.Stages, " expressions, ", total.Names, " names, ", total.Undefined, " undefined, ", total.Members, " members, ", total.Imported, " files imported"
    );
    CHECK(total.Imported > 15);
    CHECK(total.Stages == 31100);
    CHECK(total.Undefined == 1601);
    CHECK(total.Members > 5000);
}

namespace {

struct Cut {
    size_t Same = 0, Local = 0;
    std::string Failure;
};

// Cut a file after sampled identifiers, as when it is typed up to there, and compare what each one names in the cut text and in the whole text.
Cut CutShort(const CorpusFile &file) {
    Cut out;
    Session s, cut;
    for (Session *each : {&s, &cut}) each->AddSearchPath(file.Path.parent_path());
    const std::string path = file.Path.string();
    s.SetBuffer(path, file.Text);
    const ParsedFile &f = s.TermsOf(path);
    if (!f.Ok()) return out;
    const auto kind_of = [](const Session &in, Place at) { return in.Terms.KindOf(at.Term()); };
    std::vector<RefId> names;
    for (RefId r = 0; r < f.Refs.Refs.size(); ++r)
        if (const Kind kind = kind_of(s, {&f, r}); kind == Kind::Ident || kind == Kind::NegIdent || kind == Kind::Access) names.push_back(r);
    const auto statements = f.Refs.Children(f.Refs.Root());
    // Return the statement of the file that a ref is in, by its position among them.
    const auto statement = [&](RefId r) { return std::ranges::upper_bound(statements, r) - statements.begin(); };
    // What a name stands for: where its definition is written, or why it has none.
    const auto say = [](const std::expected<Place, const char *> &found) {
        return found ? std::format("{} at {}", found->File->Path, found->Source().SpanBegin) : std::string(found.error());
    };
    const std::string nothing = "this is undefined", unparsed = "its definition does not parse";
    const size_t stride = std::max<size_t>(1, names.size() / 24);
    for (size_t i = 0; i < names.size() && out.Failure.empty(); i += stride) {
        const Place whole{&f, names[i]};
        const TermRef &t = whole.Source();
        const auto fail = [&](const std::string &why) { out.Failure = std::format("{} cut at {}: {}", file.Relative, t.SpanEnd, why); };
        cut.SetBuffer(path, file.Text.substr(0, t.SpanEnd));
        const Place at = AtCursor(cut.TermsOf(path), t.SpanEnd);
        if (!at || at.Source().SpanBegin != t.SpanBegin || at.Source().SpanEnd != t.SpanEnd || kind_of(cut, at) != kind_of(s, whole))
            return fail("the cursor is at another expression"), out;
        if (UsesNames(cut.Terms, at) != UsesNames(s.Terms, whole)) return fail("a parameter and a use of a name are taken for each other"), out;
        if (!UsesNames(s.Terms, whole)) continue;
        const auto before = DefinitionOf(s, whole);
        const std::string now = say(DefinitionOf(cut, at));
        // A name that is in scope is listed. A member is listed after its qualifier.
        const std::string_view name = s.Terms.Lexeme(t.ValueId);
        if (kind_of(s, whole) != Kind::Access && now != nothing && !now.starts_with("unknown, because a file") &&
            !std::ranges::contains(NamesAt(cut, at), name, [](std::string_view head) { return head.substr(0, head.find_first_of("( \t")); }))
            fail(std::format("`{}` is in scope and is not listed", name));
        // What a member is of can be defined after the cut: then its first name is not defined in the cut text.
        Place owner = at;
        while (kind_of(cut, owner) == Kind::Access) owner = owner.Child(0);
        const bool later = owner != at && say(DefinitionOf(cut, owner)) == nothing;
        const auto imports = [&](RefId r) { return kind_of(s, {&f, r}) == Kind::Import && f.Refs.Refs[r].SpanBegin >= t.SpanEnd; };
        // What the cut text answers, where what is written before the cut tells: a name is bound or defined there, or no later text can define it.
        std::optional<std::string> expected;
        if (!before) {
            const std::string refusal = before.error();
            if (refusal.starts_with("this is a parameter") || refusal.starts_with("this is an iteration index") || refusal == nothing) expected = refusal;
        } else if (later) {
        } else if (before->File != &f) {
            // An import after the cut can supply it.
            if (std::ranges::none_of(statements, imports)) expected = say(before);
        } else if (statement(before->Ref) < statement(whole.Ref)) {
            expected = say(before);
        } else if (f.Refs.Refs[f.Refs.PathTo(before->Ref).rbegin()[1]].SpanEnd <= t.SpanBegin) {
            // A definition in the statement that is cut, written before the cut, is in scope there, and is not one to open.
            expected = unparsed;
            ++out.Local;
        }
        if (!expected) continue;
        ++out.Same;
        if (now != *expected) fail(std::format("`{}` is `{}` in the whole text, and `{}` in the cut text", name, *expected, now));
    }
    return out;
}

} // namespace

TEST_CASE("a name in text that is cut after it names what it names in the whole text, when that is written before the cut") {
    Cut total;
    for (const Cut &c : MapEach<Cut>(WholeCorpus(), CutShort)) {
        if (!c.Failure.empty()) FAIL_CHECK(c.Failure);
        total.Same += c.Same, total.Local += c.Local;
    }
    MESSAGE(total.Same, " compared, ", total.Local, " of them defined before the cut in the statement that is cut");
    CHECK(total.Same > 5000);
    CHECK(total.Local > 100);
}
