#include "syntax/Parser.h"

#include "syntax/Prec.h"

#include <cassert>
#include <map>
#include <optional>

namespace faustlens {
namespace {

struct ParseError {};

enum class Frame : uint8_t { StmtList, DefList, RecList, RuleList, ArgList };

bool FrameConsumes(Frame f, Tok t) { return f != Frame::ArgList && t == Tok::EndDef; }

bool FrameStopsBefore(Frame f, Tok t) {
    switch (f) {
        case Frame::StmtList:
        case Frame::RuleList: return t == Tok::RBraq;
        case Frame::DefList: return t == Tok::RBraq || t == Tok::RCroc;
        case Frame::RecList: return t == Tok::RBraq || t == Tok::Where;
        case Frame::ArgList: return t == Tok::Par || t == Tok::RPar;
    }
    return false;
}

constexpr bool IsOpener(Tok t) { return t == Tok::LPar || t == Tok::LBraq || t == Tok::LCroc; }
constexpr bool IsCloser(Tok t) { return t == Tok::RPar || t == Tok::RBraq || t == Tok::RCroc; }
// What ends an expression or a list of them: a closing bracket or tag, `;` and `,`.
constexpr bool Ends(Tok t) { return IsCloser(t) || t == Tok::EndDef || t == Tok::Par || t == Tok::EEqn || t == Tok::EDgm || t == Tok::EDoc; }

struct Built {
    ValueId V = NoTerm;
    RefId R = NoRef;
};

// Convert bottom-up parser refs to the RefTree's required preorder.
struct RefBuilder {
    std::vector<TermRef> Refs;
    std::vector<RefId> Pool;

    RefId Add(ValueId v, uint32_t begin, uint32_t end, std::span<const Built> kids) {
        TermRef r;
        r.ValueId = v;
        r.SpanBegin = r.OuterBegin = begin;
        r.SpanEnd = r.OuterEnd = end;
        r.FirstChild = uint32_t(Pool.size());
        r.ChildCount = uint32_t(kids.size());
        for (const Built &k : kids) Pool.push_back(k.R);
        Refs.push_back(r);
        return RefId(Refs.size() - 1);
    }

    void SetOuter(RefId r, uint32_t begin, uint32_t end) {
        Refs[r].OuterBegin = begin;
        Refs[r].OuterEnd = end;
    }

    // Use an explicit stack to avoid recursion depth limits.
    RefTree Finish(RefId root) const {
        RefTree out;
        out.Refs.reserve(Refs.size());
        out.ChildPool.reserve(Pool.size());
        struct Pending {
            RefId Src;
            RefId Self;
            uint32_t Next;
        };
        std::vector<Pending> stack;
        const auto place = [&](RefId src) {
            const auto self = RefId(out.Refs.size());
            out.Refs.push_back(Refs[src]);
            out.Refs[self].FirstChild = uint32_t(out.ChildPool.size());
            out.ChildPool.resize(out.Refs[self].FirstChild + Refs[src].ChildCount);
            stack.push_back({src, self, 0});
        };
        place(root);
        while (!stack.empty()) {
            Pending &p = stack.back();
            const TermRef &s = Refs[p.Src];
            if (p.Next == s.ChildCount) {
                stack.pop_back();
                continue;
            }
            const uint32_t i = p.Next++;
            out.ChildPool[out.Refs[p.Self].FirstChild + i] = RefId(out.Refs.size());
            place(Pool[s.FirstChild + i]);
        }
        return out;
    }
};

struct Parser {
    Terms &Terms;
    std::string_view Src;
    uint32_t File;
    TokenVector Tokens;
    std::vector<Diagnostic> Diags;
    RefBuilder Refs;
    uint32_t Cur = 0;
    uint32_t LastEnd = 0;
    uint32_t Depth = 0;
    std::vector<Frame> Frames;
    std::vector<Built> Orphans; // built nodes without a parent yet, for recovery holes
    bool Incomplete = false; // the item being parsed is missing a token or an operand, and parsing continued past it
    std::vector<uint32_t> Heads; // the first token of each clause of the items being parsed
    std::map<uint32_t, uint32_t> Cuts; // by the first token of a malformed item, the token of the later definition that ends it

    Parser(faustlens::Terms &t, std::string_view s, uint32_t f) : Terms(t), Src(s), File(f) {
        LexResult lex = Lex(Src);
        Tokens = std::move(lex.Tokens);
        Diags = std::move(lex.Diags);
        for (Diagnostic &d : Diags) d.File = File;
        SkipTrivia();
    }

