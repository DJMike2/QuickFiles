#include "search/search.h"

#include "checks/checks.h"
#include "filesystem/file_kinds.h"
#include "parallel.h"
#include "reading/file_reading.h"
#include "reading/inkskim.h"
#include "reading/pdf.h"
#include "search/search_scope.h"
#include "storage/database.h"
#include "text.h"

#include <QRegularExpression>
#include <QString>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <numeric>
#include <set>
#include <unordered_map>

namespace {

constexpr const char *LOG = "app.core.search";

// Bump when the indexed document format changes so cached vectors are rebuilt.
const Text INDEX_FORMAT = "map3";
// Refresh PDF text and routing after changes without rebuilding other file types.
const Text PDF_TEXT_VERSION = "+pdf3";
// The final review sees this much of each file's text, a few files at a time.
constexpr size_t REVIEW_EXCERPT = 600, REVIEW_BATCH = 5;
// A wider window lets preview work overlap PDF reads. Embeddings keep the same batch size.
constexpr int READERS = 4;
constexpr size_t READ_CHUNK = 64, VISION_CHUNK = 384, EMBED_BATCH = 8;

// Keyword boundaries treat letters and non-decimal Unicode numbers alike.
const char *const LETTER = "[\\p{L}\\p{Nl}\\p{No}]";

// One file as the index holds it.
struct Indexed {
    Text path;                         // below the searched folder
    long long modified = 0, size = 0;  // nanoseconds; bytes
    Text text;                         // its excerpt, or what it shows
    std::vector<float> vector;         // where its document lies among the others
    Text encoder;                      // what made the text and the vector; empty for the plain encoder
};

void stop_if(const Cancelled &cancelled) {
    if (cancelled && cancelled())
        throw Interrupted("Search stopped");
}

void tell(const Status &status, const Text &message) {
    if (status)
        status(message);
}

QString wide(const Text &text) {
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

// Keep the first occurrence of each term.
std::vector<Text> distinct(const std::vector<Text> &texts) {
    std::vector<Text> once;
    std::set<Text> seen;
    for (const Text &text : texts)
        if (seen.insert(text).second)
            once.push_back(text);
    return once;
}

// ---- words

bool word_character(char32_t character) {
    return is_word(character) && character != '_';
}

bool digits(const Characters &word) {
    return std::all_of(word.begin(), word.end(), [](char32_t character) { return QChar::digitValue(character) != -1; });
}

// Split digit runs from letters so "HW02" can match "hw 2".
std::vector<Characters> runs(const Text &text) {
    std::vector<Characters> found;
    enum { Neither, Letters, Digits } before = Neither;
    for (const char32_t character : characters(text)) {
        const auto kind = is_digit(character) ? Digits : word_character(character) ? Letters : Neither;
        if (kind != Neither && kind != before)
            found.emplace_back();
        if (kind != Neither)
            found.back() += character;
        before = kind;
    }
    return found;
}

size_t word_count(const Text &text) {
    size_t count = 0;
    bool inside = false;
    for (const char32_t character : characters(text)) {
        const bool word = word_character(character);
        count += word && !inside;
        inside = word;
    }
    return count;
}

// Match a keyword or phrase in readable text; nothing when it is too short to mean anything.
std::optional<QRegularExpression> keyword_pattern(const Text &keyword) {
    std::vector<Characters> parts = runs(keyword);
    size_t letters = 0;
    for (const Characters &part : parts)
        letters += part.size();
    if (letters < 2)
        return std::nullopt;
    Characters body;
    for (Characters &part : parts) {
        // Plurals are folded, so "stats" matches STAT and "solution" matches solutions.
        const char32_t before_last = part.size() > 1 ? part[part.size() - 2] : 0;
        if (part.size() > 3 && part.back() == 's' && before_last != 's' && before_last != 'u' && before_last != 'i')
            part.pop_back();
        if (!body.empty())
            body += U"[^\\p{L}\\p{N}]*";
        // Numbers ignore leading zeros, so "hw 2" finds HW02.
        const size_t begin = part.find_first_not_of(U'0');
        body += !digits(part) ? part : begin == Characters::npos ? U"0*0" : U"0*" + part.substr(begin);
    }
    // Letters may not touch the keyword (hw must not match "show") but digits may (hw6),
    // except after a trailing number: "homework 2" must not match "homework 21".
    const Text end = digits(parts.back()) ? "(?!\\p{Nd})" : Text("(?:e?s)?(?!") + LETTER + ")";
    return QRegularExpression(wide(Text("(?<!") + LETTER + ")" + utf8(body) + end));
}

long long occurrences(const QRegularExpression &pattern, const QString &text) {
    long long count = 0;
    for (QRegularExpressionMatchIterator found = pattern.globalMatch(text); found.hasNext(); found.next())
        ++count;
    return count;
}

// The user's own words, keeping a number with the word before it ("homework 2", "lab 4").
std::vector<Text> own_terms(const Text &text) {
    const std::vector<Characters> words = runs(casefold(text));
    std::vector<Text> terms;
    for (size_t index = 0; index < words.size(); ++index) {
        const Text word = utf8(words[index]);
        if (digits(words[index]) && !terms.empty() && utf8(words[index - 1]) == terms.back())
            terms.back() += " " + word;
        else
            terms.push_back(word);
    }
    return distinct(terms);
}

// ---- files

// The broad kinds of the files with that extension, in words: "document", "image", or "other".
Text kinds_of(const Text &extension) {
    std::vector<Text> kinds;
    for (const auto &[kind, extensions] : SEARCH_KINDS)
        if (extensions.count(extension))
            kinds.push_back(kind);
    return kinds.empty() ? "other" : join(kinds, " ");
}

// "image" or "video" for a file that is described by what it shows.
Text visual_kind(const Text &extension) {
    for (const char *kind : {"image", "video"})
        if (extensions_of(kind).count(extension))
            return kind;
    return "";
}

Text extension_of(const Text &relative) {
    return lower(stem_and_suffix(name_part(relative)).second);
}

// The text embedded for one file: its readable name, folder, kind and excerpt.
Text document(const Text &relative, const Text &text) {
    const Text folder = folder_part(relative), extension = extension_of(relative);
    return readable(stem_and_suffix(name_part(relative)).first) + "\nFolder: " + (folder.empty() ? "top level" : readable(folder))
           + "\nKind: " + kinds_of(extension) + " file (" + (extension.empty() ? "no extension" : extension) + ")\n" + text;
}

// The day a file was last changed, as 2026-01-31.
Text day_of(const Indexed &file) {
    return local_date(static_cast<double>(file.modified) / 1e9);
}

// The numbers of a vector as the index stores them, and back.
Bytes stored(const std::vector<float> &vector) {
    return {Text(reinterpret_cast<const char *>(vector.data()), vector.size() * sizeof(float))};
}

std::vector<float> vector_of(const Text &bytes) {
    if (bytes.empty() || bytes.size() % sizeof(float))
        return {};
    std::vector<float> vector(bytes.size() / sizeof(float));
    std::memcpy(vector.data(), bytes.data(), bytes.size());
    return vector;
}

// ---- the request

// The typed request as the model read it.
struct Request {
    explicit Request(const Json &asked)
        : query(member(asked, "query").text), sort(word(asked.get("sort"), "relevance")), after(word(asked.get("modified_after"))),
          before(word(asked.get("modified_before"))), keywords(texts_of(asked.get("keywords"))), kinds(texts_of(asked.get("kinds"))),
          extensions(texts_of(&member(asked, "extensions"))), exclude_extensions(texts_of(&member(asked, "exclude_extensions"))),
          exclude_terms(texts_of(&member(asked, "exclude_terms"))), identifiers(texts_of(&member(asked, "identifiers"))),
          min_size_mb(number(asked.get("min_size_mb"))), max_size_mb(number(asked.get("max_size_mb"))) {
        if (const Json *terms = asked.get("subject_terms"))
            subject_terms = texts_of(terms);
    }

    Text query, sort, after, before;  // after, before: days, as 2026-01-31
    std::vector<Text> keywords, kinds, extensions, exclude_extensions, exclude_terms, identifiers;
    double min_size_mb, max_size_mb;
    // The keywords that name the subject itself; every one of them until the model has said.
    std::optional<std::vector<Text>> subject_terms;

private:
    static const Json &member(const Json &asked, const char *name) {
        const Json *value = asked.get(name);
        if (!value)
            throw Failure::key(name);
        return *value;
    }
    static Text word(const Json *value, const char *otherwise = "") { return value && value->type == Json::String ? value->text : otherwise; }
    static double number(const Json *value) {
        return !value ? 0 : value->type == Json::Int ? std::stod(value->text) : value->number;
    }
    static std::vector<Text> texts_of(const Json *list) {
        std::vector<Text> texts;
        if (list)
            for (const Json &item : list->items)
                texts.push_back(item.text);
        return texts;
    }
};

// "2 GB" or "300 MB"
Text megabytes(double value) {
    char text[40];
    std::snprintf(text, sizeof text, value >= 1024 ? "%g GB" : "%g MB", value >= 1024 ? value / 1024 : value);
    return text;
}

// The request's filters in words: "PDF files; larger than 2 MB; newest first".
Text filters_of(const Request &request) {
    std::vector<Text> parts, formats = request.kinds;
    for (const Text &extension : request.extensions)
        formats.push_back(upper(extension.substr(std::min(extension.find_first_not_of('.'), extension.size()))));
    if (!formats.empty())
        parts.push_back(join(formats, " or ") + " files");
    if (request.min_size_mb)
        parts.push_back("larger than " + megabytes(request.min_size_mb));
    if (request.max_size_mb)
        parts.push_back("smaller than " + megabytes(request.max_size_mb));
    if (!request.after.empty())
        parts.push_back("modified since " + request.after);
    if (!request.before.empty())
        parts.push_back("modified before " + request.before);
    std::vector<Text> excluded = request.exclude_extensions;
    excluded.insert(excluded.end(), request.exclude_terms.begin(), request.exclude_terms.end());
    if (!excluded.empty())
        parts.push_back("excluding " + join(excluded, ", "));
    if (request.sort != "relevance") {
        if (request.sort != "newest" && request.sort != "oldest" && request.sort != "largest" && request.sort != "smallest")
            throw Failure::key(request.sort);
        parts.push_back(request.sort + " first");
    }
    return join(parts, "; ");
}

// The indexed files that pass the request's filters.
std::vector<const Indexed *> filtered(const std::vector<Indexed> &rows, const Request &request) {
    Extensions include(request.extensions.begin(), request.extensions.end());
    for (const Text &kind : request.kinds) {
        const Extensions &extensions = extensions_of(kind);
        include.insert(extensions.begin(), extensions.end());
    }
    const Extensions exclude(request.exclude_extensions.begin(), request.exclude_extensions.end());
    const double low = request.min_size_mb * 1024 * 1024, high = request.max_size_mb * 1024 * 1024;
    // Exclusions also match words separated by punctuation or number boundaries.
    std::vector<QRegularExpression> excluded;
    for (const Text &term : request.exclude_terms)
        if (const std::optional<QRegularExpression> pattern = keyword_pattern(term))
            excluded.push_back(*pattern);
    const auto named_excluded = [&](const Indexed &file) {
        const Text path = casefold(file.path);
        const QString name = wide(casefold(readable(stem_and_suffix(name_part(file.path)).first) + " " + readable(folder_part(file.path))));
        return std::any_of(request.exclude_terms.begin(), request.exclude_terms.end(), [&](const Text &term) { return path.find(term) != NONE; })
               || std::any_of(excluded.begin(), excluded.end(), [&](const QRegularExpression &pattern) { return pattern.match(name).hasMatch(); });
    };
    std::vector<const Indexed *> kept;
    for (const Indexed &file : rows) {
        const Text extension = extension_of(file.path);
        if ((!include.empty() && !include.count(extension)) || exclude.count(extension))
            continue;
        if (!request.exclude_terms.empty() && named_excluded(file))
            continue;
        if ((low && static_cast<double>(file.size) < low) || (high && static_cast<double>(file.size) > high))
            continue;
        if (!request.after.empty() || !request.before.empty()) {
            const Text modified = day_of(file);
            if ((!request.after.empty() && modified < request.after) || (!request.before.empty() && modified > request.before))
                continue;
        }
        kept.push_back(&file);
    }
    return kept;
}

// ---- ranking

// Rank best scores first, breaking ties in walk order.
std::vector<size_t> highest_first(const std::vector<double> &values) {
    std::vector<size_t> order(values.size());
    std::iota(order.begin(), order.end(), size_t(0));
    std::stable_sort(order.begin(), order.end(), [&](size_t one, size_t other) { return values[one] > values[other]; });
    return order;
}

// The candidates with their scores, the best first: a file is found by the request's words in its
// name, folder and text, and by how near its document lies to the request's meaning.
std::vector<std::pair<double, const Indexed *>> ranked(const std::vector<const Indexed *> &candidates, const Text &original,
                                                       const Request &request, const Text &topic,
                                                       const std::vector<std::vector<float>> &queries) {
    std::vector<Text> terms = own_terms(topic);
    terms.insert(terms.end(), request.keywords.begin(), request.keywords.end());
    for (const Text &term : own_terms(first(original, 1000)))
        terms.push_back(term);
    terms = distinct(terms);
    std::vector<std::pair<Text, QRegularExpression>> patterns;
    for (const Text &term : terms)
        if (const std::optional<QRegularExpression> pattern = keyword_pattern(term))
            patterns.emplace_back(term, *pattern);
    const std::vector<Text> &subject_terms = request.subject_terms ? *request.subject_terms : terms;
    const std::set<Text> subject(subject_terms.begin(), subject_terms.end());
    std::vector<QRegularExpression> named;
    for (const Text &identifier : request.identifiers)
        if (const std::optional<QRegularExpression> pattern = keyword_pattern(identifier))
            named.push_back(*pattern);

    const size_t count = candidates.size();
    std::vector<char> carries(count, false);  // whether a file carries every name the request gave
    std::vector<double> lengths(count);       // in words
    std::vector<std::vector<long long>> found(count, std::vector<long long>(patterns.size()));  // how often each term is in a file
    std::vector<long long> frequency(patterns.size());                                          // in how many files a term is
    for (size_t index = 0; index < count; ++index) {
        const Indexed &file = *candidates[index];
        const auto [stem, suffix] = stem_and_suffix(name_part(file.path));
        const Text fields[] = {casefold(readable(stem) + " " + suffix.substr(suffix.empty() ? 0 : 1)),
                               casefold(readable(folder_part(file.path))), casefold(file.text)};
        const QString wide_fields[] = {wide(fields[0]), wide(fields[1]), wide(fields[2])};
        carries[index] = !named.empty() && std::all_of(named.begin(), named.end(), [&](const QRegularExpression &pattern) {
            return std::any_of(std::begin(wide_fields), std::end(wide_fields), [&](const QString &field) { return pattern.match(field).hasMatch(); });
        });
        lengths[index] = static_cast<double>(word_count(fields[0]) + word_count(fields[1]) + word_count(fields[2]));
        const QString text = wide_fields[0] + u' ' + wide_fields[1] + u' ' + wide_fields[2];
        const bool has_text = !strip(file.text).empty();
        for (size_t term = 0; term < patterns.size(); ++term) {
            if (has_text || subject.count(patterns[term].first))
                found[index][term] = occurrences(patterns[term].second, text);
            frequency[term] += found[index][term] > 0;
        }
    }
    const double mean_length = std::max(std::accumulate(lengths.begin(), lengths.end(), 0.) / static_cast<double>(count), 1.);
    std::vector<double> lexical(count), semantic(count), scores(count);
    for (size_t term = 0; term < patterns.size(); ++term) {
        const double in = static_cast<double>(frequency[term]);
        const double weight = std::log(1 + (static_cast<double>(count) - in + .5) / (in + .5));
        for (size_t index = 0; index < count; ++index) {
            const double times = static_cast<double>(found[index][term]);
            lexical[index] += weight * times * 2.2 / (times + 1.2 * (.25 + .75 * lengths[index] / mean_length));
        }
    }

    // The request's readings as one direction of length 1.
    std::vector<double> direction(queries.front().size());
    for (const std::vector<float> &query : queries)
        for (size_t at = 0; at < direction.size(); ++at)
            direction[at] += query[at] / static_cast<double>(queries.size());
    const double norm = std::max(std::sqrt(std::inner_product(direction.begin(), direction.end(), direction.begin(), 0.)), 1e-12);
    for (size_t index = 0; index < count; ++index) {
        const std::vector<float> &vector = candidates[index]->vector;
        if (vector.size() != direction.size())
            throw Failure::value("The search index holds a vector of another size for " + candidates[index]->path);
        semantic[index] = std::inner_product(vector.begin(), vector.end(), direction.begin(), 0.) / norm;
    }

    // Combine independent lexical and semantic rankings; the model judges meaning.
    for (const std::vector<double> *values : {&semantic, &lexical}) {
        size_t rank = 0;
        for (const size_t index : highest_first(*values)) {
            if (values == &lexical && lexical[index] <= 0)
                break;
            scores[index] += 1. / static_cast<double>(60 + ++rank);
        }
    }
    const bool any_carries = std::find(carries.begin(), carries.end(), 1) != carries.end();
    std::vector<std::pair<double, const Indexed *>> best;
    for (const size_t index : highest_first(scores))
        if (!any_carries || carries[index])
            best.emplace_back(scores[index] * 30.5, candidates[index]);
    return best;
}

// What the files are put in order by for a sort the request asks for, the lowest first.
long long sort_key(const Text &sort, const Indexed &file) {
    return sort == "oldest" ? file.modified : sort == "largest" ? -file.size : sort == "smallest" ? file.size : -file.modified;
}

// What the reviewer sees of a file: its name, folder, kind and a short excerpt.
Candidate candidate_of(const Indexed &file) {
    return {file.path, name_part(file.path), folder_part(file.path), kinds_of(extension_of(file.path)), first(file.text, REVIEW_EXCERPT),
            file.size, day_of(file)};
}

// The files of those shown that the model finds to fit the request, a few judged at a time.
std::set<Text> reviewed(Model &model, const Text &request, const std::vector<Candidate> &files) {
    std::vector<std::vector<Candidate>> batches;
    for (const bool with_text : {true, false}) {
        std::vector<Candidate> group;
        for (const Candidate &file : files)
            if (!strip(file.excerpt).empty() == with_text)
                group.push_back(file);
        for (size_t offset = 0; offset < group.size(); offset += REVIEW_BATCH) {
            const auto begin = group.begin() + static_cast<long>(offset);
            batches.emplace_back(begin, begin + static_cast<long>(std::min(REVIEW_BATCH, group.size() - offset)));
        }
    }
    // Small packets keep the review focused.
    std::set<Text> kept;
    const int threads = std::min(model.slots(), static_cast<int>(batches.size()));
    for (const std::vector<Text> &keys :
         in_parallel(batches, threads, [&](const std::vector<Candidate> &batch) { return model.review_results(request, batch); }))
        kept.insert(keys.begin(), keys.end());
    return kept;
}

SearchReport retrieve(const FileSearch &search, const Text &root, const Text &original, Json asked, const std::vector<Indexed> &rows,
                      size_t skipped) {
    Request request(asked);
    const std::vector<const Indexed *> candidates = filtered(rows, request);
    // Keywords alone still name a subject ("python scripts" -> code files about python).
    Text topic = strip(request.query);
    if (topic.empty())
        topic = join(request.keywords, " ");
    const Text filters = filters_of(request);
    const bool metadata_only = topic.empty() && !filters.empty();
    if (topic.empty() && !metadata_only)
        topic = original;  // The model found neither a topic nor a filter; search the words as typed.
    std::vector<std::pair<double, const Indexed *>> ranking;
    if (!candidates.empty() && metadata_only) {
        for (const Indexed *file : candidates)
            ranking.emplace_back(1., file);
    } else if (!candidates.empty()) {
        tell(search.status, "Finding matching files…");
        if (std::any_of(candidates.begin(), candidates.end(), [](const Indexed *file) { return strip(file->text).empty(); })) {
            std::vector<Text> terms = own_terms(topic);
            terms.insert(terms.end(), request.keywords.begin(), request.keywords.end());
            request.subject_terms = search.model.review_search_terms(topic, distinct(terms));
            // The request the report gives back holds them too.
            Json subject_terms = Json::array(std::vector<Json>(request.subject_terms->begin(), request.subject_terms->end()));
            const auto known = std::find_if(asked.members.begin(), asked.members.end(),
                                            [](const auto &member) { return member.first == "subject_terms"; });
            if (known == asked.members.end())
                asked.members.emplace_back("subject_terms", std::move(subject_terms));
            else
                known->second = std::move(subject_terms);
        }
        ranking = ranked(candidates, original, request, topic, search.embedder.embed({topic, first(original, 1000)}, true));
    }
    if (request.sort != "relevance" || metadata_only) {
        std::stable_sort(ranking.begin(), ranking.end(), [&](const auto &one, const auto &other) {
            return sort_key(request.sort, *one.second) < sort_key(request.sort, *other.second);
        });
        // The graph orders results by score, so scores follow the requested order.
        for (size_t index = 0; index < ranking.size(); ++index)
            ranking[index].first = 1 - static_cast<double>(index) / static_cast<double>(ranking.size());
    }

    struct Shown {
        double score;
        const Indexed *file;
        Text path;
    };
    std::vector<Shown> shown;
    size_t matched = 0;
    for (const auto &[score, file] : ranking) {
        stop_if(search.cancelled);
        try {
            const Text path = checked_read_path(root, file->path);
            if (!is_file(path))
                continue;
            ++matched;
            if (shown.size() < FileSearch::MAX_RESULTS)
                shown.push_back({score, file, path});
        } catch (const Failure &) {
            // A file that can no longer be read is no match.
        }
    }
    const size_t checked = metadata_only ? 0 : shown.size();
    if (checked) {
        // Review original intent after applying the deterministic filters.
        tell(search.status, "Checking which matches fit your request…");
        try {
            const Text review_request =
                Json::object({{"request", original}, {"subject", topic}, {"applied_filters", filters},
                              {"calendar", local_date(static_cast<double>(std::time(nullptr)))}, {"exclude_terms", *asked.get("exclude_terms")}})
                    .dump(false);
            std::vector<Candidate> files;
            for (const Shown &item : shown)
                files.push_back(candidate_of(*item.file));
            const std::set<Text> kept = reviewed(search.model, review_request, files);
            shown.erase(std::remove_if(shown.begin(), shown.end(), [&](const Shown &item) { return !kept.count(item.file->path); }), shown.end());
        } catch (const ModelFailure &failure) {
            log(Level::Warning, LOG, "Search review failed: " + failure.text());
            throw;
        }
    }

    SearchReport report;
    for (const Shown &item : shown) {
        const Text name = name_of(item.path), suffix = stem_and_suffix(name).second;
        report.results.push_back({item.file->path, name, item.path, suffix.substr(suffix.empty() ? 0 : 1), item.score, item.file->size,
                                  static_cast<double>(item.file->modified) / 1e9});
    }
    // After a review only the files it kept count; unreviewed filter results report every match.
    const size_t count = checked ? report.results.size() : matched;
    const Text in_words = filters.empty() ? "." : " (" + filters + ").";
    Text answer;
    if (count) {
        answer = "Found " + grouped(std::to_string(count)) + " matching file" + plural(static_cast<long long>(count)) + in_words;
        if (checked && matched > checked)
            answer += " Checked the top " + std::to_string(checked) + " of " + grouped(std::to_string(matched)) + " possible matches.";
        else if (matched > report.results.size())
            answer += " Showing the top " + std::to_string(report.results.size()) + ".";
    } else {
        answer = "No close matches found in this folder" + in_words + " Try a different description or file type.";
    }
    answer += " Searched " + grouped(std::to_string(rows.size())) + " indexed file" + plural(static_cast<long long>(rows.size())) + ".";
    if (skipped)
        answer += " Skipped " + grouped(std::to_string(skipped)) + " inaccessible files.";
    report.query = original;
    report.normalized_query = topic.empty() ? filters : topic;
    report.root = root;
    report.answer = answer;
    report.matched_files = count;
    report.indexed_files = rows.size();
    report.request = std::move(asked);
    return report;
}

// ---- the index

// One update of the file map: every file below the folder is walked, and a new or changed one is
// read, described when it is a picture, embedded and stored.
class Indexing {
public:
    Indexing(const FileSearch &search, Database &database, const Text &root)
        : search(search), database(database), root(root), vision(search.vision && search.vision->available() ? search.vision : nullptr),
          dimensions(search.embedder.dimensions()), encoder(search.embedder.fingerprint() + ":" + INDEX_FORMAT),
          described(vision ? encoder + "+vision:" + vision->fingerprint() : ""), may_read(root) {
        for (const Text &pattern : search.exclude_patterns)
            excluded_names.emplace_back(normcase(pattern));
    }

    void run() {
        for (Row &row : database.run("SELECT path, mtime_ns, size, text, vector, encoder FROM search_files WHERE root=?", {root})) {
            Indexed file{std::get<Text>(row[0]), std::get<long long>(row[1]), std::get<long long>(row[2]), std::get<Text>(row[3]),
                         vector_of(std::get<Text>(row[4])), std::get<Text>(row[5])};
            const Text path = file.path;
            unseen.emplace(path, std::move(file));
        }
        walk(root, "");
        index_walked();
        flush();
        describe();
        flush();
        stop_if(search.cancelled);
        Transaction removing(database);
        for (const auto &[path, file] : unseen)
            database.run("DELETE FROM search_files WHERE root=? AND path=?", {root, path});
        removing.commit();
        if (scope)
            log(Level::Info, LOG, "Search scope: requests=" + std::to_string(scope->calls) + " cached=" + std::to_string(scope->cached)
                                      + " deferred=" + std::to_string(scope->deferred));
    }

    std::vector<Indexed> current;  // the files below the folder, as the index now holds them
    size_t skipped = 0;            // files that could not be read

private:
    // A file found on the walk: one the index still holds as it is, or one to be read.
    struct Walked {
        Indexed file;
        Text path;  // where a new or changed file is read; empty for one the index still holds
    };
    struct Excerpt {
        Text text, layout;
    };
    struct Picture {
        Text path, kind;
    };
    struct Visual {
        Indexed file;
        Text kind;  // image, video or scan
    };

    bool excluded(const Text &name) const {
        const Text folded = normcase(name);
        return std::any_of(excluded_names.begin(), excluded_names.end(), [&](const Glob &pattern) { return pattern.matches(folded); });
    }

    // Whether what the index holds of a file can stay.
    bool reusable(const Indexed &file, const Info &info) const {
        if (file.modified != info.modified || file.size != info.size || file.vector.size() != dimensions)
            return false;
        Text made_by = file.encoder;
        const Text extension = extension_of(file.path);
        if (extension == ".pdf") {
            if (!ends_with(made_by, PDF_TEXT_VERSION))
                return false;
            made_by.erase(made_by.size() - PDF_TEXT_VERSION.size());
        }
        if (made_by == encoder)
            // Describe previously undescribed media when image support becomes available.
            return !(vision && (extension == ".pdf" || !visual_kind(extension).empty()));
        // Keep descriptions while AI is unavailable; refresh them when its fingerprint changes.
        return starts_with(made_by, encoder + "+vision:") && (described.empty() || described == made_by);
    }

    // Whether a link leads to a folder; not when that cannot be told.
    static bool leads_to_folder(const Text &link) {
        try {
            return is_folder(link);
        } catch (const Failure &) {
            return false;
        }
    }

    // Visit files before subfolders, each in name order.
    void walk(const Text &directory, const Text &below) {
        std::vector<std::pair<Text, Info>> entries;
        try {
            entries = list_entries(directory);
        } catch (const Failure &) {
            return;  // A folder that cannot be listed is passed over.
        }
        stop_if(search.cancelled);
        std::vector<Text> folders, files;
        for (const auto &[name, info] : entries)
            (info.directory() || (info.symlink() && leads_to_folder(joined(directory, name))) ? folders : files).push_back(name);
        std::sort(folders.begin(), folders.end());
        std::sort(files.begin(), files.end());
        std::vector<Text> entered;
        for (const Text &name : folders)
            if (!excluded(name) && may_read.allowed(below + name, joined(directory, name)))
                entered.push_back(joined(directory, name));
        if (!entered.empty()) {
            if (!scope) {
                const Text &index = search.database_path;
                scope.emplace(search.model, joined(parent_of(index), stem_and_suffix(name_of(index)).first + ".scope.sqlite3"), search.status,
                              search.cancelled);
            }
            entered = scope->allowed(entered, [&](const Text &path) {
                return !excluded(name_of(path)) && may_read.allowed(relative_to(path, root), path);
            });
        }
        for (const Text &name : files) {
            stop_if(search.cancelled);
            if (starts_with(name, ".") || excluded(name))
                continue;
            try {
                const Text relative = below + name, path = joined(directory, name);
                if (!may_read.allowed(relative, path)) {
                    ++skipped;
                    continue;
                }
                const Info info = info_of(path);
                if (!info.regular())
                    continue;
                auto old = unseen.extract(relative);
                if (!old.empty() && reusable(old.mapped(), info)) {
                    if (walked.empty()) {
                        current.push_back(std::move(old.mapped()));
                        continue;
                    }
                    walked.push_back({std::move(old.mapped()), ""});
                } else
                    walked.push_back({{relative, info.modified, info.size, "", {}, ""}, path});
                if (walked.size() >= (vision ? VISION_CHUNK : READ_CHUNK))
                    index_walked();
            } catch (const ModelFailure &) {
                throw;
            } catch (const Failure &) {
                ++skipped;
            }
        }
        for (const Text &folder : entered)
            walk(folder, below + name_of(folder) + "/");
    }

    static std::vector<Picture> preview_jobs(const std::vector<const Walked *> &unread) {
        std::vector<Picture> pictures;
        for (const auto *item : unread) {
            const auto kind = visual_kind(extension_of(item->file.path));
            if (!kind.empty())
                pictures.push_back({item->path, kind});
        }
        // Start the clips first because each one requires several seeks.
        std::stable_partition(pictures.begin(), pictures.end(), [](const Picture &item) { return item.kind == "video"; });
        return pictures;
    }

    // Index the walked files in walk order, so rows and embedding batches keep that order.
    void index_walked() {
        if (walked.empty())
            return;
        std::vector<const Walked *> unread;
        for (const Walked &item : walked)
            if (!item.path.empty())
                unread.push_back(&item);
        const bool has_pdfs = std::any_of(unread.begin(), unread.end(), [](const Walked *item) {
            return extension_of(item->file.path) == ".pdf";
        });
        // Reserve part of the existing reader pool for previews. Only compressed frames
        // survive to the description pass, where model requests retain their original order.
        const int readers = std::min<size_t>(unread.size(), has_pdfs ? pdf_workers() : READERS);
        const auto pictures = has_pdfs && vision && readers >= 3 ? preview_jobs(unread) : std::vector<Picture>{};
        const int preparers = std::min<size_t>(readers / 3, pictures.size());
        std::atomic<size_t> next_picture{0};
        const auto prepare = [&] {
            for (size_t i; (i = next_picture++) < pictures.size();) {
                stop_if(search.cancelled);
                if (!vision->prepare_frame(pictures[i].path, pictures[i].kind))
                    break;
            }
        };
        InOrder<bool> frames(preparers, preparers, [&] {
            return [&](size_t) {
                prepare();
                return true;
            };
        });
        InOrder<Excerpt> excerpts(unread.size(), readers - preparers, [&] {
            return [&, pdfs = InkSkim(search.pdf_binary, vision != nullptr)](size_t index) mutable {
                FileEntry entry;
                entry.rel_path = unread[index]->file.path;
                entry.extension = extension_of(entry.rel_path);
                entry.abs_path = unread[index]->path;
                entry.size_bytes = unread[index]->file.size;
                Text words = read_content(entry, 64 * 1024, search.excerpt_chars, search.cancelled, &pdfs);
                return Excerpt{std::move(words), entry.extension == ".pdf" ? pdfs.layout_hint() : Text{}};
            };
        });
        for (Walked &item : walked) {
            stop_if(search.cancelled);
            Indexed &file = item.file;
            if (item.path.empty()) {
                current.push_back(std::move(file));
                continue;
            }
            try {
                auto excerpt = excerpts.next();
                file.text = std::move(excerpt.text);
                const Text extension = extension_of(file.path);
                Text kind = vision ? visual_kind(extension) : "";
                if (vision && extension == ".pdf") {
                    // The two readers can disagree about damaged page trees.
                    if (!excerpt.layout.empty() && !pdf_preview_valid(item.path, search.cancelled))
                        excerpt.layout.clear();
                    if (vision->needs_pdf_image(item.path, file.text, excerpt.layout)) {
                        kind = "scan";
                        if (preparers)
                            vision->prepare_frame(item.path, kind);
                    } else
                        file.encoder = described;  // Cache successful text-only routing too.
                }
                if (!kind.empty()) {
                    visual.push_back({std::move(file), std::move(kind)});  // Described after the walk, with progress.
                    continue;
                }
                pending.push_back(std::move(file));
                if (pending.size() == EMBED_BATCH)
                    flush();
            } catch (const ModelFailure &) {
                throw;
            } catch (const Failure &) {
                ++skipped;
            }
        }
        // The caller can help as soon as it has finished inspecting PDFs.
        prepare();
        for (int i = 0; i < preparers; ++i)
            frames.next();
        walked.clear();
    }

    // Embeds and stores the files that are waiting.
    void flush() {
        if (pending.empty())
            return;
        stop_if(search.cancelled);
        tell(search.status, "Indexing file contents… " + grouped(std::to_string(current.size())) + " files checked");
        std::vector<Text> documents;
        for (const Indexed &file : pending)
            documents.push_back(document(file.path, file.text));
        auto vectors = search.embedder.embed(documents);
        stop_if(search.cancelled);
        Transaction storing(database);
        for (size_t index = 0; index < pending.size(); ++index) {
            Indexed &file = pending[index];
            Info info;
            try {
                info = info_of(item_path(root, file.path));
            } catch (const Failure &) {
                continue;
            }
            if (info.modified != file.modified || info.size != file.size)
                continue;  // An edited file is refreshed on the next search.
            file.vector = std::move(vectors[index]);
            const Text made_by = (file.encoder.empty() ? encoder : file.encoder) + (extension_of(file.path) == ".pdf" ? PDF_TEXT_VERSION : "");
            database.run("INSERT OR REPLACE INTO search_files VALUES(?,?,?,?,?,?,?)",
                         {root, file.path, file.modified, file.size, file.text, stored(file.vector), made_by});
            current.push_back(std::move(file));
        }
        storing.commit();
        pending.clear();
    }

    // The photos, videos and scans found on the walk, described several at a time.
    void describe() {
        if (visual.empty())
            return;
        size_t done = 0;
        try {
            // Keep one decoded image waiting beside the active shared-model requests.
            InOrder<Text> descriptions(visual.size(), vision->slots() + 1, [&] {
                return [&](size_t index) {
                    return vision->describe(item_path(root, visual[index].file.path), visual[index].kind);
                };
            });
            while (done < visual.size()) {
                stop_if(search.cancelled);
                tell(search.status, "Describing photos, videos and scans… " + grouped(std::to_string(done + 1)) + "/"
                                        + grouped(std::to_string(visual.size())));
                Indexed &file = visual[done].file;
                file.text = descriptions.next();
                file.encoder = described;
                pending.push_back(std::move(file));
                ++done;
                if (pending.size() == EMBED_BATCH)
                    flush();
            }
        } catch (const ModelFailure &failure) {
            // Index the rest without descriptions; they are described on a later search.
            log(Level::Warning, LOG, "Image description failed; indexing remaining media without descriptions: " + failure.text());
            for (; done < visual.size(); ++done)
                pending.push_back(std::move(visual[done].file));
        }
    }

    const FileSearch &search;
    Database &database;
    const Text &root;
    Vision *vision;         // nothing while pictures are not described
    size_t dimensions;      // of a vector
    Text encoder;           // what makes a plain file's text and vector
    Text described;         // what makes them with the vision model at work; empty without it
    WalkCheck may_read;
    std::vector<Glob> excluded_names;
    std::optional<SearchScope> scope;
    std::unordered_map<Text, Indexed> unseen;  // old rows still unaccounted for on this walk
    std::vector<Walked> walked;
    std::vector<Indexed> pending;  // read, waiting to be embedded
    std::vector<Visual> visual;    // read, waiting to be described
};

}  // namespace

Text readable(const Text &text) {
    // Split punctuation, word boundaries and numbers without guessing what abbreviations mean.
    const auto small = [](char32_t character) { return character >= 'a' && character <= 'z'; };
    const auto capital = [](char32_t character) { return character >= 'A' && character <= 'Z'; };
    Characters words;
    char32_t before = 0;
    for (const char32_t character : characters(text)) {
        const bool letter = small(character) || capital(character), letter_before = small(before) || capital(before);
        const bool boundary = (small(before) && capital(character)) || (letter_before && is_digit(character)) || (is_digit(before) && letter);
        if ((boundary || !word_character(character)) && !words.empty() && words.back() != ' ')
            words += ' ';
        if (word_character(character))
            words += character;
        before = character;
    }
    if (!words.empty() && words.back() == ' ')
        words.pop_back();
    return utf8(words);
}

bool keyword_found(const Text &keyword, const Text &text) {
    const std::optional<QRegularExpression> pattern = keyword_pattern(keyword);
    return pattern && pattern->match(wide(text)).hasMatch();
}

FileSearch::FileSearch(Model &model, Embedder &embedder, Vision *vision, Text database_path, std::vector<Text> exclude_patterns,
                       size_t excerpt_chars, Status status, Cancelled cancelled, Text pdf_binary)
    : model(model), embedder(embedder), vision(vision), database_path(std::move(database_path)),
      exclude_patterns(std::move(exclude_patterns)), excerpt_chars(excerpt_chars), status(std::move(status)),
      cancelled(std::move(cancelled)), pdf_binary(std::move(pdf_binary)) {}

SearchReport FileSearch::search(const Text &selected, const Text &typed) const {
    stop_if(cancelled);
    const Text root = resolve_safe(selected), query = strip(typed);
    const auto [selectable, reason] = validate_root_selection(root);
    if (!selectable)
        throw Failure::value(reason);
    if (query.empty() || length(query) > 12000)
        throw Failure::value("Enter a search request of 1–12,000 characters");
    if (!model.available())
        throw ModelFailure("Set up the local AI engine and Qwen model before searching");
    embedder.prestart();
    model.prestart();
    make_folders(parent_of(database_path));
    make_private_file(database_path);
    Database database(database_path);
    database.script("CREATE TABLE IF NOT EXISTS search_files ("
                    "root TEXT NOT NULL, path TEXT NOT NULL, mtime_ns INTEGER NOT NULL,"
                    "size INTEGER NOT NULL, text TEXT NOT NULL, vector BLOB NOT NULL,"
                    "encoder TEXT NOT NULL, PRIMARY KEY(root,path))");
    tell(status, "Checking files and updating the local search index…");
    Indexing indexing(*this, database, root);
    indexing.run();
    database.close();
    stop_if(cancelled);
    tell(status, "Understanding your search…");
    Json asked = model.rewrite_query(query);
    stop_if(cancelled);
    return retrieve(*this, root, query, std::move(asked), indexing.current, indexing.skipped);
}
