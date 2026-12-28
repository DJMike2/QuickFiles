// The local models as the core asks them: every request goes to an object of app.ai.
#include "binding/binding.h"

#include <pybind11/numpy.h>
#include <pybind11/stl.h>

namespace {

// callable(arguments): its answer, or the failure the core knows the error as.
template <typename... Arguments> py::object asked(const py::object &callable, Arguments &&...arguments) {
    try {
        return callable(std::forward<Arguments>(arguments)...);
    } catch (py::error_already_set &error) {
        const py::module_ server = py::module_::import("app.ai.llm_server");
        if (error.matches(server.attr("ContextTooLargeError")))
            throw ContextTooLarge(fs(py::str(error.value())), kept(error.value()));
        if (error.matches(server.attr("LLMServerError")))
            throw ModelFailure(fs(py::str(error.value())), kept(error.value()));
        fail(error);
    }
}

bool truth(py::handle value) {
    return PyObject_IsTrue(value.ptr()) == 1;
}

class PythonModel : public Model {
public:
    PythonModel(py::object runtime, py::object progress, py::object cancelled)
        : runtime(std::move(runtime)), progress(std::move(progress)), cancelled(std::move(cancelled)) {
        carry_context();
        const py::module_ prompts = py::module_::import("app.ai.prompts");
        folder_prompt = fs(prompts.attr("FOLDER_ROLE_PROMPT"));
        file_prompt = fs(prompts.attr("FILE_PROMPT"));
        scope_prompt = fs(prompts.attr("SEARCH_SCOPE_PROMPT"));
        organizer_prompts = Json::array();
        for (const py::handle prompt : prompts.attr("ORGANIZER_PROMPTS"))
            organizer_prompts.items.push_back(fs(prompt));
        for (const py::handle role : prompts.attr("SEARCH_SCOPE_ROLES"))
            scope_roles.push_back(fs(role));
    }

    bool available() override {
        const py::gil_scoped_acquire python;
        return truth(runtime) && truth(runtime.attr("available"));
    }
    int slots() override {
        const py::gil_scoped_acquire python;
        return runtime.attr("slots").cast<int>();
    }
    Text cache_key() override {
        const py::gil_scoped_acquire python;
        return fs(runtime.attr("model_cache_key"));
    }

    FolderAnswer describe_folder(const Text &evidence) override {
        const py::gil_scoped_acquire python;
        const py::object answer = asked("describe_folder", text(evidence), progress, cancelled);
        return {said(answer["what"]), said(answer["role"]), said(answer["kept"])};
    }
    FileAnswer describe_file(const Text &request, const Text &picture) override {
        const py::gil_scoped_acquire python;
        const py::object shown = picture.empty() ? py::object(py::none()) : py::object(py::bytes(picture));
        const py::object answer = asked("describe_file", text(request), progress, cancelled, py::arg("picture") = shown);
        FileAnswer file{said(answer["what"]), {}, said(answer["category"]), said(answer["name"])};
        for (const py::handle thing : answer["things"])
            file.things.push_back(said(thing));
        return file;
    }
    Verdict judge_named(const Text &listing, int number, const Text &label) override {
        const py::gil_scoped_acquire python;
        return verdict(asked("judge_named", text(listing), number, text(label), progress, cancelled));
    }
    Verdict judge_category(const Text &listing, int number, const Text &label) override {
        const py::gil_scoped_acquire python;
        return verdict(asked("judge_category", text(listing), number, text(label), progress, cancelled));
    }
    bool same_thing(const Text &first, const Text &second) override {
        const py::gil_scoped_acquire python;
        return truth(asked("same_thing", text(first), text(second), progress, cancelled));
    }
    bool check_join(const Text &first, const Text &second) override {
        const py::gil_scoped_acquire python;
        return truth(asked("check_join", text(first), text(second), progress, cancelled));
    }
    bool check_fit(const Text &folder, const Text &file, bool strict) override {
        const py::gil_scoped_acquire python;
        return truth(asked("check_fit", text(folder), text(file), progress, cancelled, py::arg("strict") = strict));
    }
    std::vector<ProposedGroup> discover_groups(const Text &listing, int count) override {
        const py::gil_scoped_acquire python;
        std::vector<ProposedGroup> groups;
        for (const py::handle group : asked("discover_groups", text(listing), count, progress, cancelled))
            groups.push_back({said(group["folder"]), group["members"].cast<std::vector<int>>()});
        return groups;
    }
    Text place_file(const Text &listing, const Text &file) override {
        const py::gil_scoped_acquire python;
        return said(asked("place_file", text(listing), text(file), progress, cancelled));
    }
    Text propose_merge(const Text &listing, const Text &folder) override {
        const py::gil_scoped_acquire python;
        return said(asked("propose_merge", text(listing), text(folder), progress, cancelled));
    }
    Text propose_parent(const Text &listing, const Text &folder) override {
        const py::gil_scoped_acquire python;
        return said(asked("propose_parent", text(listing), text(folder), progress, cancelled));
    }
    Text name_folder(const Text &folder) override {
        const py::gil_scoped_acquire python;
        return said(asked("name_folder", text(folder), progress, cancelled));
    }
    Text name_series(const Text &series) override {
        const py::gil_scoped_acquire python;
        return said(asked("name_series", text(series), progress, cancelled));
    }
    Text name_subfolder(const Text &parent, const Text &files) override {
        const py::gil_scoped_acquire python;
        return said(asked("name_subfolder", text(parent), text(files), progress, cancelled));
    }
    std::pair<bool, Text> subfolder_kind(const Text &parent) override {
        const py::gil_scoped_acquire python;
        return judged(asked("subfolder_kind", text(parent), progress, cancelled));
    }
    std::pair<bool, Text> check_sibling(const Text &parent, const Text &folder) override {
        const py::gil_scoped_acquire python;
        return judged(asked("check_sibling", text(parent), text(folder), progress, cancelled));
    }