    ParseResult Run() {
        std::vector<Built> stmts;
        {
            const FrameGuard g(*this, Frame::StmtList);
            ParseStmtsInto(stmts, Tok::Eof);
        }
        const Built program = Node(Kind::Program, 0, 0, 0, stmts, 0, uint32_t(Src.size()));

        ParseResult out;
        out.Root = program.V;
        out.Refs = Refs.Finish(program.R);
        out.Tokens = std::move(Tokens);
        SortAndDedupe(Diags);
        out.Diags = std::move(Diags);
        const auto unread = [&](const TermRef &r) {
            return Terms.KindOf(r.ValueId) == Kind::Hole && Terms.Get(r.ValueId).Form == uint8_t(HoleForm::Unreadable);
        };
        out.HasUnreadable = !out.Diags.empty() && std::ranges::any_of(out.Refs.Refs, unread);
        return out;
    }

    struct FrameGuard {
        Parser &P;
        FrameGuard(Parser &parser, Frame f) : P(parser) { P.Frames.push_back(f); }
        ~FrameGuard() { P.Frames.pop_back(); }
    };

    void SkipTrivia() {
        while (Cur < Tokens.size() && IsTrivia(Tokens[Cur].Kind)) ++Cur;
    }
    Tok Peek() const { return Tokens[Cur].Kind; }
    // The token after one, past blanks and comments.
    uint32_t After(uint32_t i) const {
        do ++i;
        while (i < Tokens.size() && IsTrivia(Tokens[i].Kind));
        return i;
    }
    Tok KindAt(uint32_t i) const { return i < Tokens.size() ? Tokens[i].Kind : Tok::Eof; }
    Tok PeekNext() const { return KindAt(After(Cur)); }
    bool At(Tok t) const { return Peek() == t; }
    uint32_t Begin() const { return Tokens[Cur].Begin; }
    uint32_t End() const { return Tokens[Cur].End; }
    std::string_view Text() const { return Src.substr(Begin(), Tokens[Cur].End - Begin()); }
    void Bump() {
        if (Peek() == Tok::Eof) return;
        LastEnd = Tokens[Cur].End;
        ++Cur;
        SkipTrivia();
    }
    bool Accept(Tok t) {
        if (!At(t)) return false;
        Bump();
        return true;
    }
    // A missing token that ends an expression is reported and parsing continues, so that the item keeps its tree.
    void Expect(Tok t) {
        if (Accept(t)) return;
        if (!Ends(t)) Fail();
        Lack();
    }
    void Unexpected() {
        Diags.push_back({.Code = Code::SynUnexpectedToken, .File = File, .Begin = Begin(), .End = End(), .Payload = std::string(TokenName(Peek()))});
    }
    [[noreturn]] void Fail() {
        Unexpected();
        throw ParseError{};
    }
    // Report what is missing here, and continue.
    void Lack() {
        Unexpected();
        Incomplete = true;
    }
    [[noreturn]] void FailWith(Code code) {
        Diags.push_back({.Code = code, .File = File, .Begin = Begin(), .End = End()});
        throw ParseError{};
    }

    // Count depth at ParseExpr, which every nesting construct enters.
    struct DepthGuard {
        Parser &P;
        explicit DepthGuard(Parser &parser) : P(parser) {
            // Check before incrementing because a throwing constructor cannot restore the counter.
            if (P.Depth >= MaxTermDepth) P.FailWith(Code::SynDepthExceeded);
            ++P.Depth;
        }
        ~DepthGuard() { --P.Depth; }
    };

