// The local model as the core asks it: every request goes to the runtime object of app.ai.
#include "binding.h"

#include <pybind11/stl.h>

namespace {

class PythonModel : public Model {
public:
    PythonModel(py::object runtime, py::object progress, py::object cancelled)
        : runtime(std::move(runtime)), progress(std::move(progress)), cancelled(std::move(cancelled)),
          model_error(py::module_::import("app.ai.llm_server").attr("LLMServerError")) {
        const py::module_ prompts = py::module_::import("app.ai.prompts");
        folder_prompt = fs(prompts.attr("FOLDER_ROLE_PROMPT"));
        file_prompt = fs(prompts.attr("FILE_PROMPT"));
        organizer_prompts = Json::array();
        for (const py::handle prompt : prompts.attr("ORGANIZER_PROMPTS"))
            organizer_prompts.items.push_back(fs(prompt));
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

private:
    // runtime.method(arguments): its answer, or the failure the core knows the error as.
    template <typename... Arguments> py::object asked(const char *method, Arguments &&...arguments) {
        try {
            return runtime.attr(method)(std::forward<Arguments>(arguments)...);
        } catch (py::error_already_set &error) {
            if (error.matches(model_error))
                throw ModelFailure(fs(py::str(error.value())), kept(error.value()));
            fail(error);
        }
    }
    static bool truth(py::handle value) { return PyObject_IsTrue(value.ptr()) == 1; }
    static Verdict verdict(const py::object &answer) { return {said(answer["kind"]), said(answer["folder"])}; }
    // A yes or no together with a few words.
    static std::pair<bool, Text> judged(const py::object &answer) {
        const py::tuple parts = answer;
        return {truth(parts[0]), said(parts[1])};
    }

    py::object runtime, progress, cancelled, model_error;
};

}  // namespace

std::unique_ptr<Model> python_model(py::object runtime, py::object progress, py::object cancelled) {
    return std::make_unique<PythonModel>(std::move(runtime), std::move(progress), std::move(cancelled));
}
