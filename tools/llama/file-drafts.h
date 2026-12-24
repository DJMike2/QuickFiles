#pragma once
// Predictions only. The target verifies the candidate window in the normal way.
#include "../src/draft-projection.h"

struct FormatHints {
    struct Slot {
        llama_tokens seen, trial, prompt;
        proposal::Extra extra;
        bool eligible = false, initialized = false;
    };
    std::vector<Slot> slots;
    struct Pattern {
        int field;
        llama_tokens ids;
    };
    std::vector<Pattern> patterns;
    llama_tokens labels;
    const llama_vocab *dictionary = nullptr;
    int end = -1;

    void init(const llama_vocab *vocab, size_t count) {
        slots.resize(count);
        if (llama_vocab_n_tokens(vocab) != proposal::vocab_size)
            return;
        end = llama_vocab_eos(vocab);
        if (end < 0 || end >= proposal::vocab_size)
            return;
        auto tokens = [&](const std::string &text) { return common_tokenize(vocab, text, false); };
        for (auto label : {"what", "things", "category", "name"}) {
            auto t = tokens(label);
            if (t.size() != 1)
                return;
            labels.push_back(t.front());
        }
        auto add = [&](int field, std::string text) { patterns.push_back({field, tokens(text)}); };
        add(0, "{\n  \"what\": \"");
        add(1, ".\",\n  \"things\": [\"");
        add(1, "\",\n  \"things\": [\"");
        add(2, "\"],\n  \"category\": \"");
        add(2, " [],\n  \"category\": \"");
        add(3, "\",\n  \"name\": \"");
        add(4, "\"\n}");
        patterns.back().ids.push_back(end);
        for (const auto &p : patterns)
            if (p.ids.empty())
                return;
        dictionary = vocab;
    }

    // Match a suffix of the current answer against the next JSON separator.
    // A label inside a quoted string may give a bad guess. It has no authority
    // over the grammar, target sampling or the stopping condition.
    bool finish(int seq, llama_tokens &result, size_t limit) {
        if (result.size() >= limit)
            return false;
        auto &s = slots[seq];
        const size_t n = s.seen.size() + result.size();
        auto token = [&](size_t i) { return i < s.seen.size() ? s.seen[i] : result[i - s.seen.size()]; };
        int stage = 0;
        for (size_t i = 1; i < n && stage < 4; ++i) {
            if (token(i) == labels[stage])
                ++stage;
        }
        const size_t room = limit - result.size();
        for (auto &p : patterns) {
            if (p.field != stage && p.field + 1 != stage)
                continue;
            const auto &ids = p.ids;
            for (int k = int(std::min(n, ids.size() - 1)); k >= 1; --k) {
                if (p.field == 0 && n != size_t(k))
                    continue;
                if (k == 1 && p.field != stage)
                    continue;
                bool match = true;
                for (int j = 0; j < k; ++j)
                    match &= token(n - k + j) == ids[j];
                if (!match)
                    continue;
                size_t used = std::min(room, ids.size() - k);
                if (used < room && p.field != 4 && used < 3)
                    continue;
                result.insert(result.end(), ids.begin() + k, ids.begin() + k + used);
                // Preserve a fixed verifier shape. EOS here is an ordinary
                // proposal, discarded at the first disagreement with the target.
                result.resize(limit, end);
                return true;
            }
        }
        if (n >= 2) {
            const llama_tokens *source = nullptr;
            size_t length = 1, offset = 0;
            // Search each source backwards and prefer an equally long answer match.
            for (auto *values : {&s.seen, &s.prompt}) {
                if (values->size() <= room)
                    continue;
                for (size_t i = values->size() - room; i > length; --i) {
                    if ((*values)[i - 1] != token(n - 1))
                        continue;
                    size_t match = 1;
                    while (match < i && match < n && match < 16 &&
                           (*values)[i - match - 1] == token(n - match - 1))
                        ++match;
                    if (match <= length || match + 1 < room)
                        continue;
                    bool valid = true;
                    for (size_t j = 0; j < room; ++j) {
                        int value = (*values)[i + j];
                        if (value < 0 || value >= proposal::vocab_size ||
                            llama_vocab_is_control(dictionary, value))
                            valid = false;
                    }
                    if (!valid)
                        continue;
                    length = match;
                    offset = i;
                    source = values;
                }
            }
            if (source) {
                result.insert(result.end(), source->begin() + offset, source->begin() + offset + room);
                return true;
            }
        }
        return false;
    }

    void reset(int seq, const llama_tokens &prompt) {
        if (!dictionary)
            return;
        auto &s = slots[seq];
        s = {};
        s.eligible = true;
        // Bound both memory and suffix search time for long inputs.
        auto first = prompt.end() - std::min<size_t>(prompt.size(), 1024);
        s.prompt.assign(first, prompt.end());
    }

    void prepare(Slot &s, int rows) {
        const auto &prompt = s.prompt;
        s.extra.reset();
        for (auto &p : patterns)
            for (auto id : p.ids)
                s.extra.add(id);
        for (auto it = prompt.rbegin(); it != prompt.rend() && s.extra.count < std::min(400, rows); ++it) {
            s.extra.add(*it);
        }
        // Many words have distinct tokens at the start and inside a phrase.
        {
            int n = 0;
            for (auto it = prompt.rbegin(); it != prompt.rend() && n < 200 && s.extra.count < std::min(460, rows); ++it, ++n) {
                if (*it < 0 || *it >= proposal::vocab_size)
                    continue;
                auto word = common_token_to_piece(dictionary, *it);
                if (word.size() < 3 || word.size() > 48)
                    continue;
                if (word.front() == ' ')
                    word.erase(0, 1);
                else
                    word.insert(0, " ");
                auto tokens = common_tokenize(dictionary, word, false);
                if (tokens.size() == 1)
                    s.extra.add(tokens[0]);
            }
        }
    }

    void start(int seq, llama_token id) {
        auto &s = slots[seq];
        if (!s.initialized) {
            prepare(s, proposal::active ? proposal::active->rows : proposal::size);
            s.initialized = true;
        }
        s.trial.clear();
        s.seen.push_back(id);
        s.extra.add(id);
    }

    // A late neural step is expensive even if just one file still needs it.
    // Finish cheap continuations first. Padding keeps the target batch dense.
    // Each EOS is only a guess and goes through ordinary full verification.
    bool complete(int seq, llama_tokens &result, size_t limit, bool parallel) {
        if (finish(seq, result, limit)) return true;
        if (!parallel || result.size() < proposal::neural_limit || result.size() >= limit)
            return false;
        result.resize(limit, end);
        return true;
    }

    // Only the verified prefix becomes answer history. The next sampled
    // token arrives separately via start(), including after a full rejection.
    void commit(int seq, size_t n) {
        auto &s = slots[seq];
        if (s.trial.empty())
            return;
        n = std::min(n, s.trial.size());
        s.seen.insert(s.seen.end(), s.trial.begin(), s.trial.begin() + n);
        for (size_t i = 0; i < n; i++)
            s.extra.add(s.trial[i]);
        s.trial.clear();
    }
};