    Built Node(Kind k, uint8_t form, uint16_t variants, uint32_t payload, std::span<const Built> kids, uint32_t begin, uint32_t end) {
        std::vector<ValueId> ids;
        ids.reserve(kids.size());
        for (const Built &b : kids) ids.push_back(b.V);
        const ValueId v = Terms.Make(k, form, payload, variants, ids);
        const RefId r = Refs.Add(v, begin, end, kids);
        assert(Orphans.size() >= kids.size());
        // Not `resize`, which the compiler calls here instead of inlining once it is also used where an item is parsed again.
        Orphans.erase(Orphans.end() - ptrdiff_t(kids.size()), Orphans.end());
        const Built b{v, r};
        Orphans.push_back(b);
        return b;
    }
    // End the node after the last token taken.
    Built Node(Kind k, uint8_t form, uint16_t variants, uint32_t payload, std::span<const Built> kids, uint32_t begin) {
        return Node(k, form, variants, payload, kids, begin, LastEnd);
    }
    Built Node(Kind k, uint8_t form, uint16_t variants, uint32_t payload, std::initializer_list<Built> kids, uint32_t begin) {
        return Node(k, form, variants, payload, std::span<const Built>(kids.begin(), kids.size()), begin, LastEnd);
    }
    Built Node(Kind k, std::span<const Built> kids, uint32_t begin) { return Node(k, 0, 0, 0, kids, begin, LastEnd); }
    Built Leaf(Kind k, uint32_t payload, uint32_t begin) { return Node(k, 0, 0, payload, {}, begin, LastEnd); }
    Built LeafHere(Kind k) {
        const uint32_t begin = Begin();
        const StrId s = Terms.InternStr(Text());
        Bump();
        return Leaf(k, s, begin);
    }
    StrId ExpectLexeme(Tok t) {
        if (!At(t)) Fail();
        const StrId s = Terms.InternStr(Text());
        Bump();
        return s;
    }
    // Take the member after a dot or the first argument of a keyword, which is empty when missing.
    StrId LexemeIfWritten(Tok t) {
        if (At(t)) return ExpectLexeme(t);
        Lack();
        return Terms.InternStr("");
    }
    Built ExpectLeaf(Tok t, Kind k) {
        if (!At(t)) Fail();
        return LeafHere(k);
    }

    bool StopsHere(Tok t) const {
        if (t == Tok::Eof) return true;
        // Preserve enclosing stop tokens to keep recovery holes within their statement.
        for (const Frame f : Frames)
            if (FrameStopsBefore(f, t)) return true;
        return false;
    }

    // Skip the rest of an unreadable item.
    void Sync() {
        const Frame frame = Frames.back();
        int nesting = 0; // Match synchronization tokens only at the entry bracket depth.
        while (!At(Tok::Eof)) {
            const Tok t = Peek();
            if (nesting == 0) {
                if (StopsHere(t)) break;
                if (FrameConsumes(frame, t)) {
                    Bump();
                    break;
                }
            }
            if (IsOpener(t)) ++nesting;
            else if (IsCloser(t) && nesting > 0) --nesting;
            Bump();
        }
    }

    // Return whether a definition begins at a token: with a word that `=` follows, or that parameters and `=` follow.
    bool HeadAt(uint32_t i) const {
        if (Tokens[i].Kind != Tok::Ident) return false;
        uint32_t after = After(i);
        if (KindAt(after) == Tok::LPar) {
            int open = 0;
            do {
                open += (Tokens[after].Kind == Tok::LPar) - (Tokens[after].Kind == Tok::RPar);
                after = After(after);
            } while (open > 0 && KindAt(after) != Tok::Eof);
        }
        return KindAt(after) == Tok::Def;
    }
    // Return where a later definition, import or declaration begins among the tokens that an item took, or their end.
    // The heads that were read as those of the item's own clauses are not one, and neither is a definition in a list of them inside the item.
    uint32_t NextHead(uint32_t from, uint32_t to, std::span<const uint32_t> own) const {
        int lists = 0; // the braces and brackets that are open, from the first that opens a list of definitions
        Tok before = Tok::Eof;
        for (uint32_t i = from; i < to; before = Tokens[i].Kind, i = After(i)) {
            const Tok t = Tokens[i].Kind;
            if (t == Tok::LBraq || t == Tok::LCroc)
                lists += lists > 0 || t == Tok::LCroc || before == Tok::With || before == Tok::LetRec || before == Tok::Environment;
            else if (t == Tok::RBraq || t == Tok::RCroc) lists -= lists > 0;
            else if (lists == 0 && i != from && (t == Tok::Import || t == Tok::Declare || (HeadAt(i) && !std::ranges::contains(own, i)))) return i;
        }
        return to;
    }

