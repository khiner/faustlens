#include "query/Definition.h"

#include "syntax/Edit.h"
#include "syntax/Parser.h"

#include <algorithm>
#include <format>
#include <map>
#include <optional>
#include <ranges>
#include <span>

namespace faustlens {
namespace {

using Found = std::expected<Place, const char *>;
// What a name in scope stands for.
struct Binding {
    std::string_view Head; // the name with its parameters: text of a file or of the terms
    const RefId *List = nullptr; // the statements that define it, and the one of them that does
    RefId Statement = NoRef;
    Place Body; // what Among gives for it, when that is an expression which Members looks into
};
// The first to give a name is the nearest, and keeps it.
using Names = std::map<std::string_view, Binding>;

constexpr const char *Nothing = "this is undefined";
constexpr const char *Parameter = "this is a parameter, which each call supplies";
constexpr const char *Evaluated = "only evaluation can tell what this names";
constexpr const char *Patterns = "this is defined by pattern clauses, not by one body";
constexpr const char *Unparsed = "its definition does not parse";
constexpr const char *Unknown = "unknown, because a file has an unreadable item or an import is missing";

// The statements and expressions that read another file.
constexpr uint64_t Reading = KindMask({Kind::Import, Kind::Library, Kind::Component});
// The expressions that Members finds members in, or follows to them.
constexpr uint64_t Holding =
    KindMask({Kind::Library, Kind::Component, Kind::Environment, Kind::ModifLocalDef, Kind::With, Kind::Ident, Kind::Access, Kind::Apply});

struct Resolver {
    Session &S;
    // Bound the definitions followed to reach one member, because an environment can be defined by itself.
    int Steps = 64;
    std::vector<const ParsedFile *> Searched;
    // Typed text and the place that it is typed for, where the free names of the text are looked up.
    const ParsedFile *Typed = nullptr;
    Place Around;
    // The main file of the program. A lookup that ends in another file continues around each statement that imports that file.
    const ParsedFile *Program = nullptr;
    // Only list a file's own definitions: not its imports, and not the libraries that it names.
    bool Own = false;
    // Only names that begin with this are listed.
    std::string_view Prefix;

    // The file that each import, library or component names, or null. Each is found once, because finding one reads the disk.
    std::map<std::pair<const ParsedFile *, RefId>, const ParsedFile *> Targets;
    // What each list of statements defines, by name, and where it imports: the statements of a list are read once.
    struct Listing {
        std::vector<std::pair<StrId, RefId>> Defined;
        std::vector<RefId> Imports;
    };
    std::map<const RefId *, Listing> Listings;
    // For each file, the statements that import it, in the main file and in the files reached from it.
    // They are found once, because finding them reads every one of those files.
    std::optional<std::map<const ParsedFile *, std::vector<Place>>> Imports;
    // The files that a lookup has left for their imports, which ends it where files import each other.
    std::vector<const ParsedFile *> Left;
    // Whether a lookup passed a file or an import with unknown definitions.
    bool Unsure = false;

    const Node &Value(const ParsedFile &f, RefId r) const { return S.Terms.Get(f.Refs.Refs[r].ValueId); }
    Kind KindOf(const ParsedFile &f, RefId r) const { return S.Terms.KindOf(f.Refs.Refs[r].ValueId); }
    const ParsedFile *Target(const ParsedFile &f, RefId r) {
        const auto [known, added] = Targets.try_emplace({&f, r});
        if (added)
            if (const auto path = S.Resolve(std::string(StripQuotes(S.Terms.Lexeme(f.Refs.Refs[r].ValueId))), f.Path)) known->second = &S.TermsOf(*path);
        return known->second;
    }

    // The statements of a list, with each incomplete item in place of its Hole: such an item defines and imports like any other.
    auto Read(const ParsedFile &f, std::span<const RefId> statements) const {
        return std::views::transform(statements, [&f, this](RefId r) {
            return !f.Ok() && KindOf(f, r) == Kind::Hole && Value(f, r).Form == uint8_t(HoleForm::Incomplete) ? f.Refs.Children(r).front() : r;
        });
    }

