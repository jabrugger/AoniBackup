#include "core/store.hpp"
#include "core/crypto.hpp"
#include "core/service.hpp"

#include <aclapi.h>
#include <sddl.h>
#include <shlobj.h>
#include <sqlite3.h>

#include <stdexcept>

namespace aoni {

namespace fs = std::filesystem;

namespace {
struct Stmt {
    sqlite3_stmt* s = nullptr;
    Stmt(sqlite3* db, const char* sql) {
        if (sqlite3_prepare_v2(db, sql, -1, &s, nullptr) != SQLITE_OK) {
            throw std::runtime_error(std::string("sqlite3_prepare_v2 failed: ") + sqlite3_errmsg(db));
        }
    }
    ~Stmt() {
        if (s) sqlite3_finalize(s);
    }
    void bind_text(int idx, const std::string& v) {
        sqlite3_bind_text(s, idx, v.c_str(), static_cast<int>(v.size()), SQLITE_TRANSIENT);
    }
    void bind_int64(int idx, int64_t v) { sqlite3_bind_int64(s, idx, v); }
    void bind_null(int idx) { sqlite3_bind_null(s, idx); }
    std::string col_text(int idx) const {
        const unsigned char* p = sqlite3_column_text(s, idx);
        return p ? reinterpret_cast<const char*>(p) : "";
    }
    bool col_is_null(int idx) const { return sqlite3_column_type(s, idx) == SQLITE_NULL; }
};
} // namespace

Store::Store(sqlite3* db) : db_(db) {
    migrate();
}

Store::Store(const fs::path& db_path) {
    if (db_path.has_parent_path()) {
        fs::create_directories(db_path.parent_path());
    }
    std::string u8 = wide_to_utf8(db_path.wstring());
    if (sqlite3_open(u8.c_str(), &db_) != SQLITE_OK) {
        std::string err = db_ ? sqlite3_errmsg(db_) : "unknown error";
        if (db_) sqlite3_close(db_);
        db_ = nullptr;
        throw std::runtime_error("Failed to open SQLite DB: " + err);
    }
    migrate();
}

Store Store::open_in_memory() {
    sqlite3* db = nullptr;
    if (sqlite3_open(":memory:", &db) != SQLITE_OK) {
        throw std::runtime_error("Failed to open in-memory SQLite DB");
    }
    return Store(db);
}

fs::path Store::user_db_path() {
    PWSTR local_app = nullptr;
    fs::path base;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local_app))) {
        base = fs::path(local_app);
        CoTaskMemFree(local_app);
    } else {
        base = fs::temp_directory_path();
    }
    return base / L"AoniBackup" / L"aoni.db";
}

fs::path Store::service_db_path() {
    PWSTR prog_data = nullptr;
    fs::path base;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramData, 0, nullptr, &prog_data))) {
        base = fs::path(prog_data);
        CoTaskMemFree(prog_data);
    } else {
        base = fs::path(L"C:\\ProgramData");
    }
    return base / L"AoniBackup" / L"aoni.db";
}

fs::path Store::default_db_path() {
    if (is_running_as_service() || is_service_installed()) {
        return service_db_path();
    }
    return user_db_path();
}

const wchar_t* Store::service_data_dir_sddl() {
    // Strictly SYSTEM + Administrators ONLY: prevents non-admin local users from
    // tampering with scheduled hooks in aoni.db (LPE to SYSTEM) or reading machine-DPAPI keys.
    return L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)";
}