    // Where an item begins: what is put back to parse it again.
    struct ItemStart {
        uint32_t Cur, Begin, LastEnd;
        size_t Orphans, Items, Diags, Refs, Pool, Heads;
    };
    // Parse one item, and return the form of its Hole when it is malformed. An unreadable item is skipped.
    template<class Item> std::optional<HoleForm> ParseItem(const Item &item) {
        Incomplete = false;
        try {
            item();
        } catch (const ParseError &) {
            Sync();
            return HoleForm::Unreadable;
        }
        return Incomplete ? std::optional(HoleForm::Incomplete) : std::nullopt;
    }
    // Make a Hole of a malformed item: see HoleForm. The form is that of the first try, if one was made.
    // In a list of definitions such an item ends before a later definition: it is parsed again with the text ending there.
    template<class Item> [[gnu::noinline]] void Mend(std::vector<Built> &out, const ItemStart &start, std::optional<HoleForm> form, const Item &item) {
        // An item inside one that is parsed again ends where it did, without the search.
        auto cut = Cuts.find(start.Cur);
        if (cut == Cuts.end()) {
            if (!form && !(form = ParseItem(item))) return;
            const bool defines = Frames.back() == Frame::StmtList || Frames.back() == Frame::DefList;
            if (const uint32_t head = defines ? NextHead(start.Cur, Cur, std::span(Heads).subspan(start.Heads)) : Cur; head != Cur)
                cut = Cuts.emplace(start.Cur, head).first;
        }
        if (cut != Cuts.end()) {
            Cur = start.Cur, LastEnd = start.LastEnd;
            Orphans.resize(start.Orphans), out.resize(start.Items), Diags.resize(start.Diags), Refs.Refs.resize(start.Refs), Refs.Pool.resize(start.Pool);
            const Tok hidden = std::exchange(Tokens[cut->second].Kind, Tok::Eof);
            form = ParseItem(item);
            Tokens[cut->second].Kind = hidden;
            if (!form) return;
        }
        out.resize(start.Items);
        const std::vector<Built> kids(Orphans.begin() + start.Orphans, Orphans.end());
        const uint32_t end = std::max(start.Begin, LastEnd);
        // Only an unreadable item keeps its text: an incomplete one keeps the item, and can hold the rest of the file.
        const std::string_view text = *form == HoleForm::Unreadable ? Src.substr(start.Begin, end - start.Begin) : std::string_view();
        out.push_back(Node(Kind::Hole, uint8_t(*form), 0, Terms.InternStr(text), kids, start.Begin, end));
    }

    // Parse the items of a list. This is kept out of the function that parses expressions, which runs for each of them.
    template<class Stop, class Item> [[gnu::noinline]] void ParseItems(std::vector<Built> &out, Stop stop, Item item) {
        while (!At(Tok::Eof) && !stop()) {
            const ItemStart start{Cur, Begin(), LastEnd, Orphans.size(), out.size(), Diags.size(), Refs.Refs.size(), Refs.Pool.size(), Heads.size()};
            const bool around = Incomplete;
            // Once an item has ended before a later definition, `Mend` makes the first try too: it knows where an item that is parsed again ends.
            std::optional<HoleForm> form;
            if (!Cuts.empty() || (form = ParseItem(item))) [[unlikely]]
                Mend(out, start, form, item);
            Heads.resize(start.Heads);
            Incomplete = around;
            if (Cur == start.Cur) Bump();
        }
    }

    void ParseStmtsInto(std::vector<Built> &out, Tok terminator) {
        ParseItems(out, [&] { return At(terminator); }, [&] { ParseStatement(out); });
    }

    uint16_t ParseVariants() {
        uint16_t variants = 0;
        for (; Peek() >= Tok::FloatMode && Peek() <= Tok::FixedPointMode; Bump()) variants |= VariantOf(Peek());
        return variants;
    }

    void ParseStatement(std::vector<Built> &out) {
        const uint32_t begin = Begin();
        const uint16_t variants = ParseVariants();
        switch (Peek()) {
            case Tok::Import: {
                Bump();
                Expect(Tok::LPar);
                const StrId spec = ExpectLexeme(Tok::String);
                Expect(Tok::RPar);
                Expect(Tok::EndDef);
                out.push_back(Node(Kind::Import, 0, variants, spec, {}, begin));
                return;
            }
            case Tok::Declare: {
                Bump();
                const StrId name = ExpectLexeme(Tok::Ident);
                if (At(Tok::Ident)) {
                    const Built key = LeafHere(Kind::Str);
                    const Built value = ExpectLeaf(Tok::String, Kind::Str);
                    Expect(Tok::EndDef);
                    out.push_back(Node(Kind::DeclareDef, 0, variants, name, {key, value}, begin));
                    return;
                }
                const Built value = ExpectLeaf(Tok::String, Kind::Str);
                Expect(Tok::EndDef);
                out.push_back(Node(Kind::Declare, 0, variants, name, {value}, begin));
                return;
            }
            case Tok::BDoc: out.push_back(ParseMdoc(variants)); return;
            default: break;
        }
        ParseDefinitionInto(out, begin, variants);
    }

