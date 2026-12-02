#include "core/vss.hpp"
#include "core/models.hpp"

#include <windows.h>
#include <objbase.h>
#include <vss.h>
#include <vswriter.h>
#include <vsbackup.h>

#include <algorithm>
#include <cstring>
#include <cwctype>
#include <iomanip>
#include <set>
#include <sstream>

namespace aoni {

namespace {

std::wstring to_upper_w(std::wstring s) {
    for (auto& ch : s) {
        ch = static_cast<wchar_t>(std::towupper(ch));
    }
    return s;
}

std::string hr_to_hex(HRESULT hr) {
    std::ostringstream oss;
    oss << "0x" << std::hex << std::uppercase << std::setw(8) << std::setfill('0')
        << static_cast<uint32_t>(hr);
    return oss.str();
}

HRESULT wait_vss_async(IVssAsync* async) {
    if (!async) return E_POINTER;
    HRESULT hr = async->Wait();
    if (FAILED(hr)) return hr;
    HRESULT status = S_OK;
    hr = async->QueryStatus(&status, nullptr);
    if (FAILED(hr)) return hr;
    if (status == VSS_S_ASYNC_FINISHED) return S_OK;
    return FAILED(status) ? status : E_FAIL;
}

std::wstring ensure_trailing_backslash(std::wstring s) {
    if (!s.empty() && s.back() != L'\\' && s.back() != L'/') {
        s.push_back(L'\\');
    }
    return s;
}

} // namespace

bool is_process_elevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return false;
    }
    TOKEN_ELEVATION elev{};
    DWORD ret_len = 0;
    BOOL ok = GetTokenInformation(token, TokenElevation, &elev, sizeof(elev), &ret_len);
    CloseHandle(token);
    return ok && elev.TokenIsElevated != 0;
}

std::wstring extract_local_fixed_volume_root(const std::string& utf8_path) {
    if (utf8_path.size() < 2) return {};
    std::wstring w = utf8_to_wide(utf8_path);
    // Reject UNC paths (\\server\share) and device paths (\\?\...)
    if (w.size() >= 2 && (w[0] == L'\\' || w[0] == L'/') && (w[1] == L'\\' || w[1] == L'/')) {
        return {};
    }
    // Expect standard drive letter path like "C:\..." or "C:/..." or "C:"
    if (w.size() >= 2 && std::iswalpha(w[0]) && w[1] == L':') {
        std::wstring root;
        root.push_back(static_cast<wchar_t>(std::towupper(w[0])));
        root.push_back(L':');
        root.push_back(L'\\');
        UINT dtype = GetDriveTypeW(root.c_str());
        if (dtype == DRIVE_FIXED) {
            return root;
        }
    }
    return {};
}

VssSnapshotSet::~VssSnapshotSet() {
    release();
}

VssSnapshotSet::VssSnapshotSet(VssSnapshotSet&& other) noexcept
    : vss_(other.vss_),
      has_snapshot_set_(other.has_snapshot_set_),
      com_initialized_(other.com_initialized_),
      mappings_(std::move(other.mappings_)) {
    std::memcpy(snapshot_set_id_, other.snapshot_set_id_, sizeof(snapshot_set_id_));
    other.vss_ = nullptr;
    other.has_snapshot_set_ = false;
    other.com_initialized_ = false;
    std::memset(other.snapshot_set_id_, 0, sizeof(other.snapshot_set_id_));
}

VssSnapshotSet& VssSnapshotSet::operator=(VssSnapshotSet&& other) noexcept {
    if (this != &other) {
        release();
        vss_ = other.vss_;
        has_snapshot_set_ = other.has_snapshot_set_;
        com_initialized_ = other.com_initialized_;
        std::memcpy(snapshot_set_id_, other.snapshot_set_id_, sizeof(snapshot_set_id_));
        mappings_ = std::move(other.mappings_);
        other.vss_ = nullptr;
        other.has_snapshot_set_ = false;
        other.com_initialized_ = false;
        std::memset(other.snapshot_set_id_, 0, sizeof(other.snapshot_set_id_));
    }
    return *this;
}