void Store::ensure_service_data_dir_acls() {
    fs::path root = service_db_path().parent_path();
    fs::path keys = root / L"keys";

    const wchar_t* sddl = service_data_dir_sddl();
    PSECURITY_DESCRIPTOR psd = nullptr;
    SECURITY_ATTRIBUTES sa{};
    SECURITY_ATTRIBUTES* psa = nullptr;
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &psd, nullptr)) {
        sa.nLength = sizeof(sa);
        sa.lpSecurityDescriptor = psd;
        sa.bInheritHandle = FALSE;
        psa = &sa;
    }

    CreateDirectoryW(root.c_str(), psa);
    CreateDirectoryW(keys.c_str(), psa);

    if (psd) {
        BOOL dacl_present = FALSE, dacl_defaulted = FALSE;
        PACL dacl = nullptr;
        if (GetSecurityDescriptorDacl(psd, &dacl_present, &dacl, &dacl_defaulted) && dacl_present) {
            auto apply_acl = [&](const fs::path& target) {
                SetNamedSecurityInfoW(
                    const_cast<LPWSTR>(target.c_str()), SE_FILE_OBJECT,
                    DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                    nullptr, nullptr, dacl, nullptr);
            };
            apply_acl(root);
            apply_acl(keys);

            // Also lock down pre-existing DB/WAL/SHM and key files on upgrades.
            std::error_code ec;
            for (const auto& entry : fs::directory_iterator(root, fs::directory_options::skip_permission_denied, ec)) {
                if (entry.is_regular_file(ec)) apply_acl(entry.path());
            }
            ec.clear();
            for (const auto& entry : fs::directory_iterator(keys, fs::directory_options::skip_permission_denied, ec)) {
                if (entry.is_regular_file(ec)) apply_acl(entry.path());
            }
        }
        LocalFree(psd);
    }
}

Store::~Store() {
    if (db_) sqlite3_close(db_);
}

Store::Store(Store&& other) noexcept : db_(other.db_) { other.db_ = nullptr; }

Store& Store::operator=(Store&& other) noexcept {
    if (this != &other) {
        if (db_) sqlite3_close(db_);
        db_ = other.db_;
        other.db_ = nullptr;
    }
    return *this;
}

void Store::exec(const char* sql) const {
    char* errmsg = nullptr;
    if (sqlite3_exec(db_, sql, nullptr, nullptr, &errmsg) != SQLITE_OK) {
        std::string err = errmsg ? errmsg : "sqlite3_exec error";
        if (errmsg) sqlite3_free(errmsg);
        throw std::runtime_error(err);
    }
}

void Store::migrate() {
    auto ensure_column = [&](const char* table, const char* col, const char* def_sql) {
        std::string pragma = std::string("PRAGMA table_info(") + table + ")";
        Stmt st(db_, pragma.c_str());
        bool found = false;
        while (sqlite3_step(st.s) == SQLITE_ROW) {
            if (st.col_text(1) == col) {
                found = true;
                break;
            }
        }
        if (!found) {
            std::string alter = std::string("ALTER TABLE ") + table + " ADD COLUMN " + col + " " + def_sql;
            exec(alter.c_str());
        }
    };

    exec(
        "PRAGMA journal_mode = WAL;"
        "PRAGMA synchronous = NORMAL;"
        "PRAGMA foreign_keys = ON;"
        "PRAGMA busy_timeout = 5000;"
        "CREATE TABLE IF NOT EXISTS repositories ("
        "  id TEXT PRIMARY KEY,"
        "  name TEXT NOT NULL UNIQUE,"
        "  path TEXT NOT NULL,"
        "  zstd_level INTEGER NOT NULL DEFAULT 3,"
        "  min_free_bytes INTEGER,"
        "  created_at TEXT NOT NULL"
        ");"
        "CREATE TABLE IF NOT EXISTS tasks ("
        "  id TEXT PRIMARY KEY,"
        "  name TEXT NOT NULL UNIQUE,"
        "  enabled INTEGER NOT NULL DEFAULT 1,"
        "  config_json TEXT NOT NULL,"
        "  created_at TEXT NOT NULL,"
        "  updated_at TEXT NOT NULL"
        ");"
        "CREATE TABLE IF NOT EXISTS task_runs ("
        "  id TEXT PRIMARY KEY,"
        "  task_id TEXT NOT NULL,"
        "  task_name TEXT NOT NULL,"
        "  started_at TEXT NOT NULL,"
        "  started_unix INTEGER NOT NULL DEFAULT 0,"
        "  finished_at TEXT,"
        "  status TEXT NOT NULL,"
        "  results_json TEXT NOT NULL,"
        "  summary TEXT"
        ");"
        "CREATE TABLE IF NOT EXISTS run_logs ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  run_id TEXT NOT NULL,"
        "  timestamp TEXT NOT NULL,"
        "  level TEXT NOT NULL,"
        "  message TEXT NOT NULL,"
        "  FOREIGN KEY (run_id) REFERENCES task_runs(id) ON DELETE CASCADE"
        ");"
        "CREATE TABLE IF NOT EXISTS app_settings ("
        "  key TEXT PRIMARY KEY,"
        "  value TEXT NOT NULL"
        ");");

    // Idempotent schema upgrades for databases created by earlier prototypes
    ensure_column("repositories", "zstd_level", "INTEGER NOT NULL DEFAULT 3");
    ensure_column("repositories", "min_free_bytes", "INTEGER");
    ensure_column("repositories", "net_user", "TEXT");
    ensure_column("task_runs", "started_unix", "INTEGER NOT NULL DEFAULT 0");
    ensure_column("task_runs", "summary", "TEXT");

    exec("CREATE INDEX IF NOT EXISTS idx_runs_task ON task_runs(task_id, started_unix DESC);");
}

