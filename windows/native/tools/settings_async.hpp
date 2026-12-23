#ifndef BOSHIAMY_SETTINGS_ASYNC_HPP
#define BOSHIAMY_SETTINGS_ASYNC_HPP
#include <windows.h>

#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <system_error>
#include <thread>
#include <utility>

namespace boshiamy {
/** 一個已結束的背景要求，以及設定視窗在意的幾種結果。 */
template <class Host> struct HostCompletion {
    using Command = decltype(Host::Request::command);
    Command command;
    typename Host::Result result;
    /** 背景程序收到要求並依協定回覆；回覆的內容仍可能是失敗。 */
    bool replied = result.failure == decltype(result.failure)::None &&
        result.reply.protocol_failure == decltype(result.reply.protocol_failure)::None;
    bool succeeded = replied && Host::succeeded(result.reply);
    /** 背景程序固定了一份新的快照。 */
    bool prepared = succeeded && command == Command::Prepare && Host::valid(result.reply.snapshot);
    /** 背景程序明確表示快照已經不存在，不需要再釋放。 */
    bool expired = replied && Host::expired(result.reply);
    /** 背景程序已不再保留快照。 */
    bool released = command == Command::Save || command == Command::Cancel ? succeeded || expired
                                                                           : command == Command::Preview && expired;
};

/** 開不了執行緒時回傳 false；工作自己持有需要的東西，沒有人會等它結束。 */
template <class Task> bool launch(Task task) {
    try {
        std::thread(std::move(task)).detach();
        return true;
    } catch (const std::system_error&) {
        return false;
    }
}

/**
 * 在背景執行緒送出要求，完成後以 kCompletionMessage 通知視窗；同時只有一個要求。
 * 視窗關閉時若背景程序還留著匯出快照，由這裡負責取消，因為那時已經沒有視窗能處理回覆。
 */
template <class Host>
class AsyncState : public std::enable_shared_from_this<AsyncState<Host>> {
public:
    using Request = typename Host::Request;
    using Result = typename Host::Result;
    using Completion = HostCompletion<Host>;
    using Command = typename Completion::Command;
    using Callback = std::function<Result(const Request&)>;
    static constexpr UINT kCompletionMessage = Host::kCompletionMessage;

    AsyncState(HWND window, Callback callback) : window_(window), callback_(std::move(callback)) {}

    /** gate 會持有到背景程序回覆為止。 */
    bool begin(const Request& request, std::shared_ptr<void> gate) {
        const std::lock_guard<std::mutex> guard(mutex_);
        if (closing_ || busy_) return false;
        busy_ = launch([self = this->shared_from_this(), request, gate = std::move(gate)]() mutable {
            self->run(request, std::move(gate));
        });
        return busy_;
    }
    std::optional<Completion> take() {
        const std::lock_guard<std::mutex> guard(mutex_);
        return std::exchange(completion_, std::nullopt);
    }
    void close() {
        const std::lock_guard<std::mutex> guard(mutex_);
        if (!closing_ && !busy_ && snapshot_) launch([self = this->shared_from_this()] { self->release(); });
        closing_ = true;
    }

private:
    Result invoke(const Request& request) const {
        try {
            return callback_(request);
        } catch (...) {
            Result result;
            result.failure = decltype(result.failure)::Disconnect;
            return result;
        }
    }
    void run(const Request& request, std::shared_ptr<void> gate) {
        Completion completion{request.command, invoke(request)};
        gate.reset();
        std::unique_lock<std::mutex> guard(mutex_);
        if (completion.released) snapshot_.reset();
        if (completion.prepared) snapshot_ = completion.result.reply.snapshot;
        if (closing_) {
            guard.unlock();
            if (snapshot_ && request.command != Command::Cancel) release();
            return;
        }
        busy_ = false;
        completion_ = std::move(completion);
        PostMessageW(window_, kCompletionMessage, 0, 0);
    }
    /** 只在關閉後呼叫一次；此時不會再有其他執行緒存取 snapshot_。 */
    void release() const {
        Request request;
        request.command = Command::Cancel;
        request.snapshot = *snapshot_;
        invoke(request);
    }

    std::mutex mutex_;
    const HWND window_;
    const Callback callback_;
    bool closing_ = false, busy_ = false;
    std::optional<Completion> completion_;
    std::optional<decltype(Request::snapshot)> snapshot_;
};
} // namespace boshiamy
#endif