    // A definition for a precision other than double is not read.
    static bool Defines(const Node &v) { return Kind(v.Kind) == Kind::Definition && (v.Aux == 0 || (v.Aux & Double) != 0); }
    // A list with no statements has no place of its own to be known by.
    const Listing &Listed(const ParsedFile &f, std::span<const RefId> statements) {
        static const Listing none;
        if (statements.empty()) return none;
        const auto [known, added] = Listings.try_emplace(statements.data());
        if (added) {
            for (const RefId r : Read(f, statements)) {
                const Node &v = Value(f, r);
                if (Defines(v)) known->second.Defined.emplace_back(v.Payload, r);
                else if (Kind(v.Kind) == Kind::Import) known->second.Imports.push_back(r);
            }
            std::ranges::sort(known->second.Defined);
        }
        return known->second;
    }

    // Return the body these statements give the name, or nullopt when none defines it.
    std::optional<Found> Among(const ParsedFile &f, std::span<const RefId> statements, StrId name) {
        std::vector<RefId> clauses;
        for (const auto &[_, r] : std::ranges::equal_range(Listed(f, statements).Defined, name, {}, &std::pair<StrId, RefId>::first))
            clauses.append_range(f.Refs.Children(r));
        if (clauses.empty()) return std::nullopt;
        const auto parts = f.Refs.Children(clauses.front());
        if (clauses.size() > 1) return std::unexpected(parts.size() > 1 ? Patterns : "this is defined more than once");
        if (!ParamsOf(S.Terms, f.Refs.Refs[clauses.front()].ValueId)) return std::unexpected(Patterns);
        return Place{&f, parts.back()};
    }

    // Statements win over imports, and a later import over an earlier one.
    std::optional<Found> InStatements(const ParsedFile &f, std::span<const RefId> statements, StrId name) {
        if (auto own = Among(f, statements, name)) return own;
        for (const RefId r : Listed(f, statements).Imports | std::views::reverse) {
            const ParsedFile *target = Target(f, r);
            Unsure |= !target;
            if (auto found = target ? InFile(*target, name) : std::nullopt) return found;
        }
        return std::nullopt;
    }
    std::optional<Found> InFile(const ParsedFile &f, StrId name) {
        Unsure |= f.HasUnreadable || f.Root == NoTerm;
        if (f.Refs.Refs.empty() || std::ranges::contains(Searched, &f)) return std::nullopt;
        Searched.push_back(&f);
        return InStatements(f, f.Refs.Children(f.Refs.Root()), name);
    }
    // A failed search reports an undefined name, unless it passed a file or an import with unknown definitions.
    Found Answer(std::optional<Found> found) const { return found ? *found : std::unexpected(Unsure ? Unknown : Nothing); }
    // Search a file from its top, as a search for a name begins.
    Found From(const ParsedFile &f, StrId name) {
        Searched.clear();
        Unsure = false;
        return Answer(InFile(f, name));
    }
    Found InTarget(Place reference, StrId name) {
        const ParsedFile *target = Target(*reference.File, reference.Ref);
        return target ? From(*target, name) : std::unexpected("this file cannot be found");
    }

    // Add the files that the refs under one read to those still to read, and the imports among them.
    void AddRead(const ParsedFile &f, RefId in, std::vector<const ParsedFile *> &read) {
        for (const RefId r : f.Refs.Children(in)) {
            const ValueId value = f.Refs.Refs[r].ValueId;
            if (!(S.Terms.Kinds[value] & Reading)) continue;
            if (!((Reading >> int(S.Terms.KindOf(value))) & 1)) {
                AddRead(f, r, read);
            } else if (const ParsedFile *target = Target(f, r)) {
                if (!std::ranges::contains(read, target)) read.push_back(target);
                if (S.Terms.KindOf(value) == Kind::Import) (*Imports)[target].push_back({&f, r});
            }
        }
    }
    // Where a lookup continues after a file: around each statement that imports the file, and for typed text, around the expression that it is typed for.
    // A lookup ends at the top of the main file.
    std::span<const Place> ImportsOf(const ParsedFile &f) {
        if (&f == Typed) return {&Around, 1};
        if (!Program || &f == Program) return {};
        if (!Imports) {
            Imports.emplace();
            std::vector<const ParsedFile *> read{Program};
            for (size_t i = 0; i < read.size(); ++i)
                if (const ParsedFile &file = *read[i]; file.Root != NoTerm) AddRead(file, file.Refs.Root(), read);
        }
        const auto found = Imports->find(&f);
        return found == Imports->end() ? std::span<const Place>() : found->second;
    }

