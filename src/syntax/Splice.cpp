#include "syntax/Splice.h"

#include "syntax/Lexer.h"

#include <algorithm>
#include <format>

namespace faustlens {
namespace {

// Match printer traversal to refs in preorder.
// Collect the context of each ref, in order.
struct CtxCollector : Sink {
    const Terms &Terms;
    const RefTree &Refs;
    std::vector<Ctx> Out;

    CtxCollector(const faustlens::Terms &t, const RefTree &r) : Terms(t), Refs(r) {}
    void Print(std::string_view) override {}
    void Enter(ValueId v, const Ctx &ctx) override {
        auto last = RefId(Out.size());
        // An unreadable item is printed as its text, without the refs inside it.
        if (Terms.KindOf(v) == Kind::Hole && Terms.Get(v).Form == uint8_t(HoleForm::Unreadable))
            while (!Refs.Children(last).empty()) last = Refs.Children(last).back();
        Out.resize(last + 1, ctx);
    }
    // Use top-level precedence inside retained parentheses to preserve identity splices.
    bool AlreadyGrouped(ValueId) override {
        if (Out.empty() || Out.size() > Refs.Refs.size()) return false;
        const TermRef &t = Refs.Refs[Out.size() - 1];
        return t.OuterBegin != t.SpanBegin || t.OuterEnd != t.SpanEnd;
    }
};

// Return the source token that ends at an offset, or nothing.
std::string_view TokenEndingAt(const SpliceContext &sc, uint32_t at) {
    const auto it = std::ranges::lower_bound(sc.Tokens, at, {}, &Token::End);
    return at == 0 || it == sc.Tokens.end() || it->End != at ? std::string_view() : sc.Src.substr(it->Begin, at - it->Begin);
}

struct SpliceSink : Sink {
    const SpliceContext &Sc;
    std::string_view S;
    const RefTree &Refs;
    const TermRef &Target;
    struct Piece {
        uint32_t Begin = 0, End = 0;
        std::string Text;
        bool Retained = false;
    };
    std::span<const SourceLink> Links;
    bool Explicit = false;
    std::vector<uint32_t> Path, NextChild;
    Ctx Destination;
    std::vector<Piece> Pieces;
    std::vector<std::pair<uint32_t, uint32_t>> Retained;
    uint32_t ClaimCursor = 0, Cursor = 0;
    const SpliceContext::Gap *Model = nullptr; // spacing for new operators
    std::string Pending;
    size_t Anchor = 0;
    EditScript Script;

    SpliceSink(const SpliceContext &context, RefId t, std::span<const SourceLink> links = {}, bool explicit_links = false)
        : Sc(context), S(context.Src), Refs(context.Refs), Target(context.Refs.Refs[t]), Links(links), Explicit(explicit_links), ClaimCursor(Target.OuterBegin),
          Cursor(Target.OuterBegin) {}

    void Enter(ValueId, const Ctx &ctx) override {
        if (!NextChild.empty()) Path.push_back(NextChild.back()++);
        NextChild.push_back(0);
        Destination = ctx;
    }
    void Leave() override {
        NextChild.pop_back();
        if (!Path.empty()) Path.pop_back();
    }
    void Print(std::string_view text) override { Pieces.push_back({0, 0, std::string(text), false}); }

    void Keep(uint32_t begin, uint32_t end) {
        Pieces.push_back({begin, end, {}, true});
        Retained.emplace_back(begin, end);
        ClaimCursor = std::max(ClaimCursor, end);
    }

    bool Retain(ValueId v, bool needs_parens) override {
        const RefId r = Claim(v);
        if (r == NoRef) return false;
        const TermRef &ref = Refs.Refs[r];
        if (const auto *gap = Sc.GapTo(ref.OuterBegin); gap != nullptr && gap->Begin >= Target.OuterBegin && gap->Lead < gap->End) Keep(gap->Lead, gap->End);
        if (ref.OuterBegin != ref.SpanBegin || ref.OuterEnd != ref.SpanEnd) {
            Keep(ref.OuterBegin, ref.OuterEnd);
            return true;
        }
        // Wrap retained expressions used as arguments when commas occur below their root.
        const bool grammar_changes = Destination.Level == Level::Argument && Sc.Ctxs[r].Level == Level::Expression && RowOf(Sc.Terms, v).Level != 0;
        if (needs_parens || grammar_changes) Print("(");
        Keep(ref.SpanBegin, ref.SpanEnd);
        if (needs_parens || grammar_changes) Print(")");
        return true;
    }

