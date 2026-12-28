#pragma push_macro("slots")
#undef slots
#include <pybind11/embed.h>
#pragma pop_macro("slots")

#include "backend.h"

#include <QDateTime>
#include <QJsonDocument>

#include "qt_messages.h"

namespace py = pybind11;

// The backend's Python objects. They live as long as the process.
struct Backend::Objects {
    py::object operations, context, path, planAction, organizationPlan, arrivals;
    py::object config() const { return context.attr("config"); }
    py::object plan;  // of the last scan; its folder snapshots authorize the apply
    py::object arguments, result;  // of the operation in progress
};

namespace {
QString toText(const py::handle &value) { return QString::fromStdString(py::str(value).cast<std::string>()); }

py::list actionList(const py::object &planAction, const QVector<PlanAction> &actions) {
    py::list list;
    for (const PlanAction &action : actions) {
        py::object identity = py::none();
        if (!action.identity.isEmpty()) {
            py::list parts;
            for (qint64 part : action.identity)
                parts.append(part);
            identity = parts;
        }
        list.append(planAction(action.type.toStdString(), action.src.toStdString(), action.dst.toStdString(),
                               action.category.toStdString(), action.reason.toStdString(), identity));
    }
    return list;
}

void readActions(const py::handle &source, QVector<PlanAction> &actions) {
    for (const py::handle action : source) {
        PlanAction item{toText(action.attr("type")), toText(action.attr("src_rel")), toText(action.attr("dst_rel")),
                        toText(action.attr("category")), toText(action.attr("reason")), {}};
        const py::object identity = action.attr("source_identity");
        if (!identity.is_none())
            for (const py::handle part : identity)
                item.identity.append(part.cast<qint64>());
        actions.append(item);
    }
}

// A Python error as the log shows it everywhere else: "Traceback (most recent call last): …".
std::string traceback(py::error_already_set &error) {
    const py::object trace = error.trace() ? py::object(error.trace()) : py::object(py::none());
    return py::str("").attr("join")(py::module_::import("traceback").attr("format_exception")(error.type(), error.value(), trace)).cast<std::string>();
}

QStringList strings(const py::handle &source) {
    QStringList list;
    for (const py::handle item : source)
        list.append(toText(item));
    return list;
}

py::list pythonStrings(const QStringList &source) {
    py::list list;
    for (const QString &item : source)
        list.append(item.toStdString());
    return list;
}
}  // namespace

Backend::Backend(const BackendOptions &options, QObject *parent) : QObject(parent), options(options) {
    qRegisterMetaType<std::shared_ptr<Inventory>>();
    qRegisterMetaType<std::shared_ptr<Plan>>();
    qRegisterMetaType<ExecutionResult>();
    qRegisterMetaType<UndoResult>();
    qRegisterMetaType<QList<QPair<QString, QString>>>();
    openedAt = QDateTime::currentMSecsSinceEpoch() / 1000.0;
}

Backend::~Backend() {
    // The user may close the window while hardware detection still uses this backend.
    if (startupThread.joinable())
        startupThread.join();
}