    void carry_context() { context = py::module_::import("contextvars").attr("copy_context")(); }

    void prestart() override {
        const py::gil_scoped_acquire python;
        asked("prestart", cancelled);
    }
    Json rewrite_query(const Text &query) override {
        const py::gil_scoped_acquire python;
        return json_of(asked("rewrite_query", text(query), progress, cancelled));
    }
    std::vector<Text> review_search_terms(const Text &subject, const std::vector<Text> &terms) override {
        const py::gil_scoped_acquire python;
        std::vector<Text> chosen;
        for (const py::handle term : asked("review_search_terms", text(subject), texts(terms), progress, cancelled))
            chosen.push_back(said(term));
        return chosen;
    }
    std::vector<Text> review_results(const Text &request, const std::vector<Candidate> &files) override {
        const py::gil_scoped_acquire python;
        py::list candidates;
        for (const Candidate &file : files) {
            py::dict candidate;
            candidate["key"] = text(file.key);
            candidate["name"] = text(file.name);
            candidate["folder"] = text(file.folder);
            candidate["kind"] = text(file.kind);
            candidate["excerpt"] = text(file.excerpt);
            candidate["size_bytes"] = file.size_bytes;
            candidate["modified"] = text(file.modified);
            candidates.append(candidate);
        }
        std::vector<Text> kept;
        for (const py::handle key : asked("review_results", text(request), candidates, progress, cancelled))
            kept.push_back(fs(key));
        return kept;
    }
    std::vector<Text> describe_search_folders(const std::vector<Text> &evidence) override {
        const py::gil_scoped_acquire python;
        std::vector<Text> roles;
        for (const py::handle folder : asked("describe_search_folders", texts(evidence), progress, cancelled))
            roles.push_back(said(folder["role"]));
        return roles;
    }

private:
    // runtime.method(arguments), with the context variables carried.
    template <typename... Arguments> py::object asked(const char *method, Arguments &&...arguments) {
        return ::asked(context.attr("copy")().attr("run"), runtime.attr(method), std::forward<Arguments>(arguments)...);
    }
    static Verdict verdict(const py::object &answer) { return {said(answer["kind"]), said(answer["folder"])}; }
    // A yes or no together with a few words.
    static std::pair<bool, Text> judged(const py::object &answer) {
        const py::tuple parts = answer;
        return {truth(parts[0]), said(parts[1])};
    }

    py::object runtime, progress, cancelled, context;
};

class PythonEmbedder : public Embedder {
public:
    PythonEmbedder(py::object embeddings, py::object status, py::object progress, py::object cancelled)
        : embeddings(std::move(embeddings)), status(std::move(status)), progress(std::move(progress)), cancelled(std::move(cancelled)) {}

