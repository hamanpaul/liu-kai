#ifndef LIUKAI_INSTALLER_TSF_SHARED_STORE_HPP
#define LIUKAI_INSTALLER_TSF_SHARED_STORE_HPP
#include "windows_backend.hpp"
#include "../tsf/windows_profile_display_update.hpp"
#include "profile_uninstall_cleanup.hpp"
#include "independent_categories.hpp"
#include <optional>

namespace boshiamy::installer {

inline const CLSID& kInstallerTsfClsid = kServiceClsid;
inline constexpr DWORD kInstallerProfileCapsSysTraySupport = kProfileCapsSysTraySupport;
inline constexpr uint32_t kProfileUserStateMagic = 0x3155534c; // LSU1
inline constexpr wchar_t kMarkerRoot[] = L"Software\\LiuKai\\Installer";

class TsfSharedApi {
public:
    virtual ~TsfSharedApi() = default;
    virtual HRESULT profile_present(bool* present) = 0;
    virtual HRESULT profile_presence_after_write(bool, bool* present) { return profile_present(present); }
    virtual HRESULT profile_capabilities(DWORD* capabilities) {
        if (!capabilities) return E_POINTER;
        *capabilities = 0;
        return E_NOTIMPL;
    }
    virtual HRESULT profile_capabilities_with_required(DWORD, DWORD* capabilities) {
        return profile_capabilities(capabilities);
    }
    // Optional metadata support. Legacy fake/host APIs retain their old path
    // policy when no independently read icon metadata is available.
    virtual HRESULT profile_icon_path(std::wstring* path) {
        if (!path) return E_POINTER;
        path->clear();
        return E_NOTIMPL;
    }
    virtual HRESULT relocate_profile_icon(const std::wstring&, const std::wstring&) { return E_NOTIMPL; }
    virtual HRESULT register_profile(const std::wstring& icon_path, bool enabled_by_default) = 0;
    virtual HRESULT unregister_profile() = 0;
    virtual HRESULT profile_user_state(bool* enabled, bool* is_default) = 0;
    virtual HRESULT restore_profile_user_state(bool enabled, bool is_default) = 0;
    virtual HRESULT category_present(Resource resource, bool* present) = 0;
    virtual HRESULT category_presence_after_write(Resource resource, bool, bool* present) {
        return category_present(resource, present);
    }
    virtual HRESULT register_category(Resource resource) = 0;
    virtual HRESULT unregister_category(Resource resource) = 0;
};

class WindowsTsfSharedApi final : public TsfSharedApi {
    ComPtr<ITfInputProcessorProfileMgr> profiles_;
    ComPtr<ITfInputProcessorProfiles> user_profiles_;
    ComPtr<ITfCategoryMgr> categories_;
    const HRESULT ready_ = outcome([this] {
        demand(create_instance(CLSID_TF_InputProcessorProfiles, &profiles_));
        demand(create_instance(CLSID_TF_InputProcessorProfiles, &user_profiles_));
        demand(create_instance(CLSID_TF_CategoryMgr, &categories_));
    });
    bool profile_relocation_uncertain_ = false;
    bool profile_was_unregistered_ = false;