void Backend::start() {
    if (startupThread.joinable())
        return;
    // The interpreter starts and loads the backend off the window's thread, so the window can show first.
    startupThread = std::thread([this] {
        try {
            if (options.pythonHome.isEmpty()) {
                py::initialize_interpreter();
            } else {
                PyConfig config;
                PyConfig_InitPythonConfig(&config);
                config.write_bytecode = 0;
                PyConfig_SetString(&config, &config.home, options.pythonHome.toStdWString().c_str());
                py::initialize_interpreter(&config, 0, nullptr, false);
            }
        } catch (const std::exception &error) {
            // Python itself could not start, for example when its standard library is missing.
            const QString message = QString("Python could not start: %1").arg(error.what());
            QMetaObject::invokeMethod(this, [this, message] { emit startFailed(message); }, Qt::QueuedConnection);
            return;
        }
        QString failure;
        try {
            py::module_ sys = py::module_::import("sys");
            sys.attr("path").attr("insert")(0, options.codebase.toStdString());
            for (const QString &path : options.extraPaths)
                sys.attr("path").attr("append")(path.toStdString());
            if (!options.sitePackages.isEmpty())
                py::module_::import("site").attr("addsitedir")(options.sitePackages.toStdString());
            py::module_::import("app.platforms").attr("require_supported_platform")();
            logQtMessagesToBackend();
            objects = new Objects;
            objects->path = py::module_::import("pathlib").attr("Path");
            if (options.contextFactory.isEmpty()) {
                const py::object configType = py::module_::import("app.config").attr("AppConfig");
                const py::object config = options.appDataDir.isEmpty() ? configType()
                                                                       : configType(objects->path(options.appDataDir.toStdString()));
                const py::module_ logging = py::module_::import("app.logging_setup");
                logging.attr("setup_logging")(py::object(config.attr("app_data_dir")).attr("__truediv__")("logs"));
                sys.attr("excepthook") = logging.attr("log_unhandled_exception");
                objects->context = py::module_::import("app.bootstrap").attr("AppContext")(config);
            } else {
                const QStringList parts = options.contextFactory.split(':');
                objects->context = py::module_::import(parts[0].toStdString().c_str()).attr(parts[1].toStdString().c_str())();
            }
            objects->operations = py::module_::import("app.operations");
            const py::module_ core = py::module_::import("app.core.api");
            objects->planAction = core.attr("PlanAction");
            objects->organizationPlan = core.attr("OrganizationPlan");
            objects->arrivals = core.attr("ArrivalWatch")();
            ready = true;
        } catch (py::error_already_set &error) {
            failure = error.matches(PyExc_RuntimeError) ? toText(error.value()) : QString::fromStdString(error.what());
            try {
                py::module_::import("logging").attr("getLogger")("app.ui.backend").attr("error")("Application failed to start or run\n%s", traceback(error));
            } catch (py::error_already_set &) {
            }
        } catch (const std::exception &error) {
            failure = error.what();
        }
        PyEval_SaveThread();
        QMetaObject::invokeMethod(this, [this, failure] {
            if (ready)
                emit started();
            else
                emit startFailed(failure);
        }, Qt::QueuedConnection);
    });
}

void Backend::shutdown() {
    if (!ready)
        return;
    py::gil_scoped_acquire gil;
    try {
        objects->context.attr("shutdown")();
    } catch (py::error_already_set &) {
    }
}

// ---- background operations

bool Backend::run(const QString &operationKind, std::function<void()> prepare, const char *operation, std::function<void()> deliver) {
    if (!ready || !kind.isEmpty())
        return false;
    kind = operationKind;
    cancelRequested = false;
    std::thread([this, operationKind, prepare = std::move(prepare), operation, deliver = std::move(deliver)] {
        QString error;
        bool stopped = false;
        {
            py::gil_scoped_acquire gil;
            try {
                objects->arguments = py::tuple();
                objects->result = py::none();
                if (prepare)
                    prepare();
                const py::object target = objects->operations.attr(operation);
                const py::object arguments = objects->arguments;
                const py::object call = py::cpp_function([target, arguments](const py::object &context, const py::object &status,
                                                                             const py::object &progress, const py::object &cancelled) {
                    return target(context, *py::tuple(arguments), status, progress, cancelled);
                });
                const py::object status = py::cpp_function([this](const std::string &message) { emit this->status(QString::fromStdString(message)); });
                const py::object progress = py::cpp_function([this](double done, double total, const std::string &name) {
                    emit this->progress(done, total, QString::fromStdString(name));
                });
                const py::object cancelled = py::cpp_function([this] { return cancelRequested.load(); });
                const py::tuple outcome = objects->operations.attr("run")(objects->context, operationKind.toStdString(), call, status, progress, cancelled);
                objects->result = outcome[0];
                error = toText(outcome[1]);
                stopped = outcome[2].cast<bool>();
                if (error.isEmpty() && !stopped && deliver)
                    deliver();
            } catch (py::error_already_set &failure) {
                py::module_::import("logging").attr("getLogger")("app.ui.backend").attr("error")("Operation could not be run\n%s", traceback(failure));
                error = "Couldn't complete this request. Please try again.";
            }
        }
        QMetaObject::invokeMethod(this, [this, operationKind, error, stopped] {
            kind.clear();
            emit finished(operationKind, error, stopped);
        }, Qt::QueuedConnection);
    }).detach();
    return true;
}