void Store::upsert_repository(const RepositoryConfig& r) {
    Stmt st(db_,
        "INSERT INTO repositories (id, name, path, zstd_level, min_free_bytes, created_at, net_user) "
        "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7) "
        "ON CONFLICT(id) DO UPDATE SET name=excluded.name, path=excluded.path, "
        "zstd_level=excluded.zstd_level, min_free_bytes=excluded.min_free_bytes, net_user=excluded.net_user");
    st.bind_text(1, r.id);
    st.bind_text(2, r.name);
    st.bind_text(3, r.path);
    st.bind_int64(4, r.zstd_level);
    if (r.min_free_bytes) st.bind_int64(5, static_cast<int64_t>(*r.min_free_bytes));
    else st.bind_null(5);
    st.bind_text(6, r.created_at);
    st.bind_text(7, r.net_user);
    if (sqlite3_step(st.s) != SQLITE_DONE) {
        throw std::runtime_error(std::string("upsert_repository failed: ") + sqlite3_errmsg(db_));
    }
}

std::vector<RepositoryConfig> Store::list_repositories() const {
    Stmt st(db_, "SELECT id, name, path, zstd_level, min_free_bytes, created_at, net_user FROM repositories ORDER BY name ASC");
    std::vector<RepositoryConfig> out;
    while (sqlite3_step(st.s) == SQLITE_ROW) {
        RepositoryConfig r;
        r.id = st.col_text(0);
        r.name = st.col_text(1);
        r.path = st.col_text(2);
        r.zstd_level = static_cast<int>(sqlite3_column_int64(st.s, 3));
        if (!st.col_is_null(4)) r.min_free_bytes = static_cast<uint64_t>(sqlite3_column_int64(st.s, 4));
        r.created_at = st.col_text(5);
        if (!st.col_is_null(6)) r.net_user = st.col_text(6);
        out.push_back(std::move(r));
    }
    return out;
}

std::optional<RepositoryConfig> Store::get_repository(const std::string& id_or_name) const {
    Stmt st(db_, "SELECT id, name, path, zstd_level, min_free_bytes, created_at, net_user FROM repositories WHERE id=?1 OR name=?1");
    st.bind_text(1, id_or_name);
    if (sqlite3_step(st.s) != SQLITE_ROW) return std::nullopt;
    RepositoryConfig r;
    r.id = st.col_text(0);
    r.name = st.col_text(1);
    r.path = st.col_text(2);
    r.zstd_level = static_cast<int>(sqlite3_column_int64(st.s, 3));
    if (!st.col_is_null(4)) r.min_free_bytes = static_cast<uint64_t>(sqlite3_column_int64(st.s, 4));
    r.created_at = st.col_text(5);
    if (!st.col_is_null(6)) r.net_user = st.col_text(6);
    return r;
}

