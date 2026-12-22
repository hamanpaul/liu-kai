#ifndef LIUKAI_INSTALLER_WINDOWS_BACKEND_HPP
#define LIUKAI_INSTALLER_WINDOWS_BACKEND_HPP
#include "../tsf/registration_support.hpp"
#include "dual_architecture_transaction.hpp"
#include "deployment_access_preflight.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cwctype>
#include <functional>
#include <memory>

namespace boshiamy::installer {
using namespace setup;

class SharedResourceStore {
public:
    virtual ~SharedResourceStore() = default;
    virtual HRESULT read(Resource resource, ResourceState* state) = 0;
    virtual HRESULT apply(Resource resource, const ResourceState& desired) = 0;
    virtual HRESULT restore(Resource resource, const ResourceState& snapshot) = 0;
    virtual HRESULT verify_applied(Resource, const ResourceState& desired, const ResourceState& observed) const {
        return desired == observed ? S_OK : kConflict;
    }
    virtual HRESULT project_apply_state(Resource, const ResourceState& state, ResourceState* out) const {
        if (!out) return E_POINTER;
        *out = state;
        return S_OK;
    }
    virtual HRESULT verify_install_health() { return S_OK; }
    virtual HRESULT prepare_apply_targets(TransactionOperation, const InstallRequest&, const ResourceStates&,
                                          ResourceStates* desired) { return desired ? S_OK : E_POINTER; }
    virtual bool failure_may_have_mutated(Resource, HRESULT) const { return true; }
};

/** CLSID 機碼的完整內容；交易快照保存它，回復時逐值還原。 */
struct RegistryTree {
    static constexpr DWORD kMaxDepth = 32, kMaxRows = 4096, kMaxNameUnits = 32760, kMaxValueBytes = 1024 * 1024;
    static constexpr DWORD kFormatVersion = 1;
    struct Value {
        std::wstring name;
        DWORD type = 0;
        std::vector<BYTE> bytes;
        bool operator==(const Value& other) const {
            return name == other.name && type == other.type && bytes == other.bytes;
        }
    };
    std::wstring name;
    std::vector<Value> values;
    std::vector<RegistryTree> children;

    /** 登錄的列舉順序沒有意義，所以只比內容。 */
    bool operator==(const RegistryTree& other) const {
        return name == other.name &&
            std::is_permutation(values.begin(), values.end(), other.values.begin(), other.values.end()) &&
            std::is_permutation(children.begin(), children.end(), other.children.begin(), other.children.end());
    }
    template <class Rows> static auto find(Rows& rows, const std::wstring& name) {
        return std::find_if(rows.begin(), rows.end(),
            [&](const auto& row) { return _wcsicmp(row.name.c_str(), name.c_str()) == 0; });
    }
    std::wstring text(const std::wstring& value_name) const {
        const auto value = find(values, value_name);
        demand_that(value != values.end(), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
        std::wstring text;
        demand_that(decode_string(value->type, value->bytes, &text), kInvalidData);
        return text;
    }
    void set_text(const std::wstring& value_name, const std::wstring& text) {
        auto value = find(values, value_name);
        if (value == values.end()) value = values.insert(value, Value{value_name, REG_SZ, {}});
        value->type = REG_SZ;
        value->bytes = string_bytes(text);
    }

    static RegistryTree capture(HKEY key, DWORD depth = 0) {
        demand_that(depth <= kMaxDepth, HRESULT_FROM_WIN32(ERROR_STACK_OVERFLOW));
        DWORD child_count = 0, child_name = 0, value_count = 0, value_name = 0, value_bytes = 0;
        demand_win32(RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, &child_count, &child_name, nullptr,
            &value_count, &value_name, &value_bytes, nullptr, nullptr));
        demand_that(child_count <= kMaxRows && value_count <= kMaxRows && child_name <= kMaxNameUnits &&
            value_name <= kMaxNameUnits && value_bytes <= kMaxValueBytes, HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE));
        RegistryTree tree;
        std::vector<wchar_t> name(std::max(child_name, value_name) + 2);
        std::vector<BYTE> data(value_bytes + 1);
        for (DWORD i = 0; i < value_count; ++i) {
            DWORD units = static_cast<DWORD>(name.size()), size = static_cast<DWORD>(data.size()), type = 0;
            demand_win32(RegEnumValueW(key, i, name.data(), &units, nullptr, &type, data.data(), &size));
            tree.values.push_back({{name.data(), units}, type, {data.begin(), data.begin() + size}});
        }
        for (DWORD i = 0; i < child_count; ++i) {
            DWORD units = static_cast<DWORD>(name.size());
            demand_win32(RegEnumKeyExW(key, i, name.data(), &units, nullptr, nullptr, nullptr, nullptr));
            const std::wstring child(name.data(), units);
            RegistryKey child_key;
            demand_win32(open_key(key, child, KEY_READ, &child_key));
            tree.children.push_back(capture(child_key.get(), depth + 1));
            tree.children.back().name = child;
        }
        return tree;
    }
    void restore(HKEY parent, const std::wstring& path) const {
        RegistryKey key;
        demand_win32(create_key(parent, path, &key));
        // Restore is exact: remove current contents before recreating the snapshot.
        const LSTATUS cleared = RegDeleteTreeW(key.get(), nullptr);
        if (cleared != ERROR_FILE_NOT_FOUND) demand_win32(cleared);
        for (const auto& value : values)
            demand_win32(RegSetValueExW(key.get(), value.name.c_str(), 0, value.type, value.bytes.data(),
                static_cast<DWORD>(value.bytes.size())));
        for (const auto& child : children) child.restore(key.get(), child.name);
    }

