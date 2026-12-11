// Data passed between the planner, preview, validator, and executor.
#pragma once

#include "json.h"

#include <unordered_map>

struct PlanAction {
    Text type, src_rel, dst_rel, category, reason;
    Json source_identity;  // identity() of the source when the action was checked; null before that
};

// The integers of a recorded state, each as its low and high 64 bits.
using State = std::vector<unsigned long long>;

// What is recorded of one folder.
struct FolderRecord {
    Json identity;               // the list as recorded: what the journal is given back
    std::optional<State> state;  // its integers
    std::unordered_map<Text, std::optional<State>> entries;
    bool complete = false;       // holds exactly 'identity' and 'entries': only then can a fresh reading equal it
};

// The folders a plan was made for, by key, in the order given.
using FolderRecords = std::vector<std::pair<Text, FolderRecord>>;

struct OrganizationPlan {
    Text root;
    std::vector<PlanAction> actions;
    std::vector<Text> warnings;
    long long excluded_count = 0;
    FolderRecords authorization;
};