    template<class Word> bool AnyWord(const ParsedFile &f, RefId pattern, const Word &word) const {
        const Kind kind = KindOf(f, pattern);
        if (kind == Kind::Ident || kind == Kind::Str) return word(f, pattern, Parameter);
        return std::ranges::any_of(f.Refs.Children(pattern), [&](RefId r) { return AnyWord(f, r, word); });
    }
    // Call `defs` with each list of definitions around the last ref of a path, and `word` with each ref whose payload is a word that is bound there,
    // the nearest first, until one returns true.
    // A word comes with why it has no definition, or with nothing when it is a recursive definition.
    // `around` leaves out what the last ref itself binds, as for text written in its place.
    template<class Defs, class Word> bool Scopes(const ParsedFile &f, std::span<const RefId> path, bool around, const Defs &defs, const Word &word) {
        Unsure |= f.HasUnreadable;
        RefId child = around ? path.back() : NoRef;
        for (const RefId at : path.first(path.size() - around) | std::views::reverse) {
            const auto kids = f.Refs.Children(at);
            bool done = false;
            switch (KindOf(f, at)) {
                case Kind::LetRec:
                    // Only the recursive bodies see the local definitions.
                    done = (child != kids.front() && defs(f, kids.subspan(1))) ||
                        std::ranges::any_of(Read(f, kids.subspan(1)), [&](RefId r) { return KindOf(f, r) == Kind::RecDef && word(f, r, nullptr); });
                    break;
                case Kind::With: done = defs(f, kids.subspan(1)); break;
                case Kind::Clause:
                case Kind::Rule:
                case Kind::Lambda:
                    done = child == kids.back() && std::ranges::any_of(kids.first(kids.size() - 1), [&](RefId r) { return AnyWord(f, r, word); });
                    break;
                case Kind::Iterate: done = child == kids.back() && word(f, at, "this is an iteration index"); break;
                case Kind::Environment:
                case Kind::Program: done = defs(f, kids); break;
                default: break;
            }
            if (done) return true;
            child = at;
        }
        // An import merges a file into the scope of its statement: what is defined around each import of the file is in scope in it.
        if (std::ranges::contains(Left, &f)) return false;
        Left.push_back(&f);
        const bool done = std::ranges::any_of(ImportsOf(f), [&](Place at) { return Scopes(*at.File, at.File->Refs.PathTo(at.Ref), true, defs, word); });
        Left.pop_back();
        return done;
    }

    // Look the name up from this expression outwards, or from around it: as text written in its place does.
    Found Lookup(Place from, StrId name, bool around = false) { return Lookup(*from.File, from.File->Refs.PathTo(from.Ref), name, around); }
    // The path leads from the root of the file down to the expression.
    Found Lookup(const ParsedFile &f, std::span<const RefId> path, StrId name, bool around = false) {
        Unsure = false;
        std::optional<Found> found;
        Scopes(
            f, path, around,
            [&](const ParsedFile &in, std::span<const RefId> list) {
                Searched.clear();
                return (found = InStatements(in, list, name)).has_value();
            },
            [&](const ParsedFile &in, RefId r, const char *why) {
                if (Value(in, r).Payload == name) found = why ? Found(std::unexpected(why)) : Place{&in, in.Refs.Children(r).front()};
                return found.has_value();
            }
        );
        return Answer(found);
    }

    // Return the expression that one stands for, a step nearer to the environment that holds its members:
    // what local definitions are written after, and the body of what a name, a member or a call names.
    Found Step(Place of) {
        if (--Steps < 0) return std::unexpected("this is defined by itself");
        const Kind kind = KindOf(*of.File, of.Ref);
        if (kind == Kind::With || kind == Kind::ModifLocalDef) return of.Child(0);
        if (kind != Kind::Ident && kind != Kind::Access && kind != Kind::Apply) return std::unexpected(Evaluated);
        const auto body = Definition(of);
        if (!body) return body.error() == Parameter ? std::unexpected(Evaluated) : body;
        // Only a function with all its arguments gives its body.
        const auto path = body->File->Refs.PathTo(body->Ref);
        const size_t params = body->File->Refs.Children(path[path.size() - 2]).size() - 1;
        const size_t args = kind == Kind::Apply ? of.File->Refs.Children(of.Ref).size() - 1 : 0;
        return params == args ? body : std::unexpected(Evaluated);
    }
    // Look the name up in the environment that an expression stands for.
    Found Member(Place of, StrId name) {
        switch (KindOf(*of.File, of.Ref)) {
            case Kind::Library:
            case Kind::Component: return InTarget(of, name);
            case Kind::Environment: return Lookup(of, name);
            case Kind::ModifLocalDef:
                if (auto found = Among(*of.File, of.File->Refs.Children(of.Ref).subspan(1), name)) return *found;
                [[fallthrough]];
            default: return Step(of).and_then([&](Place next) { return Member(next, name); });
        }
    }

