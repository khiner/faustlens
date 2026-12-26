#include "query/Definition.h"

#include "syntax/Edit.h"

#include <algorithm>
#include <optional>
#include <ranges>
#include <span>

namespace faustlens {
namespace {

using Found = std::expected<Place, const char *>;

constexpr const char *Nothing = "nothing defines this name";
constexpr const char *Parameter = "this is a parameter, which each call supplies";
constexpr const char *Evaluated = "only evaluation can tell what this names";
constexpr const char *Patterns = "this is defined by patterns, which have no single diagram";

struct Resolver {
    Session &S;
    // Bound the definitions followed to reach one member, because an environment can be defined by itself.
    int Steps = 64;
    std::vector<const ParsedFile *> Searched;

    const Node &Value(const ParsedFile &f, RefId r) const { return S.Terms.Get(f.Refs.Refs[r].ValueId); }
    Kind KindOf(const ParsedFile &f, RefId r) const { return S.Terms.KindOf(f.Refs.Refs[r].ValueId); }
    std::optional<std::string> Target(const ParsedFile &f, RefId r) const {
        return S.Resolve(std::string(StripQuotes(S.Terms.Lexeme(f.Refs.Refs[r].ValueId))), f.Path);
    }

    bool Binds(const ParsedFile &f, RefId pattern, StrId name) const {
        const Kind kind = KindOf(f, pattern);
        if (kind == Kind::Ident || kind == Kind::Str) return Value(f, pattern).Payload == name;
        return std::ranges::any_of(f.Refs.Children(pattern), [&](RefId r) { return Binds(f, r, name); });
    }

    // Return the body these statements give the name, or nullopt when none defines it.
    std::optional<Found> Among(const ParsedFile &f, std::span<const RefId> statements, StrId name) const {
        std::vector<RefId> clauses;
        for (const RefId r : statements) {
            const Node &v = Value(f, r);
            const bool admitted = v.Aux == 0 || (v.Aux & Double) != 0;
            if (KindOf(f, r) == Kind::Definition && v.Payload == name && admitted) clauses.append_range(f.Refs.Children(r));
        }
        if (clauses.empty()) return std::nullopt;
        const auto parts = f.Refs.Children(clauses.front());
        if (clauses.size() > 1) return std::unexpected(parts.size() > 1 ? Patterns : "this is defined more than once");
        if (!ParamsOf(S.Terms, f.Refs.Refs[clauses.front()].ValueId)) return std::unexpected(Patterns);
        return Place{&f, parts.back()};
    }

    // Statements win over imports, and a later import over an earlier one.
    std::optional<Found> InStatements(const ParsedFile &f, std::span<const RefId> statements, StrId name) {
        if (auto own = Among(f, statements, name)) return own;
        for (const RefId r : statements | std::views::reverse)
            if (KindOf(f, r) == Kind::Import)
                if (const auto target = Target(f, r))
                    if (auto found = InFile(*target, name)) return found;
        return std::nullopt;
    }
    std::optional<Found> InFile(const std::string &path, StrId name) {
        const ParsedFile &f = S.TermsOf(path);
        if (f.Refs.Refs.empty() || std::ranges::contains(Searched, &f)) return std::nullopt;
        Searched.push_back(&f);
        return InStatements(f, f.Refs.Children(f.Refs.Root()), name);
    }
    Found InTarget(Place reference, StrId name) {
        const auto path = Target(*reference.File, reference.Ref);
        if (!path) return std::unexpected("this file cannot be found");
        Searched.clear();
        return InFile(*path, name).value_or(std::unexpected(Nothing));
    }

    // Look the name up from this expression outwards.
    Found Lookup(Place from, StrId name) {
        const ParsedFile &f = *from.File;
        RefId child = NoRef;
        for (const RefId at : f.Refs.PathTo(from.Ref) | std::views::reverse) {
            const auto kids = f.Refs.Children(at);
            switch (KindOf(f, at)) {
                case Kind::With:
                    if (auto found = Among(f, kids.subspan(1), name)) return *found;
                    break;
                case Kind::LetRec: {
                    const auto local = std::ranges::find(kids, Kind::Definition, [&](RefId r) { return KindOf(f, r); });
                    // Only the recursive bodies see the local definitions.
                    if (child != kids.front())
                        if (auto found = Among(f, {local, kids.end()}, name)) return *found;
                    for (const RefId r : std::span(kids.begin(), local))
                        if (KindOf(f, r) == Kind::RecDef && Value(f, r).Payload == name) return Place{&f, f.Refs.Children(r).front()};
                    break;
                }
                case Kind::Clause:
                case Kind::Rule:
                case Kind::Lambda:
                    if (child == kids.back() && std::ranges::any_of(kids.first(kids.size() - 1), [&](RefId r) { return Binds(f, r, name); }))
                        return std::unexpected(Parameter);
                    break;
                case Kind::Iterate:
                    if (child == kids.back() && Value(f, at).Payload == name) return std::unexpected("this is an iteration index");
                    break;
                case Kind::Environment:
                case Kind::Program:
                    Searched.clear();
                    if (auto found = InStatements(f, kids, name)) return *found;
                    break;
                default: break;
            }
            child = at;
        }
        return std::unexpected(Nothing);
    }

