#pragma once
#ifdef _WIN32
#include "independent_categories.hpp"
#include "storage.hpp"

namespace boshiamy::installer::package_categories {
inline const GUID& tray = kTipCapabilitySysTray;
inline const GUID& ui = kTipCapabilityUiElement;
inline const GUID immersive = {0x13a016df, 0x560b, 0x46cd, {0x94, 0x7a, 0x4c, 0x3a, 0xf1, 0xe0, 0xe3, 0x5d}};
inline const GUID input_mode = {0xccf05dd7, 0x4a87, 0x11d7, {0xa6, 0xe2, 0x00, 0x06, 0x5b, 0x84, 0x43, 0x5c}};
using Categories = std::vector<GUID>;
inline bool contains(const Categories& values, const GUID& id) {
    return std::find(values.begin(), values.end(), id) != values.end();
}
inline bool extra(const GUID& id) { return id == immersive || id == input_mode; }
inline bool has_extras(const Categories& values) { return std::any_of(values.begin(), values.end(), extra); }
inline bool known(const GUID& id) {
    return extra(id) || id == GUID_TFCAT_TIP_KEYBOARD || id == tray || id == ui;
}
inline bool same(const Categories& a, const Categories& b) {
    return a.size() == b.size() &&
        std::all_of(a.begin(), a.end(), [&](const GUID& id) { return contains(b, id); });
}

class Store {
public:
    virtual ~Store() = default;
    virtual HRESULT read(Categories*) = 0;
    virtual HRESULT remove(const GUID&) = 0;
    virtual HRESULT add(const GUID&) { return E_NOTIMPL; }
};
/** 讀取全部類別；有不認得或重複的項目就拒絕。 */
inline HRESULT capture(Store& store, Categories* out) {
    if (!out) return E_POINTER;
    out->clear();
    const HRESULT status = store.read(out);
    const bool valid = std::all_of(out->begin(), out->end(), [&](const GUID& id) {
        return known(id) && std::count(out->begin(), out->end(), id) == 1;
    });
    return status == S_OK && !valid ? kConflict : status;
}
// 趁 COM 與 profile 的來源依據還在時移除新式能力。這是解除安裝的明確進度，不在七項資源的回復快照內；
// 中斷後可以憑同樣的來源依據重試。
inline HRESULT remove_extras(Store& store, const Categories& captured) {
    return attempt([&] {
        Categories remaining;
        demand(capture(store, &remaining));
        demand_that(same(remaining, captured), kConflict);
        const auto verify = [&] {
            Categories fresh;
            demand(capture(store, &fresh));
            demand_that(same(fresh, remaining), kConflict);
        };
        while (has_extras(remaining)) {
            const auto candidate = std::find_if(remaining.begin(), remaining.end(), extra);
            verify();
            demand(store.remove(*candidate));
            remaining.erase(candidate);
            verify();
        }
    });
}

class WindowsStore final : public Store {
public:
    WindowsStore()
        : ready_(CoCreateInstance(CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER, IID_ITfCategoryMgr,
                                  reinterpret_cast<void**>(&manager_))) {}
    ~WindowsStore() override {
        if (manager_) manager_->Release();
    }
    WindowsStore(const WindowsStore&) = delete;
    WindowsStore& operator=(const WindowsStore&) = delete;
    HRESULT read(Categories* out) override {
        if (!out) return E_POINTER;
        out->clear();
        return ready_ == S_OK ? independent_categories::read_fresh(out) : ready_;
    }
    HRESULT remove(const GUID& id) override {
        const HRESULT status = writable(id);
        return status == S_OK ? manager_->UnregisterCategory(kServiceClsid, id, kServiceClsid) : status;
    }
    HRESULT add(const GUID& id) override {
        const HRESULT status = writable(id);
        return status == S_OK ? manager_->RegisterCategory(kServiceClsid, id, kServiceClsid) : status;
    }

private:
    HRESULT writable(const GUID& id) const { return ready_ == S_OK && !extra(id) ? E_INVALIDARG : ready_; }
    ITfCategoryMgr* manager_ = nullptr;
    HRESULT ready_;
};
}
#endif