    HRESULT cached_profile_present(bool* present) {
        *present = false;
        return FAILED(ready_) ? ready_ : find_profile(profiles_, present);
    }
    static const GUID& category_id(Resource resource) {
        if (resource == Resource::keyboard_category) return GUID_TFCAT_TIP_KEYBOARD;
        return resource == Resource::system_tray_category ? kTipCapabilitySysTray : kTipCapabilityUiElement;
    }
    template <class Query> static HRESULT settle(Query query, bool expected, bool* present) {
        return independent_categories::retry_presence(query, [] { Sleep(250); }, expected, 40, present);
    }
public:
    HRESULT ready() const { return ready_; }
    HRESULT profile_present(bool* present) override {
        if (profile_relocation_uncertain_) return kConflict;
        if (FAILED(ready_)) return ready_;
        return profile_was_unregistered_ ? independent_categories::read_profile_present_fresh(present)
                                         : cached_profile_present(present);
    }
    HRESULT profile_presence_after_write(bool expected, bool* present) override {
        return settle([this](bool* value) { return profile_present(value); }, expected, present);
    }
    HRESULT profile_icon_path(std::wstring* path) override {
        if (!path) return E_POINTER;
        path->clear();
        return profile_relocation_uncertain_ ? kConflict : profile_display::windows_detail::read_profile_icon_path(
            HKEY_LOCAL_MACHINE, profile_display::windows_detail::profile_key_path(), path);
    }
    HRESULT relocate_profile_icon(const std::wstring& expected, const std::wstring& target) override {
        if (profile_relocation_uncertain_) return kConflict;
        const auto result = profile_display::WindowsProfileDisplayBackend().relocate_icon(expected, target);
        profile_relocation_uncertain_ = result.uncertain;
        return result.operation;
    }
    HRESULT profile_capabilities(DWORD* capabilities) override {
        return profile_capabilities_with_required(0, capabilities);
    }
    HRESULT profile_capabilities_with_required(DWORD required, DWORD* capabilities) override {
        if (!capabilities) return E_POINTER;
        *capabilities = 0;
        bool present = false;
        const HRESULT status = cached_profile_present(&present);
        if (status != S_OK) return status;
        return independent_categories::read_profile_caps_fresh(capabilities, present, required);
    }
    HRESULT register_profile(const std::wstring& icon_path, bool enabled_by_default) override {
        if (FAILED(ready_)) return ready_;
        const HRESULT status = setup::register_profile(profiles_, kDisplayDescription, icon_path, enabled_by_default);
        if (status == S_OK) profile_was_unregistered_ = false;
        return status;
    }
    HRESULT unregister_profile() override {
        return outcome([&] {
            demand(ready_);
            profile_uninstall::WindowsStore residue(profile_display::windows_detail::profile_key_path());
            profile_uninstall::UserState before;
            demand(residue.read_user(&before));
            demand(profiles_->UnregisterProfile(kServiceClsid, kProfileLanguage, kProfileGuid, 0));
            profile_was_unregistered_ = true;
            demand(profile_uninstall::finish(residue, before));
        });
    }
    HRESULT profile_user_state(bool* enabled, bool* is_default) override {
        if (!enabled || !is_default) return E_POINTER;
        *enabled = *is_default = false;
        return outcome([&] {
            demand(ready_);
            BOOL enabled_value = FALSE;
            demand(user_profiles_->IsEnabledLanguageProfile(kServiceClsid, kProfileLanguage, kProfileGuid,
                &enabled_value));
            *enabled = enabled_value != FALSE;
            CLSID service{};
            GUID profile{};
            const HRESULT status = user_profiles_->GetDefaultLanguageProfile(kProfileLanguage, GUID_TFCAT_TIP_KEYBOARD,
                &service, &profile);
            if (status == S_FALSE) return;
            demand(status);
            *is_default = service == kServiceClsid && profile == kProfileGuid;
        });
    }
    HRESULT restore_profile_user_state(bool enabled, bool is_default) override {
        if (FAILED(ready_)) return ready_;
        const HRESULT status =
            user_profiles_->EnableLanguageProfile(kServiceClsid, kProfileLanguage, kProfileGuid, enabled);
        if (FAILED(status)) return status;
        if (!is_default) return S_OK;
        return user_profiles_->SetDefaultLanguageProfile(kProfileLanguage, kServiceClsid, kProfileGuid);
    }
    HRESULT category_present(Resource resource, bool* present) override {
        if (!present) return E_POINTER;
        *present = false;
        if (FAILED(ready_)) return ready_;
        std::vector<GUID> categories;
        const HRESULT status = independent_categories::read_fresh(&categories);
        if (status != S_OK) return status;
        *present = std::find(categories.begin(), categories.end(), category_id(resource)) != categories.end();
        return S_OK;
    }
    HRESULT category_presence_after_write(Resource resource, bool expected, bool* present) override {
        return settle([=](bool* value) { return category_present(resource, value); }, expected, present);
    }
    HRESULT register_category(Resource resource) override {
        return FAILED(ready_) ? ready_ :
            categories_->RegisterCategory(kServiceClsid, category_id(resource), kServiceClsid);
    }
    HRESULT unregister_category(Resource resource) override {
        return FAILED(ready_) ? ready_ :
            categories_->UnregisterCategory(kServiceClsid, category_id(resource), kServiceClsid);
    }
};

struct OwnerMarker {
    bool present = false;
    std::wstring owner;
    std::wstring path;
    bool enabled_by_default = true;
    std::vector<unsigned char> encoded;
};
inline void transfer_owner_marker(WireCodec& codec, OwnerMarker& marker) {
    codec.expect(1);
    codec.list(marker.owner, 32760);
    codec.list(marker.path, 32760);
    uint32_t enabled = marker.enabled_by_default;
    codec.number(enabled);
    demand_that(enabled <= 1, kInvalidData);
    marker.enabled_by_default = enabled != 0;
}
inline void encode_owner_marker(OwnerMarker marker, std::vector<unsigned char>* out) {
    out->clear();
    WireCodec codec(*out, false);
    transfer_owner_marker(codec, marker);
}
/** 讀出開頭的標記，傳回它佔用的長度；開頭不是標記時為 0。 */
inline size_t decode_owner_marker(std::vector<unsigned char> bytes, OwnerMarker* marker) {
    WireCodec codec(bytes, true);
    OwnerMarker decoded;
    if (outcome([&] { transfer_owner_marker(codec, decoded); }) != S_OK) return 0;
    bytes.resize(codec.position());
    decoded.present = true;
    decoded.encoded = std::move(bytes);
    *marker = std::move(decoded);
    return codec.position();
}

/** 設定檔的使用者狀態；以 LSU1 尾端接在標記後面。 */
struct ProfileUserState {
    bool enabled = false;
    bool is_default = false;
    bool operator==(const ProfileUserState& other) const {
        return enabled == other.enabled && is_default == other.is_default;
    }
};
inline constexpr size_t kUserStateBytes = sizeof(kProfileUserStateMagic) + 2;
/** offset 之後恰好是一個合法的 LSU1 尾端才有值。 */
inline std::optional<ProfileUserState> user_state_at(const std::vector<unsigned char>& bytes, size_t offset) {
    if (bytes.size() != offset + kUserStateBytes) return {};
    uint32_t magic = 0;
    std::memcpy(&magic, bytes.data() + offset, sizeof(magic));
    const unsigned char enabled = bytes[bytes.size() - 2], is_default = bytes.back();
    if (magic != kProfileUserStateMagic || enabled > 1 || is_default > 1) return {};
    return ProfileUserState{enabled != 0, is_default != 0};
}
// Only for states produced by read_uncached, including borrowed profiles
// whose LSU1 suffix has no owner-marker prefix.
inline std::optional<ProfileUserState> observed_user_state(const ResourceState& state) {
    const size_t size = state.private_data.size();
    if (!state.present || size < kUserStateBytes) return {};
    return user_state_at(state.private_data, size - kUserStateBytes);
}

class OwnerMarkerStore {
public:
    virtual ~OwnerMarkerStore() = default;
    virtual HRESULT read(Resource resource, OwnerMarker* marker) = 0;
    virtual HRESULT write(Resource resource, const OwnerMarker& marker) = 0;
    virtual HRESULT remove(Resource resource) = 0;
};

enum class SharedStoreTracePhase : uint8_t { Read, Apply, ApplyCompensation, Restore, RestoreCompensation, Health };
enum class SharedStoreTraceStage : uint8_t {
    StateRevalidation, CategoryReadback, MarkerRead, RegisterCategory, CategoryReadbackAfterRegister,
    ProfileCapabilities, UnregisterCategory, UnregisterCategoryCompensation, CategoryReadbackAfterCompensation,
    MarkerWrite, MarkerRemove, FinalReadback, FinalVerification,
    ProfileReadback, RegisterProfile, UnregisterProfile, ProfileIconReadback,
    ProfileUserStateRestore, ProfileUserStateReadback, ProfileUserStateVerification,
    FinalUserStateVerification, FinalMarkerVerification, PostApplyVerification
};
struct SharedStoreTraceEvent {
    SharedStoreTracePhase phase = SharedStoreTracePhase::Read;
    SharedStoreTraceStage stage = SharedStoreTraceStage::StateRevalidation;
    Resource resource = Resource::count;
    HRESULT status = S_OK;
    bool present_known = false;
    bool present = false;
    bool capabilities_known = false;
    DWORD capabilities = 0;
    DWORD required_capability = 0;
    bool user_state_known = false;
    bool enabled = false;
    bool is_default = false;
};
class SharedStoreTrace {
    std::array<SharedStoreTraceEvent, 128> events_{};
    size_t count_ = 0;
    size_t dropped_ = 0;
public:
    void record(const SharedStoreTraceEvent& event) noexcept {
        if (count_ < events_.size()) {
            events_[count_++] = event;
            return;
        }
        // Read-heavy deploys can produce more successful observations than the
        // fixed buffer holds before a useful failure is reached. Keep failures
        // by removing the oldest successful observation and appending the
        // failure, so retained events remain in chronological order. Never
        // allocate or alter the operation being diagnosed.
        ++dropped_;
        const auto oldest = std::find_if(events_.begin(), events_.end(),
            [](const auto& kept) { return SUCCEEDED(kept.status); });
        if (SUCCEEDED(event.status) || oldest == events_.end()) return;
        std::copy(oldest + 1, events_.end(), oldest);
        events_.back() = event;
    }
    const SharedStoreTraceEvent* data() const noexcept { return events_.data(); }
    size_t size() const noexcept { return count_; }
    size_t dropped_count() const noexcept { return dropped_; }
};

/** 共用資源在 Resource 裡相連；依序是設定檔與三個類別。 */
inline size_t shared_index(Resource resource) { return detail::index(resource) - detail::index(Resource::profile); }

class RegistryOwnerMarkerStore final : public OwnerMarkerStore {
    HKEY hive_;
    std::wstring root_, owner_;

