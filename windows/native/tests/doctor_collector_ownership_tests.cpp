#include "../doctor_poc.hpp"
#include "../doctor_runtime.hpp"

#include <windows.h>
#include <sddl.h>

#include <exception>
#include <iostream>
#include <string>
#include <thread>

namespace {

using CollectorOwnership = boshiamy::doctor::poc::CollectorOwnership;
using DoctorRuntimeOwnership = boshiamy::doctor::DoctorRuntimeOwnership;
namespace poc_detail = boshiamy::doctor::detail;

constexpr HRESULT kBusy = HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS);

struct Attempt {
    bool acquired = false;
    HRESULT hr = E_FAIL;
    const wchar_t* error = nullptr;
};

struct SecurityDescriptorGuard {
    PSECURITY_DESCRIPTOR value = nullptr;
    ~SecurityDescriptorGuard() {
        if (value != nullptr) {
            LocalFree(value);
        }
    }
};

struct MutexHandleGuard {
    HANDLE value = nullptr;
    ~MutexHandleGuard() {
        if (value != nullptr) {
            CloseHandle(value);
        }
    }
};

void print_hr(HRESULT hr) {
    std::wcout << std::hex << static_cast<unsigned long>(hr) << std::dec;
}

template <typename Work>
Attempt in_worker(Work work) {
    Attempt attempt;
    std::thread worker;
    try {
        worker = std::thread([&] {
            try {
                work(attempt);
            } catch (const std::exception&) {
                attempt.error = L"worker threw std::exception";
            } catch (...) {
                attempt.error = L"worker threw an unknown exception";
            }
        });
    } catch (const std::exception&) {
        attempt.error = L"could not create worker thread";
        return attempt;
    } catch (...) {
        attempt.error = L"worker thread creation failed unexpectedly";
        return attempt;
    }
    worker.join();
    return attempt;
}

template <typename Ownership>
bool isolation_precondition(const wchar_t* label, const std::wstring& name) {
    try {
        Attempt first;
        {
            Ownership owner;
            first.acquired = owner.try_acquire();
            first.hr = owner.result();
        }
        if (!first.acquired || first.hr != S_OK) {
            std::wcout << L"FAIL isolation-precondition: " << label << L" mutex "
                       << name;
            if (!first.acquired && first.hr == kBusy) {
                std::wcout << L": foreign writer already owns it, HRESULT 0x";
            } else {
                std::wcout << L": expected an available mutex with S_OK; acquired="
                           << first.acquired << L", HRESULT 0x";
            }
            print_hr(first.hr);
            std::wcout << L'\n';
            return false;
        }

        const Attempt second = in_worker([](Attempt& out) {
            Ownership owner;
            out.acquired = owner.try_acquire();
            out.hr = owner.result();
        });
        if (second.error != nullptr || !second.acquired || second.hr != S_OK) {
            std::wcout << L"FAIL isolation-precondition: " << label
                       << L" mutex " << name
                       << L": not released for a separate-thread reacquisition";
            if (second.error != nullptr) {
                std::wcout << L": " << second.error;
            } else {
                std::wcout << L"; acquired=" << second.acquired << L", HRESULT 0x";
                print_hr(second.hr);
            }
            std::wcout << L'\n';
            return false;
        }
        return true;
    } catch (const std::exception&) {
        std::wcout << L"FAIL isolation-precondition: " << label
                   << L" threw std::exception while probing " << name << L'\n';
    } catch (...) {
        std::wcout << L"FAIL isolation-precondition: " << label
                   << L" failed unexpectedly while probing " << name << L'\n';
    }
    return false;
}

struct Score {
    int passed = 0;
    int failed = 0;

    void expect(const wchar_t* label, bool ok, const Attempt* attempt = nullptr) {
        if (ok) {
            ++passed;
            std::wcout << L"PASS " << label << L'\n';
            return;
        }
        ++failed;
        std::wcout << L"FAIL " << label;
        if (attempt != nullptr) {
            std::wcout << L" (acquired=" << attempt->acquired
                       << L", HRESULT 0x";
            print_hr(attempt->hr);
            std::wcout << L')';
            if (attempt->error != nullptr) {
                std::wcout << L": " << attempt->error;
            }
        }
        std::wcout << L'\n';
    }
};