    void transfer(WireCodec& codec, DWORD depth = 0) {
        DWORD value_count = static_cast<DWORD>(values.size()), child_count = static_cast<DWORD>(children.size());
        codec.number(value_count);
        codec.number(child_count);
        demand_that(depth <= kMaxDepth && value_count <= kMaxRows && child_count <= kMaxRows, kInvalidData);
        values.resize(value_count);
        children.resize(child_count);
        for (auto& value : values) {
            codec.list(value.name, kMaxNameUnits);
            codec.number(value.type);
            codec.list(value.bytes, kMaxValueBytes);
        }
        for (auto& child : children) {
            codec.list(child.name, kMaxNameUnits);
            demand_that(!child.name.empty(), kInvalidData);
            child.transfer(codec, depth + 1);
        }
    }
    static RegistryTree decode(std::vector<BYTE> bytes) {
        WireCodec codec(bytes, true);
        RegistryTree root;
        codec.expect(kFormatVersion);
        root.transfer(codec);
        demand_that(codec.position() == bytes.size(), kInvalidData);
        return root;
    }
};

class WindowsInstallerBackend final : public Backend {
    struct Capture {
        bool present = false;
        RegistryTree tree;
        std::vector<BYTE> bytes;
    };
    /** 一個 COM 登錄檢視，以及用來偵測外部變更的上次讀回與上次寫入。 */
    struct ComView {
        RegistryKey classes;
        bool present = false, applied_valid = false;
        std::vector<BYTE> snapshot, applied;
        void observe(const Capture& capture) {
            present = capture.present;
            snapshot = capture.bytes;
        }
        void demand_unchanged(const Capture& capture) const {
            demand_that(capture.present == present && capture.bytes == snapshot, kConflict);
        }
    };
    ComView user64_, user32_, machine64_;
    std::wstring machine_sid_, machine_install_root_;
    bool machine_writable_, machine_root_is_clsid_;
    std::wstring clsid_name_, owner_;
    SharedResourceStore& shared_;
    std::function<LONG(HKEY, const std::wstring&)> delete_owned_tree_;

