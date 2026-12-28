#pragma once

#include <future>
#include <memory>
#include <pqrs/dispatcher.hpp>
#include <stdexcept>

namespace example {
// Serialize factory assignment with notification delivery when callbacks use
// the owning pointer.
class dispatcher_context final : public pqrs::dispatcher::dispatcher_client {
public:
  explicit dispatcher_context(std::weak_ptr<pqrs::dispatcher::dispatcher> dispatcher)
      : dispatcher_client(dispatcher) {}
  ~dispatcher_context() override { detach_from_dispatcher(); }
};

template <typename Function>
void run_on_dispatcher(std::weak_ptr<pqrs::dispatcher::dispatcher> dispatcher, Function function) {
  dispatcher_context context(dispatcher);
  if (context.dispatcher_thread()) {
    function();
    return;
  }
  auto task = std::make_shared<std::packaged_task<void()>>(std::move(function));
  auto done = task->get_future();
  if (!context.enqueue_to_dispatcher([task] {
        (*task)();
      })) {
    throw std::runtime_error("dispatcher is unavailable");
  }
  done.get();
}

} // namespace example