    bool Join(ValueId v) override {
        const Node &op = Sc.Terms.Get(v);
        const auto comma = [](const Node &t) { return Kind{t.Kind} == Kind::Par || Kind{t.Kind} == Kind::Route; };
        const auto same = [&](const SpliceContext::Gap &gap) {
            const Node &other = Sc.Terms.Get(gap.Of);
            return (comma(op) && comma(other)) || (other.Kind == op.Kind && other.Form == op.Form && other.Payload == op.Payload);
        };
        if (const auto *gap = Sc.GapFrom(ClaimCursor); gap != nullptr && gap->End <= Target.OuterEnd && same(*gap)) {
            Model = gap;
            Keep(gap->Begin, gap->Lead);
            return true;
        }
        if (Model == nullptr || !same(*Model)) {
            // Try the target's own operator, then the ones on either side of the target.
            Model = nullptr;
            const auto kids = Refs.Children(RefId(&Target - Refs.Refs.data()));
            for (const auto *gap : {kids.empty() ? nullptr : Sc.GapFrom(Refs.Refs[kids[0]].OuterEnd), Sc.GapTo(Target.OuterBegin), Sc.GapFrom(Target.OuterEnd)})
                if (Model == nullptr && gap != nullptr && same(*gap)) Model = gap;
        }
        if (Model == nullptr) return false;
        Print(WithoutComments(Model->Begin, Model->Lead));
        return true;
    }

    std::string WithoutComments(uint32_t begin, uint32_t end) const {
        std::string out;
        for (auto it = std::ranges::upper_bound(Sc.Tokens, begin, {}, &Token::End); it != Sc.Tokens.end() && it->Begin < end; ++it) {
            if (IsComment(it->Kind)) continue;
            const std::string_view text = S.substr(it->Begin, it->End - it->Begin);
            // Join the blanks on either side of a comment.
            if (it->Kind == Tok::Whitespace && !out.empty() && out.back() == ' ') {
                if (!text.contains('\n')) continue;
                out.erase(out.find_last_not_of(" \t") + 1);
            }
            out.append(text);
        }
        return out;
    }

    EditScript Finish() {
        std::ranges::sort(Retained);
        std::vector<std::pair<uint32_t, uint32_t>> regions;
        for (const auto &[begin, end] : Retained) {
            if (regions.empty() || begin > regions.back().second) regions.emplace_back(begin, end);
            else regions.back().second = std::max(regions.back().second, end);
        }
        Retained = std::move(regions);
        for (const Piece &piece : Pieces) {
            if (piece.Retained) RetainSpan(piece.Begin, piece.End);
            else Append(piece.Text);
        }
        Flush(Target.OuterEnd);
        return std::move(Script);
    }

    // Return the first matching ref at or after the cursor, or the first within the target.
    RefId Claim(ValueId v) const {
        if (Explicit) {
            for (const SourceLink &link : Links) {
                if (link.Path != Path || link.Source >= Refs.Refs.size()) continue;
                const TermRef &ref = Refs.Refs[link.Source];
                if (ref.ValueId == v && ref.OuterBegin >= Target.OuterBegin && ref.OuterEnd <= Target.OuterEnd) return link.Source;
            }
            return NoRef;
        }
        const std::vector<RefId> *list = Sc.Claims(v);
        if (list == nullptr) return NoRef;
        // Include both bounds so ancestors sharing the target start and the target itself qualify.
        const auto outer_begin = [this](RefId r) { return Refs.Refs[r].OuterBegin; };
        const auto begin = std::ranges::lower_bound(*list, Target.OuterBegin, {}, outer_begin);
        const auto end = std::ranges::upper_bound(begin, list->end(), Target.OuterEnd, {}, outer_begin);

        RefId first = NoRef;
        for (auto it = begin; it != end; ++it) {
            if (Refs.Refs[*it].OuterEnd > Target.OuterEnd) continue;
            if (first == NoRef) first = *it;
            if (Refs.Refs[*it].OuterBegin >= ClaimCursor) return *it;
        }
        return first;
    }

