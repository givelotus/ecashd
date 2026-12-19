// Copyright (c) 2026 The Lotus developers
// Distributed under the MIT software license; see COPYING.
#include "cut_model.h"
#include <algorithm>
#include <map>
#include <queue>

namespace snowstorm_v2_oracle::cut {
Result select(std::span<const Body> open, std::span<const Body> prefix, std::span<const Body> other,
              const std::set<Key> &contested, std::span<const Body> kept_active, const std::set<u64> &final_out_ids) {
    // Visit a child only after each tracked parent TxId is in the prefix or selected.
    const std::size_t n = open.size();
    std::set<Hash32> prefix_txids;
    for (const auto &body : prefix) prefix_txids.insert(body.key.txid);
    std::set<Hash32> tracked_txids;
    for (const auto bodies : {open, other, kept_active}) {
        for (const auto &body : bodies) tracked_txids.insert(body.key.txid);
    }
    std::map<Hash32, std::vector<std::size_t>> children;
    std::vector<std::size_t> indegree(n, 0);
    for (std::size_t c = 0; c < n; ++c) {
        std::set<Hash32> waiting;
        for (const auto &input : open[c].inputs) {
            if (input.txid != open[c].key.txid && tracked_txids.contains(input.txid) &&
                !prefix_txids.contains(input.txid)) {
                waiting.insert(input.txid);
            }
        }
        indegree[c] = waiting.size();
        for (const auto &txid : waiting) children[txid].push_back(c);
    }
    using Ready = std::pair<u64, std::size_t>;
    std::priority_queue<Ready, std::vector<Ready>, std::greater<>> ready;
    for (std::size_t i = 0; i < n; ++i) {
        if (indegree[i] == 0) ready.push({open[i].incarnation, i});
    }
    Result result;
    std::vector<bool> visited(n);
    std::vector<const Body *> chosen;
    // §3.1: a parent requirement is met by TxId, by any body with it in the prefix or selected.
    const auto txid_met = [&](const Hash32 &txid) {
        const auto same = [&](const Body &b) { return b.key.txid == txid; };
        if (std::any_of(prefix.begin(), prefix.end(), same)) return true;
        return std::any_of(chosen.begin(), chosen.end(), [&](const Body *b) { return same(*b); });
    };
    while (!ready.empty()) {
        const auto index = ready.top().second;
        ready.pop();
        visited[index] = true;
        const Body &body = open[index];
        result.visit.push_back(body.key);
        bool conflicts_prefix = false, conflicts_selected = false, parents_met = true;
        for (const auto &frozen : prefix) conflicts_prefix = conflicts_prefix || directly_conflict(body, frozen);
        for (const auto *picked : chosen) conflicts_selected = conflicts_selected || directly_conflict(body, *picked);
        // Condition 1 from v5.28: a kept active body counts like a selected one.
        for (const auto &kept : kept_active) conflicts_selected = conflicts_selected || directly_conflict(body, kept);
        const auto parent_check = [&](const Body &candidate) {
            if (candidate.key != body.key && spends(body, candidate) && !txid_met(candidate.key.txid)) parents_met = false;
        };
        for (const auto &candidate : open) parent_check(candidate);
        for (const auto &candidate : other) parent_check(candidate);
        for (const auto &candidate : kept_active) parent_check(candidate);
        // Conditions 2, 3 and 4. A body failing condition 4 isn't one "failing only condition 1".
        const bool clean = parents_met && !contested.contains(body.key) && !final_out_ids.contains(body.id);
        if (clean && !conflicts_prefix && !conflicts_selected) {
            result.selected.push_back(body.key);
            chosen.push_back(&body);
            const auto waiting = children.extract(body.key.txid);
            if (!waiting.empty()) {
                for (const auto child : waiting.mapped()) {
                    if (--indegree[child] == 0) ready.push({open[child].incarnation, child});
                }
            }
        } else if (clean && !conflicts_prefix) {
            result.active_out.push_back(body.key);
        } else {
            result.deferred.push_back(body.key);
        }
    }
    for (std::size_t i = 0; i < n; ++i) {
        if (!visited[i]) result.deferred.push_back(open[i].key);
    }
    return result;
}

bool postconditions_hold(std::span<const Body> open, std::span<const Body> prefix, const Result &result,
                         const std::set<Key> &contested, std::span<const Body> kept_active,
                         const std::set<u64> &final_out_ids) {
    std::map<Key, const Body *> by_key;
    for (const auto &body : open) by_key[body.key] = &body;
    if (result.selected.size() + result.active_out.size() + result.deferred.size() != open.size()) return false;
    std::vector<const Body *> chosen;
    for (const auto &key : result.selected) chosen.push_back(by_key.at(key));
    const auto met = [&](const Body &parent) {
        const auto same = [&](const Body &b) { return b.key.txid == parent.key.txid; };
        if (std::any_of(prefix.begin(), prefix.end(), same)) return true;
        return std::any_of(chosen.begin(), chosen.end(), [&](const Body *b) { return same(*b); });
    };
    const auto conflicts_prefix = [&](const Body &body) {
        return std::any_of(prefix.begin(), prefix.end(), [&](const Body &f) { return directly_conflict(body, f); });
    };
    const auto conflicts_chosen = [&](const Body &body) {
        return std::any_of(chosen.begin(), chosen.end(), [&](const Body *c) { return c->key != body.key && directly_conflict(body, *c); });
    };
    const auto conflicts_kept = [&](const Body &body) {
        return std::any_of(kept_active.begin(), kept_active.end(), [&](const Body &k) { return directly_conflict(body, k); });
    };
    const auto id_clean = [&](const Body &body) { return !final_out_ids.contains(body.id); };
    const auto parents_met = [&](const Body &body) {
        const auto ok = [&](const Body &other) { return other.key == body.key || !spends(body, other) || met(other); };
        return std::all_of(open.begin(), open.end(), ok) && std::all_of(kept_active.begin(), kept_active.end(), ok);
    };
    for (const auto *body : chosen) {
        if (conflicts_prefix(*body) || conflicts_chosen(*body) || conflicts_kept(*body) || !parents_met(*body) ||
            contested.contains(body->key) || !id_clean(*body))
            return false;
    }
    for (const auto &key : result.active_out) {
        const Body &body = *by_key.at(key);
        if (conflicts_prefix(body) || !(conflicts_chosen(body) || conflicts_kept(body)) || !parents_met(body) ||
            contested.contains(key) || !id_clean(body))
            return false;
    }
    for (const auto &key : result.deferred) {
        const Body &body = *by_key.at(key);
        if (!conflicts_prefix(body) && parents_met(body) && !contested.contains(key) && id_clean(body)) return false;
    }
    return true;
}
} // namespace snowstorm_v2_oracle::cut