bool Store::delete_repository(const std::string& id) {
    Stmt st(db_, "DELETE FROM repositories WHERE id=?1");
    st.bind_text(1, id);
    sqlite3_step(st.s);
    return sqlite3_changes(db_) > 0;
}

void Store::upsert_task(const TaskConfig& t) {
    std::string json_str = to_json_task(t).dump();
    Stmt st(db_,
        "INSERT INTO tasks (id, name, enabled, config_json, created_at, updated_at) "
        "VALUES (?1, ?2, ?3, ?4, ?5, ?6) "
        "ON CONFLICT(id) DO UPDATE SET name=excluded.name, enabled=excluded.enabled, "
        "config_json=excluded.config_json, updated_at=excluded.updated_at");
    st.bind_text(1, t.id);
    st.bind_text(2, t.name);
    st.bind_int64(3, t.enabled ? 1 : 0);
    st.bind_text(4, json_str);
    st.bind_text(5, t.created_at);
    st.bind_text(6, t.updated_at);
    if (sqlite3_step(st.s) != SQLITE_DONE) {
        throw std::runtime_error(std::string("upsert_task failed: ") + sqlite3_errmsg(db_));
    }
}

std::vector<TaskConfig> Store::list_tasks() const {
    Stmt st(db_, "SELECT config_json FROM tasks ORDER BY name ASC");
    std::vector<TaskConfig> out;
    while (sqlite3_step(st.s) == SQLITE_ROW) {
        auto j = nlohmann::json::parse(st.col_text(0));
        out.push_back(from_json_task(j));
    }
    return out;
}

std::optional<TaskConfig> Store::get_task(const std::string& id_or_name) const {
    Stmt st(db_, "SELECT config_json FROM tasks WHERE id=?1 OR name=?1");
    st.bind_text(1, id_or_name);
    if (sqlite3_step(st.s) != SQLITE_ROW) return std::nullopt;
    return from_json_task(nlohmann::json::parse(st.col_text(0)));
}

bool Store::delete_task(const std::string& id) {
    Stmt st(db_, "DELETE FROM tasks WHERE id=?1");
    st.bind_text(1, id);
    sqlite3_step(st.s);
    return sqlite3_changes(db_) > 0;
}

void Store::create_run(const TaskRunRecord& run) {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& d : run.destination_results) arr.push_back(to_json_dest_result(d));
    Stmt st(db_,
        "INSERT INTO task_runs (id, task_id, task_name, started_at, started_unix, finished_at, status, results_json, summary) "
        "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9)");
    st.bind_text(1, run.id);
    st.bind_text(2, run.task_id);
    st.bind_text(3, run.task_name);
    st.bind_text(4, run.started_at);
    st.bind_int64(5, run.started_unix);
    if (run.finished_at) st.bind_text(6, *run.finished_at); else st.bind_null(6);
    st.bind_text(7, run_status_str(run.status));
    st.bind_text(8, arr.dump());
    if (run.summary) st.bind_text(9, *run.summary); else st.bind_null(9);
    if (sqlite3_step(st.s) != SQLITE_DONE) {
        throw std::runtime_error(std::string("create_run failed: ") + sqlite3_errmsg(db_));
    }
}

void Store::update_run(const TaskRunRecord& run) {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& d : run.destination_results) arr.push_back(to_json_dest_result(d));
    Stmt st(db_, "UPDATE task_runs SET finished_at=?2, status=?3, results_json=?4, summary=?5 WHERE id=?1");
    st.bind_text(1, run.id);
    if (run.finished_at) st.bind_text(2, *run.finished_at); else st.bind_null(2);
    st.bind_text(3, run_status_str(run.status));
    st.bind_text(4, arr.dump());
    if (run.summary) st.bind_text(5, *run.summary); else st.bind_null(5);
    sqlite3_step(st.s);
}