    // Merge adjacent same-name clauses only.
    void ParseDefinitionInto(std::vector<Built> &out, uint32_t begin, uint16_t variants) {
        StrId name = 0;
        std::vector<Built> clauses{ParseClause(name)};
        while (SameNameClauseAhead(name, variants)) {
            ParseVariants();
            clauses.push_back(ParseClause(name));
        }
        out.push_back(Node(Kind::Definition, 0, variants, name, clauses, begin));
    }

    bool SameNameClauseAhead(StrId name, uint16_t variants) {
        const uint32_t saved_cur = Cur, saved_end = LastEnd;
        const uint16_t v = ParseVariants();
        const bool match = v == variants && At(Tok::Ident) && Terms.Str(name) == Text() && (PeekNext() == Tok::LPar || PeekNext() == Tok::Def);
        Cur = saved_cur;
        // Restore LastEnd so lookahead cannot extend later spans.
        LastEnd = saved_end;
        return match;
    }

    // Parameters can be patterns.
    Built ParseClause(StrId &name) {
        const uint32_t begin = Begin();
        Heads.push_back(Cur);
        name = ExpectLexeme(Tok::Ident);
        std::vector<Built> kids;
        if (Accept(Tok::LPar)) ParseArgsInto(kids);
        Expect(Tok::Def);
        kids.push_back(ParseExpr(0, Level::Expression));
        Expect(Tok::EndDef);
        return Node(Kind::Clause, kids, begin);
    }

    void ParseDefListInto(std::vector<Built> &out, Tok terminator) {
        const FrameGuard g(*this, Frame::DefList);
        ParseItems(
            out, [&] { return At(terminator); },
            [&] {
                const uint32_t begin = Begin();
                const uint16_t variants = ParseVariants();
                ParseDefinitionInto(out, begin, variants);
            }
        );
        Expect(terminator);
    }

    void ParseRecListInto(std::vector<Built> &out) {
        const FrameGuard g(*this, Frame::RecList);
        ParseItems(
            out, [&] { return At(Tok::RBraq) || At(Tok::Where); },
            [&] {
                const uint32_t begin = Begin();
                Expect(Tok::Delay1);
                const StrId name = ExpectLexeme(Tok::Ident);
                Expect(Tok::Def);
                const Built body = ParseExpr(0, Level::Expression);
                Expect(Tok::EndDef);
                out.push_back(Node(Kind::RecDef, 0, 0, name, {body}, begin));
            }
        );
    }

    Built ParseMdoc(uint16_t variants) {
        const uint32_t begin = Begin();
        Expect(Tok::BDoc);
        std::vector<Built> parts;
        while (!At(Tok::Eof) && !At(Tok::EDoc)) {
            switch (Peek()) {
                case Tok::DocChar: parts.push_back(LeafHere(Kind::MdocProse)); break;
                case Tok::BEqn: parts.push_back(ParseMdocExpr(Kind::MdocEquation, Tok::EEqn)); break;
                case Tok::BDgm: parts.push_back(ParseMdocExpr(Kind::MdocDiagram, Tok::EDgm)); break;
                case Tok::Notice: {
                    const uint32_t b = Begin();
                    Bump();
                    parts.push_back(Leaf(Kind::MdocNotice, 0, b));
                    break;
                }
                case Tok::BLst: parts.push_back(ParseMdocListing()); break;
                case Tok::BMetadata: {
                    const uint32_t b = Begin();
                    Bump();
                    const StrId name = ExpectLexeme(Tok::Ident);
                    Expect(Tok::EMetadata);
                    parts.push_back(Node(Kind::MdocMetadata, 0, 0, name, {}, b));
                    break;
                }
                default: Fail();
            }
        }
        Expect(Tok::EDoc);
        return Node(Kind::MdocBlock, 0, variants, 0, parts, begin);
    }

    Built ParseMdocExpr(Kind k, Tok closer) {
        const uint32_t begin = Begin();
        Bump();
        const Built e = ParseExpr(0, Level::Expression);
        Expect(closer);
        return Node(k, 0, 0, 0, {e}, begin);
    }

