// Read-only file search: plan the request, update a local file map, retrieve, report.
#pragma once

#include "model.h"

// A name as words: split at punctuation, at a capital after a small letter and between letters and
// numbers, without guessing what abbreviations mean.
Text readable(const Text &text);
// Whether a keyword or phrase is found in readable text; never for one too short to mean anything.
bool keyword_found(const Text &keyword, const Text &text);

struct FoundFile {
    Text id;  // its path below the searched folder
    Text name, path;
    Text type;  // its extension without the dot
    double score = 0;
    long long size_bytes = 0;
    double modified = 0;  // seconds
};

struct SearchReport {
    Text query;             // the request as it was typed
    Text normalized_query;  // its topic, or the filters of a request without one
    Text root, answer;
    size_t matched_files = 0, indexed_files = 0;
    Json request;  // the request as the model read it
    std::vector<FoundFile> results;
};

class FileSearch {
public:
    static constexpr size_t MAX_RESULTS = 10;

    // vision: nothing when photos, videos and scans are not described. exclude_patterns: names the
    // search passes over. excerpt_chars: how much of a file's text the index keeps.
    FileSearch(Model &model, Embedder &embedder, Vision *vision, Text database_path, std::vector<Text> exclude_patterns = {},
               size_t excerpt_chars = 2000, Status status = nullptr, Cancelled cancelled = nullptr, Text pdf_binary = "");
    SearchReport search(const Text &root, const Text &query) const;

    Model &model;
    Embedder &embedder;
    Vision *vision;
    Text database_path;
    std::vector<Text> exclude_patterns;
    size_t excerpt_chars;
    Status status;
    Cancelled cancelled;
    Text pdf_binary;
};