bool Backend::scan(const QString &root) {
    return run("scan", [this, root] { objects->arguments = py::make_tuple(objects->path(root.toStdString())); }, "scan", [this] {
        const py::tuple result = objects->result;
        objects->plan = result[1];
        auto inventory = std::make_shared<Inventory>();
        auto plan = std::make_shared<Plan>();
        const py::object source = result[0];
        inventory->root = plan->root = toText(source.attr("root"));
        for (const py::handle entry : source.attr("entries"))
            inventory->entries.append(toText(entry.attr("rel_path")));
        inventory->directories = strings(source.attr("directories"));
        inventory->protectedDirs = strings(source.attr("protected_directories"));
        for (const auto item : py::dict(source.attr("folder_notes")))
            inventory->notes.insert(toText(item.first), toText(item.second));
        inventory->totalFiles = inventory->entries.size();
        inventory->skippedCount = source.attr("skipped_count").cast<int>();
        inventory->errorCount = source.attr("error_count").cast<int>();
        inventory->authorized = py::len(source.attr("authorization")) > 0;
        readActions(result[1].attr("actions"), plan->actions);
        plan->warnings = strings(result[1].attr("warnings"));
        plan->excludedCount = result[1].attr("excluded_count").cast<int>();
        emit scanned(inventory, plan);
    });
}

bool Backend::apply(const QVector<PlanAction> &actions) {
    return run("apply", [this, actions] {
        const py::object scanned = objects->plan;
        objects->arguments = py::make_tuple(objects->organizationPlan(
            scanned.attr("root"), actionList(objects->planAction, actions), py::list(scanned.attr("warnings")),
            py::arg("authorization") = scanned.attr("authorization")));
    }, "apply", [this] {
        const py::object result = objects->result;
        emit applied({result.attr("succeeded").cast<int>(), result.attr("failed").cast<int>(), result.attr("skipped").cast<int>(),
                      strings(result.attr("errors"))});
    });
}

bool Backend::undo(const UndoTarget &confirmed) {
    // Another window or a watched folder may have added a batch during confirmation.
    const UndoTarget current = undoTarget();
    if (current.root.isEmpty() || current.id != confirmed.id || current.root != confirmed.root)
        return false;
    return run("undo", [this, confirmed] {
        objects->arguments = py::make_tuple(objects->path(confirmed.root.toStdString()), confirmed.id);
    }, "undo", [this] {
        const py::object result = objects->result;
        emit undone({result.attr("reversed_ok").cast<int>(), result.attr("skipped").cast<int>(), strings(result.attr("errors"))});
    });
}

bool Backend::fileArrivals(const QString &root, const QStringList &names) {
    return run("watch", [this, root, names] {
        objects->arguments = py::make_tuple(objects->path(root.toStdString()), pythonStrings(names));
    }, "file_arrivals", [this] {
        QList<QPair<QString, QString>> moved;
        for (const py::handle item : objects->result) {
            const py::tuple pair = py::reinterpret_borrow<py::tuple>(item);
            moved.append({toText(pair[0]), toText(pair[1])});
        }
        emit arrivalsFiled(moved);
    });
}

bool Backend::search(const QString &root, const QString &query) {
    return run("search", [this, root, query] {
        objects->arguments = py::make_tuple(objects->path(root.toStdString()), query.toStdString());
    }, "search", [this] {
        const std::string payload = py::module_::import("json").attr("dumps")(objects->result).cast<std::string>();
        emit searched(QJsonDocument::fromJson(QByteArray::fromStdString(payload)).object());
    });
}

bool Backend::install() {
    return run("install", nullptr, "install", nullptr);
}

void Backend::cancel() {
    cancelRequested = true;
    if (!ready)
        return;
    py::gil_scoped_acquire gil;
    try {
        objects->context.attr("cancel_ai")();
    } catch (py::error_already_set &) {
    }
}

// ---- preferences

QVariant Backend::setting(const QString &key) const {
    if (!ready)
        return {};
    py::gil_scoped_acquire gil;
    const py::object value = objects->config().attr("get")(key.toStdString());
    if (value.is_none())
        return {};
    if (py::isinstance<py::bool_>(value))
        return value.cast<bool>();
    if (py::isinstance<py::str>(value))
        return toText(value);
    return strings(value);
}

void Backend::saveSettings(const QVariantMap &values) {
    py::gil_scoped_acquire gil;
    py::dict changes;
    for (auto it = values.begin(); it != values.end(); ++it) {
        const std::string key = it.key().toStdString();
        if (it.value().typeId() == QMetaType::Bool)
            changes[key.c_str()] = it.value().toBool();
        else if (it.value().typeId() == QMetaType::QStringList)
            changes[key.c_str()] = pythonStrings(it.value().toStringList());
        else
            changes[key.c_str()] = it.value().toString().toStdString();
    }
    objects->config().attr("update")(changes);
}

