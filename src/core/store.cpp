#include "core/store.hpp"
#include "core/crypto.hpp"
#include "core/service.hpp"
#include "core/vss.hpp"

#include <windows.h>
#include <aclapi.h>
#include <lm.h>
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
    void run(const char* what) {
        if (sqlite3_step(s) != SQLITE_DONE) {
            throw std::runtime_error(std::string(what) + " failed: " + sqlite3_errmsg(sqlite3_db_handle(s)));
        }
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
    // OW: files made by an elevated admin belong to that user, whose unelevated programs could
    // otherwise rewrite this very list.
    return L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;RC;;;OW)";
}

namespace {

constexpr const wchar_t* QUARANTINE_MARK = L".no-confiable-";

struct LocalMem {
    void* p = nullptr;
    ~LocalMem() { if (p) LocalFree(p); }
};

struct FileHandle {
    HANDLE h = INVALID_HANDLE_VALUE;
    ~FileHandle() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
};

bool is_admin_side_sid(PSID sid) {
    return IsWellKnownSid(sid, WinLocalSystemSid) || IsWellKnownSid(sid, WinBuiltinAdministratorsSid);
}

bool is_current_user(PSID sid) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    alignas(TOKEN_USER) BYTE buf[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    DWORD len = 0;
    const bool same = GetTokenInformation(token, TokenUser, buf, sizeof(buf), &len) &&
                      EqualSid(sid, reinterpret_cast<TOKEN_USER*>(buf)->User.Sid);
    CloseHandle(token);
    return same;
}

bool is_administrator_account(PSID sid) {
    BYTE admins[SECURITY_MAX_SID_SIZE];
    DWORD admins_len = sizeof(admins);
    wchar_t group[256]{}, domain[256]{};
    DWORD group_len = 256, domain_len = 256;
    SID_NAME_USE use{};
    if (!CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, admins, &admins_len) ||
        !LookupAccountSidW(nullptr, admins, group, &group_len, domain, &domain_len, &use)) {
        return false;
    }

    bool found = false;
    LPBYTE data = nullptr;
    DWORD count = 0, total = 0;
    if (NetLocalGroupGetMembers(nullptr, group, 0, &data, MAX_PREFERRED_LENGTH, &count, &total, nullptr) == NERR_Success) {
        const auto* members = reinterpret_cast<const LOCALGROUP_MEMBERS_INFO_0*>(data);
        for (DWORD i = 0; i < count && !found; ++i) found = EqualSid(sid, members[i].lgrmi0_sid) != FALSE;
    }
    if (data) NetApiBufferFree(data);
    if (found) return true;

    // Administrators through a domain group.
    wchar_t user[256]{};
    DWORD user_len = 256;
    domain_len = 256;
    if (!LookupAccountSidW(nullptr, sid, user, &user_len, domain, &domain_len, &use) || use != SidTypeUser) return false;
    const std::wstring account = std::wstring(domain) + L"\\" + user;
    data = nullptr;
    if (NetUserGetLocalGroups(nullptr, account.c_str(), 0, LG_INCLUDE_INDIRECT, &data, MAX_PREFERRED_LENGTH, &count, &total) == NERR_Success) {
        const auto* groups = reinterpret_cast<const LOCALGROUP_USERS_INFO_0*>(data);
        for (DWORD i = 0; i < count && !found; ++i) found = _wcsicmp(groups[i].lgrui0_name, group) == 0;
    }
    if (data) NetApiBufferFree(data);
    return found;
}

/// True when only administrators could have written inside a folder with this DACL.
bool is_private_dacl(PACL dacl) {
    if (!dacl) return false; // no DACL: open to everyone
    for (DWORD i = 0; i < dacl->AceCount; ++i) {
        void* ace = nullptr;
        if (!GetAce(dacl, i, &ace)) return false;
        const auto* header = static_cast<const ACE_HEADER*>(ace);
        if (header->AceType == ACCESS_DENIED_ACE_TYPE) continue;
        if (header->AceType != ACCESS_ALLOWED_ACE_TYPE) return false;
        PSID sid = &static_cast<ACCESS_ALLOWED_ACE*>(ace)->SidStart;
        if (!is_admin_side_sid(sid) && !IsWellKnownSid(sid, WinCreatorOwnerRightsSid)) return false;
    }
    return true;
}

enum class Origin { Private, Trusted, Untrusted };