    Built ParseMdocListing() {
        const uint32_t begin = Begin();
        Expect(Tok::BLst);
        uint8_t form = 0;
        while (!At(Tok::Eof) && !At(Tok::ELst)) {
            const int attribute = int(Peek()) - int(Tok::LstDependencies);
            if (attribute < 0 || attribute > 2) FailWith(Code::SynBadListingAttribute);
            Bump();
            Expect(Tok::LstEq);
            Expect(Tok::LstQ);
            form = uint8_t((form | ListingSet(attribute)) & ~ListingValue(attribute));
            if (At(Tok::LstTrue)) form |= ListingValue(attribute);
            else if (!At(Tok::LstFalse)) Fail();
            Bump();
            Expect(Tok::LstQ);
        }
        Expect(Tok::ELst);
        return Node(Kind::MdocListing, form, 0, 0, {}, begin);
    }

    Built ParseExpr(uint16_t min_bp, Level level) {
        const DepthGuard guard(*this);
        Built lhs = ParsePrimary();
        // A missing operand begins before the next token.
        const uint32_t begin = Refs.Refs[lhs.R].OuterBegin;
        for (;;) {
            const Tok t = Peek();
            const OpRow &row = RowOf(t);
            if (row.Level == 0 || !Fits(row, level) || LeftBp(row) <= min_bp) break;
            lhs = ParseLed(lhs, t, row, level, begin);
        }
        return lhs;
    }

    Built ParseLed(Built lhs, Tok t, const OpRow &row, Level level, uint32_t begin) {
        const uint8_t form = row.Kind == Kind::Merge ? uint8_t(Text() == "+>" ? MergeSpelling::Plus : MergeSpelling::Colon) : 0;
        Bump();
        if (row.Shape == OpShape::Infix) {
            const Built rhs = ParseExpr(RightBp(row), level);
            return Node(row.Kind, form, 0, row.Kind == Kind::BinOp ? uint32_t(t) : 0, {lhs, rhs}, begin);
        }
        StrId member = 0;
        std::vector<Built> kids{lhs};
        if (row.Shape == OpShape::Suffix) Expect(Tok::LBraq);
        switch (row.Kind) {
            case Kind::Access: member = LexemeIfWritten(Tok::Ident); break;
            case Kind::Apply: ParseArgsInto(kids); break;
            case Kind::ModifLocalDef: ParseDefListInto(kids, Tok::RCroc); break;
            case Kind::With: ParseDefListInto(kids, Tok::RBraq); break;
            case Kind::LetRec:
                ParseRecListInto(kids);
                if (Accept(Tok::Where)) ParseDefListInto(kids, Tok::RBraq);
                else Expect(Tok::RBraq);
                break;
            default: break;
        }
        return Node(row.Kind, 0, 0, member, kids, begin);
    }

    // Parse arguments or patterns up to and including the closing parenthesis.
    void ParseArgsInto(std::vector<Built> &out) {
        const FrameGuard g(*this, Frame::ArgList);
        do out.push_back(ParseExpr(0, Level::Argument));
        while (Accept(Tok::Par));
        Expect(Tok::RPar);
    }

    Built ParsePrimary() {
        const uint32_t begin = Begin();
        const Tok t = Peek();
        switch (t) {
            case Tok::Int: return LeafHere(Kind::Int);
            case Tok::Float: return LeafHere(Kind::Real);
            // Treat bare minus as a primitive unless followed by a literal or identifier.
            case Tok::Add:
            case Tok::Sub: {
                const Tok next = PeekNext();
                if (next == Tok::Int || next == Tok::Float) return SignedLiteral(begin, next);
                if (t == Tok::Sub && next == Tok::Ident) {
                    Bump();
                    const StrId name = ExpectLexeme(Tok::Ident);
                    return Leaf(Kind::NegIdent, name, begin);
                }
                return PrimHere();
            }
            case Tok::Ident: return LeafHere(Kind::Ident);
            case Tok::LPar: {
                Bump();
                Built inner = ParseExpr(0, Level::Expression);
                Expect(Tok::RPar);
                // Preserve grouping in ref spans.
                Refs.SetOuter(inner.R, begin, LastEnd);
                return inner;
            }
            case Tok::Lambda: return ParseLambda(begin);
            case Tok::LCroc: return ParseModulation(begin);
            case Tok::Case: return ParseCase(begin);
            case Tok::FFunction: return ParseFFun(begin);
            case Tok::FConstant:
            case Tok::FVariable: return ParseForeignValue(begin, t);
            case Tok::Environment: {
                Bump();
                Expect(Tok::LBraq);
                std::vector<Built> stmts;
                {
                    const FrameGuard g(*this, Frame::StmtList);
                    ParseStmtsInto(stmts, Tok::RBraq);
                }
                Expect(Tok::RBraq);
                return Node(Kind::Environment, stmts, begin);
            }
            case Tok::Waveform: return ParseWaveform(begin);
            case Tok::Route: return ParseRoute(begin);
            case Tok::Inputs:
            case Tok::Outputs: {
                Bump();
                Expect(Tok::LPar);
                const Built e = ParseExpr(0, Level::Expression);
                Expect(Tok::RPar);
                return Node(t == Tok::Inputs ? Kind::Inputs : Kind::Outputs, 0, 0, 0, {e}, begin);
            }
            default: break;
        }
        if (const CallRow *call = CallOf(t)) return ParseCall(*call, t, begin);
        return PrimHere();
    }