    std::wstring key_path(Resource resource) const {
        static constexpr const wchar_t* kLeaves[] = {
            L"Profile", L"KeyboardCategory", L"SystemTrayCategory", L"UiElementCategory",
        };
        return root_ + kLeaves[shared_index(resource)];
    }
public:
    RegistryOwnerMarkerStore(HKEY hive, const std::wstring& root, REFCLSID service, std::wstring owner)
        : hive_(hive), root_(root + L"\\" + guid_text(service) + L"\\"), owner_(std::move(owner)) {}
    HRESULT read(Resource resource, OwnerMarker* marker) override {
        if (!marker) return E_POINTER;
        *marker = {};
        return outcome([&] {
            RegistryKey key;
            const LSTATUS status = open_key(hive_, key_path(resource), KEY_READ, &key);
            if (missing(status)) return;
            demand_win32(status);
            std::vector<BYTE> bytes;
            DWORD type = 0;
            demand_win32(win32::read_value(key.get(), L"Record", &bytes, &type));
            const size_t used = type == REG_BINARY && bytes.size() <= 256 * 1024
                ? decode_owner_marker(bytes, marker) : 0;
            demand_that(used && used == bytes.size(), kInvalidData);
        });
    }
    HRESULT write(Resource resource, const OwnerMarker& marker) override {
        return outcome([&] {
            demand_that(marker.owner == owner_ && marker.present, E_INVALIDARG);
            RegistryKey key;
            demand_win32(create_key(hive_, key_path(resource), &key));
            std::vector<BYTE> bytes;
            encode_owner_marker(marker, &bytes);
            demand_win32(RegSetValueExW(key.get(), L"Record", 0, REG_BINARY, bytes.data(),
                static_cast<DWORD>(bytes.size())));
            OwnerMarker verify;
            demand(read(resource, &verify));
            demand_that(verify.present && verify.encoded == bytes, kInvalidData);
        });
    }
    HRESULT remove(Resource resource) override {
        const LSTATUS status = RegDeleteTreeW(hive_, key_path(resource).c_str());
        return missing(status) ? S_OK : HRESULT_FROM_WIN32(status);
    }
};

// Borrowed metadata relocation is opt-in at the validated package-deployment
// composition root. It changes no lifecycle ownership and never adopts markers.
enum class ProfileRelocationPolicy { owned_only, package_borrowed_metadata };

class WindowsTsfSharedStore final : public SharedResourceStore {
    using Phase = SharedStoreTracePhase;
    using Stage = SharedStoreTraceStage;
    struct Slot {
        std::optional<ResourceState> last;
        struct Applied {
            ResourceState target, state;
        };
        std::optional<Applied> applied;
        /** 已寫入但擁有權還沒確認的項目；內容是設定檔的圖示路徑，類別為空字串。 */
        std::optional<std::wstring> pending;
        bool uncertain_creation = false;
    };
    /** 診斷事件的共同欄位。 */
    struct Context {
        Phase phase;
        Resource resource;
        bool profile() const { return resource == Resource::profile; }
        Context compensating() const {
            return {phase == Phase::Apply ? Phase::ApplyCompensation : Phase::RestoreCompensation, resource};
        }
    };
    TsfSharedApi& api_;
    OwnerMarkerStore& markers_;
    std::wstring owner_;
    SharedStoreTrace* trace_;
    ProfileRelocationPolicy relocation_policy_;
    std::array<Slot, 4> slots_;

