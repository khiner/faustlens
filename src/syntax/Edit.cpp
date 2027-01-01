#include "syntax/Edit.h"

#include "syntax/Lexer.h"
#include "syntax/Parser.h"
#include "syntax/Prec.h"
#include "syntax/Printer.h"

#include <algorithm>
#include <charconv>
#include <ranges>
#include <span>
#include <string>

namespace faustlens {
namespace {

std::string_view Trim(std::string_view text) {
    const auto begin = text.find_first_not_of(" \t\r\n\v\f");
    if (begin == std::string_view::npos) return {};
    return text.substr(begin, text.find_last_not_of(" \t\r\n\v\f") - begin + 1);
}

Tok SoleToken(std::string_view text) {
    const LexResult lex = Lex(text);
    if (!lex.Diags.empty() || lex.Tokens.size() != 2) return Tok::Eof;
    const Token &t = lex.Tokens.front();
    return t.Begin == 0 && t.End == text.size() && !IsTrivia(t.Kind) ? t.Kind : Tok::Eof;
}

// Signed literals are single leaves only inside waveform syntax.
Tok SoleNumber(std::string_view text) {
    if (text.starts_with('-') || text.starts_with('+')) text.remove_prefix(1);
    const Tok t = SoleToken(text);
    return t == Tok::Int || t == Tok::Float ? t : Tok::Eof;
}

// Return whether a label reads a name.
bool Reads(std::string_view label, std::string_view name) {
    for (auto read = NextRead(label); read; read = NextRead(label, read->End))
        if (read->Name == name) return true;
    return false;
}

// Read an Int leaf in plain decimal only.
bool DecimalInt(const Terms &t, ValueId v, uint32_t *out) {
    if (t.KindOf(v) != Kind::Int) return false;
    const std::string_view s = t.Lexeme(v);
    return std::from_chars(s.data(), s.data() + s.size(), *out).ec == std::errc();
}

// Visit Par nodes throughout the subtree.
void FlattenPar(const Terms &t, ValueId v, std::vector<ValueId> &out) {
    if (t.KindOf(v) != Kind::Par) {
        out.push_back(v);
        return;
    }
    FlattenPar(t, t.Child(v, 0), out);
    FlattenPar(t, t.Child(v, 1), out);
}

struct LinkedTerm {
    ValueId Value;
    std::vector<SourceLink> Links;
};

LinkedTerm Original(const EditContext &ed, RefId r) { return {ed.ValueOf(r), {{{}, r}}}; }

LinkedTerm Join(EditContext &ed, Kind kind, uint8_t form, LinkedTerm a, LinkedTerm b) {
    const ValueId v = ed.Terms.Make(kind, form, 0, 0, {a.Value, b.Value});
    if (a.Links.size() == 1 && a.Links[0].Path.empty() && b.Links.size() == 1 && b.Links[0].Path.empty()) {
        const RefId parent = ed.Parent(a.Links[0].Source);
        if (parent != NoRef && ed.ValueOf(parent) == v) {
            const auto kids = ed.Refs.Children(parent);
            if (kids.size() == 2 && kids[0] == a.Links[0].Source && kids[1] == b.Links[0].Source) return Original(ed, parent);
        }
    }
    for (auto &link : a.Links) link.Path.insert(link.Path.begin(), 0);
    for (auto &link : b.Links) {
        link.Path.insert(link.Path.begin(), 1);
        a.Links.push_back(std::move(link));
    }
    return {v, std::move(a.Links)};
}

LinkedTerm FoldLinked(EditContext &ed, Kind kind, uint8_t form, std::vector<LinkedTerm> terms) {
    if (RowOf(kind).Assoc == Assoc::Right) {
        LinkedTerm out = std::move(terms.back());
        for (size_t i = terms.size() - 1; i-- > 0;) out = Join(ed, kind, form, std::move(terms[i]), std::move(out));
        return out;
    }
    LinkedTerm out = std::move(terms.front());
    for (size_t i = 1; i < terms.size(); ++i) out = Join(ed, kind, form, std::move(out), std::move(terms[i]));
    return out;
}

Edit Replacement(RefId target, LinkedTerm term) { return {target, term.Value, nullptr, std::move(term.Links)}; }

} // namespace

Edit EditContext::Compose(RefId sel, Kind comp, uint8_t form, Side side, ValueId stage) {
    if (!IsComposition(comp)) return {NoRef, NoTerm, "not a composition"};
    if (sel >= Refs.Refs.size()) return {NoRef, NoTerm, "nothing is selected"};
    if (!IsExpression(KindAt(sel))) return {NoRef, NoTerm, "not an expression"};
    const RefId up = Parent(sel);
    if (up != NoRef && KindAt(up) == Kind::Waveform) return {NoRef, NoTerm, "a waveform holds numbers, not stages"};
    if (stage == NoTerm) stage = Terms.MakePrim(Prim::Wire);

    if (up != NoRef && KindAt(up) == comp && Terms.Get(ValueOf(up)).Form == form) {
        const auto kids = Refs.Children(up);
        if (kids.size() == 2) {
            const bool sel_is_left = kids[0] == sel;
            if (sel_is_left == (RowOf(comp).Assoc == Assoc::Right)) {
                std::vector<LinkedTerm> chain{Original(*this, kids[0]), Original(*this, kids[1])};
                const size_t at = (sel_is_left ? 0 : 1) + (side == Side::After ? 1 : 0);
                chain.insert(chain.begin() + long(at), LinkedTerm{stage, {}});
                return Replacement(up, FoldLinked(*this, comp, form, std::move(chain)));
            }
        }
    }
    LinkedTerm a = Original(*this, sel), b{stage, {}};
    if (side == Side::Before) std::swap(a, b);
    return Replacement(sel, Join(*this, comp, form, std::move(a), std::move(b)));
}

std::vector<uint32_t> EditContext::Added(const Edit &e) const {
    std::vector<uint32_t> path;
    if (!e) return path;
    const auto above = Refs.PathTo(e.Target);
    for (size_t i = 1; i < above.size(); ++i)
        path.push_back(uint32_t(std::ranges::find(Refs.Children(above[i - 1]), above[i]) - Refs.Children(above[i - 1]).begin()));
    // Go down the value to the first part without a link at or under it.
    const size_t root = path.size();
    const auto descend = [&](ValueId v, const auto &self) -> bool {
        const std::span here(path.begin() + long(root), path.end());
        const auto under = [&](const SourceLink &l) { return l.Path.size() >= here.size() && std::ranges::equal(here, std::span(l.Path).first(here.size())); };
        if (std::ranges::none_of(e.Links, under)) return true;
        if (std::ranges::any_of(e.Links, [&](const SourceLink &l) { return under(l) && l.Path.size() == here.size(); })) return false;
        for (uint32_t i = 0; i < Terms.Children(v).size(); ++i) {
            path.push_back(i);
            if (self(Terms.Child(v, i), self)) return true;
            path.pop_back();
        }
        return false;
    };
    if (!descend(e.Value, descend)) path.clear();
    return path;
}

Edit EditContext::Delete(RefId sel) {
    if (sel >= Refs.Refs.size()) return {NoRef, NoTerm, "nothing is selected"};
    const RefId up = Parent(sel);
    if (up == NoRef) return {NoRef, NoTerm, "nothing holds this stage"};
    if (!IsComposition(KindAt(up))) return {NoRef, NoTerm, "only a stage of a composition can be removed"};
    const auto kids = Refs.Children(up);
    if (kids.size() != 2) return {NoRef, NoTerm, "only a stage of a composition can be removed"};
    return Replacement(up, Original(*this, kids[0] == sel ? kids[1] : kids[0]));
}

Edit EditContext::Retext(RefId sel, std::string_view text) {
    if (sel >= Refs.Refs.size()) return {NoRef, NoTerm, "nothing is selected"};
    if (!IsExpression(KindAt(sel))) return {NoRef, NoTerm, "not an expression"};
    if (const RefId up = Parent(sel); up != NoRef && KindAt(up) == Kind::Waveform) {
        text = Trim(text);
        const Tok tok = SoleNumber(text);
        if (tok == Tok::Eof) return {NoRef, NoTerm, "a waveform holds numbers, not stages"};
        return {sel, Terms.MakeLeaf(tok == Tok::Int ? Kind::Int : Kind::Real, Terms.InternStr(text)), nullptr, {}, std::string(text)};
    }
    const ParseResult typed = ParseExpression(Terms, text);
    if (typed.Root == NoTerm) return {NoRef, NoTerm, "this text is not an expression"};
    // Without the comments and the parentheses around the whole of it: the place it goes to says whether it needs any.
    const TermRef &all = typed.Refs.Refs[typed.Refs.Root()];
    return {sel, typed.Root, nullptr, {}, std::string(text.substr(all.SpanBegin, all.SpanEnd - all.SpanBegin))};
}

Edit EditContext::Extract(RefId sel, std::string_view identifier) {
    if (sel >= Refs.Refs.size()) return {NoRef, NoTerm, "nothing is selected"};
    if (!IsExpression(KindAt(sel))) return {NoRef, NoTerm, "not an expression"};
    identifier = Trim(identifier);
    if (SoleToken(identifier) != Tok::Ident)
        return {NoRef, NoTerm, std::ranges::contains(Keywords(), identifier, &Spelling::Text) ? "this is a keyword" : "this is not an identifier"};
    const auto payload = [&](RefId r) { return Terms.Get(ValueOf(r)).Payload; };

    // A `[...]` replaces definitions by identifier in the scope of the value that it modifies, which can be any scope of the file.
    // So what a `[...]` defines is not defined a second time, and a selection that uses it stays where it is.
    // The same goes for what a `letrec` around the selection defines recursively: as an argument, it would be reduced to a number when it is constant.
    const auto has = [&](RefId r, Kind kind) { return Terms.Has(ValueOf(r), kind); };
    const auto all = std::views::iota(RefId(0), RefId(Refs.Refs.size()));
    std::vector<StrId> bound, hidden;
    if (has(Refs.Root(), Kind::ModifLocalDef))
        for (const RefId r : all)
            if (KindAt(r) == Kind::ModifLocalDef) hidden.append_range(Refs.Children(r).subspan(1) | std::views::transform(payload));

    // Go out to the `with` that gets the definition, or to the definition or `case` rule that gets a `with` for it.
    // A lambda or an iteration on the way binds names that the new definition takes as parameters.
    RefId into = NoRef;
    const auto path = Refs.PathTo(sel);
    for (size_t up = path.size() - 1; up-- > 0;) {
        const RefId child = path[up + 1], at = path[up];
        const auto kids = Refs.Children(at);
        const Kind kind = KindAt(at);
        if (kind == Kind::Waveform) return {NoRef, NoTerm, "a waveform holds numbers, not stages"};
        if ((kind == Kind::Clause || kind == Kind::Rule) && child != kids.back()) return {NoRef, NoTerm, "this is part of a pattern"};
        if (into != NoRef) continue;
        if (kind == Kind::With || kind == Kind::Clause || kind == Kind::Rule || kind == Kind::RecDef) into = at;
        if (kind == Kind::Iterate && child == kids.back()) bound.insert(bound.begin(), payload(at));
        if (kind == Kind::Lambda) bound.insert_range(bound.begin(), kids.first(kids.size() - 1) | std::views::transform(payload));
        if (kind == Kind::LetRec)
            hidden.append_range(kids | std::views::filter([&](RefId r) { return KindAt(r) == Kind::RecDef; }) | std::views::transform(payload));
    }
    if (into == NoRef) return {NoRef, NoTerm, "no definition holds this"};
    if (std::ranges::any_of(Refs.Children(into), [&](RefId r) { return KindAt(r) == Kind::Hole; })) return {NoRef, NoTerm, "a definition here does not parse"};

    // Return whether an expression uses a name: as an identifier or in a label. An environment looks up a member that it does not define
    // in the scopes around where it is written, so a member is a use too where an environment is written.
    // Equal terms are one term, and each is looked at once: a definition that is generated has far fewer terms than refs.
    std::vector<bool> seen;
    const auto search = [&](ValueId in, StrId name, bool members, const auto &self) -> bool {
        if (seen[in]) return false;
        seen[in] = true;
        const Kind kind = Terms.KindOf(in);
        const StrId text = Terms.Get(in).Payload;
        if ((kind == Kind::Ident || kind == Kind::NegIdent || (members && kind == Kind::Access)) && text == name) return true;
        if ((IsLabelled(kind) || kind == Kind::Modulator) && Reads(Terms.Str(text), Terms.Str(name))) return true;
        return std::ranges::any_of(Terms.Children(in), [&](ValueId kid) { return self(kid, name, members, self); });
    };
    const auto uses = [&](RefId in, StrId name) {
        seen.assign(ValueOf(in) + 1, false); // a term is made after the terms under it
        return search(ValueOf(in), name, has(in, Kind::Environment), search);
    };
    // The new definition is seen in all of the `with`, or of the clause or rule that gets one, which must not use the identifier already.
    // An environment that is written there looks the identifier up there when it is read as a member that the environment does not define.
    const StrId id = Terms.InternStr(identifier);
    const bool defined = std::ranges::any_of(Refs.Children(into), [&](RefId r) { return KindAt(r) == Kind::Definition && payload(r) == id; });
    const auto member = [&](RefId r) { return KindAt(r) == Kind::Access && payload(r) == id; };
    if (defined || std::ranges::contains(bound, id) || std::ranges::contains(hidden, id) || uses(into, id) ||
        (has(into, Kind::Environment) && std::ranges::any_of(all, member)))
        return {NoRef, NoTerm, "this identifier is already used here"};
    if (std::ranges::any_of(hidden, [&](StrId name) { return uses(sel, name); })) return {NoRef, NoTerm, "this uses what a `letrec` or a `[...]` defines"};

    std::vector<ValueId> call{Terms.MakeLeaf(Kind::Ident, id)};
    for (const StrId name : bound)
        if (const ValueId argument = Terms.MakeLeaf(Kind::Ident, name); !std::ranges::contains(call, argument) && uses(sel, name)) call.push_back(argument);
    const ValueId value = call.size() == 1 ? call.front() : Terms.Make(Kind::Apply, call);
    return {sel, value, nullptr, {}, PrintTerm(Terms, value), into};
}

std::vector<RefId> EditContext::EntryRefs(RefId route) const {
    std::vector<RefId> refs;
    const auto walk = [&](auto &&self, RefId r) -> void {
        if (KindAt(r) != Kind::Par) refs.push_back(r);
        else
            for (const RefId child : Refs.Children(r)) self(self, child);
    };
    const auto kids = Refs.Children(route);
    if (kids.size() > 2) walk(walk, kids[2]);
    return refs;
}

Edit EditContext::Rewire(RefId route, uint32_t in, uint32_t out, bool connect) {
    if (route >= Refs.Refs.size() || KindAt(route) != Kind::Route) return {NoRef, NoTerm, "not a route"};
    const auto entries = EntryRefs(route);
    if (entries.size() % 2 != 0) return {NoRef, NoTerm, "its entries do not pair up"};
    size_t at = 0;
    for (; at < entries.size(); at += 2) {
        uint32_t a = 0, b = 0;
        if (DecimalInt(Terms, ValueOf(entries[at]), &a) && DecimalInt(Terms, ValueOf(entries[at + 1]), &b) && a == in && b == out) break;
    }
    if (connect && at != entries.size()) return {route, ValueOf(route)};
    if (!connect && at == entries.size()) return {NoRef, NoTerm, "no such connection"};

    std::vector<LinkedTerm> chain;
    for (size_t i = 0; i < entries.size(); ++i)
        if (connect || i < at || i >= at + 2) chain.push_back(Original(*this, entries[i]));
    if (connect)
        for (const uint32_t channel : {in, out}) chain.push_back({Terms.MakeLeaf(Kind::Int, Terms.InternStr(std::to_string(channel))), {}});

    const auto refs = Refs.Children(route);
    std::vector<ValueId> kids{ValueOf(refs[0]), ValueOf(refs[1])};
    std::vector<SourceLink> links{{{0}, refs[0]}, {{1}, refs[1]}};
    // Preserve route(n,m) for absent entries.
    if (!chain.empty()) {
        auto folded = FoldLinked(*this, Kind::Par, 0, std::move(chain));
        kids.push_back(folded.Value);
        for (auto &link : folded.Links) {
            link.Path.insert(link.Path.begin(), 2);
            links.push_back(std::move(link));
        }
    }
    return {route, Terms.Make(Kind::Route, kids), nullptr, std::move(links)};
}

Wiring RouteWiring(const Terms &t, ValueId v) {
    Wiring w;
    if (t.KindOf(v) != Kind::Route) return w;
    const std::span<const ValueId> kids = t.Children(v);
    if (kids.size() < 2) return w;
    if (!DecimalInt(t, kids[0], &w.Ins) || !DecimalInt(t, kids[1], &w.Outs)) return {};
    if (kids.size() < 3) return w;

    std::vector<ValueId> entries;
    FlattenPar(t, kids[2], entries);
    // Exclude odd entry lists because rewiring requires complete pairs.
    if (entries.size() % 2 != 0) return w;
    for (size_t i = 0; i + 1 < entries.size(); i += 2) {
        uint32_t a = 0, b = 0;
        if (!DecimalInt(t, entries[i], &a) || !DecimalInt(t, entries[i + 1], &b)) continue;
        // Exclude out-of-range pairs, which route no signal.
        if (a == 0 || b == 0 || a > w.Ins || b > w.Outs) continue;
        w.Pairs.emplace_back(a, b);
    }
    return w;
}

} // namespace faustlens
