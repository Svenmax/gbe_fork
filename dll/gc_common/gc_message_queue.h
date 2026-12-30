#pragma once

#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <utility>

namespace gbe::gc {

// The SDK caller holds global_mutex. Hooks may re-enter the queue on that thread.
class MessageQueue {
public:
    using Clock = std::chrono::steady_clock;
    using Hook = std::function<void()>;
    using Counts = std::pair<size_t, size_t>; // pending, readable
    using Notify = std::function<void(uint32_t)>;
    enum class ReadResult { Empty, BufferTooSmall, Delivered };

    using Trace = std::function<void(uint32_t, const std::string &)>;
    explicit MessageQueue(Notify notify, Trace trace = {})
        : notify_(std::move(notify)), trace_(std::move(trace)) {}
    void Push(uint32_t type, std::string body, Hook ready = {}, Hook retrieved = {});
    void Schedule(uint32_t type, std::string body, Clock::time_point due, Hook ready = {});
    void Poll(Clock::time_point now);
    void WaitForWelcome() { waiting_ = true; }
    bool WelcomeReceived() const { return welcomed_; }
    bool Peek(uint32_t *masked_type, uint32_t *size) const;
    bool Contains(uint32_t masked_type) const;
    ReadResult Read(uint32_t &type, void *dest, uint32_t capacity, uint32_t &size,
                    Clock::time_point now);
    Counts Discard(const std::function<bool(uint32_t)> &predicate);
    Counts Sizes() const noexcept { return {pending_.size(), readable_.size()}; }
    void Clear();
    void Reset();

private:
    struct Message {
        uint32_t type;
        std::string body;
        Hook ready;
        Hook retrieved;
    };
    void Publish(Message message);
    Notify notify_;
    Trace trace_;
    // Equivalent keys retain insertion order, including identical deadlines.
    std::multimap<Clock::time_point, Message> pending_;
    std::deque<Message> readable_;
    bool waiting_{};
    bool welcomed_{};
    Clock::time_point welcome_time_{};
};

} // namespace gbe::gc
