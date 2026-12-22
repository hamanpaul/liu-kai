#pragma once
#include "dual_architecture_transaction.hpp"
#include "profile_display_plan.hpp"
#include "profile_display_payload.hpp"
#include <optional>

namespace boshiamy::installer::profile_display_backend {
using namespace setup;
using profile_display_state::DisplaySnapshot;

class DisplayAccess {
public:
    virtual ~DisplayAccess() = default;
    virtual HRESULT capture(DisplaySnapshot*) = 0;
    // Authority includes this exact hive/view/key and an exact inverse; COM ownership alone is insufficient.
    virtual HRESULT authorize(const DisplaySnapshot& expected, const DisplaySnapshot& target) = 0;
    virtual HRESULT exchange(const DisplaySnapshot& expected, const DisplaySnapshot& target) = 0;
    virtual HRESULT verify_target(const DisplaySnapshot&) = 0;
};
// Explicit policy persists across a transaction/recovery: never auto-wrap a legacy journal.
enum class Mode { existing_profile_metadata };

/** 拆開 PDE1，得到共用設定檔原本的狀態與名稱快照。 */
inline void unpack(const ResourceState& full, ResourceState* base, DisplaySnapshot* display) {
    profile_display_payload::Payload payload;
    demand(profile_display_payload::decode(full.private_data, &payload));
    demand_that(payload.has_display, kInvalidData);
    *base = full;
    base->private_data = std::move(payload.legacy);
    *display = std::move(payload.display);
}
/** 把名稱快照包進 base 的不透明內容。 */
inline void pack(const DisplaySnapshot& display, ResourceState* base) {
    std::vector<BYTE> packed;
    demand(profile_display_payload::encode(base->private_data, display, &packed));
    base->private_data = std::move(packed);
}

/** 在共用設定檔上多記錄顯示名稱；其他資源一律交給 inner。 */
class DisplayBackend final : public Backend {
    Backend& inner_;
    DisplayAccess& access_;
    std::wstring stable_module_;
    ResourceState last_, applied_;
    bool valid_ = false, applied_valid_ = false, may_mutate_ = false;
    std::optional<DisplaySnapshot> health_target_;

    HRESULT capture_profile(ResourceState* out) {
        *out = {};
        return outcome([&] {
            ResourceState base, check;
            demand(inner_.read(Resource::profile, &base));
            if (base.present) {
                DisplaySnapshot display;
                demand(access_.capture(&display));
                demand(inner_.read(Resource::profile, &check));
                demand_that(check == base, kConflict);
                pack(display, &base);
            }
            *out = std::move(base);
        });
    }
    HRESULT change_metadata(const ResourceState& target, bool restoring) {
        applied_valid_ = may_mutate_ = false;
        return outcome([&] {
            ResourceState target_base, current, current_base, after;
            DisplaySnapshot wanted, before, planned;
            unpack(target, &target_base, &wanted);
            demand_that(target.present, E_NOTIMPL);
            const HRESULT captured = capture_profile(&current);
            const bool had_expected = std::exchange(valid_, valid_ && captured == S_OK);
            demand(captured);
            demand_that(!had_expected || current == last_, kConflict);
            unpack(current, &current_base, &before);
            // This slice never re-registers, removes, or adopts ownership of a shared profile.
            demand_that(current_base == target_base &&
                same_except_descriptions(before.profile, wanted.profile), kConflict);
            demand(profile_display_plan::make_target(restoring ? wanted : before, stable_module_, &planned));
            // A cold inverse accepts only attributable before/our-target partial phases.
            demand_that(restoring ? attributable(before, wanted, planned) : planned == wanted, kConflict);
            demand(access_.authorize(before, wanted));
            may_mutate_ = !(before == wanted);
            const HRESULT written = may_mutate_ ? access_.exchange(before, wanted) : S_OK;
            const HRESULT observed = capture_profile(&after);
            valid_ = observed == S_OK;
            if (valid_) last_ = after;
            demand(written);
            demand(observed);
            demand_that(after == target, kInvalidData);
            if (restoring) return;
            demand(access_.verify_target(wanted));
            applied_ = target;
            applied_valid_ = true;
        });
    }
public:
    // Existing metadata mode requires a module from validated durable package identity.
    DisplayBackend(Backend& inner, DisplayAccess& access, Mode, std::wstring stable_module = {})
        : inner_(inner), access_(access), stable_module_(std::move(stable_module)) {}

