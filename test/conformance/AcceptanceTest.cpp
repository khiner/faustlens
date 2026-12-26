// Compare acceptance and token boundaries against the independent tree-sitter-faust grammar.
#include "property/Corpus.h"
#include "syntax/Parser.h"

#include "doctest.h"
#include "tree_sitter/api.h"

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

extern "C" const TSLanguage *tree_sitter_faust(void);

using namespace faustlens;
using namespace faustlens::test;

namespace {

using Span = std::pair<uint32_t, uint32_t>;

void CollectLeaves(TSNode node, std::vector<Span> &out) {
    const uint32_t n = ts_node_child_count(node);
    if (n == 0 && ts_node_is_named(node)) out.emplace_back(ts_node_start_byte(node), ts_node_end_byte(node));
    for (uint32_t i = 0; i < n; ++i) CollectLeaves(ts_node_child(node, i), out);
}

// Return the leaves of the other parser's tree, or nothing if it rejects the text.
std::optional<std::vector<Span>> TreeSitterLeaves(const std::string &src) {
    const std::unique_ptr<TSParser, decltype(&ts_parser_delete)> parser(ts_parser_new(), ts_parser_delete);
    ts_parser_set_language(parser.get(), tree_sitter_faust());
    const std::unique_ptr<TSTree, decltype(&ts_tree_delete)> tree(
        ts_parser_parse_string(parser.get(), nullptr, src.data(), uint32_t(src.size())), ts_tree_delete
    );
    const TSNode root = ts_tree_root_node(tree.get());
    if (ts_node_has_error(root)) return std::nullopt;
    std::vector<Span> leaves;
    CollectLeaves(root, leaves);
    return leaves;
}

} // namespace

TEST_CASE("tree-sitter-faust accepts and rejects the same files, and its leaves agree with the tokens") {
    for (const CorpusFile &f : WholeCorpus()) {
        INFO(f.Relative);
        Terms terms;
        const ParseResult r = Parse(terms, f.Text);
        const auto leaves = TreeSitterLeaves(f.Text);
        CHECK(r.Diags.empty() == leaves.has_value());
        if (!r.Diags.empty() || !leaves) continue;

        auto token = r.Tokens.begin();
        for (const auto &[begin, end] : *leaves) {
            while (token->Kind != Tok::Eof && (token->End <= begin || IsTrivia(token->Kind))) ++token;
            // The other leaves are comments, which are trivia here.
            if (token->Kind == Tok::Eof || end <= token->Begin) continue;
            // One parser can emit a coarser leaf than the other.
            const bool nested = (begin >= token->Begin && end <= token->End) || (begin <= token->Begin && end >= token->End);
            CHECK_MESSAGE(nested, "leaf [", begin, ",", end, ") straddles token [", token->Begin, ",", token->End, ")");
        }
    }
}
