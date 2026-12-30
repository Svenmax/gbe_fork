#include "gc_common/gc_message_queue.h"
#include "gc_common/gc_wire_envelope.h"

#include <algorithm>

namespace gbe::gc {
namespace {
bool IsWelcome(uint32_t type) {
    return MaskEMsg(type) == 4004 || MaskEMsg(type) == 4005;
}
} // namespace

void MessageQueue::Publish(Message message) {
    if (auto ready = std::move(message.ready))
        ready();
    const auto size = static_cast<uint32_t>(message.body.size());
    readable_.push_back(std::move(message));
    notify_(size);
}

void MessageQueue::Push(uint32_t type, std::string body, Hook ready, Hook retrieved) {
    Publish({type, std::move(body), std::move(ready), std::move(retrieved)});
}

void MessageQueue::Schedule(uint32_t type, std::string body, Clock::time_point due, Hook ready) {
    pending_.emplace(due, Message{type, std::move(body), std::move(ready), {}});
}

void MessageQueue::Poll(Clock::time_point now) {
    if (waiting_ && welcomed_ && now - welcome_time_ > std::chrono::milliseconds(200))
        waiting_ = false;

    while (!pending_.empty()) {
        auto it = pending_.begin();
        if (waiting_) {
            while (it != pending_.end() && it->first <= now && !IsWelcome(it->second.type))
                ++it;
        }
        if (it == pending_.end() || it->first > now)
            break;
        // Remove before executing hooks. A hook can cancel the remaining work.
        Message message = std::move(it->second);
        pending_.erase(it);
        Publish(std::move(message));
    }
}

bool MessageQueue::Peek(uint32_t *masked_type, uint32_t *size) const {
    if (readable_.empty())
        return false;
    if (masked_type)
        *masked_type = MaskEMsg(readable_.front().type);
    if (size)
        *size = static_cast<uint32_t>(readable_.front().body.size());
    return true;
}

bool MessageQueue::Contains(uint32_t masked_type) const {
    return std::any_of(readable_.begin(), readable_.end(), [masked_type](const auto &m) {
        return MaskEMsg(m.type) == masked_type;
    });
}

MessageQueue::ReadResult MessageQueue::Read(uint32_t &type, void *dest, uint32_t capacity,
                                             uint32_t &size, Clock::time_point now) {
    if (readable_.empty()) {
        size = 0;
        return ReadResult::Empty;
    }
    auto &front = readable_.front();
    if (front.body.size() > capacity)
        return ReadResult::BufferTooSmall;
    if (IsWelcome(front.type)) {
        welcomed_ = true;
        welcome_time_ = now;
    }
    type = front.type;
    size = static_cast<uint32_t>(front.body.size());
    if (size)
        front.body.copy(static_cast<char *>(dest), size);
    if (trace_)
        trace_(type, front.body);
    auto retrieved = std::move(front.retrieved);
    readable_.pop_front();
    if (!readable_.empty())
        notify_(static_cast<uint32_t>(readable_.front().body.size()));
    if (retrieved)
        retrieved();
    return ReadResult::Delivered;
}

MessageQueue::Counts MessageQueue::Discard(const std::function<bool(uint32_t)> &predicate) {
    const auto before = Sizes();
    for (auto it = pending_.begin(); it != pending_.end();) {
        if (predicate(MaskEMsg(it->second.type)))
            it = pending_.erase(it);
        else
            ++it;
    }
    readable_.erase(std::remove_if(readable_.begin(), readable_.end(), [&](const auto &m) {
        return predicate(MaskEMsg(m.type));
    }), readable_.end());
    return {before.first - pending_.size(), before.second - readable_.size()};
}

void MessageQueue::Clear() {
    pending_.clear();
    readable_.clear();
}

void MessageQueue::Reset() {
    Clear();
    waiting_ = welcomed_ = false;
    welcome_time_ = {};
}
} // namespace gbe::gc