    HRESULT read(Resource resource, ResourceState* out) override {
        if (resource != Resource::profile) return inner_.read(resource, out);
        const HRESULT status = capture_profile(out);
        valid_ = status == S_OK;
        if (valid_) last_ = *out;
        else applied_valid_ = false;
        return status;
    }
    HRESULT apply(Resource resource, const ResourceState& state) override {
        return resource == Resource::profile ? change_metadata(state, false) : inner_.apply(resource, state);
    }
    HRESULT restore(Resource resource, const ResourceState& state) override {
        return resource == Resource::profile ? change_metadata(state, true) : inner_.restore(resource, state);
    }
    HRESULT validate_install(const InstallRequest& request) override { return inner_.validate_install(request); }
    HRESULT prepare_apply_targets(TransactionOperation operation, const InstallRequest& request,
                                  const ResourceStates& before, ResourceStates* desired) override {
        health_target_.reset();
        return outcome([&] {
            demand(inner_.prepare_apply_targets(operation, request, before, desired));
            const auto& old = before[static_cast<size_t>(Resource::profile)];
            auto& target = (*desired)[static_cast<size_t>(Resource::profile)];
            if (operation == TransactionOperation::uninstall) return demand_that(old == target, E_NOTIMPL);
            demand_that(old.present && target.present, E_NOTIMPL);
            ResourceState base, planned_base;
            DisplaySnapshot captured, planned;
            unpack(old, &base, &captured);
            unpack(target, &planned_base, &planned);
            demand_that(planned_base == base, E_NOTIMPL);
            demand_that(exact_path_equal(request.icon_path, stable_module_), E_INVALIDARG);
            demand(profile_display_plan::make_target(captured, stable_module_, &planned));
            demand(access_.authorize(captured, planned));
            demand(access_.authorize(planned, captured));
            pack(planned, &base);
            target = std::move(base);
            health_target_ = std::move(planned);
        });
    }
    HRESULT verify_applied(Resource resource, const ResourceState& wanted,
                           const ResourceState& observed) const override {
        if (resource != Resource::profile) return inner_.verify_applied(resource, wanted, observed);
        return valid_ && applied_valid_ && wanted == applied_ && observed == applied_ && observed == last_
            ? S_OK : kConflict;
    }
    HRESULT project_apply_state(Resource resource, const ResourceState& state, ResourceState* out) const override {
        if (resource != Resource::profile) return inner_.project_apply_state(resource, state, out);
        if (!out) return E_POINTER;
        *out = {};
        return outcome([&] {
            ResourceState base, projected;
            DisplaySnapshot display;
            unpack(state, &base, &display);
            demand(inner_.project_apply_state(resource, base, &projected));
            pack(display, &projected);
            *out = std::move(projected);
        });
    }
    bool failure_may_have_mutated(Resource resource, HRESULT status) const override {
        return resource == Resource::profile ? may_mutate_ : inner_.failure_may_have_mutated(resource, status);
    }
    HRESULT verify_install_health() override {
        return outcome([&] {
            demand(inner_.verify_install_health());
            if (!health_target_) return;
            ResourceState current, base;
            DisplaySnapshot display;
            demand(capture_profile(&current));
            unpack(current, &base, &display);
            demand_that(display == *health_target_, kConflict);
            demand(access_.verify_target(display));
        });
    }
};

} // namespace boshiamy::installer::profile_display_backend
