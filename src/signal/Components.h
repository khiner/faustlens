// Strongly connected components, for solving recursive groups in dependency order.
#pragma once

#include <algorithm>
#include <cstdint>
#include <span>
#include <vector>

namespace faustlens {

struct Components {
    static constexpr uint32_t None = 0xFFFFFFFFu;

    std::vector<std::vector<uint32_t>> Members; // each component follows those it reads
    std::vector<uint32_t> Of; // component by node

    // reads lists the nodes that each node reads.
    explicit Components(std::span<const std::vector<uint32_t>> reads) : Of(reads.size(), None) {
        // Tarjan's algorithm, with an explicit stack for deep graphs.
        std::vector<uint32_t> index(reads.size(), None), low(reads.size(), None), open;
        struct Frame {
            uint32_t Node;
            size_t Next;
        };
        std::vector<Frame> frames;
        uint32_t counter = 0;
        const auto enter = [&](uint32_t node) {
            index[node] = low[node] = counter++;
            open.push_back(node);
            frames.push_back({node, 0});
        };
        for (uint32_t root = 0; root < reads.size(); ++root) {
            if (index[root] != None) continue;
            enter(root);
            while (!frames.empty()) {
                const uint32_t node = frames.back().Node;
                if (frames.back().Next < reads[node].size()) {
                    const uint32_t read = reads[node][frames.back().Next++];
                    if (index[read] == None) enter(read);
                    // A visited node without a component is still open.
                    else if (Of[read] == None) low[node] = std::min(low[node], index[read]);
                    continue;
                }
                frames.pop_back();
                if (!frames.empty()) low[frames.back().Node] = std::min(low[frames.back().Node], low[node]);
                if (low[node] != index[node]) continue;
                std::vector<uint32_t> &members = Members.emplace_back();
                do {
                    members.push_back(open.back());
                    open.pop_back();
                    Of[members.back()] = uint32_t(Members.size() - 1);
                } while (members.back() != node);
            }
        }
    }
};

} // namespace faustlens