    Slot& slot_of(Resource resource) { return slots_[shared_index(resource)]; }

    /** 讀取成功時才有值；失敗時的輸出不能當成觀察結果。 */
    template <class T> static std::optional<T> known(HRESULT status, const T& value) {
        return status == S_OK ? std::optional<T>(value) : std::nullopt;
    }
    void record(const SharedStoreTraceEvent& event) const noexcept {
        if (trace_) trace_->record(event);
    }
    HRESULT trace(const Context& at, Stage stage, HRESULT status, std::optional<bool> present = {}) const noexcept {
        record({at.phase, stage, at.resource, status, present.has_value(), present.value_or(false)});
        return status;
    }
    HRESULT trace_user(const Context& at, Stage stage, HRESULT status,
                       std::optional<ProfileUserState> user) const noexcept {
        const auto [enabled, is_default] = user.value_or(ProfileUserState{});
        record({at.phase, stage, at.resource, status, false, false, false, 0, 0, user.has_value(), enabled,
            is_default});
        return status;
    }

    HRESULT read_presence(Resource resource, bool* present) {
        return resource == Resource::profile ? api_.profile_present(present) : api_.category_present(resource, present);
    }
    HRESULT read_user_state(const Context& at, ProfileUserState* user) {
        const HRESULT status = api_.profile_user_state(&user->enabled, &user->is_default);
        return trace_user(at, Stage::ProfileUserStateReadback, status, known(status, *user));
    }
    HRESULT read_uncached(Resource resource, ResourceState* state) {
        if (!state) return E_POINTER;
        *state = {};
        return outcome([&] {
            const Context at{Phase::Read, resource};
            const Slot& slot = slot_of(resource);
            bool present = false;
            const HRESULT status = read_presence(resource, &present);
            demand(trace(at, at.profile() ? Stage::ProfileReadback : Stage::CategoryReadback, status,
                known(status, present)));
            // A failed registration API is allowed to have side effects. Without
            // durable ownership proof, neither presence nor absence can be adopted
            // as a completed mutation or used to remove another actor's relation.
            demand_that(!slot.uncertain_creation, HRESULT_FROM_WIN32(ERROR_RETRY));
            // After a successful create, an absent TSF read may be a delayed
            // observation. It is not evidence that compensation has completed.
            // Keep the operation pending and fail closed until it can be observed
            // or an explicit removal has independently established absence.
            demand_that(present || !slot.pending, HRESULT_FROM_WIN32(ERROR_RETRY));
            OwnerMarker marker;
            demand(trace(at, Stage::MarkerRead, markers_.read(resource, &marker)));
            const bool owned = marker.present && marker.owner == owner_;
            state->present = present;
            state->owner = marker.present ? marker.owner : present ? owner_ : L"";
            state->created_by_lifecycle = owned || slot.pending;
            state->path = owned ? marker.path : slot.pending.value_or(L"");
            state->private_data = marker.encoded;
            if (!at.profile() || !present) return;
            std::wstring icon;
            const HRESULT icon_status = trace(at, Stage::ProfileIconReadback, api_.profile_icon_path(&icon));
            if (icon_status == S_OK) {
                if (icon.empty()) demand(trace(at, Stage::ProfileIconReadback, kInvalidData));
                demand_that(slot.pending == icon || (marker.present ? !owned || icon == marker.path : !slot.pending),
                    kConflict);
                state->path = icon;
            } else {
                demand_that(icon_status == E_NOTIMPL, icon_status);
            }
            ProfileUserState user;
            demand(read_user_state(at, &user));
            WireCodec(state->private_data, false).expect(kProfileUserStateMagic);
            state->private_data.push_back(user.enabled);
            state->private_data.push_back(user.is_default);
        });
    }
    /** 讀取失敗後，之前的觀察不能再當成寫入的比對基準。 */
    HRESULT reread(Resource resource, ResourceState* state) {
        const HRESULT status = read_uncached(resource, state);
        if (status != S_OK) slot_of(resource).last.reset();
        return status;
    }

