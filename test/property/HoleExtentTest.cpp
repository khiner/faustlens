#include "property/Corpus.h"
#include "syntax/Parser.h"

#include "doctest.h"

#include <string>
#include <vector>

using namespace faustlens;
using namespace faustlens::test;

namespace {

// Check that every ref lies in its parent, after the sibling before it, and that only the Hole of an unreadable item holds text: its own.
void CheckRefs(const std::string &name, const std::string &src) {
    Terms terms;
    const ParseResult r = Parse(terms, src);
    bool holes = false;
    for (RefId i = 0; i < r.Refs.Refs.size(); ++i) {
        const TermRef &p = r.Refs.Refs[i];
        uint32_t at = p.OuterBegin;
        for (const RefId c : r.Refs.Children(i)) {
            const TermRef &kid = r.Refs.Refs[c];
            if (kid.OuterBegin < at || kid.OuterEnd < kid.OuterBegin || kid.OuterEnd > p.OuterEnd)
                FAIL_CHECK(name, ": ref ", c, " is outside ref ", i, " or before its sibling");
            at = kid.OuterEnd;
        }
        if (terms.KindOf(p.ValueId) != Kind::Hole) continue;
        holes = true;
        const auto form = HoleForm(terms.Get(p.ValueId).Form);
        const bool unread = form == HoleForm::Unreadable;
        if (terms.Lexeme(p.ValueId) != (unread ? std::string_view(src).substr(p.SpanBegin, p.SpanEnd - p.SpanBegin) : std::string_view()))
            FAIL_CHECK(name, ": the hole at ", p.SpanBegin, " does not hold its text, or holds text that its item gives");
        if (!unread && r.Refs.Children(i).size() != size_t(form == HoleForm::Incomplete))
            FAIL_CHECK(name, ": the hole at ", p.SpanBegin, " is incomplete and does not hold one item, or is a missing operand and holds something");
    }
    if (holes && r.Diags.empty()) FAIL_CHECK(name, ": a hole without a diagnostic");
}

} // namespace

TEST_CASE("the same bytes recovered in different frames intern apart") {
    // Recovery-hole children can differ for the same source lexeme.
    Terms terms;
    const ParseResult top = Parse(terms, "process = ?;");
    const ParseResult nested = Parse(terms, "process = x with { y = ?; };");
    REQUIRE(!top.Diags.empty());
    REQUIRE(!nested.Diags.empty());
    CHECK(top.Root != nested.Root);
}

TEST_CASE("refs nest in text that is cut short") {
    for (const std::string src : {
             "process = a : b : ;\nother = 1;",
             "bad = ?;\ngood = 1;",
             "process = x with { bad = ?; good = 1; };",
             "process = case { (0) => ?; (1) => 2; };",
             "process = a letrec { 'x = ?; };",
             "process = f(?, 2);",
             "process = (",
             "process =",
             "x = : b;",
             "process = a.;",
         })
        CheckRefs(src, src);

    // Each file cut at a half, a third and a quarter, and every twentieth small file cut after each of its tokens.
    size_t cuts = 0, files = 0;
    for (const CorpusFile &f : TestsCorpus()) {
        if (f.Text.size() < 32) continue;
        for (const size_t denom : {2u, 3u, 4u}) CheckRefs(f.Relative, f.Text.substr(0, f.Text.size() / denom)), ++cuts;
        if (f.Text.size() > 2000 || files++ % 20 != 0) continue;
        for (const Token &t : Lex(f.Text).Tokens) CheckRefs(f.Relative, f.Text.substr(0, t.End)), ++cuts;
    }
    MESSAGE("refs checked in ", cuts, " cut files");
    CHECK(cuts > 2000);
}

TEST_CASE("a recovery never runs past its enclosing frame's stop token") {
    Terms terms;
    const std::string src = "process = x with { bad ? ; };\nafter = 1;";
    const ParseResult r = Parse(terms, src);
    REQUIRE(!r.Diags.empty());
    for (const TermRef &ref : r.Refs.Refs) {
        if (terms.KindOf(ref.ValueId) != Kind::Hole) continue;
        CHECK(ref.SpanEnd <= src.find('}'));
    }
    bool has_after = false;
    for (const ValueId stmt : terms.Children(r.Root)) has_after |= terms.KindOf(stmt) == Kind::Definition && terms.Lexeme(stmt) == "after";
    CHECK(has_after);
}
