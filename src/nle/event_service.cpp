#include "nle/services.h"

#include <memory>
#include <utility>

#include "nle/session_impl.h"

namespace rookie::nle {

EventService::~EventService() = default;

Subscription EventService::subscribe(EventFilter filter, EventHandler handler) {
    if (session_ == nullptr || !session_->events) {
        return Subscription{};
    }
    const std::shared_ptr<EventHub> hub = session_->events;
    const std::uint64_t id = hub->add_event_subscriber(std::move(filter), std::move(handler));
    std::weak_ptr<EventHub> weak = hub;
    return Subscription([weak, id]() {
        if (const auto locked = weak.lock()) {
            locked->remove_subscriber(id);
        }
    });
}

Subscription EventService::subscribe_jobs(JobEventHandler handler) {
    if (session_ == nullptr || !session_->events) {
        return Subscription{};
    }
    const std::shared_ptr<EventHub> hub = session_->events;
    const std::uint64_t id = hub->add_job_subscriber(std::move(handler));
    std::weak_ptr<EventHub> weak = hub;
    return Subscription([weak, id]() {
        if (const auto locked = weak.lock()) {
            locked->remove_subscriber(id);
        }
    });
}

std::vector<Event> EventService::poll_events() {
    if (session_ == nullptr || !session_->events) {
        return {};
    }
    return session_->events->poll_events();
}

std::vector<JobProgressEvent> EventService::poll_job_events() {
    if (session_ == nullptr || !session_->events) {
        return {};
    }
    return session_->events->poll_job_events();
}

}  // namespace rookie::nle