    // Add the head of each definition among the statements, then those of the files that the statements import.
    void Heads(const ParsedFile &f, std::span<const RefId> statements, Names &out) {
        for (const RefId r : Read(f, statements)) {
            const Node &v = Value(f, r);
            const std::string_view name = S.Terms.Str(v.Payload);
            if (!Defines(v) || !name.starts_with(Prefix)) continue;
            // The head begins at the name, after a precision that the definition is for.
            const RefId clause = f.Refs.Children(r).front(), value = f.Refs.Children(clause).back();
            if (Own && (KindOf(f, value) == Kind::Library || KindOf(f, value) == Kind::Component)) continue;
            const uint32_t begin = f.Refs.Refs[clause].SpanBegin, body = f.Refs.Refs[value].OuterBegin;
            const std::string_view head = std::string_view(f.Text).substr(begin, body - begin);
            const auto [known, added] = out.try_emplace(name, head.substr(0, head.find_last_not_of(" \t\r\n", head.rfind('=') - 1) + 1), statements.data(), r);
            // As in Among: a name that the list defines once, with one clause that binds plain parameters, has a body.
            if (!added) {
                if (known->second.List == statements.data() && known->second.Statement != r) known->second.Body = {};
            } else if (f.Refs.Children(r).size() == 1 && ((Holding >> int(KindOf(f, value))) & 1) && ParamsOf(S.Terms, f.Refs.Refs[clause].ValueId)) {
                known->second.Body = {&f, value};
            }
        }
        if (Own) return;
        for (const RefId r : Read(f, statements) | std::views::reverse)
            if (KindOf(f, r) == Kind::Import)
                if (const ParsedFile *target = Target(f, r)) HeadsIn(*target, out);
    }
    void HeadsIn(const ParsedFile &f, Names &out) {
        if (f.Refs.Refs.empty() || std::ranges::contains(Searched, &f)) return;
        Searched.push_back(&f);
        Heads(f, f.Refs.Children(f.Refs.Root()), out);
    }
    // Add a name that is written without parameters: the payload of an expression.
    void Plain(const ParsedFile &f, RefId r, Names &out) const {
        const std::string_view name = S.Terms.Lexeme(f.Refs.Refs[r].ValueId);
        // An iteration with a missing index binds nothing.
        if (!name.empty() && name.starts_with(Prefix)) out.try_emplace(name, name);
    }

    // Add every name that Lookup finds from around this expression.
    void InScope(Place from, Names &out) {
        Scopes(
            *from.File, from.File->Refs.PathTo(from.Ref), true, [&](const ParsedFile &in, std::span<const RefId> list) { return Heads(in, list, out), false; },
            [&](const ParsedFile &in, RefId r, const char *) { return Plain(in, r, out), false; }
        );
    }

    // Add every name that Member finds in the environment that an expression stands for.
    void Members(Place of, Names &out) {
        const ParsedFile &f = *of.File;
        const auto kids = f.Refs.Children(of.Ref);
        switch (KindOf(f, of.Ref)) {
            case Kind::Library:
            case Kind::Component:
                Searched.clear();
                if (const ParsedFile *target = Target(f, of.Ref)) HeadsIn(*target, out);
                break;
            case Kind::Environment:
                Searched.clear();
                Heads(f, kids, out);
                break;
            case Kind::ModifLocalDef: Heads(f, kids.subspan(1), out); [[fallthrough]];
            default:
                if (const auto next = Step(of)) Members(*next, out);
        }
    }

