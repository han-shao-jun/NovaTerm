#pragma once
#include <QMetaType>
#include <QString>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

struct SftpFileUploadControl {
    enum class State { Active, AwaitingPublication, Approved, Cancelled, Publishing };
    std::atomic<State> state{State::Active};
    // Set only if the dedicated SFTP socket was interrupted; its worker must exit.
    std::atomic_bool ioInterrupted{false};
    mutable std::mutex stateMutex;
    std::condition_variable stateChanged;
    std::function<void()> cancelCallback;
    bool cancel()
    {
        auto current = state.load(std::memory_order_acquire);
        while (current != State::Publishing) {
            if (current == State::Cancelled) return true;
            if (state.compare_exchange_weak(current, State::Cancelled, std::memory_order_acq_rel)) {
                std::function<void()> callback;
                {
                    std::lock_guard<std::mutex> lock(stateMutex);
                    callback = std::move(cancelCallback);
                }
                stateChanged.notify_all();
                if (callback) callback();
                return true;
            }
        }
        return false;
    }
    void approve(bool allowed)
    {
        auto expected = State::AwaitingPublication;
        if (state.compare_exchange_strong(expected, allowed ? State::Approved : State::Cancelled, std::memory_order_acq_rel)) {
            std::function<void()> callback;
            {
                std::lock_guard<std::mutex> lock(stateMutex);
                if (!allowed)
                    callback = std::move(cancelCallback);
            }
            stateChanged.notify_all();
            if (callback) callback();
        }
    }
    void notify()
    {
        { std::lock_guard<std::mutex> lock(stateMutex); }
        stateChanged.notify_all();
    }
    template <class Pred>
    bool waitUntil(std::chrono::steady_clock::time_point deadline, Pred&& pred)
    {
        std::unique_lock<std::mutex> lock(stateMutex);
        return stateChanged.wait_until(lock, deadline, std::forward<Pred>(pred));
    }
    void setCancelCallback(std::function<void()> callback)
    {
        bool alreadyCancelled = false;
        {
            std::lock_guard<std::mutex> lock(stateMutex);
            alreadyCancelled = state.load(std::memory_order_acquire) == State::Cancelled;
            if (!alreadyCancelled)
                cancelCallback = std::move(callback);
        }
        if (alreadyCancelled && callback)
            callback();
    }
    void clearCancelCallback()
    {
        std::lock_guard<std::mutex> lock(stateMutex);
        cancelCallback = {};
    }
};
enum class SftpFileTransferDirection { Upload, Download };
struct SftpFileUploadRequest {
    quint64 requestId{0};
    QString localRoot, localRelativePath, remoteRoot, remoteName;
    std::shared_ptr<SftpFileUploadControl> control;
    SftpFileTransferDirection direction{SftpFileTransferDirection::Upload};
    bool overwrite{false};
};
struct SftpFileUploadResult {
    quint64 requestId{0}, transferredBytes{0};
    std::optional<quint64> totalBytes; // No worker size observation in a queued/destruction fallback.
    bool published{false};
    QString publication{QStringLiteral("not_started")}, temporary{QStringLiteral("none")}, errorCode;
};
Q_DECLARE_METATYPE(SftpFileUploadResult)