    OwnerMarker make_marker(const Context& at, const ResourceState& desired) const {
        OwnerMarker marker, prior;
        marker.present = desired.created_by_lifecycle;
        marker.owner = desired.owner;
        if (at.profile()) marker.path = desired.path;
        if (decode_owner_marker(desired.private_data, &prior) && prior.owner == owner_)
            marker.enabled_by_default = prior.enabled_by_default;
        encode_owner_marker(marker, &marker.encoded);
        return marker;
    }
    void add_relation(const Context& at, const ResourceState& target, std::optional<ProfileUserState>* registered) {
        Slot& slot = slot_of(at.resource);
        const HRESULT status = at.profile()
            ? trace(at, Stage::RegisterProfile, api_.register_profile(target.path, false))
            : trace(at, Stage::RegisterCategory, api_.register_category(at.resource));
        if (FAILED(status)) slot.uncertain_creation = true;
        demand_success(status);
        demand_that(at.profile() || status == S_OK, kConflict);
        slot.pending = at.profile() ? target.path : L"";
        if (!at.profile()) return;
        // Only an exact tagged suffix after a valid marker is a snapshot.
        // Empty, new, and orphan-marker states are fresh installs.
        OwnerMarker prior;
        const size_t prefix = decode_owner_marker(target.private_data, &prior);
        const auto snapshot = prefix ? user_state_at(target.private_data, prefix) : std::nullopt;
        const ProfileUserState wanted = snapshot.value_or(ProfileUserState{true, false});
        // This stage records the requested state. The next stage records
        // the independently observed state, without additional API calls.
        demand_success(trace_user(at, Stage::ProfileUserStateRestore,
            api_.restore_profile_user_state(wanted.enabled, wanted.is_default), wanted));
        ProfileUserState observed;
        demand(read_user_state(at, &observed));
        if (observed.enabled != wanted.enabled || (wanted.is_default && !observed.is_default))
            demand(trace_user(at, Stage::ProfileUserStateVerification, kInvalidData, observed));
        // A false default request does not clear an existing default.
        // Preserve the actual verified value for the later readback.
        *registered = observed;
    }
    HRESULT remove_relation(const Context& at, bool compensation) {
        if (at.profile()) return trace(at, Stage::UnregisterProfile, api_.unregister_profile());
        const HRESULT status = api_.unregister_category(at.resource);
        return compensation ? trace(at.compensating(), Stage::UnregisterCategoryCompensation, status)
                            : trace(at, Stage::UnregisterCategory, status);
    }
    static HRESULT strict(HRESULT status) { return status == S_OK || FAILED(status) ? status : E_FAIL; }
    static DWORD required_capability(Resource resource) {
        return resource == Resource::system_tray_category ? kProfileCapsSysTraySupport : kProfileCapsUiElementEnabled;
    }
    void verify_capability(const Context& at, bool relation_was_present) {
        bool present = false;
        const HRESULT readback = api_.category_present(at.resource, &present);
        demand(strict(trace(at, Stage::CategoryReadbackAfterRegister, readback, known(readback, present))));
        if (!present) demand(trace(at, Stage::FinalVerification, kInvalidData, false));

        const DWORD required = required_capability(at.resource);
        DWORD capabilities = 0;
        HRESULT status = api_.profile_capabilities_with_required(required, &capabilities);
        record({at.phase, Stage::ProfileCapabilities, at.resource, status, false, false, status == S_OK, capabilities,
            required});
        if (status == S_FALSE) status = E_FAIL;
        if (status == S_OK && !(capabilities & required)) status = kUnsupported;
        // Compensate only the relation this transition added. An
        // already-present relation may be borrowed, so leave it intact
        // and report the missing capability to the caller.
        if (status != S_OK && !relation_was_present) {
            const HRESULT removed = remove_relation(at, true);
            bool remains = true;
            const HRESULT checked = api_.category_present(at.resource, &remains);
            trace(at.compensating(), Stage::CategoryReadbackAfterCompensation, checked, known(checked, remains));
            demand_success(removed);
            demand_success(checked);
            demand_that(removed == S_OK && checked == S_OK && !remains, kInvalidData);
            slot_of(at.resource).pending.reset();
        }
        demand(status);
    }
    // A newly added TSF relation must not become unowned if its
    // durable marker cannot be committed. Compensate immediately;
    // if compensation fails, keep the pending state so transaction
    // rollback can retry under its compare-before-restore guard.
    void compensate_unmarked(const Context& at) {
        remove_relation(at, true);
        bool present = true;
        if (read_presence(at.resource, &present) == S_OK && !present) slot_of(at.resource).pending.reset();
        OwnerMarker partial;
        if (markers_.read(at.resource, &partial) == S_OK && partial.present && partial.owner == owner_)
            markers_.remove(at.resource);
    }
    HRESULT transition(const Context& at, const ResourceState& current, const ResourceState& target,
                       ResourceState* verified) {
        return outcome([&] {
            Slot& slot = slot_of(at.resource);
            const bool target_owned = target.present && target.created_by_lifecycle;
            const bool profile_kept = at.profile() && current.present && target.present;
            if (current.present && !current.created_by_lifecycle) {
                ResourceState icon_only_target = target;
                icon_only_target.path = current.path;
                const bool borrowed_icon_only =
                    relocation_policy_ == ProfileRelocationPolicy::package_borrowed_metadata && at.profile() &&
                    current.owner == owner_ && icon_only_target == current;
                demand_that(target == current || borrowed_icon_only, kConflict);
            }
            OwnerMarker marker;
            demand(trace(at, Stage::MarkerRead, markers_.read(at.resource, &marker)));
            demand_that(!marker.present || marker.owner == owner_, kForeignOwner);
            auto expected_user = observed_user_state(current);
            demand_that(!profile_kept || expected_user, kInvalidData);
            // Build the exact marker before writing. A first readback with the same
            // owner/path but changed opaque fields must not become our baseline.
            const OwnerMarker desired_marker = target_owned ? make_marker(at, target) : OwnerMarker{};
            if (profile_kept && current.path != target.path) {
                std::wstring icon;
                const HRESULT status = trace(at, Stage::ProfileIconReadback, api_.profile_icon_path(&icon));
                demand(status == E_NOTIMPL ? kUnsupported : status);
                demand_that(icon == current.path, kConflict);
                // Attribute a successful API write whose marker commit may still
                // fail. No unrelated path may be adopted by readback or rollback.
                if (current.created_by_lifecycle) slot.pending = target.path;
                demand(api_.relocate_profile_icon(current.path, target.path));
            }
            if (current.present != target.present) {
                if (target.present) add_relation(at, target, &expected_user);
                else demand(remove_relation(at, false));
                bool observed = false;
                const HRESULT status = at.profile() ? api_.profile_presence_after_write(target.present, &observed)
                    : api_.category_presence_after_write(at.resource, target.present, &observed);
                demand(trace(at, Stage::FinalReadback, status, known(status, observed)));
                if (observed != target.present) demand(trace(at, Stage::FinalVerification, kInvalidData, observed));
                if (!observed) slot.pending.reset();
            }
            if (target.present && !at.profile() && at.resource != Resource::keyboard_category)
                verify_capability(at, current.present);
            if (target_owned) {
                const HRESULT written = trace(at, Stage::MarkerWrite, markers_.write(at.resource, desired_marker));
                if (FAILED(written) && !current.present) compensate_unmarked(at);
                demand_success(written);
            } else if (marker.present) {
                demand_success(trace(at, Stage::MarkerRemove, markers_.remove(at.resource)));
            }
            if (target_owned || !target.present) slot.pending.reset();

            const HRESULT status = read_uncached(at.resource, verified);
            demand(trace(at, Stage::FinalReadback, status, known(status, verified->present)));
            // New APIs verify independently read icon-file metadata; legacy APIs
            // retain their marker-only path policy and cannot relocate profiles.
            if (verified->present != target.present || verified->created_by_lifecycle != target_owned ||
                (target_owned && (verified->owner != target.owner || verified->path != target.path)))
                demand(trace(at, Stage::FinalVerification, kInvalidData, verified->present));
            const bool has_user = at.profile() && target.present;
            const auto verified_user = observed_user_state(*verified);
            if (has_user && (!verified_user || !(verified_user == expected_user)))
                demand(trace_user(at, Stage::FinalUserStateVerification, kInvalidData, verified_user));
            const auto& expected = desired_marker.encoded;
            const auto& stored = verified->private_data;
            if (stored.size() != expected.size() + (has_user ? kUserStateBytes : 0) ||
                !std::equal(expected.begin(), expected.end(), stored.begin()))
                demand(trace(at, at.profile() ? Stage::FinalMarkerVerification : Stage::FinalVerification,
                    kInvalidData));
            trace(at, Stage::FinalVerification, S_OK, verified->present);
        });
    }
    HRESULT change(const Context& at, const ResourceState& target) {
        const bool applying = at.phase == Phase::Apply;
        Slot& slot = slot_of(at.resource);
        slot.applied.reset();
        if (applying && !slot.last) return E_UNEXPECTED;
        ResourceState current, verified, after;
        const HRESULT before = reread(at.resource, &current);
        trace(at, Stage::StateRevalidation, before, known(before, current.present));
        if (before != S_OK) return before;
        if (slot.last != current) {
            if (applying) trace(at, Stage::StateRevalidation, kConflict, current.present);
            return kConflict;
        }
        const HRESULT changed = transition(at, current, target, &verified);
        const HRESULT observed = reread(at.resource, &after);
        if (observed == S_OK) slot.last = after;
        if (changed != S_OK) return changed;
        if (observed != S_OK || !applying) return observed;
        // New owner-marker and user-state bytes are produced by this store.
        // Retain their exact readback rather than comparing them with the
        // pre-write opaque bytes carried by the transaction's desired state.
        // A later read must match the already validated write. Never
        // adopt a foreign marker or changed user state as a new baseline.
        if (after != verified) return trace(at, Stage::PostApplyVerification, kInvalidData);
        slot.applied = Slot::Applied{target, std::move(verified)};
        return S_OK;
    }
public:
    WindowsTsfSharedStore(TsfSharedApi& api, OwnerMarkerStore& markers, std::wstring owner,
                          SharedStoreTrace* trace = nullptr,
                          ProfileRelocationPolicy policy = ProfileRelocationPolicy::owned_only)
        : api_(api), markers_(markers), owner_(std::move(owner)), trace_(trace), relocation_policy_(policy) {}