void VssSnapshotSet::release() noexcept {
    if (vss_) {
        if (has_snapshot_set_) {
            IVssAsync* async = nullptr;
            if (SUCCEEDED(vss_->BackupComplete(&async)) && async) {
                wait_vss_async(async);
                async->Release();
            }
            VSS_ID set_id{};
            std::memcpy(&set_id, snapshot_set_id_, sizeof(VSS_ID));
            LONG deleted = 0;
            VSS_ID non_deleted = GUID_NULL;
            vss_->DeleteSnapshots(set_id, VSS_OBJECT_SNAPSHOT_SET, TRUE, &deleted, &non_deleted);
            has_snapshot_set_ = false;
        }
        vss_->FreeWriterMetadata();
        vss_->Release();
        vss_ = nullptr;
    }
    mappings_.clear();
    if (com_initialized_) {
        CoUninitialize();
        com_initialized_ = false;
    }
}

void VssSnapshotSet::add_mapping_for_test(const std::wstring& volume_root, const std::wstring& shadow_root) {
    VolumeMapping m;
    m.volume_root = ensure_trailing_backslash(volume_root);
    m.volume_root_upper = to_upper_w(m.volume_root);
    m.shadow_root = ensure_trailing_backslash(shadow_root);
    m.shadow_root_upper = to_upper_w(m.shadow_root);
    mappings_.push_back(std::move(m));
}

bool VssSnapshotSet::create_for_sources(
    const std::vector<std::string>& sources,
    std::vector<std::string>& warnings) {
    release();

    // 1. Collect unique local fixed volume roots
    std::set<std::wstring> volumes;
    for (const auto& s : sources) {
        std::wstring root = extract_local_fixed_volume_root(s);
        if (!root.empty()) {
            volumes.insert(root);
        }
    }
    if (volumes.empty()) {
        // Only UNC / non-fixed sources; nothing to snapshot with VSS.
        return false;
    }

    if (!is_process_elevated()) {
        warnings.push_back(
            "VSS activado pero AoniBackup no se ejecuta como Administrador; "
            "continuando en modo directo (archivos bloqueados podrian omitirse).");
        return false;
    }

    // 2. Initialize COM on this thread
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (hr == S_OK || hr == S_FALSE) {
        com_initialized_ = true;
    } else if (hr != RPC_E_CHANGED_MODE) {
        warnings.push_back("VSS: CoInitializeEx fallo (" + hr_to_hex(hr) + "); continuando en modo directo.");
        return false;
    }

    // 3. Create IVssBackupComponents
    hr = CreateVssBackupComponents(&vss_);
    if (FAILED(hr) || !vss_) {
        warnings.push_back("VSS: CreateVssBackupComponents fallo (" + hr_to_hex(hr) + "); continuando en modo directo.");
        release();
        return false;
    }

    hr = vss_->InitializeForBackup();
    if (FAILED(hr)) {
        warnings.push_back("VSS: InitializeForBackup fallo (" + hr_to_hex(hr) + "); continuando en modo directo.");
        release();
        return false;
    }

    hr = vss_->SetContext(VSS_CTX_BACKUP);
    if (FAILED(hr)) {
        warnings.push_back("VSS: SetContext fallo (" + hr_to_hex(hr) + "); continuando en modo directo.");
        release();
        return false;
    }

    hr = vss_->SetBackupState(false, false, VSS_BT_COPY, false);
    if (FAILED(hr)) {
        warnings.push_back("VSS: SetBackupState fallo (" + hr_to_hex(hr) + "); continuando en modo directo.");
        release();
        return false;
    }

    // Gather writer metadata (best-effort; some systems have slow/disabled writers)
    {
        IVssAsync* async = nullptr;
        hr = vss_->GatherWriterMetadata(&async);
        if (SUCCEEDED(hr) && async) {
            wait_vss_async(async);
            async->Release();
        }
    }

    // 4. Start snapshot set and add volumes
    VSS_ID set_id = GUID_NULL;
    hr = vss_->StartSnapshotSet(&set_id);
    if (FAILED(hr)) {
        warnings.push_back("VSS: StartSnapshotSet fallo (" + hr_to_hex(hr) + "); continuando en modo directo.");
        release();
        return false;
    }
    static_assert(sizeof(VSS_ID) == sizeof(snapshot_set_id_), "VSS_ID must be 16 bytes");
    std::memcpy(snapshot_set_id_, &set_id, sizeof(VSS_ID));
    has_snapshot_set_ = true;

    std::vector<std::pair<std::wstring, VSS_ID>> added_vols;
    for (const auto& vol : volumes) {
        VSS_ID snap_id = GUID_NULL;
        std::wstring vol_mut = vol;
        hr = vss_->AddToSnapshotSet(vol_mut.data(), GUID_NULL, &snap_id);
        if (FAILED(hr)) {
            warnings.push_back(
                "VSS: no se pudo agregar el volumen " + wide_to_utf8(vol) +
                " (" + hr_to_hex(hr) + "); se leera en modo directo.");
            continue;
        }
        added_vols.emplace_back(vol, snap_id);
    }

    if (added_vols.empty()) {
        warnings.push_back("VSS: ningun volumen pudo agregarse al snapshot; continuando en modo directo.");
        release();
        return false;
    }

    // 5. PrepareForBackup + DoSnapshotSet
    {
        IVssAsync* async = nullptr;
        hr = vss_->PrepareForBackup(&async);
        if (SUCCEEDED(hr) && async) {
            hr = wait_vss_async(async);
            async->Release();
        }
        if (FAILED(hr)) {
            warnings.push_back("VSS: PrepareForBackup fallo (" + hr_to_hex(hr) + "); continuando en modo directo.");
            release();
            return false;
        }
    }

    {
        IVssAsync* async = nullptr;
        hr = vss_->DoSnapshotSet(&async);
        if (SUCCEEDED(hr) && async) {
            hr = wait_vss_async(async);
            async->Release();
        }
        if (FAILED(hr)) {
            warnings.push_back("VSS: DoSnapshotSet fallo (" + hr_to_hex(hr) + "); continuando en modo directo.");
            release();
            return false;
        }
    }

    // 6. Query shadow device paths
    for (const auto& [vol, snap_id] : added_vols) {
        VSS_SNAPSHOT_PROP prop{};
        hr = vss_->GetSnapshotProperties(snap_id, &prop);
        if (SUCCEEDED(hr) && prop.m_pwszSnapshotDeviceObject) {
            VolumeMapping m;
            m.volume_root = ensure_trailing_backslash(vol);
            m.volume_root_upper = to_upper_w(m.volume_root);
            m.shadow_root = ensure_trailing_backslash(std::wstring(prop.m_pwszSnapshotDeviceObject));
            m.shadow_root_upper = to_upper_w(m.shadow_root);
            mappings_.push_back(std::move(m));
        } else {
            warnings.push_back(
                "VSS: GetSnapshotProperties fallo para " + wide_to_utf8(vol) +
                " (" + hr_to_hex(hr) + ").");
        }
        VssFreeSnapshotProperties(&prop);
    }

    if (mappings_.empty()) {
        release();
        return false;
    }
    return true;
}