/// Opens the object itself (never what a link points to), decides who controlled it until now
/// and, unless untrusted, leaves it owned by Administrators with the service ACL.
Origin take_over(const fs::path& path, bool directory, bool inside_private_dir, PSECURITY_DESCRIPTOR sd) {
    FileHandle file;
    file.h = CreateFileW(
        path.c_str(), READ_CONTROL | WRITE_DAC | WRITE_OWNER | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file.h == INVALID_HANDLE_VALUE) return Origin::Untrusted; // it denies access to administrators

    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file.h, &info)) return Origin::Untrusted;
    const bool is_dir = (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if ((info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || is_dir != directory) return Origin::Untrusted;
    if (!directory && info.nNumberOfLinks > 1) return Origin::Untrusted;

    PSID owner = nullptr;
    PACL dacl = nullptr;
    LocalMem current;
    if (GetSecurityInfo(file.h, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                        &owner, nullptr, &dacl, nullptr, &current.p) != ERROR_SUCCESS) {
        return Origin::Untrusted;
    }
    if (!inside_private_dir && !is_admin_side_sid(owner) && !is_current_user(owner) && !is_administrator_account(owner)) {
        return Origin::Untrusted;
    }
    const Origin origin = is_private_dacl(dacl) ? Origin::Private : Origin::Trusted;

    // Not SetNamedSecurityInfo: it would also rewrite the children, through links if there are any.
    if (!SetKernelObjectSecurity(
            file.h, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, sd)) {
        throw std::runtime_error("No se pudo proteger " + wide_to_utf8(path.wstring()) +
                                 " (error " + std::to_string(GetLastError()) + ")");
    }
    return origin;
}

fs::path move_aside(const fs::path& path) {
    fs::path dest = path;
    dest += QUARANTINE_MARK + utf8_to_wide(generate_uuid_v4().substr(0, 8));
    if (!MoveFileExW(path.c_str(), dest.c_str(), 0)) {
        throw std::runtime_error(
            wide_to_utf8(path.wstring()) + " no fue creado por un administrador y no se pudo apartar (error " +
            std::to_string(GetLastError()) + "). Revisalo y eliminalo antes de usar el modo servicio.");
    }
    return dest;
}

} // namespace

std::vector<fs::path> Store::ensure_service_data_dir_acls() {
    return secure_data_dir(service_db_path().parent_path());
}

std::vector<fs::path> Store::secure_data_dir(const fs::path& root) {
    if (!is_process_elevated()) {
        throw std::runtime_error("Se necesitan permisos de administrador para preparar " + wide_to_utf8(root.wstring()));
    }
    LocalMem dir_sd, full_sd;
    const std::wstring with_owner = std::wstring(L"O:BA") + service_data_dir_sddl();
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(service_data_dir_sddl(), SDDL_REVISION_1, &dir_sd.p, nullptr) ||
        !ConvertStringSecurityDescriptorToSecurityDescriptorW(with_owner.c_str(), SDDL_REVISION_1, &full_sd.p, nullptr)) {
        throw std::runtime_error("No se pudo preparar la seguridad de la carpeta del servicio");
    }
    std::vector<fs::path> moved;

    auto prepare_dir = [&](const fs::path& dir, bool inside_private_dir) {
        SECURITY_ATTRIBUTES sa{sizeof(sa), dir_sd.p, FALSE};
        auto create = [&]() { return CreateDirectoryW(dir.c_str(), &sa) != FALSE; };
        if (!create()) {
            if (GetLastError() != ERROR_ALREADY_EXISTS) {
                throw std::runtime_error("No se pudo crear " + wide_to_utf8(dir.wstring()) +
                                         " (error " + std::to_string(GetLastError()) + ")");
            }
            const Origin origin = take_over(dir, true, inside_private_dir, full_sd.p);
            if (origin != Origin::Untrusted) return origin == Origin::Private;
            moved.push_back(move_aside(dir));
            if (!create()) throw std::runtime_error("Otro programa está interfiriendo con " + wide_to_utf8(dir.wstring()));
        }
        if (take_over(dir, true, true, full_sd.p) == Origin::Untrusted) {
            throw std::runtime_error("No se pudo proteger " + wide_to_utf8(dir.wstring()));
        }
        return true;
    };
    auto secure_files = [&](const fs::path& dir, bool was_private) {
        std::vector<fs::path> files;
        for (const auto& entry : fs::directory_iterator(dir)) {
            const bool real_dir = entry.is_directory() && !entry.is_symlink();
            if (!real_dir && entry.path().filename().wstring().find(QUARANTINE_MARK) == std::wstring::npos) {
                files.push_back(entry.path());
            }
        }
        for (const auto& f : files) {
            if (take_over(f, false, was_private, full_sd.p) == Origin::Untrusted && fs::exists(fs::symlink_status(f))) {
                moved.push_back(move_aside(f));
            }
        }
    };

    // The folder first: from then on nobody else can add anything while its contents are reviewed.
    const fs::path keys = root / L"keys";
    const bool root_private = prepare_dir(root, false);
    const bool keys_private = prepare_dir(keys, root_private);
    secure_files(root, root_private);
    secure_files(keys, keys_private);
    return moved;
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
    st.run("delete_repository");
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