    // Look the name up in the environment that an expression stands for.
    Found Member(Place of, StrId name) {
        if (--Steps < 0) return std::unexpected("this is defined by itself");
        switch (KindOf(*of.File, of.Ref)) {
            case Kind::Library:
            case Kind::Component: return InTarget(of, name);
            case Kind::Environment: return Lookup(of, name);
            case Kind::With: return Member(of.Child(0), name);
            case Kind::ModifLocalDef:
                if (auto found = Among(*of.File, of.File->Refs.Children(of.Ref).subspan(1), name)) return *found;
                return Member(of.Child(0), name);
            case Kind::Ident:
            case Kind::Access:
            case Kind::Apply: {
                const auto body = Definition(of);
                if (!body) return body.error() == Parameter ? std::unexpected(Evaluated) : body;
                // Only a function with all its arguments gives its body.
                const auto path = body->File->Refs.PathTo(body->Ref);
                const size_t params = body->File->Refs.Children(path[path.size() - 2]).size() - 1;
                const size_t args = KindOf(*of.File, of.Ref) == Kind::Apply ? of.File->Refs.Children(of.Ref).size() - 1 : 0;
                if (params == args) return Member(*body, name);
                break;
            }
            default: break;
        }
        return std::unexpected(Evaluated);
    }

    Found Definition(Place at) {
        const ParsedFile &f = *at.File;
        switch (KindOf(f, at.Ref)) {
            case Kind::Ident:
            case Kind::NegIdent: return Lookup(at, Value(f, at.Ref).Payload);
            case Kind::Access: return Member(at.Child(0), Value(f, at.Ref).Payload);
            case Kind::Component: return InTarget(at, S.Terms.InternStr("process"));
            case Kind::Apply:
            case Kind::ModifLocalDef: return Definition(at.Child(0));
            case Kind::Lambda: return Place{&f, f.Refs.Children(at.Ref).back()};
            default: return std::unexpected("this names no definition");
        }
    }
};

auto BodyIn(const Terms &terms) {
    return [&terms](Place at) {
        while (terms.KindOf(at.Term()) == Kind::Lambda) at = {at.File, at.File->Refs.Children(at.Ref).back()};
        return at;
    };
}

constexpr uint64_t Named = KindMask({Kind::Ident, Kind::NegIdent, Kind::Access, Kind::Component, Kind::Apply, Kind::ModifLocalDef, Kind::Lambda});

} // namespace

std::expected<Place, const char *> DefinitionOf(Session &session, const std::string &path, std::string_view name) {
    return Resolver{session}.InFile(path, session.Terms.InternStr(name)).value_or(std::unexpected(Nothing)).transform(BodyIn(session.Terms));
}

std::expected<Place, const char *> DefinitionOf(Session &session, Place at) { return Resolver{session}.Definition(at).transform(BodyIn(session.Terms)); }

std::expected<std::vector<Place>, const char *> Inside(Session &session, Place at) {
    const Kind kind = session.Terms.KindOf(at.Term());
    const auto kids = at.File->Refs.Children(at.Ref);
    const bool applies = kind == Kind::Apply;
    const Kind head = applies ? session.Terms.KindOf(at.Child(0).Term()) : kind;
    if ((Named >> int(head)) & 1) return DefinitionOf(session, at).transform([](Place body) { return std::vector{body}; });
    if (kind == Kind::Case) return std::unexpected(Patterns);
    if (kind == Kind::Library || kind == Kind::Environment) return std::unexpected("an environment has no diagram of its own");

    std::vector<Place> operands;
    if (kind != Kind::Waveform)
        for (const RefId r : kids.subspan(applies))
            if (IsExpression(session.Terms.KindOf(at.File->Refs.Refs[r].ValueId))) operands.push_back({at.File, r});
    if (operands.empty()) return std::unexpected("there is nothing inside this stage");
    return operands;
}

} // namespace faustlens