    void RetainSpan(uint32_t begin, uint32_t end) {
        if (begin >= Cursor) {
            Flush(begin);
            Cursor = end;
        } else {
            Append(S.substr(begin, end - begin));
        }
    }

    void Append(std::string_view text) { AppendUnfused(Pending, Anchor, text); }

    void Flush(uint32_t upto) {
        const std::string_view original = S.substr(Cursor, upto - Cursor);
        if (original != Pending) {
            std::string text = Salvage(Pending, Cursor, upto);
            // Check newly adjacent source tokens after an empty replacement.
            if (WouldFuse(TokenEndingAt(Sc, Cursor), text.empty() ? S.substr(upto) : text)) text.insert(text.begin(), ' ');
            if (!text.empty() && WouldFuse(text, S.substr(upto))) text += ' ';
            Script.push_back({Cursor, upto, std::move(text)});
        }
        Pending.clear();
        Anchor = 0;
        Cursor = upto;
    }

    // Preserve comments in gaps between retained spans.
    std::string Salvage(std::string_view text, uint32_t begin, uint32_t end) const {
        const TokenVector &tokens = Sc.Tokens;
        const auto first = std::ranges::upper_bound(tokens, begin, {}, &Token::End);

        const auto content = std::ranges::find_if_not(first, tokens.end(), IsTrivia, &Token::Kind);
        const uint32_t pivot = content == tokens.end() ? end : std::min(end, content->Begin);
        std::string before, after;
        for (auto it = first; it != tokens.end() && it->Begin < end; ++it) {
            if (!IsComment(it->Kind)) continue;
            // Exclude every retained region from comment salvage, including regions emitted later.
            const auto kept = std::ranges::upper_bound(Retained, it->Begin, {}, &std::pair<uint32_t, uint32_t>::first);
            if (kept != Retained.begin() && std::prev(kept)->second >= it->End) continue;
            const std::string_view comment = S.substr(it->Begin, it->End - it->Begin);
            // A line comment keeps its newline and the indentation of what follows.
            const auto next = std::next(it);
            const std::string_view space = it->Kind == Tok::BlockComment ? " " :
                next->Kind == Tok::Whitespace                            ? S.substr(next->Begin, next->End - next->Begin) :
                                                                           "\n";
            if (it->Begin < pivot) {
                if (before.empty() || before.back() == '/') before += ' ';
                before.append(comment);
                if (it->Kind == Tok::LineComment) before.append(space);
            } else {
                after.append(comment);
                after.append(space);
            }
        }
        if (before.empty() && after.empty()) return std::string(text);
        if (!before.empty() && before.back() != '/' && text.starts_with(' ')) text.remove_prefix(1);
        return std::format("{}{}{}", before, text, after);
    }
};

// Return the blanks that the line of an offset begins with.
std::string_view LineIndent(const SpliceContext &sc, uint32_t at) {
    const std::string_view line = sc.Src.substr(*std::prev(std::ranges::upper_bound(sc.LineStarts, at)));
    return line.substr(0, line.find_first_not_of(" \t"));
}

// Write source for another line: each later line begins with the blanks of that line, in place of as many as the line of the source begins with.
std::string Moved(const SpliceContext &sc, uint32_t begin, uint32_t end, std::string_view to) {
    const std::string_view from = LineIndent(sc, begin);
    std::string out;
    for (auto it = std::ranges::lower_bound(sc.Tokens, begin, {}, &Token::Begin); it != sc.Tokens.end() && it->Begin < end; ++it) {
        const std::string_view text = sc.Src.substr(it->Begin, it->End - it->Begin);
        // A line that begins inside a string or a comment is left as it is, and so is a line of blanks.
        const size_t line = it->Kind == Tok::Whitespace ? text.rfind('\n') : text.npos;
        if (line == text.npos) out += text;
        else out.append(text.substr(0, line + 1)).append(to).append(text.substr(std::min(line + 1 + from.size(), text.size())));
    }
    return out;
}

// Write the definition of an extraction: the text of the target, under the call that takes its place.
Replacement Definition(const SpliceContext &sc, const Edit &edit) {
    const std::string_view src = sc.Src;
    const TermRef &stage = sc.Refs.Refs[edit.Target], &into = sc.Refs.Refs[edit.Into];
    const auto blank = [&](uint32_t begin, uint32_t end) { return src.substr(begin, end - begin).find_first_not_of(" \t\r\n") == src.npos; };
    // Parentheses go, unless they hold a comment beside the expression.
    const bool bare = stage.OuterBegin == stage.SpanBegin || (blank(stage.OuterBegin + 1, stage.SpanBegin) && blank(stage.SpanEnd, stage.OuterEnd - 1));
    const uint32_t begin = bare ? stage.SpanBegin : stage.OuterBegin, end = bare ? stage.SpanEnd : stage.OuterEnd;
    const auto define = [&](std::string_view indent) { return std::format("{} = {};", edit.Spelling, Moved(sc, begin, end, indent)); };

    // A new line ends as the lines of the source do, and begins with a tab more where the source has lines that begin with tabs.
    const std::string_view nl = src.contains("\r\n") ? "\r\n" : "\n", step = src.contains("\n\t") ? "\t" : "    ";
    const auto parts = sc.Refs.Children(edit.Into);
    const TermRef &last = sc.Refs.Refs[parts.back()];
    if (sc.Terms.KindOf(into.ValueId) != Kind::With) {
        // A definition that begins its line gets a `with` on lines of its own.
        const std::string_view indent = LineIndent(sc, into.SpanBegin);
        if (indent.data() + indent.size() != src.data() + into.SpanBegin) return {last.OuterEnd, last.OuterEnd, std::format(" with {{ {} }}", define(indent))};
        return {last.OuterEnd, last.OuterEnd, std::format("{2}{0}with {{{2}{0}{3}{1}{2}{0}}}", indent, define(std::format("{}{}", indent, step)), nl, step)};
    }
    const std::string_view indent = LineIndent(sc, last.OuterBegin);
    if (parts.size() == 1) return {into.SpanEnd - 1, into.SpanEnd - 1, std::format(" {} ", define(indent))};
    // The comments on the line of the last definition stay with it.
    uint32_t at = last.OuterEnd;
    bool commented = false;
    for (auto it = std::ranges::lower_bound(sc.Tokens, at, {}, &Token::Begin); it != sc.Tokens.end() && IsTrivia(it->Kind); ++it) {
        if (it->Kind == Tok::Whitespace && src.substr(it->Begin, it->End - it->Begin).contains('\n')) break;
        if (IsComment(it->Kind)) at = it->End, commented = it->Kind == Tok::LineComment;
    }
    // The new definition is as far from the last one as that is from what precedes it, and on a line after a line comment.
    const std::string_view before = src.substr(0, last.OuterBegin), gap = before.substr(before.find_last_not_of(" \t\r\n") + 1);
    return {at, at, std::format("{}{}{}", commented && !gap.contains('\n') ? nl : "", gap, define(indent))};
}

} // namespace

std::string ApplyScript(std::string_view src, const EditScript &script) {
    std::string out;
    uint32_t at = 0;
    for (const Replacement &r : script) {
        out.append(src.substr(at, r.Begin - at));
        out.append(r.Text);
        at = r.End;
    }
    out.append(src.substr(at));
    return out;
}

SpliceContext::SpliceContext(const faustlens::Terms &t, std::string_view text, const RefTree &tree, const TokenVector &toks)
    : Terms(t), Src(text), Refs(tree), Tokens(toks) {
    if (!Refs.Refs.empty()) {
        CtxCollector collector(Terms, Refs);
        Render(Terms, Refs.Refs[Refs.Root()].ValueId, Ctx{}, collector);
        Ctxs = std::move(collector.Out);
    }
    LineStarts.push_back(0);
    for (uint32_t i = 0; i < Src.size(); ++i)
        if (Src[i] == '\n') LineStarts.push_back(i + 1);
    for (RefId r = 0; r < Refs.Refs.size(); ++r) {
        const ValueId v = Refs.Refs[r].ValueId;
        ByValue[v].push_back(r);
        const auto kids = Refs.Children(r);
        const Kind kind = Terms.KindOf(v);
        if (kind == Kind::Route || ((IsComposition(kind) || kind == Kind::BinOp) && kids.size() == 2))
            for (size_t i = 1; i < kids.size(); ++i) Gaps.push_back({Refs.Refs[kids[i - 1]].OuterEnd, Refs.Refs[kids[i]].OuterBegin, 0, v});
    }
    for (Gap &gap : Gaps) gap.Lead = LeadOf(gap);
    std::ranges::sort(Gaps, {}, &Gap::Begin);
}

uint32_t SpliceContext::LeadOf(const Gap &gap) const {
    auto it = std::ranges::upper_bound(Tokens, gap.Begin, {}, &Token::End);
    while (it != Tokens.end() && IsTrivia(it->Kind)) ++it; // up to the operator
    uint32_t lead = gap.End;
    for (++it; it < Tokens.end() && it->Begin < gap.End; ++it) {
        // Comments on the operator's line belong to what precedes them.
        if (it->Kind == Tok::Whitespace && Src.substr(it->Begin, it->End - it->Begin).contains('\n')) return it->End;
        if (IsComment(it->Kind)) lead = std::min(lead, it->Begin);
    }
    return lead;
}

const SpliceContext::Gap *SpliceContext::GapFrom(uint32_t begin) const {
    const auto it = std::ranges::lower_bound(Gaps, begin, {}, &Gap::Begin);
    return it != Gaps.end() && it->Begin == begin ? &*it : nullptr;
}

const SpliceContext::Gap *SpliceContext::GapTo(uint32_t end) const {
    const auto it = std::ranges::lower_bound(Gaps, end, {}, &Gap::End);
    return it != Gaps.end() && it->End == end ? &*it : nullptr;
}

const std::vector<RefId> *SpliceContext::Claims(ValueId v) const {
    const auto it = ByValue.find(v);
    return it == ByValue.end() ? nullptr : &it->second;
}

Ctx SpliceContext::At(RefId target) const {
    Ctx ctx = target < Ctxs.size() ? Ctxs[target] : Ctx{};
    const uint32_t at = Refs.Refs[target].OuterBegin;
    // Scan forward to keep long-line processing linear.
    const auto line = std::upper_bound(LineStarts.begin(), LineStarts.end(), at) - 1;
    ctx.Indent = at - *line;
    return ctx;
}

EditScript SpliceContext::Splice(RefId target, ValueId new_root) const {
    SpliceSink sink(*this, target);
    Render(Terms, new_root, At(target), sink);
    return sink.Finish();
}

EditScript SpliceContext::Splice(const Edit &edit) const {
    if (edit.Target >= Refs.Refs.size()) return {};
    if (!edit.Spelling.empty()) {
        const TermRef &at = Refs.Refs[edit.Target];
        if (edit.Value == at.ValueId && edit.Spelling == Src.substr(at.SpanBegin, at.SpanEnd - at.SpanBegin)) return {};
        const bool parens = NeedsParens(RowOf(Terms, edit.Value), At(edit.Target));
        // Parentheses that the source has stay, with the blanks and the comments that they have beside the expression.
        if (parens && at.OuterBegin < at.SpanBegin) return {{at.SpanBegin, at.SpanEnd, edit.Spelling}};
        std::string text = parens ? std::format("({})", edit.Spelling) : edit.Spelling;
        if (WouldFuse(TokenEndingAt(*this, at.OuterBegin), text)) text.insert(text.begin(), ' ');
        if (WouldFuse(text, Src.substr(at.OuterEnd))) text += ' ';
        EditScript script{{at.OuterBegin, at.OuterEnd, std::move(text)}};
        if (edit.Into < Refs.Refs.size()) script.push_back(Definition(*this, edit));
        return script;
    }
    const auto unchanged = [&](const SourceLink &link) {
        RefId r = edit.Target;
        for (const uint32_t index : link.Path) {
            const auto kids = Refs.Children(r);
            if (index >= kids.size()) return false;
            r = kids[index];
        }
        return r == link.Source;
    };
    if (edit.Value == Refs.Refs[edit.Target].ValueId && std::ranges::all_of(edit.Links, unchanged)) return {};
    SpliceSink sink(*this, edit.Target, edit.Links, true);
    Render(Terms, edit.Value, At(edit.Target), sink);
    return sink.Finish();
}

} // namespace faustlens