    Built PrimHere() {
        const uint32_t begin = Begin();
        const Tok t = Peek();
        const Prim p = PrimForToken(t);
        // A missing operand is an empty Hole, after the text before it.
        if (p == Prim::Count_) {
            Lack();
            return Node(Kind::Hole, uint8_t(HoleForm::Missing), 0, Terms.InternStr(""), {}, LastEnd, LastEnd);
        }
        const auto form = uint8_t(t == Tok::PowFun ? PowSpelling::Fun : PowSpelling::Caret);
        Bump();
        return Node(Kind::Prim, form, 0, uint32_t(p), {}, begin);
    }

    // Store binding parameters as Str.
    Built ParseLambda(uint32_t begin) {
        Bump();
        Expect(Tok::LPar);
        std::vector<Built> kids;
        do kids.push_back(ExpectLeaf(Tok::Ident, Kind::Str));
        while (Accept(Tok::Par));
        Expect(Tok::RPar);
        Expect(Tok::Dot);
        Expect(Tok::LPar);
        kids.push_back(ParseExpr(0, Level::Expression));
        Expect(Tok::RPar);
        return Node(Kind::Lambda, kids, begin);
    }

    Built ParseModulation(uint32_t begin) {
        Bump();
        std::vector<Built> kids;
        do {
            const uint32_t mb = Begin();
            const StrId name = ExpectLexeme(Tok::String);
            std::vector<Built> value;
            if (Accept(Tok::Seq)) value.push_back(ParseExpr(0, Level::Argument));
            kids.push_back(Node(Kind::Modulator, 0, 0, name, value, mb));
        } while (Accept(Tok::Par));
        Expect(Tok::LApply);
        kids.push_back(ParseExpr(0, Level::Expression));
        Expect(Tok::RCroc);
        return Node(Kind::Modulation, kids, begin);
    }

    Built ParseCase(uint32_t begin) {
        Bump();
        Expect(Tok::LBraq);
        std::vector<Built> rules;
        {
            const FrameGuard g(*this, Frame::RuleList);
            ParseItems(rules, [&] { return At(Tok::RBraq); }, [&] { rules.push_back(ParseRule()); });
        }
        Expect(Tok::RBraq);
        if (rules.empty()) Diags.push_back({.Code = Code::SynEmptyCase, .File = File, .Begin = begin, .End = LastEnd});
        return Node(Kind::Case, rules, begin);
    }

    Built ParseRule() {
        const uint32_t begin = Begin();
        Expect(Tok::LPar);
        std::vector<Built> kids;
        ParseArgsInto(kids);
        Expect(Tok::Arrow);
        kids.push_back(ParseExpr(0, Level::Expression));
        Expect(Tok::EndDef);
        return Node(Kind::Rule, kids, begin);
    }

    Built ParseFFun(uint32_t begin) {
        Bump();
        Expect(Tok::LPar);
        std::vector<Built> kids;
        kids.push_back(ExpectTypeName(/*allow_any=*/false)); // return type
        do kids.push_back(ExpectLeaf(Tok::Ident, Kind::Str));
        while (Accept(Tok::Or));
        const auto name_count = uint8_t(kids.size() - 1);
        if (name_count > 4) Fail();
        Expect(Tok::LPar);
        if (!At(Tok::RPar)) {
            do kids.push_back(ExpectTypeName(/*allow_any=*/true));
            while (Accept(Tok::Par));
        }
        Expect(Tok::RPar);
        Expect(Tok::Par);
        kids.push_back(ExpectFString());
        Expect(Tok::Par);
        kids.push_back(ExpectLeaf(Tok::String, Kind::Str));
        Expect(Tok::RPar);
        return Node(Kind::FFun, name_count, 0, 0, kids, begin);
    }