std::vector<TaskConfig> Store::list_tasks(std::vector<BrokenTask>* broken) const {
    Stmt st(db_, "SELECT config_json, id, name, enabled FROM tasks ORDER BY name ASC");
    std::vector<TaskConfig> out;
    int rc = SQLITE_ROW;
    while ((rc = sqlite3_step(st.s)) == SQLITE_ROW) {
        try {
            out.push_back(from_json_task(nlohmann::json::parse(st.col_text(0))));
        } catch (const std::exception& ex) {
            if (broken) broken->push_back({st.col_text(1), st.col_text(2), sqlite3_column_int(st.s, 3) != 0, ex.what()});
        }
    }
    if (rc != SQLITE_DONE) throw std::runtime_error(std::string("list_tasks failed: ") + sqlite3_errmsg(db_));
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
    st.run("delete_task");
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
    st.run("update_run");
}

size_t Store::fail_interrupted_runs(const std::string& reason) {
    Stmt st(db_, "UPDATE task_runs SET status='failed', finished_at=?1, summary=?2 WHERE status='running'");
    st.bind_text(1, now_utc_iso());
    st.bind_text(2, reason);
    st.run("fail_interrupted_runs");
    return static_cast<size_t>(sqlite3_changes(db_));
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
    st.run("append_log");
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
    st.run("set_setting");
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

void Store::replace_with(const Store& other) {
    sqlite3_backup* backup = sqlite3_backup_init(db_, "main", other.db_, "main");
    if (!backup) throw std::runtime_error(std::string("No se pudo copiar la configuración: ") + sqlite3_errmsg(db_));
    int rc = SQLITE_OK;
    for (int i = 0; i < 100; ++i) { // up to 10 s while another process uses either database
        rc = sqlite3_backup_step(backup, -1);
        if (rc != SQLITE_BUSY && rc != SQLITE_LOCKED) break;
        sqlite3_sleep(100);
    }
    sqlite3_backup_finish(backup);
    if (rc != SQLITE_DONE) {
        throw std::runtime_error(std::string("No se pudo copiar la configuración: ") + sqlite3_errstr(rc));
    }
}

void Store::import_history(const fs::path& other_db, bool overwrite_settings) {
    // A second read-only connection, because a database cannot be attached inside a transaction.
    sqlite3* raw = nullptr;
    const int rc = sqlite3_open_v2(wide_to_utf8(other_db.wstring()).c_str(), &raw, SQLITE_OPEN_READONLY, nullptr);
    struct Closer { sqlite3* db; ~Closer() { sqlite3_close(db); } } closer{raw};
    if (rc != SQLITE_OK) throw std::runtime_error("No se pudo leer el historial del otro modo");
    sqlite3_busy_timeout(raw, 5000);

    auto copy_rows = [&](const char* select, const char* insert) {
        Stmt in(raw, select);
        Stmt out(db_, insert);
        int step = SQLITE_ROW;
        while ((step = sqlite3_step(in.s)) == SQLITE_ROW) {
            for (int c = 0; c < sqlite3_column_count(in.s); ++c) sqlite3_bind_value(out.s, c + 1, sqlite3_column_value(in.s, c));
            if (sqlite3_step(out.s) != SQLITE_DONE) throw std::runtime_error(std::string("import_history failed: ") + sqlite3_errmsg(db_));
            sqlite3_reset(out.s);
        }
        if (step != SQLITE_DONE) throw std::runtime_error(std::string("import_history failed: ") + sqlite3_errmsg(raw));
    };
    // Logs go first, while a run that is missing here can still be told apart.
    exec("PRAGMA defer_foreign_keys = ON;");
    copy_rows("SELECT run_id, timestamp, level, message FROM run_logs WHERE run_id IN (SELECT id FROM task_runs) ORDER BY id",
              "INSERT INTO run_logs (run_id, timestamp, level, message) SELECT ?1, ?2, ?3, ?4 "
              "WHERE NOT EXISTS (SELECT 1 FROM task_runs WHERE id=?1)");
    copy_rows("SELECT id, task_id, task_name, started_at, started_unix, finished_at, status, results_json, summary FROM task_runs",
              "INSERT OR IGNORE INTO task_runs (id, task_id, task_name, started_at, started_unix, finished_at, status, results_json, summary) "
              "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9)");
    copy_rows("SELECT key, value FROM app_settings WHERE key NOT LIKE 'mode\\_%' ESCAPE '\\'",
              overwrite_settings ? "INSERT OR REPLACE INTO app_settings (key, value) VALUES (?1, ?2)"
                                 : "INSERT OR IGNORE INTO app_settings (key, value) VALUES (?1, ?2)");
}

void Store::transaction(const std::function<void()>& body) {
    exec("BEGIN IMMEDIATE;");
    try {
        body();
        exec("COMMIT;");
    } catch (...) {
        sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
        throw;
    }
}

} // namespace aoni