    // The profile and its categories live in one shared store; the rest are COM registry views.
    static bool is_shared(Resource resource) {
        return resource >= Resource::profile && resource <= Resource::ui_element_category;
    }
    ComView& view(Resource resource) {
        return resource == Resource::machine_com_x64 ? machine64_ : resource == Resource::com_x64 ? user64_ : user32_;
    }
    const ComView& view(Resource resource) const { return const_cast<WindowsInstallerBackend*>(this)->view(resource); }
    std::wstring clsid_path(Resource resource) const {
        const bool below_clsid = resource == Resource::machine_com_x64 && machine_root_is_clsid_;
        return below_clsid ? clsid_name_ : L"CLSID\\" + clsid_name_;
    }
    static bool canonical_root(const std::wstring& value) {
        try {
            const std::filesystem::path path(value);
            if (!setup::absolute_path(value, SIZE_MAX) || path != path.lexically_normal()) return false;
            for (const auto& part : path)
                if (part == L"." || part == L"..") return false;
            return !path.filename().empty();
        } catch (...) {
            return false;
        }
    }
    static bool path_below_root(const std::wstring& path_value, const std::wstring& root_value) {
        if (!canonical_root(root_value) || !canonical_root(path_value)) return false;
        const std::filesystem::path path(path_value), root(root_value);
        auto file = path.begin();
        for (const auto& parent : root) {
            if (file == path.end() || _wcsicmp(file->c_str(), parent.c_str()) != 0) return false;
            ++file;
        }
        return file != path.end();
    }
    bool machine_request_valid(const InstallRequest& request) const {
        return !request.include_machine_com_x64 || (machine64_.classes.get() && machine_writable_ &&
            deployment_access::canonical_sid(machine_sid_) && canonical_root(machine_install_root_) &&
            !request.include_x86 && path_below_root(request.x64_binary_path, machine_install_root_) &&
            (request.expected_x64_path.empty() || path_below_root(request.expected_x64_path, machine_install_root_)));
    }