    Built ExpectTypeName(bool allow_any) {
        if (At(Tok::IntCast) || At(Tok::FloatCast) || (allow_any && At(Tok::NoTypeCast))) return LeafHere(Kind::Str);
        Fail();
    }
    Built ExpectFString() {
        if (At(Tok::String) || At(Tok::FString)) return LeafHere(Kind::Str);
        Fail();
    }

    Built ParseForeignValue(uint32_t begin, Tok t) {
        Bump();
        Expect(Tok::LPar);
        if (!At(Tok::IntCast) && !At(Tok::FloatCast)) Fail();
        const auto type = uint8_t(At(Tok::IntCast) ? FType::Int : FType::Float);
        Bump();
        const StrId name = ExpectLexeme(Tok::Ident);
        Expect(Tok::Par);
        const Built include = ExpectFString();
        Expect(Tok::RPar);
        return Node(t == Tok::FConstant ? Kind::FConst : Kind::FVar, type, 0, name, {include}, begin);
    }

    Built ParseWaveform(uint32_t begin) {
        Bump();
        Expect(Tok::LBraq);
        std::vector<Built> kids;
        do kids.push_back(ParseNumber());
        while (Accept(Tok::Par));
        Expect(Tok::RBraq);
        return Node(Kind::Waveform, kids, begin);
    }

    Built ParseNumber() {
        const uint32_t begin = Begin();
        if (At(Tok::Add) || At(Tok::Sub)) {
            const Tok next = PeekNext();
            if (next != Tok::Int && next != Tok::Float) Fail();
            return SignedLiteral(begin, next);
        }
        if (At(Tok::Int)) return LeafHere(Kind::Int);
        if (At(Tok::Float)) return LeafHere(Kind::Real);
        Fail();
    }

    Built SignedLiteral(uint32_t begin, Tok next) {
        const char sign = At(Tok::Sub) ? '-' : '+';
        Bump();
        // The lexeme is the sign and the digits, without the whitespace and comments between them.
        const StrId lex = Terms.InternStr(sign + std::string(Text()));
        Bump();
        return Leaf(next == Tok::Int ? Kind::Int : Kind::Real, lex, begin);
    }

    Built ParseRoute(uint32_t begin) {
        Bump();
        Expect(Tok::LPar);
        std::vector<Built> kids;
        kids.push_back(ParseExpr(0, Level::Argument));
        Expect(Tok::Par);
        kids.push_back(ParseExpr(0, Level::Argument));
        if (Accept(Tok::Par)) kids.push_back(ParseExpr(0, Level::Expression));
        Expect(Tok::RPar);
        return Node(Kind::Route, kids, begin);
    }

    // Parse `keyword(name, arguments...)`.
    Built ParseCall(const CallRow &call, Tok t, uint32_t begin) {
        Bump();
        Expect(Tok::LPar);
        const StrId name = LexemeIfWritten(call.Name);
        std::vector<Built> kids;
        for (size_t i = 0; i < call.Args; ++i) {
            Expect(Tok::Par);
            kids.push_back(ParseExpr(0, call.LevelOf(i)));
        }
        Expect(Tok::RPar);
        return Node(call.Kind, uint8_t(int(t) - int(call.First)), 0, name, kids, begin);
    }
};

} // namespace

ParseResult Parse(Terms &terms, std::string_view src, uint32_t file_index) { return Parser(terms, src, file_index).Run(); }

ParseResult ParseExpression(Terms &terms, std::string_view text) {
    Parser p(terms, text, 0);
    ParseResult out;
    try {
        const Built e = p.ParseExpr(0, Level::Expression);
        if (!p.At(Tok::Eof)) p.Fail();
        if (p.Diags.empty()) out.Root = e.V, out.Refs = p.Refs.Finish(e.R);
    } catch (const ParseError &) {}
    out.Tokens = std::move(p.Tokens);
    out.Diags = std::move(p.Diags);
    return out;
}

} // namespace faustlens
