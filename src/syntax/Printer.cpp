#include "syntax/Printer.h"

#include "syntax/Lexer.h"

#include <format>

namespace faustlens {
namespace {

// Parenthesize lower-precedence operands of postfix and suffix operators.
constexpr uint8_t PostfixFloor = 12;
constexpr uint8_t SuffixFloor = 1;

enum class Side { Left, Right };

uint8_t MinPrecFor(const OpRow &parent, Side side) {
    switch (parent.Shape) {
        case OpShape::Postfix: return PostfixFloor;
        case OpShape::Suffix: return SuffixFloor;
        case OpShape::Infix: break;
    }
    const bool disfavoured = (side == Side::Left) ? parent.Assoc == Assoc::Right : parent.Assoc == Assoc::Left;
    return uint8_t(parent.Level + (disfavoured ? 1 : 0));
}

struct Printer {
    const Terms &T;
    Sink &Sink;
    uint32_t Depth = 0;

    void Render(ValueId v, const Ctx &ctx) {
        Sink.Enter(v, ctx);
        struct Exit {
            faustlens::Sink &Sink;
            ~Exit() { Sink.Leave(); }
        } exit{Sink};
        const OpRow &row = RowOf(T, v);
        const bool parens = NeedsParens(row, ctx);
        const bool grouped = parens || Sink.AlreadyGrouped(v);
        if (Sink.Retain(v, parens)) return;
        // Bound recursion for terms constructed by edits.
        if (Depth >= MaxTermDepth) return;
        ++Depth;
        if (parens) Sink.Print("(");
        Own(v, grouped ? Ctx{0, Level::Expression, ctx.Indent, ctx.Name} : ctx);
        if (parens) Sink.Print(")");
        --Depth;
    }

    void P(std::string_view s) { Sink.Print(s); }
    void Lexeme(ValueId v) { P(T.Lexeme(v)); }

    void Variants(uint32_t variants) {
        for (const Tok t : {Tok::FloatMode, Tok::DoubleMode, Tok::QuadMode, Tok::FixedPointMode}) {
            if (!(variants & VariantOf(t))) continue;
            P(TokenText(t));
            P(" ");
        }
    }
    void Newline(uint32_t indent) {
        P("\n");
        P(std::string(indent, ' '));
    }

    Ctx Operand(ValueId v, Side side, const Ctx &ctx) const { return {MinPrecFor(RowOf(T, v), side), ctx.Level, ctx.Indent, 0}; }
    static Ctx Fresh(Level level, uint32_t indent) { return {0, level, indent, 0}; }

    void CommaList(std::span<const ValueId> kids, const Ctx &ctx) {
        for (size_t i = 0; i < kids.size(); ++i) {
            if (i > 0) P(",");
            Render(kids[i], ctx);
        }
    }

    void Lines(std::span<const ValueId> kids, uint32_t indent) {
        for (const ValueId k : kids) {
            Newline(indent);
            Render(k, Fresh(Level::Expression, indent));
        }
    }
    void Block(std::string_view head, std::span<const ValueId> kids, uint32_t ind) {
        P(head);
        Lines(kids, ind + 4);
        Newline(ind);
        P("}");
    }

    // Print binders or patterns, and what they apply to.
    void Rule(std::string_view open, std::string_view arrow, std::string_view close, std::span<const ValueId> kids, const Ctx &binders) {
        P(open);
        CommaList(kids.first(kids.size() - 1), binders);
        P(arrow);
        Render(kids.back(), Fresh(Level::Expression, binders.Indent));
        P(close);
    }