std::vector<TaskRunRecord> Store::list_runs(const std::string& task_id, int limit) const {
    std::vector<TaskRunRecord> out;
    const char* sql = task_id.empty()
        ? "SELECT id, task_id, task_name, started_at, started_unix, finished_at, status, results_json, summary FROM task_runs ORDER BY started_unix DESC LIMIT ?1"
        : "SELECT id, task_id, task_name, started_at, started_unix, finished_at, status, results_json, summary FROM task_runs WHERE task_id=?1 ORDER BY started_unix DESC LIMIT ?2";
    Stmt st(db_, sql);
    if (task_id.empty()) {
        st.bind_int64(1, limit);
    } else {
        st.bind_text(1, task_id);
        st.bind_int64(2, limit);
    }
    while (sqlite3_step(st.s) == SQLITE_ROW) {
        TaskRunRecord r;
        r.id = st.col_text(0);
        r.task_id = st.col_text(1);
        r.task_name = st.col_text(2);
        r.started_at = st.col_text(3);
        r.started_unix = sqlite3_column_int64(st.s, 4);
        if (!st.col_is_null(5)) r.finished_at = st.col_text(5);
        r.status = run_status_from_str(st.col_text(6));
        auto arr = nlohmann::json::parse(st.col_text(7), nullptr, false);
        if (arr.is_array()) {
            for (const auto& item : arr) r.destination_results.push_back(from_json_dest_result(item));
        }
        if (!st.col_is_null(8)) r.summary = st.col_text(8);
        out.push_back(std::move(r));
    }
    return out;
}

void Store::append_log(const std::string& run_id, const std::string& level, const std::string& message) {
    Stmt st(db_, "INSERT INTO run_logs (run_id, timestamp, level, message) VALUES (?1, ?2, ?3, ?4)");
    st.bind_text(1, run_id);
    st.bind_text(2, now_utc_iso());
    st.bind_text(3, level);
    st.bind_text(4, message);
    sqlite3_step(st.s);
}

std::vector<LogEntry> Store::list_logs(const std::string& run_id) const {
    Stmt st(db_, "SELECT id, run_id, timestamp, level, message FROM run_logs WHERE run_id=?1 ORDER BY id ASC");
    st.bind_text(1, run_id);
    std::vector<LogEntry> out;
    while (sqlite3_step(st.s) == SQLITE_ROW) {
        LogEntry e;
        e.id = sqlite3_column_int64(st.s, 0);
        e.run_id = st.col_text(1);
        e.timestamp = st.col_text(2);
        e.level = st.col_text(3);
        e.message = st.col_text(4);
        out.push_back(std::move(e));
    }
    return out;
}

std::optional<std::string> Store::get_setting(const std::string& key) const {
    Stmt st(db_, "SELECT value FROM app_settings WHERE key=?1");
    st.bind_text(1, key);
    if (sqlite3_step(st.s) == SQLITE_ROW) {
        return st.col_text(0);
    }
    return std::nullopt;
}

void Store::set_setting(const std::string& key, const std::string& value) {
    Stmt st(db_,
        "INSERT INTO app_settings (key, value) VALUES (?1, ?2) "
        "ON CONFLICT(key) DO UPDATE SET value=excluded.value");
    st.bind_text(1, key);
    st.bind_text(2, value);
    sqlite3_step(st.s);
}

ConfigExportBundle Store::export_config() const {
    ConfigExportBundle b;
    b.schema_version = 1;
    b.exported_at = now_utc_iso();
    b.repositories = list_repositories();
    b.tasks = list_tasks();

    nlohmann::json jr = nlohmann::json::array();
    for (const auto& r : b.repositories) jr.push_back(to_json_repo(r));
    nlohmann::json jt = nlohmann::json::array();
    for (const auto& t : b.tasks) jt.push_back(to_json_task(t));
    nlohmann::json payload = {{"schema_version", 1}, {"repositories", jr}, {"tasks", jt}};
    b.sha256 = sha256_hex(payload.dump());
    return b;
}

} // namespace aoni
