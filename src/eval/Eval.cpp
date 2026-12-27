#include "eval/Eval.h"

#include "signal/Simplify.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <map>

namespace faustlens {
namespace {

constexpr uint32_t InFlight = 0xFFFFFFFEu;

// Bound evaluation depth to limit stack use.
constexpr uint32_t MaxEvalDepth = 2048;

int32_t ParseInt(std::string_view s) {
    bool neg = false;
    size_t i = 0;
    if (i < s.size() && (s[i] == '+' || s[i] == '-')) neg = s[i++] == '-';
    uint32_t r = 0;
    for (; i < s.size() && s[i] >= '0' && s[i] <= '9'; ++i) r = r * 10u + uint32_t(s[i] - '0');
    // Negate unsigned values to avoid signed INT32_MIN overflow.
    return int32_t(neg ? 0u - r : r);
}

// Parse independently of locale, accepting the lexer's optional f suffix.
double ParseReal(std::string_view s) {
    // Remove the lexeme's sign because from_chars rejects leading `+`.
    bool neg = false;
    if (!s.empty() && (s[0] == '+' || s[0] == '-')) {
        neg = s[0] == '-';
        s.remove_prefix(1);
    }
    double v = 0;
    std::from_chars(s.data(), s.data() + s.size(), v);
    return neg ? -v : v;
}

std::string Unquote(std::string_view s) {
    std::string out(StripQuotes(s));
    for (char &c : out)
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    return out;
}

constexpr bool IsDigit(char c) { return c >= '0' && c <= '9'; }
constexpr bool IsIdentChar(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || IsDigit(c) || c == '_'; }

// Merge same-name definitions across the list; the parser groups adjacent clauses only.
template<class Admit> FlatMap<StrId, std::vector<ValueId>> GroupClauses(const Terms &terms, std::span<const ValueId> stmts, Admit admit) {
    FlatMap<StrId, std::vector<ValueId>> out;
    for (const ValueId s : stmts)
        if (terms.KindOf(s) == Kind::Definition && admit(s)) out[terms.Get(s).Payload].append_range(terms.Children(s));
    return out;
}

std::string_view Basename(std::string_view path) { return path.substr(path.find_last_of('/') + 1); }

// Each definition replaces the same name from an earlier import.
void AddImport(std::vector<Binding> &imported, std::span<const Binding> from) {
    for (const Binding &b : from) {
        const auto seen = std::ranges::find(imported, b.Name, &Binding::Name);
        if (seen == imported.end()) imported.push_back(b);
        else *seen = b;
    }
}

} // namespace

void MetaSet::Add(std::string key, std::string value) {
    for (const auto &[k, v] : Entries)
        if (k == key && v == value) return;
    Entries.emplace_back(std::move(key), std::move(value));
}

std::vector<Diagnostic> Evaluation::Diagnostics(Session &session) const {
    std::vector<Diagnostic> all;
    for (const auto &[path, _] : Inputs.Files) all.append_range(session.TermsOf(path).Diags);
    all.append_range(Diags);
    return all;
}

Evaluation Evaluate(Session &session, const std::string &path, bool add_normal_form, std::string_view root) {
    Evaluator evaluator{session, path, add_normal_form, root};
    evaluator.Run();
    return std::move(evaluator);
}

Evaluator::Evaluator(faustlens::Session &s, std::string path, bool add_normal_form, std::string_view root)
    // The space makes the letrec name unavailable in source syntax.
    : Session(s), Terms(s.Terms), Path(std::move(path)), ProcessName(Terms.InternStr("process")), RootName(Terms.InternStr(root)),
      LetrecBody(Terms.InternStr(" LETRECBODY")), LetrecName(Terms.MakeLeaf(Kind::Ident, LetrecBody)), AddNormalForm(add_normal_form) {
    ConstProp.Constants = true;
}

void Evaluator::Raise(Code code, std::string payload, Severity severity) {
    Diags.push_back({.Severity = severity, .Code = code, .Subject = SubjectNow, .Payload = std::move(payload)});
}

Evaluator::Result Evaluator::Fail(Code code, std::string payload) {
    Raise(code, std::move(payload));
    return {};
}

void Evaluator::Run() {
    const uint64_t root = Key(Terms.MakeLeaf(Kind::Ident, RootName), Layer(Path).value_or(NoScope));
    // Add the filename before evaluation so failures retain it and explicit declarations remain first.
    const std::string_view file = Basename(Path);
    if (!std::ranges::contains(Metadata.Entries, "name", [](const auto &e) { return e.first; })) {
        Metadata.Add("name", std::string(file.ends_with(".dsp") && file.size() > 4 ? file.substr(0, file.size() - 4) : file));
    }
    Metadata.Add("filename", std::string(file));
    if (ScopeId(root) != NoScope) Process = Finish(Eval(ValueId(root >> 32), ScopeId(root)));
    SortAndDedupe(Diags);
    Root = InsideOf(root);

    for (const auto &[key, id] : Memo) Enter(key, BodyScope(id));
    for (auto &[key, id] : Memo) {
        if (!Result(id).IsFunction()) continue;
        const CircuitId *finished = Finished.Find(Result(id).Function());
        id = finished ? *finished : NoCircuit;
    }
    Results = std::move(Memo);
}

ScopeId Evaluator::InsideOf(uint64_t key) const {
    if (const ScopeId *known = Inside.Find(key)) return *known;
    const uint32_t *id = Memo.Find(key);
    return id ? BodyScope(*id) : NoScope;
}

ScopeId Evaluator::BodyScope(Result r) const {
    if (!r.IsFunction()) {
        const ScopeId *fed_back = FedBack.Find(r.Id);
        return fed_back ? *fed_back : NoScope;
    }
    const Node f = Functions.Get(r.Function());
    if (FunctionKind(f.Kind) == FunctionKind::Component) return InsideOf(Key(f.Payload, f.Aux));
    if (FunctionKind(f.Kind) != FunctionKind::Lambda) return NoScope;
    ScopeId scope = f.Aux;
    // A function of several parameters is one lambda in another.
    for (ValueId lambda = f.Payload; Terms.KindOf(lambda) == Kind::Lambda; lambda = Terms.Child(lambda, 1)) {
        const ScopeId *inner = SymbolicScopes.Find(Key(lambda, scope));
        if (!inner) return NoScope;
        scope = *inner;
    }
    return scope;
}

std::optional<std::string> Evaluator::Resolve(const std::string &importer, const std::string &spec) {
    const auto [target, added] = Inputs.Targets.try_emplace({importer, spec});
    if (added) target->second = Session.Resolve(spec, importer);
    return target->second;
}

ScopeId Evaluator::Target(ScopeId scope, const std::string &spec) {
    const uint32_t file = Scopes.ResolutionOf(scope);
    if (file == NoResolution) return NoScope;
    const auto target = Resolve(std::string(Terms.Str(file)), spec);
    return target ? Layer(*target).value_or(NoScope) : NoScope;
}

Evaluator::Result Evaluator::MakeFunction(FunctionKind kind, uint32_t payload, uint32_t aux, std::span<const uint32_t> children, CircuitKind form) {
    Functions.SourceNow = SubjectNow;
    return Functions.Make(kind, uint8_t(form), payload, aux, children) | Result::FunctionBit;
}

Evaluator::Result Evaluator::Join(CircuitKind kind, std::span<const Result> operands, StrId label, uint8_t form) {
    std::array<uint32_t, 3> ids;
    bool function = false;
    for (size_t i = 0; i < operands.size(); ++i) {
        if (!operands[i]) return {};
        ids[i] = operands[i].Id;
        function |= operands[i].IsFunction();
    }
    const auto children = std::span<const uint32_t>(ids).first(operands.size());
    if (function) return MakeFunction(FunctionKind::Operator, label, form, children, kind);
    if (kind == CircuitKind::Route) return Route(ids);
    if (IsComposition(kind)) {
        const Arity a = Circuits.ArityOf(ids[0]), b = Circuits.ArityOf(ids[1]);
        if (!Fit(kind, a, b))
            return Fail(Code::EvalArityMismatch, std::format("{} output{} against {} input{}", a.Outs, a.Outs == 1 ? "" : "s", b.Ins, b.Ins == 1 ? "" : "s"));
    }
    return Circuits.Make(kind, form, label, 0, children);
}

Evaluator::Result Evaluator::Compose(CircuitKind kind, Result a, Result b, bool fold) {
    const Result operands[]{a, b};
    const Result whole = Join(kind, operands);
    if (kind != CircuitKind::Seq || !fold || !whole || whole.IsFunction()) return whole;

    // Fold numeric tuples composed with a wire or a primitive of one or two arguments.
    const CircuitKind to = Circuits.KindOf(b.Id);
    if (to != CircuitKind::Wire && (to != CircuitKind::Prim || PrimArity(Prim(Circuits.Get(b.Id).Payload)) > 2)) return whole;
    std::vector<CircuitId> stack{a.Id};
    while (!stack.empty()) {
        const CircuitId c = stack.back();
        stack.pop_back();
        if (Circuits.KindOf(c) == CircuitKind::Par) stack.append_range(Circuits.Children(c));
        else if (!Circuits.IsNumber(c)) return whole;
    }
    return Reduce(whole);
}

Evaluator::Result Evaluator::Route(std::span<const CircuitId, 3> parts) {
    std::vector<int32_t> values[3];
    for (size_t i = 0; i < 3; ++i) {
        if (Circuits.ArityOf(parts[i]).Ins != 0) return Fail(Code::EvalInvalidRoute, "a route's channels must be constant");
        for (const SigId s : ConstProp.Run(parts[i])) {
            if (!IsNum(ConstSigs, s)) return Fail(Code::EvalInvalidRoute, "a route's channels must be constant");
            values[i].push_back(ToInt(NumOf(ConstSigs, s)));
        }
    }
    const auto &[ins, outs, pairs] = values;
    if (ins.size() != 1 || outs.size() != 1) return Fail(Code::EvalInvalidRoute, "the number of inputs and outputs must each be one number");
    if (ins[0] < 0 || outs[0] < 0) return Fail(Code::EvalInvalidRoute, "the number of inputs and outputs cannot be negative");
    if (pairs.empty() || pairs.size() % 2 != 0) return Fail(Code::EvalInvalidRoute, "a route joins channels in pairs");
    CircuitId list = Circuits.MakeInt(pairs.back());
    for (size_t i = pairs.size() - 1; i-- > 0;) list = Circuits.Make(CircuitKind::Par, {Circuits.MakeInt(pairs[i]), list});
    return Circuits.Make(CircuitKind::Route, {Circuits.MakeInt(ins[0]), Circuits.MakeInt(outs[0]), list});
}

Evaluator::Result Evaluator::Reduce(Result r) {
    if (r.IsFunction())
        // Any other function waits for arguments, so it is not a number.
        if (const FunctionKind k = Functions.KindOf(r.Function()); k != FunctionKind::Component && k != FunctionKind::Operator) return r;
    const CircuitId c = Finish(r);
    if (c == NoCircuit) return r;
    if (Circuits.IsNumber(c)) return c;
    if (const Arity a = Circuits.ArityOf(c); a.Ins != 0 || a.Outs != 1) return r;
    if (const uint32_t *known = Reduced.Find(c)) return *known == c ? r : Result(*known);

    const size_t divisions = ConstSigs.DivisionsByZero.size();
    const SigId s = SimplifyConstant(ConstSigs, ConstProp.Run(c)[0], AddNormalForm);
    Result out = c;
    if (ConstSigs.DivisionsByZero.size() > divisions)
        out = Fail(Code::PropDivisionByZero, std::string(DivisionName(ConstSigs, ConstSigs.DivisionsByZero[divisions])));
    else if (ConstSigs.KindOf(s) == SigKind::Int) out = Circuits.MakeInt(ConstSigs.IntValue(s));
    else if (ConstSigs.KindOf(s) == SigKind::Real) out = Circuits.MakeReal(ConstSigs.RealValue(s));
    Reduced[c] = out.Id;
    return out == Result(c) ? r : out;
}

std::optional<double> Evaluator::EvalNumber(ValueId t, ScopeId scope) {
    const CircuitId c = Finish(Eval(t, scope));
    if (c == NoCircuit) return std::nullopt;
    if (const Arity a = Circuits.ArityOf(c); a.Ins != 0 || a.Outs != 1) {
        Raise(Code::EvalArityMismatch, "not a constant expression of type (0->1)");
        return std::nullopt;
    }
    const Result number = Reduce(c);
    if (IsNumber(number)) return Circuits.NumberOf(number.Id);
    if (number) Raise(Code::EvalNonConstantIterationCount);
    return std::nullopt;
}

// Substitute `%ident`, `%{ident}`, and `%2ident` as integers with optional field width.
StrId Evaluator::EvalLabel(StrId raw, ScopeId scope) {
    const std::string src = Unquote(Terms.Str(raw));
    if (src.find('%') == std::string::npos) return Circuits.Strings.Intern(src);

    std::string dst;
    size_t i = 0;
    const auto run = [&](auto accept) {
        const size_t from = i;
        while (i < src.size() && accept(src[i])) ++i;
        return src.substr(from, i - from);
    };
    while (i < src.size()) {
        if (src[i] != '%') {
            dst += src[i++];
            continue;
        }
        ++i;
        const std::string format = run(IsDigit);
        const bool braced = src[i] == '{'; // The terminating zero follows the last character.
        if (braced) ++i;
        const std::string ident = run(IsIdentChar);
        if (braced ? src[i] != '}' : ident.empty()) {
            dst += '%' + format;
            if (braced) break;
            continue;
        }
        if (braced) ++i;
        const int32_t n = ToInt(EvalNumber(Terms.MakeLeaf(Kind::Ident, Terms.InternStr(ident)), scope).value_or(0));
        // Cap printf-style field widths to bound label length.
        int width = 0;
        std::from_chars(format.data(), format.data() + format.size(), width);
        dst += std::format("{:{}}", n, std::min(4, width));
    }
    return Circuits.Strings.Intern(dst);
}

ValueId Evaluator::NestLambda(std::span<const ValueId> params, ValueId body) {
    ValueId t = body;
    for (size_t i = params.size(); i-- > 0;) { t = Terms.Make(Kind::Lambda, {params[i], t}); }
    return t;
}

ValueId Evaluator::DefinitionTerm(std::span<const ValueId> clauses) {
    const auto params_of = [&](ValueId c) { return Terms.Children(c).size() - 1; };
    if (clauses.size() == 1) {
        const std::vector<ValueId> kids = TermKids(clauses[0]);
        // Anything but distinct plain identifiers is a pattern.
        const auto params = ParamsOf(Terms, clauses[0]);
        return params ? NestLambda(*params, kids.back()) : Terms.Make(Kind::Case, {Terms.Make(Kind::Rule, kids)});
    }

    const About about(SubjectNow, clauses.back());
    const size_t npat = params_of(clauses[0]);
    if (npat == 0) {
        Raise(Code::EvalRedefinition);
        return clauses[0];
    }
    std::vector<ValueId> rules;
    for (const ValueId c : clauses) {
        if (params_of(c) != npat) {
            Raise(Code::EvalArityMismatch, "clauses disagree on their pattern count");
            continue;
        }
        rules.push_back(Terms.Make(Kind::Rule, TermKids(c)));
    }
    return Terms.Make(Kind::Case, rules);
}

// Lower letrec to a feedback lambda with named output projections.
ValueId Evaluator::LetRecToWith(ValueId t) {
    const std::vector<ValueId> kids = TermKids(t);
    size_t rec_end = 1;
    while (rec_end < kids.size() && Terms.KindOf(kids[rec_end]) != Kind::Definition) ++rec_end;
    const auto n = uint32_t(rec_end - 1);

    const ValueId wire = Terms.MakePrim(Prim::Wire);
    const ValueId cut = Terms.MakePrim(Prim::Cut);
    const auto par = [&](ValueId a, ValueId b) { return Terms.Make(Kind::Par, {a, b}); };

    // Where-definitions are visible only inside recursive bodies, so an empty letrec is its expression.
    if (n == 0) return kids[0];

    ValueId body = Terms.Child(kids[n], 0);
    for (size_t i = n; i-- > 1;) body = par(Terms.Child(kids[i], 0), body);
    if (rec_end < kids.size()) {
        std::vector<ValueId> withkids{body};
        for (size_t i = rec_end; i < kids.size(); ++i) withkids.push_back(kids[i]);
        body = Terms.Make(Kind::With, withkids);
    }

    std::vector<ValueId> params;
    params.reserve(n);
    for (uint32_t i = 0; i < n; ++i) params.push_back(Terms.MakeLeaf(Kind::Str, Terms.Get(kids[1 + i]).Payload));
    ValueId bus = wire;
    for (uint32_t i = 1; i < n; ++i) bus = par(bus, wire);
    std::vector<ValueId> with{kids[0]};
    const auto define = [&](StrId name, ValueId value) { with.push_back(Terms.Make(Kind::Definition, 0, name, 0, {Terms.Make(Kind::Clause, {value})})); };
    define(LetrecBody, Terms.Make(Kind::RecComp, {NestLambda(params, body), bus}));
    for (uint32_t i = 0; i < n; ++i) {
        ValueId sel = i == 0 ? wire : cut;
        for (uint32_t j = 1; j < n; ++j) sel = par(sel, j == i ? wire : cut);
        define(Terms.Get(params[i]).Payload, Terms.Make(Kind::Seq, {LetrecName, sel}));
    }
    return Terms.Make(Kind::With, with);
}

std::vector<Binding> Evaluator::BindingsFromDefs(std::span<const ValueId> defs, BindKind kind, ScopeId closure) {
    std::vector<Binding> out;
    for (const auto &[name, clauses] : GroupClauses(Terms, defs, [](ValueId) { return true; })) out.push_back({name, kind, DefinitionTerm(clauses), closure});
    return out;
}

std::optional<ScopeId> Evaluator::Layer(const std::string &path) {
    const auto [layer, added] = Layers.try_emplace(path);
    if (!added) return layer->second;
    const ValueId root = Session.TermsOf(path).Root;
    Inputs.Files.emplace(path, root);
    if (root == NoTerm) return layer->second = NoScope;

    // Component and library targets are read when evaluation reaches them.
    const std::vector<ValueId> statements = TermKids(root);
    std::vector<Binding> imported;
    for (const ValueId s : statements) {
        if (Terms.KindOf(s) != Kind::Import) continue;
        const About about(SubjectNow, s);
        const std::string spec(StripQuotes(Terms.Lexeme(s)));
        const auto target = Resolve(path, spec);
        if (!target) {
            Raise(Code::ResFileNotFound, spec);
            continue;
        }
        const auto sub = Layer(*target);
        if (!sub) {
            Raise(Code::ResImportCycle, spec);
            continue;
        }
        AddImport(imported, Scopes.Bindings(*sub));
    }

    const std::string_view file = Basename(path);
    for (const ValueId s : statements) {
        if (Terms.KindOf(s) != Kind::Declare || !Admitted(s)) continue;
        const std::string_view key = Terms.Lexeme(s);
        Metadata.Add(path == Path ? std::string(key) : std::format("{}/{}", file, key), Unquote(Terms.Lexeme(Terms.Child(s, 0))));
    }
    return layer->second = BuildLayer(statements, NoScope, Terms.InternStr(path), file, imported);
}

ScopeId Evaluator::EnvironmentLayer(ValueId environment, ScopeId scope) {
    const std::vector<ValueId> statements = TermKids(environment);
    std::vector<Binding> imported;
    for (const ValueId s : statements) {
        if (Terms.KindOf(s) != Kind::Import) continue;
        const ScopeId target = Target(scope, Unquote(Terms.Lexeme(s)));
        if (target == NoScope) continue;
        AddImport(imported, Scopes.Bindings(target));
    }
    return BuildLayer(statements, scope, Scopes.ResolutionOf(scope), "", imported);
}

bool Evaluator::Admitted(ValueId stmt) {
    const uint32_t variants = Terms.Get(stmt).Aux;
    if (variants == 0 || (variants & Double) != 0) return true;
    const About about(SubjectNow, stmt);
    Raise(Code::InfoPrecisionFiltered, {}, Severity::Info);
    return false;
}

ScopeId Evaluator::BuildLayer(std::span<const ValueId> stmts, ScopeId parent, StrId file, std::string_view file_key, std::span<const Binding> imported) {
    std::map<StrId, std::vector<std::pair<std::string, std::string>>> per_definition;
    for (const ValueId s : stmts) {
        if (Terms.KindOf(s) != Kind::DeclareDef || !Admitted(s)) continue;
        const std::string key = std::format("{}/{}:{}", file_key, Terms.Lexeme(s), Unquote(Terms.Lexeme(Terms.Child(s, 0))));
        per_definition[Terms.Get(s).Payload].emplace_back(key, Unquote(Terms.Lexeme(Terms.Child(s, 1))));
    }

    std::vector<Binding> bindings(imported.begin(), imported.end());
    for (const auto &[name, clauses] : GroupClauses(Terms, stmts, [this](ValueId s) { return Admitted(s); })) {
        Binding b{name, BindKind::Definition, DefinitionTerm(clauses)};
        if (const auto it = per_definition.find(name); it != per_definition.end()) {
            MetaGroups.push_back(it->second);
            b.Meta = uint32_t(MetaGroups.size() - 1);
        }
        const auto clash = std::ranges::find(bindings, name, &Binding::Name);
        if (clash != bindings.end()) {
            const About about(SubjectNow, clauses.back());
            if (clash->Id != b.Id || clash->Kind != b.Kind) Raise(Code::EvalRedefinition, std::string(Terms.Str(name)));
            *clash = b;
        } else {
            bindings.push_back(b);
        }
    }
    return Scopes.Push(parent, bindings, false, file);
}

Evaluator::Result Evaluator::Eval(ValueId t, ScopeId scope) {
    const About about(SubjectNow, t);
    const uint64_t key = Key(t, scope);
    if (const uint32_t *known = Memo.Find(key)) {
        // An in-flight memo key detects evaluation cycles such as `foo = foo`.
        return *known == InFlight ? Fail(Code::EvalLoopDetected) : Result(*known);
    }
    if (Depth >= MaxEvalDepth) return Fail(Code::EvalDepthExceeded);
    Memo[key] = InFlight;
    const uint64_t outer = std::exchange(KeyNow, key);
    ++Depth;
    const Result r = RealEval(t, scope, /*pattern=*/false);
    --Depth;
    KeyNow = outer;
    Memo[key] = r.Id;
    return r;
}

Evaluator::Result Evaluator::EvalBinding(const Binding &b, ScopeId layer) {
    if (b.Meta != 0xFFFFFFFFu)
        for (const auto &[k, v] : MetaGroups[b.Meta]) Metadata.Add(k, v);
    if (b.Kind == BindKind::Value) return b.Id;
    const ScopeId scope = b.Kind == BindKind::Definition ? layer : b.Scope;
    // Report errors in a function at the name that stands for it, because a lambda made from parameters is not in the source.
    if (Terms.KindOf(b.Id) == Kind::Lambda) return RealEval(b.Id, scope, /*pattern=*/false);
    const bool recursive = Terms.KindOf(b.Id) == Kind::Seq && Terms.Child(b.Id, 0) == LetrecName;
    Enter(KeyNow, recursive ? LetRecScope(scope) : scope);
    return Eval(b.Id, scope);
}

ScopeId Evaluator::WithScope(ValueId with, ScopeId scope) {
    const std::vector<ValueId> kids = TermKids(with);
    return Scopes.Push(scope, BindingsFromDefs(std::span(kids).subspan(1), BindKind::Definition, NoScope));
}

ScopeId Evaluator::LetRecScope(ScopeId scope) {
    ValueId body = Terms.Child(Scopes.LookupLocal(scope, LetrecBody)->Id, 0);
    std::vector<CircuitId> slots;
    for (; Terms.KindOf(body) == Kind::Lambda; body = Terms.Child(body, 1)) {
        scope = SymbolicScope(body, scope);
        slots.push_back(Scopes.LookupLocal(scope, Terms.Get(Terms.Child(body, 0)).Payload)->Id);
    }
    // Local definitions surround the recursive bodies.
    if (Terms.KindOf(body) == Kind::With) scope = WithScope(body, scope);
    for (const CircuitId slot : slots) FedBack.Insert(slot, scope);
    return scope;
}

Evaluator::Result Evaluator::EvalIdent(StrId name, ScopeId scope) {
    for (ScopeId layer = scope; layer != NoScope; layer = Scopes.Parent(layer))
        // Copy the binding before evaluation grows the pool.
        if (const Binding *b = Scopes.LookupLocal(layer, name)) return EvalBinding(Binding(*b), layer);
    return Fail(Code::EvalUnboundName, std::string(Terms.Str(name)));
}

Evaluator::Result Evaluator::EvalInPattern(ValueId t, ScopeId scope) {
    const About about(SubjectNow, t);
    const std::vector<ValueId> kids = TermKids(t);
    const auto variable = [&] { return MakeFunction(FunctionKind::Variable, Terms.Get(t).Payload, 0); };

    switch (Terms.KindOf(t)) {
        case Kind::Ident: return variable();

        // Resolve the callee in `f(x)` while binding argument identifiers.
        case Kind::Apply: {
            const Result fun = Terms.KindOf(kids[0]) == Kind::Ident ? Eval(kids[0], scope) : EvalInPattern(kids[0], scope);
            std::vector<Result> args;
            for (size_t i = 1; i < kids.size(); ++i) args.push_back(EvalInPattern(kids[i], scope));
            return Apply(fun, args);
        }

        case Kind::NegIdent: return Compose(CircuitKind::Seq, Compose(CircuitKind::Par, Circuits.MakeInt(0), variable()), Circuits.MakePrim(Prim::Sub));

        case Kind::Seq:
        case Kind::Par:
        case Kind::Split:
        case Kind::Merge:
        case Kind::RecComp:
        case Kind::BinOp:
        case Kind::Delay1:
        case Kind::With:
        case Kind::LetRec:
        case Kind::Iterate:
        case Kind::Inputs:
        case Kind::Outputs:
        case Kind::Group:
        case Kind::Route: return RealEval(t, scope, /*pattern=*/true);

        case Kind::ModifLocalDef: return Fail(Code::EvalInvalidPattern, "a local definition modifier");
        case Kind::Modulation: return Fail(Code::EvalInvalidPattern, "a modulation");

        // Identifiers inside other expressions remain references.
        default: return Eval(t, scope);
    }
}

Evaluator::Result Evaluator::RealEval(ValueId t, ScopeId scope, bool pattern) {
    const Node n = Terms.Get(t); // Copy before node construction grows the arena.
    const std::vector<ValueId> kids = TermKids(t);
    const auto eval_in = [&](ValueId c, ScopeId s) { return pattern ? EvalInPattern(c, s) : Eval(c, s); };
    const auto eval = [&](ValueId c) { return eval_in(c, scope); };
    const auto binary = [&](CircuitKind k) {
        const Result a = eval(kids[0]);
        return Compose(k, a, eval(kids[1]));
    };
    const auto infix = [&](Result a, Result b, Prim op) { return Compose(CircuitKind::Seq, Compose(CircuitKind::Par, a, b), Circuits.MakePrim(op)); };
    // The scope that `e.name` and `e[defs]` read, when e has one.
    const auto captured = [&](Result r) {
        if (!r.IsFunction()) return NoScope;
        const FunctionKind k = Functions.KindOf(r.Function());
        return k <= FunctionKind::Environment ? ScopeId(Functions.Get(r.Function()).Aux) : NoScope;
    };
    const auto text = [&](StrId s) { return Circuits.Strings.Intern(Terms.Str(s)); };

    switch (Terms.KindOf(t)) {
        case Kind::Int: return Circuits.MakeInt(ParseInt(Terms.Lexeme(t)));
        case Kind::Real: return Circuits.MakeReal(ParseReal(Terms.Lexeme(t)));
        // Wires permit folding; cuts remain opaque to patterns.
        case Kind::Prim:
            if (n.Payload == uint32_t(Prim::Wire)) return Circuits.MakeLeaf(CircuitKind::Wire);
            if (n.Payload == uint32_t(Prim::Cut)) return Circuits.MakeLeaf(CircuitKind::Cut);
            return Circuits.MakePrim(Prim(n.Payload));
        case Kind::Ident: return EvalIdent(n.Payload, scope);

        case Kind::Seq: return binary(CircuitKind::Seq);
        case Kind::Par: return binary(CircuitKind::Par);
        case Kind::Split: return binary(CircuitKind::Split);
        case Kind::Merge: return binary(CircuitKind::Merge);
        case Kind::RecComp: return binary(CircuitKind::Rec);

        case Kind::BinOp: {
            const Result a = eval(kids[0]);
            return infix(a, eval(kids[1]), PrimForToken(Tok(n.Payload)));
        }
        case Kind::Delay1: return Compose(CircuitKind::Seq, eval(kids[0]), Circuits.MakePrim(Prim::Mem));
        case Kind::NegIdent: return infix(Circuits.MakeInt(0), EvalIdent(n.Payload, scope), Prim::Sub);

        // Recurse into the body so its pattern identifiers bind.
        case Kind::With: {
            const ScopeId inside = WithScope(t, scope);
            Enter(KeyNow, inside);
            return eval_in(kids[0], inside);
        }
        case Kind::LetRec: {
            const ValueId with = LetRecToWith(t);
            if (with == kids[0]) Enter(KeyNow, scope);
            const Result r = eval(with);
            Enter(KeyNow, InsideOf(Key(with, scope)));
            return r;
        }

        case Kind::ModifLocalDef: {
            // Evaluate replacements in the current scope.
            const Result of = eval(kids[0]);
            if (!of) return {};
            const ScopeId inside = captured(of);
            if (inside == NoScope) return Fail(Code::EvalNotAClosure);
            const ScopeId modified = Scopes.ReplaceDefs(inside, BindingsFromDefs(std::span(kids).subspan(1), BindKind::Closure, scope));
            const Node f = Functions.Get(of.Function());
            return MakeFunction(FunctionKind(f.Kind), f.Payload, modified);
        }

        case Kind::Apply: {
            std::vector<Result> args;
            for (size_t i = 1; i < kids.size(); ++i) args.push_back(eval(kids[i]));
            const Result fun = eval(kids[0]);
            if (const ScopeId *written = Inside.Find(Key(kids[0], scope))) Enter(KeyNow, ScopeId(*written));
            return Apply(fun, args);
        }
        case Kind::Access: {
            const Result of = eval(kids[0]);
            if (!of) return {};
            const ScopeId inside = captured(of);
            return inside == NoScope ? Fail(Code::EvalBadAccess) : EvalIdent(n.Payload, inside);
        }
        case Kind::Lambda:
            return MakeFunction(FunctionKind::Lambda, kids.size() == 2 ? t : NestLambda(std::span(kids).first(kids.size() - 1), kids.back()), scope);
        case Kind::Case: {
            // Limit repeated-variable equality to one pattern match.
            Rules rules{t, Scopes.PushBarrier(scope)};
            const uint64_t outer = std::exchange(KeyNow, 0);
            for (const ValueId rule : kids) {
                const std::vector<ValueId> parts = TermKids(rule);
                auto &patterns = rules.Patterns.emplace_back();
                for (size_t i = 0; i + 1 < parts.size(); ++i) patterns.push_back(Simplify(EvalInPattern(parts[i], scope)));
            }
            KeyNow = outer;
            Cases.push_back(std::move(rules));
            return MakeFunction(FunctionKind::Case, uint32_t(Cases.size() - 1), 0);
        }

        case Kind::Modulation: return Modulate(kids[0], kids.size() == 2 ? kids[1] : Terms.Make(Kind::Modulation, std::span(kids).subspan(1)), scope);

        case Kind::Iterate: {
            const auto count = EvalNumber(kids[0], scope);
            return count ? Iterate(IterKind(n.Form), n.Payload, ToInt(*count), kids[1], scope, pattern) : Result();
        }

        case Kind::Inputs:
        case Kind::Outputs: {
            const CircuitId c = Finish(eval(kids[0]));
            if (c == NoCircuit) return pattern ? Fail(Code::EvalInvalidPattern, "the channels of a pattern variable") : Result();
            const Arity a = Circuits.ArityOf(c);
            return Circuits.MakeInt(Terms.KindOf(t) == Kind::Inputs ? a.Ins : a.Outs);
        }

        case Kind::Environment: return MakeFunction(FunctionKind::Environment, 0, EnvironmentLayer(t, scope));

        case Kind::Component:
        case Kind::Library: {
            // Evaluate in the target file's scope.
            const std::string spec = Unquote(Terms.Lexeme(t));
            const ScopeId target = Target(scope, spec);
            if (target == NoScope) return Fail(Code::ResFileNotFound, spec);
            if (Terms.KindOf(t) == Kind::Library) return MakeFunction(FunctionKind::Environment, 0, target);
            return MakeFunction(FunctionKind::Component, Terms.MakeLeaf(Kind::Ident, ProcessName), target);
        }

        case Kind::Waveform: {
            std::vector<CircuitId> samples;
            for (const ValueId c : kids)
                samples.push_back(Terms.KindOf(c) == Kind::Int ? Circuits.MakeInt(ParseInt(Terms.Lexeme(c))) : Circuits.MakeReal(ParseReal(Terms.Lexeme(c))));
            return Circuits.Make(CircuitKind::Waveform, samples);
        }

        case Kind::Route: {
            const CircuitId zero = Circuits.MakeInt(0);
            Result parts[]{eval(kids[0]), eval(kids[1]), kids.size() > 2 ? eval(kids[2]) : Result(Circuits.Make(CircuitKind::Par, {zero, zero}))};
            if (!pattern)
                for (Result &part : parts) part = Finish(part);
            return Join(CircuitKind::Route, parts);
        }

        case Kind::Button: return Circuits.MakeLeaf(CircuitKind::Button, EvalLabel(n.Payload, scope));
        case Kind::Checkbox: return Circuits.MakeLeaf(CircuitKind::Checkbox, EvalLabel(n.Payload, scope));
        case Kind::NumericWidget:
        case Kind::Bargraph: {
            const StrId label = EvalLabel(n.Payload, scope);
            std::vector<CircuitId> bounds;
            for (const ValueId c : kids)
                if (const auto v = EvalNumber(c, scope)) bounds.push_back(Circuits.MakeReal(*v));
            if (bounds.size() < kids.size()) return {};
            return Circuits.Make(Terms.KindOf(t) == Kind::Bargraph ? CircuitKind::Bargraph : CircuitKind::NumericWidget, n.Form, label, 0, bounds);
        }
        case Kind::Group: {
            const StrId label = EvalLabel(n.Payload, scope);
            const Result body[]{eval(kids[0])};
            return Join(CircuitKind::Group, body, label, n.Form);
        }
        case Kind::SoundfileBox: {
            const StrId label = EvalLabel(n.Payload, scope);
            const auto channels = EvalNumber(kids[0], scope);
            return channels ? Circuits.MakeLeaf(CircuitKind::Soundfile, label, uint32_t(ToInt(*channels))) : Result();
        }

        case Kind::FFun: {
            const uint32_t names = n.Form;
            // Select pipe-separated foreign names by build precision, such as sin from sinf|sin|sinl at f64.
            const StrId selected = Terms.Get(kids[std::min(names, 2u)]).Payload;
            const auto files = std::span(kids).last(2);
            Signature sig{.Include = text(Terms.Get(files[0]).Payload), .Library = text(Terms.Get(files[1]).Payload)};
            for (size_t i = 1 + names; i + 2 < kids.size(); ++i) {
                const auto type = Terms.Lexeme(kids[i]);
                sig.Args += type == "int" ? char(FType::Int) : type == "float" ? char(FType::Float) : char(2);
            }
            const FType result = Terms.Lexeme(kids[0]) == "int" ? FType::Int : FType::Float;
            return Circuits.Make(CircuitKind::FFun, uint8_t(result), text(selected), Circuits.AddSignature(std::move(sig)), {});
        }
        case Kind::FConst: return Circuits.Make(CircuitKind::FConst, n.Form, text(n.Payload), text(Terms.Get(kids[0]).Payload), {});
        case Kind::FVar: return Circuits.Make(CircuitKind::FVar, n.Form, text(n.Payload), text(Terms.Get(kids[0]).Payload), {});

        // A Hole already has a syntax diagnostic.
        case Kind::Hole: return {};

        default: return Fail(Code::EvalNotApplicable, std::string(KindName(Terms.KindOf(t))));
    }
}

} // namespace faustlens