int run_tests() {
    std::wstring sid;
    if (!poc_detail::own_user_sid(&sid)) {
        std::wcout << L"FAIL isolation-precondition: own_user_sid failed\n";
        return 3;
    }

    const std::wstring collector_name = poc_detail::mutex_name(sid);
    const std::wstring runtime_name = DoctorRuntimeOwnership::mutex_name(sid);
    const std::wstring expected_name = L"Global\\LiuKaiDoctorWriter-" + sid;
    if (!isolation_precondition<CollectorOwnership>(L"PoC unscoped", collector_name) ||
        !isolation_precondition<DoctorRuntimeOwnership>(L"runtime unscoped",
                                                         runtime_name)) {
        return 3;
    }

    Score score;
    score.expect(L"canonical unscoped names agree",
                 collector_name == expected_name && runtime_name == expected_name);
    score.expect(L"empty runtime scope selects the unscoped name",
                 runtime_name == DoctorRuntimeOwnership::mutex_name(sid, L""));

    std::wstring scope = L"collector-ownership-";
    scope += std::to_wstring(static_cast<unsigned long>(GetCurrentProcessId()));
    scope += L"-";
    scope += std::to_wstring(GetTickCount64());
    score.expect(L"scoped name extends the unscoped runtime base",
                 DoctorRuntimeOwnership::mutex_name(sid, scope) ==
                     runtime_name + L"-" + scope);

    {
        CollectorOwnership holder;
        Attempt held;
        held.acquired = holder.try_acquire();
        held.hr = holder.result();
        if (!held.acquired || held.hr != S_OK) {
            score.expect(L"PoC holder excludes unscoped runtime worker", false, &held);
            score.expect(L"scoped runtime worker remains independent", false, &held);
        } else {
            const Attempt runtime = in_worker([](Attempt& out) {
                DoctorRuntimeOwnership contender;
                out.acquired = contender.try_acquire();
                out.hr = contender.result();
            });
            score.expect(L"PoC holder excludes unscoped runtime worker",
                         runtime.error == nullptr && !runtime.acquired &&
                             runtime.hr == kBusy,
                         &runtime);

            const Attempt scoped = in_worker([&](Attempt& out) {
                DoctorRuntimeOwnership contender;
                out.acquired = contender.try_acquire(scope);
                out.hr = contender.result();
            });
            score.expect(L"scoped runtime worker remains independent",
                         scoped.error == nullptr && scoped.acquired &&
                             scoped.hr == S_OK,
                         &scoped);
        }
    }

    {
        DoctorRuntimeOwnership holder;
        Attempt held;
        held.acquired = holder.try_acquire();
        held.hr = holder.result();
        if (!held.acquired || held.hr != S_OK) {
            score.expect(L"runtime holder excludes PoC worker", false, &held);
        } else {
            const Attempt collector = in_worker([](Attempt& out) {
                CollectorOwnership contender;
                out.acquired = contender.try_acquire();
                out.hr = contender.result();
            });
            score.expect(L"runtime holder excludes PoC worker",
                         collector.error == nullptr && !collector.acquired &&
                             collector.hr == kBusy,
                         &collector);
        }
    }

    Attempt first;
    Attempt next;
    {
        CollectorOwnership owner;
        first.acquired = owner.try_acquire();
        first.hr = owner.result();
    }
    if (first.acquired && first.hr == S_OK) {
        next = in_worker([](Attempt& out) {
            DoctorRuntimeOwnership owner;
            out.acquired = owner.try_acquire();
            out.hr = owner.result();
        });
    }
    score.expect(L"runtime acquires after PoC owner is destroyed",
                 first.acquired && first.hr == S_OK && next.error == nullptr &&
                     next.acquired &&
                     next.hr == S_OK,
                 first.acquired && first.hr == S_OK ? &next : &first);

    first = Attempt{};
    next = Attempt{};
    {
        DoctorRuntimeOwnership owner;
        first.acquired = owner.try_acquire();
        first.hr = owner.result();
    }
    if (first.acquired && first.hr == S_OK) {
        next = in_worker([](Attempt& out) {
            CollectorOwnership owner;
            out.acquired = owner.try_acquire();
            out.hr = owner.result();
        });
    }
    score.expect(L"PoC acquires after runtime owner is destroyed",
                 first.acquired && first.hr == S_OK && next.error == nullptr &&
                     next.acquired &&
                     next.hr == S_OK,
                 first.acquired && first.hr == S_OK ? &next : &first);

    {
        SecurityDescriptorGuard descriptor;
        const std::wstring sddl =
            L"O:" + sid + L"D:P(A;;GA;;;WD)";
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
                sddl.c_str(), SDDL_REVISION_1, &descriptor.value, nullptr)) {
            const DWORD error = GetLastError();
            std::wcout << L"FAIL isolation-precondition: hostile mutex descriptor, "
                          L"HRESULT 0x";
            print_hr(HRESULT_FROM_WIN32(error));
            std::wcout << L'\n';
            return 3;
        }

        SECURITY_ATTRIBUTES attributes = {};
        attributes.nLength = sizeof(attributes);
        attributes.lpSecurityDescriptor = descriptor.value;

        MutexHandleGuard hostile;
        hostile.value = CreateMutexW(&attributes, FALSE, expected_name.c_str());
        const DWORD create_error = GetLastError();
        if (hostile.value == nullptr || create_error == ERROR_ALREADY_EXISTS) {
            std::wcout << L"FAIL isolation-precondition: hostile mutex creation";
            if (create_error == ERROR_ALREADY_EXISTS) {
                std::wcout << L" found a pre-existing object";
            }
            std::wcout << L", HRESULT 0x";
            print_hr(HRESULT_FROM_WIN32(create_error));
            std::wcout << L'\n';
            return 3;
        }

        const Attempt collector = in_worker([](Attempt& out) {
            CollectorOwnership contender;
            out.acquired = contender.try_acquire();
            out.hr = contender.result();
        });
        score.expect(L"PoC rejects a canonical mutex with an untrusted DACL",
                     collector.error == nullptr && !collector.acquired &&
                         collector.hr == HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED),
                     &collector);

        const Attempt runtime = in_worker([](Attempt& out) {
            DoctorRuntimeOwnership contender;
            out.acquired = contender.try_acquire();
            out.hr = contender.result();
        });
        score.expect(L"runtime rejects a canonical mutex with an untrusted DACL",
                     runtime.error == nullptr && !runtime.acquired &&
                         runtime.hr == HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED),
                     &runtime);
    }

    std::wcout << L"Summary: PASS=" << score.passed
               << L" FAIL=" << score.failed << L'\n';
    return score.failed == 0 ? 0 : 1;
}

}  // namespace

int main() {
    try {
        return run_tests();
    } catch (const std::exception&) {
        std::wcout << L"FAIL unhandled std::exception\n";
    } catch (...) {
        std::wcout << L"FAIL unhandled unknown exception\n";
    }
    return 1;
}
