#ifndef GBE_GC_MESSAGE_ROUTER_H
#define GBE_GC_MESSAGE_ROUTER_H

#include "gc_common/gc_wire_envelope.h"
#include "diag/gbe_diag_log.h"

#include <cstdint>
#include <functional>
#include <unordered_map>

namespace gbe {
namespace gc {

// Generic O(1) GC message router with duplicate-registration protection and transport-mode gating.
// Designed for any Valve GC profile (Dota 2 570, CS:GO/CS2 730, TF2 440).
template <typename ContextT>
class GcMessageRouter {
public:
    using HandlerFn = std::function<bool(ContextT &ctx, const GcDecodedPacket &packet)>;

    struct RouteEntry {
        uint32_t emsg{0};
        const char *name{nullptr};
        bool allow_direct{true};
        bool allow_wrapped{true};
        HandlerFn handler;
    };

    bool Register(uint32_t emsg, const char *name, HandlerFn handler, bool allow_direct = true, bool allow_wrapped = true) {
        const uint32_t key = MaskEMsg(emsg);
        auto it = routes_.find(key);
        if (it != routes_.end()) {
            GBE_DIAG_ERROR("GC_ROUTER", "Duplicate GC handler registration for emsg=%u: existing='%s', new='%s'",
                           key, it->second.name ? it->second.name : "?", name ? name : "?");
            return false;
        }
        routes_.emplace(key, RouteEntry{key, name ? name : "unnamed", allow_direct, allow_wrapped, std::move(handler)});
        return true;
    }

    bool HasRoute(uint32_t emsg, bool wrapped) const noexcept {
        auto it = routes_.find(MaskEMsg(emsg));
        if (it == routes_.end())
            return false;
        return wrapped ? it->second.allow_wrapped : it->second.allow_direct;
    }

    size_t Size() const noexcept {
        return routes_.size();
    }

    bool Dispatch(ContextT &ctx, const GcDecodedPacket &packet) const {
        if (!packet.valid)
            return false;

        const uint32_t key = MaskEMsg(packet.inner_emsg);
        auto it = routes_.find(key);
        if (it == routes_.end())
            return false;

        const RouteEntry &entry = it->second;
        if (packet.delivery.wrapped && !entry.allow_wrapped)
            return false;
        if (!packet.delivery.wrapped && !entry.allow_direct)
            return false;

        GBE_DIAG_DEBUG("GC_ROUTER", "Dispatching emsg=%u (%s) mode=%s has_job=%d job=%llu body_len=%zu",
                       key,
                       entry.name,
                       packet.delivery.wrapped ? "wrapped" : "direct",
                       packet.has_source_job ? 1 : 0,
                       static_cast<unsigned long long>(packet.source_job_id),
                       packet.body.size());

        return entry.handler(ctx, packet);
    }

private:
    std::unordered_map<uint32_t, RouteEntry> routes_;
};

} // namespace gc
} // namespace gbe

#endif // GBE_GC_MESSAGE_ROUTER_H