    Text fingerprint() override {
        const py::gil_scoped_acquire python;
        return said(embeddings.attr("fingerprint"));
    }
    size_t dimensions() override {
        const py::gil_scoped_acquire python;
        return embeddings.attr("dimensions").cast<size_t>();
    }
    void prestart() override {
        const py::gil_scoped_acquire python;
        asked(embeddings.attr("prestart"), cancelled);
    }
    std::vector<std::vector<float>> embed(const std::vector<Text> &inputs, bool query) override {
        const py::gil_scoped_acquire python;
        const py::object embed = embeddings.attr("embed");
        const py::object answer = query ? asked(embed, texts(inputs), status, progress, cancelled, py::arg("query") = true)
                                        : asked(embed, texts(inputs), status, progress, cancelled);
        const auto rows = py::array_t<float, py::array::c_style | py::array::forcecast>::ensure(answer);
        if (!rows || rows.ndim() != 2 || static_cast<size_t>(rows.shape(0)) != inputs.size())
            throw ModelFailure("The search model returned invalid vectors");
        std::vector<std::vector<float>> vectors;
        for (py::ssize_t row = 0; row < rows.shape(0); ++row)
            vectors.emplace_back(rows.data(row, 0), rows.data(row, 0) + rows.shape(1));
        return vectors;
    }

private:
    py::object embeddings, status, progress, cancelled;
};

class PythonVision : public Vision {
public:
    PythonVision(py::object vision, py::object status, py::object cancelled)
        : vision(std::move(vision)), status(std::move(status)), cancelled(std::move(cancelled)) {}

    bool available() override {
        const py::gil_scoped_acquire python;
        return truth(vision.attr("available"));
    }
    int slots() override {
        const py::gil_scoped_acquire python;
        return vision.attr("slots").cast<int>();
    }
    Text fingerprint() override {
        const py::gil_scoped_acquire python;
        return said(vision.attr("fingerprint"));
    }
    bool needs_pdf_image(const Text &path, const Text &words, const Text &layout) override {
        const py::gil_scoped_acquire python;
        if (!layout.empty() && truth(py::getattr(vision, "accepts_layout_hints", py::none())))
            return truth(asked(vision.attr("needs_pdf_image"), text(path), text(words), status, cancelled, text(layout)));
        return truth(asked(vision.attr("needs_pdf_image"), text(path), text(words), status, cancelled));
    }
    bool prepare_frame(const Text &path, const Text &kind) override {
        const py::gil_scoped_acquire python;
        constexpr size_t budget = 8 * 1024 * 1024, max_frames = 128;
        if (frame_bytes >= budget || frames.size() >= max_frames || !py::hasattr(vision, "prepare_frame"))
            return false;
        py::object frame;
        try {
            frame = asked(vision.attr("prepare_frame"), path_object(path), text(kind));
        } catch (const Failure &) {
            return false;  // The normal description pass can retry a transient read failure.
        }
        if (!py::isinstance<py::bytes>(frame))
            return false;
        // Decoders can release the GIL while another reader fills the queue.
        const auto bytes = py::len(frame);
        if (!bytes || bytes > budget - frame_bytes || frames.size() >= max_frames)
            return false;
        frames[text(path)] = frame;
        frame_bytes += bytes;
        return true;
    }

    Text describe(const Text &path, const Text &kind) override {
        const py::gil_scoped_acquire python;
        const py::str key = text(path);
        if (frames.contains(key)) {
            const auto frame = frames.attr("pop")(key);
            return said(asked(vision.attr("describe"), path_object(path), text(kind), status, cancelled, frame));
        }
        return said(asked(vision.attr("describe"), path_object(path), text(kind), status, cancelled));
    }

private:
    py::object vision, status, cancelled;
    py::dict frames;  // released with this request, including cancellation and exceptions
    size_t frame_bytes = 0;
};

}  // namespace

std::unique_ptr<Model> python_model(py::object runtime, py::object progress, py::object cancelled) {
    return std::make_unique<PythonModel>(std::move(runtime), std::move(progress), std::move(cancelled));
}

void carry_context(Model &model) {
    static_cast<PythonModel &>(model).carry_context();
}

std::unique_ptr<Embedder> python_embedder(py::object embeddings, py::object status, py::object progress, py::object cancelled) {
    return std::make_unique<PythonEmbedder>(std::move(embeddings), std::move(status), std::move(progress), std::move(cancelled));
}

std::unique_ptr<Vision> python_vision(py::object vision, py::object status, py::object cancelled) {
    return std::make_unique<PythonVision>(std::move(vision), std::move(status), std::move(cancelled));
}