std::filesystem::path VssSnapshotSet::translate_path(const std::filesystem::path& original) const {
    if (mappings_.empty()) return original;
    std::wstring w = original.wstring();
    // Normalize forward slashes to backslashes for prefix check
    std::wstring norm = w;
    for (auto& ch : norm) {
        if (ch == L'/') ch = L'\\';
    }
    std::wstring upper = to_upper_w(norm);

    for (const auto& m : mappings_) {
        if (upper.size() >= m.volume_root_upper.size() &&
            upper.compare(0, m.volume_root_upper.size(), m.volume_root_upper) == 0) {
            std::wstring rel = norm.substr(m.volume_root_upper.size());
            return std::filesystem::path(m.shadow_root + rel);
        }
        // Also handle bare drive like "C:" matching "C:\"
        if (m.volume_root_upper.size() == 3 && upper.size() == 2 &&
            upper[0] == m.volume_root_upper[0] && upper[1] == L':') {
            return std::filesystem::path(m.shadow_root);
        }
    }
    return original;
}

std::filesystem::path VssSnapshotSet::untranslate_path(const std::filesystem::path& shadow_path) const {
    if (mappings_.empty()) return shadow_path;
    std::wstring w = shadow_path.wstring();
    std::wstring upper = to_upper_w(w);

    for (const auto& m : mappings_) {
        if (upper.size() >= m.shadow_root_upper.size() &&
            upper.compare(0, m.shadow_root_upper.size(), m.shadow_root_upper) == 0) {
            std::wstring rel = w.substr(m.shadow_root_upper.size());
            return std::filesystem::path(m.volume_root + rel);
        }
    }
    return shadow_path;
}

} // namespace aoni