    void Own(ValueId v, const Ctx &ctx) {
        const Node &n = T.Get(v);
        const auto kids = T.Children(v);
        const uint32_t ind = ctx.Indent, inner = ctx.Indent + 4;
        switch (T.KindOf(v)) {
            case Kind::Program:
                for (uint32_t i = 0; i < kids.size(); ++i) {
                    if (i > 0) Newline(ind);
                    Render(kids[i], Fresh(Level::Expression, ind));
                }
                return;

            case Kind::Import:
                Variants(n.Aux);
                P("import(");
                Lexeme(v);
                P(");");
                return;
            case Kind::Declare:
            case Kind::DeclareDef:
                Variants(n.Aux);
                P("declare ");
                Lexeme(v);
                for (const ValueId k : kids) {
                    P(" ");
                    Render(k, ctx);
                }
                P(";");
                return;

            case Kind::Definition: {
                Ctx c = Fresh(Level::Expression, ind);
                c.Name = n.Payload;
                for (uint32_t i = 0; i < kids.size(); ++i) {
                    if (i > 0) Newline(ind);
                    // Repeat the prefix so clauses merge after reparsing.
                    Variants(n.Aux);
                    Render(kids[i], c);
                }
                return;
            }
            case Kind::Clause: {
                P(T.Str(ctx.Name));
                const auto params = kids.first(kids.size() - 1);
                if (!params.empty()) {
                    P("(");
                    CommaList(params, Fresh(Level::Argument, ind));
                    P(")");
                }
                P(" = ");
                Render(kids.back(), Fresh(Level::Expression, ind));
                P(";");
                return;
            }
            case Kind::RecDef:
                P("'");
                Lexeme(v);
                P(" = ");
                Render(kids[0], Fresh(Level::Expression, ind));
                P(";");
                return;

            case Kind::MdocBlock:
                Variants(n.Aux);
                P("<mdoc>");
                for (const ValueId k : kids) Render(k, ctx);
                P("</mdoc>");
                return;
            case Kind::MdocProse: Lexeme(v); return;
            case Kind::MdocEquation:
            case Kind::MdocDiagram: {
                const bool eqn = T.KindOf(v) == Kind::MdocEquation;
                P(eqn ? "<equation>" : "<diagram>");
                Render(kids[0], Fresh(Level::Expression, ind));
                P(eqn ? "</equation>" : "</diagram>");
                return;
            }
            case Kind::MdocMetadata:
                P("<metadata>");
                Lexeme(v);
                P("</metadata>");
                return;
            case Kind::MdocNotice: P("<notice/>"); return;
            case Kind::MdocListing: {
                P("<listing");
                // Emit each quoted attribute atomically to preserve its token boundary.
                for (int i = 0; i < 3; ++i) {
                    if (!(n.Form & ListingSet(i))) continue;
                    P(std::format(" {}=\"{}\"", TokenText(Tok(int(Tok::LstDependencies) + i)), (n.Form & ListingValue(i)) ? "true" : "false"));
                }
                P("/>");
                return;
            }

            case Kind::Seq:
            case Kind::Par:
            case Kind::Split:
            case Kind::Merge:
            case Kind::RecComp:
            case Kind::BinOp: {
                const OpRow &row = RowOf(T, v);
                Render(kids[0], Operand(v, Side::Left, ctx));
                if (!Sink.Join(v)) {
                    if (row.Spaced) P(" ");
                    P(OperatorText(v));
                    if (row.Spaced) P(" ");
                }
                Render(kids[1], Operand(v, Side::Right, ctx));
                return;
            }
            case Kind::Delay1:
                Render(kids[0], Operand(v, Side::Left, ctx));
                P("'");
                return;
            case Kind::NegIdent:
                P("-");
                Lexeme(v);
                return;

            case Kind::With:
                Render(kids[0], Operand(v, Side::Left, ctx));
                Block(" with {", kids.subspan(1), ind);
                return;
            case Kind::LetRec: {
                // Split at the first Definition to retain recovery holes on the recursion side.
                uint32_t rec_end = 1;
                while (rec_end < kids.size() && T.KindOf(kids[rec_end]) != Kind::Definition) ++rec_end;
                Render(kids[0], Operand(v, Side::Left, ctx));
                P(" letrec {");
                Lines(kids.subspan(1, rec_end - 1), inner);
                if (rec_end < kids.size()) {
                    Newline(inner);
                    P("where");
                    Lines(kids.subspan(rec_end), inner);
                }
                Newline(ind);
                P("}");
                return;
            }
            case Kind::ModifLocalDef:
                Render(kids[0], Operand(v, Side::Left, ctx));
                P("[");
                for (size_t i = 1; i < kids.size(); ++i) {
                    if (i > 1) P(" ");
                    Render(kids[i], Fresh(Level::Expression, ind));
                }
                P("]");
                return;

            case Kind::Apply:
                Render(kids[0], Operand(v, Side::Left, ctx));
                P("(");
                CommaList(kids.subspan(1), Fresh(Level::Argument, ind));
                P(")");
                return;
            case Kind::Access:
                Render(kids[0], Operand(v, Side::Left, ctx));
                P(".");
                Lexeme(v);
                return;
            case Kind::Lambda: Rule("\\(", ").(", ")", kids, ctx); return;
            case Kind::Case: Block("case {", kids, ind); return;
            case Kind::Rule: Rule("(", ") => ", ";", kids, Fresh(Level::Argument, ind)); return;
            case Kind::Modulation: Rule("[", " -> ", "]", kids, ctx); return;
            case Kind::Modulator:
                Lexeme(v);
                if (!kids.empty()) {
                    P(": ");
                    Render(kids[0], Fresh(Level::Argument, ind));
                }
                return;
            case Kind::Inputs:
            case Kind::Outputs:
                P(T.KindOf(v) == Kind::Inputs ? "inputs(" : "outputs(");
                Render(kids[0], Fresh(Level::Expression, ind));
                P(")");
                return;
            case Kind::Environment: Block("environment {", kids, ind); return;
            case Kind::Waveform:
                P("waveform{");
                CommaList(kids, Fresh(Level::Argument, ind));
                P("}");
                return;
            case Kind::Route:
                P("route(");
                Render(kids[0], Fresh(Level::Argument, ind));
                if (!Sink.Join(v)) P(",");
                Render(kids[1], Fresh(Level::Argument, ind));
                if (kids.size() > 2) {
                    if (!Sink.Join(v)) P(",");
                    Render(kids[2], Fresh(Level::Expression, ind));
                }
                P(")");
                return;

            // An incomplete item prints whole, and so with the token that was missing.
            case Kind::Hole:
                if (n.Form == uint8_t(HoleForm::Incomplete)) Render(kids[0], ctx);
                else Lexeme(v);
                return;

            case Kind::Int:
            case Kind::Real:
            case Kind::Ident:
            case Kind::Str: Lexeme(v); return;
            case Kind::Prim: P(n.Payload == uint32_t(Prim::Pow) && n.Form == uint8_t(PowSpelling::Fun) ? "pow" : PrimText(Prim(n.Payload))); return;

            case Kind::FFun: {
                const uint32_t names = n.Form;
                P("ffunction(");
                Render(kids[0], ctx);
                P(" ");
                for (uint32_t i = 0; i < names; ++i) {
                    if (i > 0) P("|");
                    Render(kids[1 + i], ctx);
                }
                P("(");
                CommaList(kids.subspan(1 + names, kids.size() - names - 3), ctx);
                P("),");
                CommaList(kids.last(2), ctx);
                P(")");
                return;
            }
            case Kind::FConst:
            case Kind::FVar:
                P(T.KindOf(v) == Kind::FConst ? "fconstant(" : "fvariable(");
                P(FType(n.Form) == FType::Int ? "int" : "float");
                P(" ");
                Lexeme(v);
                P(",");
                Render(kids[0], ctx);
                P(")");
                return;

            case Kind::Component:
            case Kind::Library:
            case Kind::Button:
            case Kind::Checkbox:
            case Kind::NumericWidget:
            case Kind::Bargraph:
            case Kind::SoundfileBox:
            case Kind::Group:
            case Kind::Iterate: {
                const CallRow &call = *CallOf(T.KindOf(v));
                P(TokenText(Tok(int(call.First) + n.Form)));
                P("(");
                Lexeme(v);
                for (size_t i = 0; i < kids.size(); ++i) {
                    P(",");
                    Render(kids[i], Fresh(call.LevelOf(i), ind));
                }
                P(")");
                return;
            }
            case Kind::Count_: break;
        }
    }

    std::string_view OperatorText(ValueId v) const {
        if (T.KindOf(v) == Kind::Merge) return T.Get(v).Form == uint8_t(MergeSpelling::Plus) ? "+>" : ":>";
        return TokenText(RowOf(T, v).Tok);
    }
};

struct StringSink : Sink {
    std::string Out;
    size_t Anchor = 0;

    void Print(std::string_view s) override { AppendUnfused(Out, Anchor, s); }
};

} // namespace

void Render(const Terms &terms, ValueId v, const Ctx &ctx, Sink &sink) { Printer{terms, sink}.Render(v, ctx); }

std::string PrintTerm(const Terms &terms, ValueId v, const Ctx &ctx) {
    StringSink sink;
    Render(terms, v, ctx, sink);
    return std::move(sink.Out);
}

} // namespace faustlens