// ---- the local AI

bool Backend::aiAvailable() const {
    if (!ready)
        return false;
    py::gil_scoped_acquire gil;
    return objects->context.attr("runtime").attr("available").cast<bool>();
}

QString Backend::backendLabel() const {
    if (!ready)
        return {};
    py::gil_scoped_acquire gil;
    return toText(objects->context.attr("runtime").attr("backend_label"));
}

void Backend::prepareSearch() {
    py::gil_scoped_acquire gil;
    objects->context.attr("prepare_search")();
}

void Backend::releaseModel() {
    py::gil_scoped_acquire gil;
    objects->context.attr("runtime").attr("shutdown")();
}

void Backend::setSearchExclusions(const QStringList &patterns) {
    py::gil_scoped_acquire gil;
    objects->context.attr("search").attr("exclude_patterns") = pythonStrings(patterns);
}

// ---- folders and names

QString Backend::rootProblem(const QString &root) const {
    py::gil_scoped_acquire gil;
    const py::tuple checked = py::module_::import("app.core.api").attr("validate_root_selection")(
        objects->path(root.toStdString()).attr("expanduser")());
    return checked[0].cast<bool>() ? QString() : toText(checked[1]);
}

QString Backend::resolved(const QString &root) const {
    py::gil_scoped_acquire gil;
    return toText(objects->path(root.toStdString()).attr("expanduser")().attr("resolve")());
}

QStringList Backend::blockedRoots() const {
    py::gil_scoped_acquire gil;
    return strings(py::module_::import("app.core.api").attr("blocked_roots")());
}

QString Backend::typeLabel(const QString &name, bool isDir, bool executable) const {
    py::gil_scoped_acquire gil;
    return toText(py::module_::import("app.core.api").attr("type_label")(
        name.toStdString(), py::arg("is_dir") = isDir, py::arg("executable") = executable));
}

bool Backend::validFilename(const QString &name) const {
    py::gil_scoped_acquire gil;
    return py::module_::import("app.core.api").attr("is_valid_filename")(name.toStdString()).cast<bool>();
}

// ---- the plan on screen

bool Backend::checkEdit(const QVector<PlanAction> &actions, QVector<PlanAction> &valid, QString &reason) {
    py::gil_scoped_acquire gil;
    const py::tuple checked = objects->operations.attr("check_edit")(objects->context, objects->plan,
                                                                    actionList(objects->planAction, actions));
    if (checked[0].is_none()) {
        reason = toText(checked[1]);
        return false;
    }
    readActions(checked[0].attr("actions"), valid);
    return true;
}

UndoTarget Backend::undoTarget() const {
    if (!ready || !kind.isEmpty())
        return {};
    py::gil_scoped_acquire gil;
    try {
        const py::object batch = objects->context.attr("journal").attr("undo_target")(openedAt);
        if (!batch.is_none())
            return {batch.attr("id").cast<qint64>(), toText(batch.attr("root"))};
    } catch (const std::exception &error) {
        qWarning("Could not check the undo journal: %s", error.what());
    }
    return {};
}

// ---- new files in the watched folder

void Backend::notePresent(const QString &root) {
    py::gil_scoped_acquire gil;
    try {
        objects->arrivals.attr("note_present")(objects->path(root.toStdString()));
    } catch (py::error_already_set &) {
    }
}

void Backend::forgetPending() {
    py::gil_scoped_acquire gil;
    objects->arrivals.attr("reset")();
}

QStringList Backend::readyArrivals(const QString &root, bool &waiting) {
    py::gil_scoped_acquire gil;
    const py::object config = objects->config();
    py::object patterns = config.attr("get")("exclude_patterns");
    const py::tuple found = objects->arrivals.attr("ready")(
        objects->path(root.toStdString()), patterns.is_none() ? py::list() : py::list(patterns),
        py::arg("shortcuts_movable") = config.attr("get")("shortcuts_movable"),
        py::arg("executables_movable") = config.attr("get")("executables_movable"));
    waiting = found[1].cast<bool>();
    return strings(found[0]);
}

// ---- facts shown by the dialogs

QString Backend::text(const QString &expression) const {
    py::gil_scoped_acquire gil;
    py::dict names;
    names["context"] = objects->context;
    try {
        return toText(py::eval(expression.toStdString(), py::globals(), names));
    } catch (py::error_already_set &error) {
        return QString("error: ") + error.what();
    }
}
