#pragma once

// (C) Copyright Takayama Fumihiko 2022.
// Distributed under the Boost Software License, Version 1.0.
// (See https://www.boost.org/LICENSE_1_0.txt)

#include "asio_helper.hpp"
#include "send_entry.hpp"
#include <algorithm>
#include <deque>
#include <filesystem>
#include <functional>
#include <optional>
#include <pqrs/dispatcher.hpp>
#include <pqrs/dispatcher/extra/debounced_task.hpp>
#include <pqrs/gsl.hpp>
#include <utility>

namespace pqrs::local_datagram::impl {
class next_heartbeat_deadline_timer final : public dispatcher::dispatcher_client {
private:
  // Keep the guard first so member initialization failures also detach.
  pqrs::dispatcher::dispatcher_client_constructor_exception_guard dispatcher_client_constructor_exception_guard_{*this};

public:
  //
  // Methods
  //

  next_heartbeat_deadline_timer(std::weak_ptr<dispatcher::dispatcher> weak_dispatcher,
                                not_null_shared_ptr_t<asio::local::datagram_protocol::endpoint> sender_endpoint,
                                std::chrono::milliseconds deadline,
                                std::function<void()> on_deadline)
      : dispatcher_client(weak_dispatcher),
        sender_endpoint_(sender_endpoint),
        on_deadline_(std::move(on_deadline)),
        task_(*this) {
    dispatcher_client_constructor_exception_guard_.initialize(
        [&] {
          set_timer(deadline);
        });
  }

  ~next_heartbeat_deadline_timer() override {
    detach_from_dispatcher();
  }

  [[nodiscard]] not_null_shared_ptr_t<asio::local::datagram_protocol::endpoint> get_sender_endpoint() const {
    return sender_endpoint_;
  }

  // `set_timer` should be called in the dispatcher thread.
  void set_timer(std::chrono::milliseconds deadline) {
    task_.debounce_after(
        [this] {
          // The callback may erase and destroy this timer.
          auto on_deadline = std::exchange(on_deadline_, {});
          if (on_deadline) {
            on_deadline();
          }
        },
        deadline);
  }

private:
  not_null_shared_ptr_t<asio::local::datagram_protocol::endpoint> sender_endpoint_;
  std::function<void()> on_deadline_;

  // Construct after potentially throwing members; destruction requires detach.
  dispatcher::extra::debounced_task task_;
};
} // namespace pqrs::local_datagram::impl