    static void read_registration(const RegistryTree& tree, ResourceState* state) {
        const auto server = RegistryTree::find(tree.children, L"InprocServer32");
        demand_that(server != tree.children.end(), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
        state->path = server->text(L"");
        state->threading_model = server->text(L"ThreadingModel");
    }
    /** 機器層 COM 另外綁定安裝者的 SID 與受管理的根目錄；傳回登錄裡記的根目錄。 */
    std::wstring machine_root(const RegistryTree& tree, const ResourceState& state) const {
        std::wstring sid, root;
        const bool readable = outcome([&] {
            sid = tree.text(L"LiuKaiInstallSid");
            root = tree.text(L"LiuKaiInstallRoot");
        }) == S_OK;
        demand_that(readable && sid == machine_sid_ && deployment_access::canonical_sid(sid) &&
            path_below_root(state.path, root) &&
            (machine_install_root_.empty() || detail::same_path(root, machine_install_root_)) &&
            state.owner == owner_ && state.threading_model == L"Apartment", kForeignOwner);
        return root;
    }

    Capture capture(Resource resource) const {
        Capture result;
        const HKEY classes = view(resource).classes.get();
        if (!classes) return result;
        RegistryKey key;
        const LSTATUS status = open_key(classes, clsid_path(resource), KEY_READ, &key);
        if (missing(status)) return result;
        demand_win32(status);
        result.tree = RegistryTree::capture(key.get());
        WireCodec codec(result.bytes, false);
        codec.expect(RegistryTree::kFormatVersion);
        result.tree.transfer(codec);
        result.present = true;
        return result;
    }
    /** 逐欄填入：狀態報告在讀取失敗時，仍會列出失敗前已讀到的欄位。 */
    void describe(Resource resource, const Capture& capture, ResourceState* state) const {
        *state = {};
        if (!capture.present) return;
        const bool machine = resource == Resource::machine_com_x64;
        state->present = true;
        state->owner = capture.tree.text(L"LiuKaiOwner");
        state->created_by_lifecycle = !machine && state->owner == owner_;
        read_registration(capture.tree, state);
        state->private_data = capture.bytes;
        if (!machine) return;
        machine_root(capture.tree, *state);
        state->created_by_lifecycle = true;
    }

    /** 寫入登錄，並同步更新預期的樹，寫完再與實際讀回的內容比對。 */
    static void write_text(HKEY key, RegistryTree& expected, const std::wstring& name, const std::wstring& text) {
        demand_that(text.find(L'\0') == std::wstring::npos && text.size() <= 32760, E_INVALIDARG);
        demand_win32(write_string(key, name.c_str(), text));
        expected.set_text(name, text);
    }
    void write_registration(Resource resource, const Capture& before, const ResourceState& desired) {
        RegistryTree expected = before.tree;
        RegistryKey key, server;
        demand_win32(create_key(view(resource).classes.get(), clsid_path(resource), &key));
        if (!before.present) {
            write_text(key.get(), expected, L"LiuKaiOwner", owner_);
            write_text(key.get(), expected, L"", kDisplayDescription);
        }
        if (resource == Resource::machine_com_x64) {
            write_text(key.get(), expected, L"LiuKaiInstallSid", machine_sid_);
            write_text(key.get(), expected, L"LiuKaiInstallRoot", machine_install_root_);
        }
        demand_win32(create_key(key.get(), L"InprocServer32", &server));
        auto child = RegistryTree::find(expected.children, L"InprocServer32");
        if (child == expected.children.end()) child = expected.children.insert(child, RegistryTree{L"InprocServer32", {}, {}});
        write_text(server.get(), *child, L"", desired.path);
        write_text(server.get(), *child, L"ThreadingModel", L"Apartment");

        const Capture after = capture(resource);
        ResourceState verified;
        describe(resource, after, &verified);
        demand_that(verified.present && verified.owner == owner_ && detail::same_path(verified.path, desired.path) &&
            verified.threading_model == L"Apartment", kInvalidData);
        demand_that(after.tree == expected, kConflict);
        view(resource).observe(after);
    }
    void delete_registration(Resource resource) {
        const HKEY classes = view(resource).classes.get();
        const std::wstring path = clsid_path(resource);
        demand_win32(delete_owned_tree_ ? delete_owned_tree_(classes, path) : RegDeleteTreeW(classes, path.c_str()));
        const Capture after = capture(resource);
        demand_that(!after.present, kInvalidData);
        view(resource).observe(after);
    }
    HRESULT apply_com(Resource resource, const ResourceState& desired) {
        ComView& target = view(resource);
        bool attempted = false;
        const HRESULT status = outcome([&] {
            if (resource == Resource::machine_com_x64) {
                demand_that(machine_writable_ && target.classes.get(), E_ACCESSDENIED);
                demand_that(!desired.present || (path_below_root(desired.path, machine_install_root_) &&
                    desired.owner == owner_), E_INVALIDARG);
            }
            target.applied_valid = false;
            const Capture before = capture(resource);
            ResourceState current;
            describe(resource, before, &current);
            target.demand_unchanged(before);
            if (desired.present) {
                demand_that(desired.owner == owner_ && desired.threading_model == L"Apartment" && !desired.path.empty(),
                    E_INVALIDARG);
                demand_that(!current.present || (current.owner == owner_ && current.threading_model == L"Apartment"),
                    kForeignOwner);
                attempted = true;
                write_registration(resource, before, desired);
            } else {
                demand_that(current.present, S_FALSE);
                demand_that(current.owner == owner_, kForeignOwner);
                attempted = true;
                delete_registration(resource);
            }
            target.applied = target.snapshot;
            target.applied_valid = true;
        });
        // 寫到一半失敗時記下實際狀態，後續的回復才能從這裡開始比對。
        if (attempted && status != S_OK) outcome([&] { target.observe(capture(resource)); });
        return status;
    }

    /** 要寫回機器層的快照，除了擁有權，內容也必須與它宣稱的欄位一致。 */
    void demand_exact_machine_snapshot(const ResourceState& snapshot) const {
        const RegistryTree tree = RegistryTree::decode(snapshot.private_data);
        machine_root(tree, snapshot);
        ResourceState stored;
        const bool readable = outcome([&] {
            stored.owner = tree.text(L"LiuKaiOwner");
            read_registration(tree, &stored);
        }) == S_OK;
        demand_that(readable && stored.owner == snapshot.owner && stored.path == snapshot.path &&
            stored.threading_model == snapshot.threading_model, kInvalidData);
    }

    static HRESULT validate_pe_dll(const std::wstring& path, WORD machine, WORD magic) {
        const auto file = win32::open_file(path, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING);
        if (!file) return win32::last_hresult();
        IMAGE_DOS_HEADER dos{};
        IMAGE_NT_HEADERS32 nt{}; // 兩種架構在 Magic 之前的版面相同，只讀到那裡。
        const bool valid = win32::read_exact(file.get(), &dos, sizeof(dos)) == ERROR_SUCCESS &&
            dos.e_magic == IMAGE_DOS_SIGNATURE && dos.e_lfanew >= 0 && dos.e_lfanew <= 16 * 1024 * 1024 &&
            SetFilePointer(file.get(), dos.e_lfanew, nullptr, FILE_BEGIN) != INVALID_SET_FILE_POINTER &&
            win32::read_exact(file.get(), &nt, offsetof(IMAGE_NT_HEADERS32, OptionalHeader) + sizeof(WORD)) == ERROR_SUCCESS &&
            nt.Signature == IMAGE_NT_SIGNATURE && nt.FileHeader.Machine == machine && nt.OptionalHeader.Magic == magic &&
            (nt.FileHeader.Characteristics & IMAGE_FILE_DLL);
        return valid ? S_OK : HRESULT_FROM_WIN32(ERROR_BAD_EXE_FORMAT);
    }
    void open_user_views(const std::wstring& classes_path, REGSAM access) {
        for (const Resource resource : {Resource::com_x64, Resource::com_x86})
            demand(open_classes_root(HKEY_CURRENT_USER, classes_path, resource, access, view(resource).classes.put()));
    }

public:
    /** 接手三個機碼的所有權。 */
    WindowsInstallerBackend(HKEY classes64, HKEY classes32, REFCLSID clsid, std::wstring owner, SharedResourceStore& shared,
                            std::function<LONG(HKEY, const std::wstring&)> delete_owned_tree = {},
                            HKEY machine_classes64 = nullptr, std::wstring machine_sid = {},
                            std::wstring machine_install_root = {}, bool machine_writable = false,
                            bool machine_root_is_clsid = false)
        : machine_sid_(std::move(machine_sid)), machine_install_root_(std::move(machine_install_root)),
          machine_writable_(machine_writable), machine_root_is_clsid_(machine_root_is_clsid),
          clsid_name_(guid_text(clsid)), owner_(std::move(owner)), shared_(shared),
          delete_owned_tree_(std::move(delete_owned_tree)) {
        *user64_.classes.put() = classes64;
        *user32_.classes.put() = classes32;
        *machine64_.classes.put() = machine_classes64;
    }
    static REGSAM view_flag(Resource resource) {
        return resource == Resource::com_x86 ? KEY_WOW64_32KEY : KEY_WOW64_64KEY;
    }
    static HRESULT open_classes_root(HKEY hive, const std::wstring& path, Resource resource, REGSAM access, HKEY* out) {
        *out = nullptr;
        return HRESULT_FROM_WIN32(RegOpenKeyExW(hive, path.c_str(), 0, access | view_flag(resource), out));
    }
    static HRESULT open_current_user(REFCLSID clsid, std::wstring owner, SharedResourceStore& shared,
                                     std::unique_ptr<WindowsInstallerBackend>* out,
                                     const std::wstring& classes_path = L"Software\\Classes",
                                     std::function<LONG(HKEY, const std::wstring&)> delete_owned_tree = {},
                                     REGSAM access = KEY_READ | KEY_WRITE) {
        out->reset();
        return outcome([&] {
            auto backend = std::make_unique<WindowsInstallerBackend>(nullptr, nullptr, clsid, owner, shared, delete_owned_tree);
            backend->open_user_views(classes_path, access);
            demand(backend->ready());
            *out = std::move(backend);
        });
    }
    // Production composition is explicit: user COM keeps its old hive, while
    // the machine view is always observed and opened for writes only by policy.
    static HRESULT open_scope(REFCLSID clsid, std::wstring owner, SharedResourceStore& shared,
                              std::unique_ptr<WindowsInstallerBackend>* out, bool machine_policy,
                              const std::wstring& install_root = {}, REGSAM access = KEY_READ | KEY_WRITE) {
        out->reset();
        return outcome([&] {
            demand_that(clsid == kServiceClsid && owner == kLifecycleOwner, E_INVALIDARG);
            std::wstring sid;
            demand_win32(deployment_access::WindowsApi().process_user_sid(&sid));
            const bool machine_writable = machine_policy && (access & (KEY_SET_VALUE | KEY_CREATE_SUB_KEY | DELETE));
            if (machine_writable) {
                demand_that(canonical_root(install_root), E_INVALIDARG);
                Owned<HANDLE> token;
                TOKEN_ELEVATION elevation{};
                DWORD size = 0;
                if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, token.put()) ||
                    !GetTokenInformation(token.get(), TokenElevation, &elevation, sizeof(elevation), &size))
                    demand(win32::last_hresult());
                demand_that(elevation.TokenIsElevated, E_ACCESSDENIED);
            }
            auto backend = std::make_unique<WindowsInstallerBackend>(nullptr, nullptr, clsid, owner, shared, nullptr, nullptr,
                sid, install_root, machine_writable, true);
            backend->open_user_views(L"Software\\Classes", access);
            // The Classes parent can deny KEY_WRITE even for elevated admins.
            // Open the actual CLSID parent and address only this product's GUID.
            demand(open_classes_root(HKEY_LOCAL_MACHINE, L"Software\\Classes\\CLSID", Resource::machine_com_x64,
                machine_policy ? access : KEY_READ, backend->machine64_.classes.put()));
            demand(backend->ready());
            *out = std::move(backend);
        });
    }
    HRESULT ready() const {
        return user64_.classes.get() && user32_.classes.get() && !owner_.empty() ? S_OK : E_INVALIDARG;
    }

    HRESULT project_apply_state(Resource resource, const ResourceState& state, ResourceState* out) const override {
        if (is_shared(resource)) return shared_.project_apply_state(resource, state, out);
        if (!out) return E_POINTER;
        *out = state.present ? state : ResourceState{};
        if (!state.present || resource != Resource::machine_com_x64) return S_OK;
        return outcome([&] {
            out->private_data.clear();
            std::wstring sid = machine_sid_, root = machine_install_root_;
            if (!state.private_data.empty()) root = machine_root(RegistryTree::decode(state.private_data), state);
            demand_that(canonical_root(root) && deployment_access::canonical_sid(sid) && path_below_root(state.path, root),
                E_INVALIDARG);
            for (wchar_t& unit : root) unit = static_cast<wchar_t>(std::towlower(unit));
            WireCodec codec(out->private_data, false);
            codec.expect(1);
            codec.list(sid, RegistryTree::kMaxNameUnits);
            codec.list(root, RegistryTree::kMaxNameUnits);
        });
    }
    HRESULT verify_install_health() override { return shared_.verify_install_health(); }
    HRESULT prepare_apply_targets(TransactionOperation operation, const InstallRequest& request,
                                  const ResourceStates& before, ResourceStates* desired) override {
        if (!machine_request_valid(request)) return E_INVALIDARG;
        const HRESULT status = shared_.prepare_apply_targets(operation, request, before, desired);
        if (status != S_OK || !request.include_machine_com_x64 || operation != TransactionOperation::uninstall) return status;
        // Removed resources read back as canonical absence. Keep complete
        // old trees in before[] for exact rollback and durable snapshots.
        for (size_t i = 0; i < desired->size(); ++i)
            if (before[i].present && !(*desired)[i].present) (*desired)[i] = {};
        return S_OK;
    }
    HRESULT validate_install(const InstallRequest& request) override {
        return outcome([&] {
            demand(ready());
            demand_that(machine_request_valid(request), E_INVALIDARG);
            const DWORD icon = GetFileAttributesW(request.icon_path.c_str());
            if (icon == INVALID_FILE_ATTRIBUTES) demand(win32::last_hresult());
            demand_that(!(icon & FILE_ATTRIBUTE_DIRECTORY), HRESULT_FROM_WIN32(ERROR_DIRECTORY));
            demand(validate_pe_dll(request.x64_binary_path, IMAGE_FILE_MACHINE_AMD64, IMAGE_NT_OPTIONAL_HDR64_MAGIC));
            if (request.include_x86)
                demand(validate_pe_dll(request.x86_binary_path, IMAGE_FILE_MACHINE_I386, IMAGE_NT_OPTIONAL_HDR32_MAGIC));
        });
    }
    HRESULT read(Resource resource, ResourceState* state) override {
        if (FAILED(ready())) return ready();
        if (!state) return E_POINTER;
        if (is_shared(resource)) return shared_.read(resource, state);
        return outcome([&] {
            const Capture current = capture(resource);
            describe(resource, current, state);
            view(resource).observe(current);
        });
    }
    HRESULT apply(Resource resource, const ResourceState& desired) override {
        if (FAILED(ready())) return ready();
        return is_shared(resource) ? shared_.apply(resource, desired) : apply_com(resource, desired);
    }
    HRESULT verify_applied(Resource resource, const ResourceState& desired, const ResourceState& observed) const override {
        if (is_shared(resource)) return shared_.verify_applied(resource, desired, observed);
        if (!desired.present) return !observed.present && observed.private_data.empty() ? S_OK : kConflict;
        const ComView& written = view(resource);
        return written.applied_valid && observed.present &&
            observed.created_by_lifecycle == desired.created_by_lifecycle && observed.owner == desired.owner &&
            detail::same_path(observed.path, desired.path) && observed.threading_model == desired.threading_model &&
            observed.private_data == written.applied ? S_OK : kConflict;
    }
    HRESULT restore(Resource resource, const ResourceState& snapshot) override {
        if (FAILED(ready())) return ready();
        if (is_shared(resource)) return shared_.restore(resource, snapshot);
        return outcome([&] {
            ComView& target = view(resource);
            if (resource == Resource::machine_com_x64) {
                demand_that(machine_writable_ && target.classes.get(), E_ACCESSDENIED);
                if (snapshot.present) demand_exact_machine_snapshot(snapshot);
            }
            target.applied_valid = false;
            target.demand_unchanged(capture(resource));
            const std::wstring path = clsid_path(resource);
            RegistryTree tree;
            if (snapshot.present) tree = RegistryTree::decode(snapshot.private_data);
            const LSTATUS cleared = RegDeleteTreeW(target.classes.get(), path.c_str());
            if (!missing(cleared)) demand_win32(cleared);
            if (snapshot.present) tree.restore(target.classes.get(), path);
            const Capture restored = capture(resource);
            demand_that(restored.present == snapshot.present && restored.bytes == snapshot.private_data, kInvalidData);
            target.observe(restored);
        });
    }
    bool failure_may_have_mutated(Resource resource, HRESULT status) const override {
        if (is_shared(resource)) return shared_.failure_may_have_mutated(resource, status);
        return status != kConflict && status != kForeignOwner && status != E_INVALIDARG;
    }
};

} // namespace boshiamy::installer
#endif