    HRESULT prepare_apply_targets(TransactionOperation operation, const InstallRequest& request,
                                  const ResourceStates& before, ResourceStates* desired) override {
        if (!desired) return E_POINTER;
        const auto& old = before[detail::index(Resource::profile)];
        auto& target = (*desired)[detail::index(Resource::profile)];
        if (operation != TransactionOperation::install_or_repair || !old.present || old.created_by_lifecycle ||
            relocation_policy_ != ProfileRelocationPolicy::package_borrowed_metadata) return S_OK;
        if (request.include_x86 || request.owner != owner_ || old.owner != owner_ || target != old ||
            !profile_display::usable_icon_path(request.icon_path)) return E_INVALIDARG;
        std::wstring icon;
        const HRESULT status = api_.profile_icon_path(&icon);
        if (status != S_OK) return status;
        if (icon != old.path) return kConflict;
        target.path = request.icon_path;
        return S_OK;
    }
    HRESULT read(Resource resource, ResourceState* state) override {
        if (!state) return E_POINTER;
        Slot& slot = slot_of(resource);
        const HRESULT status = reread(resource, state);
        if (status == S_OK) {
            slot.last = *state;
        } else {
            slot.applied.reset();
            *state = {};
        }
        return status;
    }
    HRESULT apply(Resource resource, const ResourceState& desired) override {
        return change({Phase::Apply, resource}, desired);
    }
    HRESULT restore(Resource resource, const ResourceState& snapshot) override {
        return change({Phase::Restore, resource}, snapshot);
    }
    HRESULT project_apply_state(Resource resource, const ResourceState& state, ResourceState* out) const override {
        if (!out) return E_POINTER;
        // Only recognized legacy marker/LSU1 bytes may enter this apply domain.
        // Unknown opaque payloads, including PDE1, fail closed.
        *out = {};
        OwnerMarker marker;
        const size_t prefix = decode_owner_marker(state.private_data, &marker);
        if (prefix != state.private_data.size() &&
            (resource != Resource::profile || !user_state_at(state.private_data, prefix))) return kInvalidData;
        *out = state;
        // Versioned journal projection only. CAS/verify/restore retain full bytes.
        out->private_data = {'L', 'K', 'S', 'A', 'P', 'P', 'L', 'Y', 1, 0, 0, 0};
        return S_OK;
    }
    HRESULT verify_applied(Resource resource, const ResourceState& desired,
                           const ResourceState& observed) const override {
        const Slot& slot = slots_[shared_index(resource)];
        if (!slot.last || !slot.applied) return E_UNEXPECTED;
        return desired == slot.applied->target && observed == slot.applied->state && observed == *slot.last
            ? S_OK : kConflict;
    }
    bool failure_may_have_mutated(Resource resource, HRESULT status) const override {
        return status != kConflict && status != kForeignOwner && status != E_INVALIDARG &&
            !(resource == Resource::profile && status == kUnsupported);
    }
    HRESULT verify_install_health() override {
        return outcome([&] {
            for (const Resource resource : {Resource::system_tray_category, Resource::ui_element_category}) {
                bool present = false;
                DWORD capabilities = 0;
                const DWORD required = required_capability(resource);
                demand(strict(api_.category_present(resource, &present)));
                demand(strict(api_.profile_capabilities_with_required(required, &capabilities)));
                demand_that(present && (capabilities & required), kUnsupported);
            }
        });
    }
};

} // namespace boshiamy::installer
#endif