    // Add where the expressions under the last ref of a path use an undefined name, and return whether any does.
    // A name bound by a pattern is not a use. The path leads from the root of the file, which saves finding it for each name.
    bool Undefined(const ParsedFile &f, std::vector<RefId> &path, std::vector<Span> &out) {
        const RefId ref = path.back();
        const Kind kind = KindOf(f, ref);
        const auto parts = f.Refs.Children(ref);
        bool found = false;
        for (const RefId part : kind == Kind::Clause || kind == Kind::Rule || kind == Kind::Lambda ? parts.last(1) : parts) {
            path.push_back(part);
            found |= Undefined(f, path, out);
            path.pop_back();
        }
        if (found || (kind != Kind::Ident && kind != Kind::NegIdent && kind != Kind::Access)) return found;
        Steps = 64;
        const Found definition = kind == Kind::Access ? Definition({&f, ref}) : Lookup(f, path, Value(f, ref).Payload);
        if (definition || definition.error() != Nothing) return false;
        out.push_back({f.Refs.Refs[ref].SpanBegin, f.Refs.Refs[ref].SpanEnd});
        return true;
    }

    // Nothing is marked in a file with an unreadable item, because its definitions are unknown.
    std::vector<Span> Undefined(const ParsedFile &f) {
        std::vector<Span> out;
        std::vector<RefId> path{f.Refs.Root()};
        if (!f.HasUnreadable && f.Root != NoTerm) Undefined(f, path, out);
        return out;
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

// A definition in a malformed item is in scope, but cannot be drawn or opened.
auto BodyIn(const Terms &terms) {
    return [&terms](Place at) -> Found {
        while (terms.KindOf(at.Term()) == Kind::Lambda) at = {at.File, at.File->Refs.Children(at.Ref).back()};
        const auto unparsed = [&](RefId r) { return terms.KindOf(at.File->Refs.Refs[r].ValueId) == Kind::Hole; };
        if (!at.File->Ok() && std::ranges::any_of(at.File->Refs.PathTo(at.Ref), unparsed)) return std::unexpected(Unparsed);
        return at;
    };
}

constexpr uint64_t Named = KindMask({Kind::Ident, Kind::NegIdent, Kind::Access, Kind::Component, Kind::Apply, Kind::ModifLocalDef, Kind::Lambda});

// The keywords that are written as calls, as NamesAt lists them.
constexpr std::string_view Calls[] = {
    "button(\"label\")",
    "checkbox(\"label\")",
    "component(\"file\")",
    "hbargraph(\"label\", min, max)",
    "hgroup(\"label\", x)",
    "hslider(\"label\", init, min, max, step)",
    "inputs(x)",
    "library(\"file\")",
    "nentry(\"label\", init, min, max, step)",
    "outputs(x)",
    "par(i, n, x)",
    "prod(i, n, x)",
    "route(ins, outs, pairs)",
    "seq(i, n, x)",
    "soundfile(\"label\", outputs)",
    "sum(i, n, x)",
    "tgroup(\"label\", x)",
    "vbargraph(\"label\", min, max)",
    "vgroup(\"label\", x)",
    "vslider(\"label\", init, min, max, step)",
};

} // namespace

std::expected<Place, const char *> DefinitionOf(Session &session, const std::string &path, std::string_view name) {
    return Resolver{session}.From(session.TermsOf(path), session.Terms.InternStr(name)).and_then(BodyIn(session.Terms));
}

std::expected<Place, const char *> DefinitionOf(Session &session, Place at, const ParsedFile *program) {
    return Resolver{.S = session, .Program = program}.Definition(at).and_then(BodyIn(session.Terms));
}

std::expected<std::vector<Place>, const char *> Inside(Session &session, Place at, const ParsedFile *program) {
    const Kind kind = session.Terms.KindOf(at.Term());
    const auto kids = at.File->Refs.Children(at.Ref);
    const bool applies = kind == Kind::Apply;
    const Kind head = applies ? session.Terms.KindOf(at.Child(0).Term()) : kind;
    if ((Named >> int(head)) & 1) return DefinitionOf(session, at, program).transform([](Place body) { return std::vector{body}; });
    if (kind == Kind::Case) return std::unexpected(Patterns);
    if (kind == Kind::Library || kind == Kind::Environment) return std::unexpected("an environment has no diagram of its own");

    std::vector<Place> operands;
    if (kind != Kind::Waveform)
        for (const RefId r : kids.subspan(applies))
            if (IsExpression(session.Terms.KindOf(at.File->Refs.Refs[r].ValueId))) operands.push_back({at.File, r});
    if (operands.empty()) return std::unexpected("there is nothing inside this stage");
    return operands;
}

std::vector<std::string> NamesAt(Session &session, Place at, std::string_view qualifier, std::string_view prefix, const ParsedFile *program) {
    Resolver r{.S = session, .Program = program, .Prefix = prefix};
    Names found;
    if (qualifier.empty()) {
        r.InScope(at, found);
        for (const std::string_view head : Calls)
            if (head.starts_with(prefix)) found.try_emplace(head.substr(0, head.find('(')), head);
        for (const Spelling &word : Keywords())
            if (word.Text.starts_with(prefix)) found.try_emplace(word.Text, word.Text);
    } else {
        // Follow `a.b` one member at a time, from the scope of the place.
        Found of = std::unexpected(Nothing);
        for (const auto part : std::views::split(qualifier, '.')) {
            const StrId name = session.Terms.InternStr(std::string_view(part));
            of = part.begin() == qualifier.begin() ? r.Lookup(at, name, true) : of.and_then([&](Place in) { return r.Member(in, name); });
        }
        if (of) r.Members(*of, found);
    }
    return found | std::views::values | std::views::transform(&Binding::Head) | std::ranges::to<std::vector<std::string>>();
}

std::vector<std::string> MembersAt(Session &session, Place at, std::string_view prefix, const ParsedFile *program) {
    Resolver r{.S = session, .Program = program};
    Names scope;
    r.InScope(at, scope);
    r.Own = true, r.Prefix = prefix;
    std::vector<std::pair<std::string_view, std::string>> found; // the name of each member, and how it is written from the place
    for (const auto &[name, named] : scope) {
        if (!named.Body) continue;
        Names members;
        r.Steps = 64;
        r.Members(named.Body, members);
        for (const auto &[member, written] : members) found.emplace_back(member, std::format("{}.{}", name, written.Head));
    }
    std::ranges::sort(found);
    return found | std::views::values | std::ranges::to<std::vector>();
}

std::vector<Span> UndefinedIn(Session &session, Place at, std::string_view text, const ParsedFile *program) {
    const ParsedFile typed{{ParseExpression(session.Terms, text)}, at.File->Path, std::string(text)};
    return Resolver{.S = session, .Typed = &typed, .Around = at, .Program = program}.Undefined(typed);
}

std::vector<Span> UndefinedIn(Session &session, const ParsedFile &file, const ParsedFile *program) {
    return Resolver{.S = session, .Program = program}.Undefined(file);
}

Place AtCursor(const ParsedFile &f, uint32_t cursor) {
    auto after = std::ranges::lower_bound(f.Tokens, cursor, {}, &Token::Begin);
    while (after != f.Tokens.begin() && IsTrivia(std::prev(after)->Kind)) --after;
    if (after == f.Tokens.begin()) return {};
    const uint32_t byte = std::prev(after)->Begin;
    const auto around = f.Refs.Chain(byte);
    if (around.empty()) return {};
    // The token is part of the innermost expression around it, and an operand of that expression can follow it.
    const auto operands = f.Refs.Children(around.front());
    const auto next = std::ranges::find_if(operands, [&](RefId r) { return f.Refs.Refs[r].OuterBegin > byte; });
    return {&f, next == operands.end() ? around.front() : *next};
}

bool UsesNames(const Terms &terms, Place at) {
    const auto kind = [&](RefId r) { return terms.KindOf(at.File->Refs.Refs[r].ValueId); };
    const auto path = at.File->Refs.PathTo(at.Ref);
    for (size_t i = 0; i + 1 < path.size(); ++i) {
        const Kind around = kind(path[i]);
        if ((around == Kind::Clause || around == Kind::Rule || around == Kind::Lambda) && path[i + 1] != at.File->Refs.Children(path[i]).back()) return false;
        // An unreadable item is a Hole with its parsed expressions, whatever they are part of.
        if (around == Kind::Hole && IsExpression(kind(path[i + 1]))) return false;
    }
    return true;
}

} // namespace faustlens
