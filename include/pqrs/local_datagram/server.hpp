#pragma once

// (C) Copyright Takayama Fumihiko 2018.
// Distributed under the Boost Software License, Version 1.0.
// (See https://www.boost.org/LICENSE_1_0.txt)

#include <functional>
#include <memory>
#include <pqrs/gsl.hpp>
// `pqrs::local_datagram::server` can be used safely in a multi-threaded environment.

#include "impl/server_impl.hpp"
#include "options.hpp"
#include <expected>
#include <filesystem>
#include <pqrs/dispatcher.hpp>

namespace pqrs::local_datagram {
class server final : public dispatcher::dispatcher_client {
private:
  // Keep the guard first so member initialization failures also detach.
  pqrs::dispatcher::dispatcher_client_constructor_exception_guard dispatcher_client_constructor_exception_guard_{*this};

public:
  // One handler group, installed before any asynchronous work. Handlers
  // run on the dispatcher and must not throw. Defer destruction until they return.
  struct handlers final {
    std::function<void(const std::string&)> warning_reported;
    std::function<void()> bound;
    std::function<void(const asio::error_code&)> bind_failed;
    std::function<void()> closed;
    std::function<void(not_null_shared_ptr_t<std::vector<uint8_t>>,
                       not_null_shared_ptr_t<asio::local::datagram_protocol::endpoint>)>
        received;
    std::function<void(not_null_shared_ptr_t<asio::local::datagram_protocol::endpoint> sender_endpoint)> next_heartbeat_deadline_exceeded;
  };

private:
  const not_null_shared_ptr_t<const handlers> callbacks_;

  template <auto Member, typename... Args>
  void notify(const Args&... args) {
    auto callbacks = callbacks_;
    if (const auto& callback = (*callbacks).*Member) {
      callback(args...);
    }
  }

public:
  // Methods

  server(const server&) = delete;

  struct make_parameters final {
    // Keep the dispatcher alive until destruction finishes.
    std::weak_ptr<pqrs::dispatcher::dispatcher> dispatcher;
    std::filesystem::path server_socket_file_path;
    server_options options{};
    server::handlers handlers{};
  };

  // Install settings and handlers before automatic asynchronous startup.
  // Handlers may run before make returns. Create and assign on the dispatcher
  // when a handler references its owning variable. Connection/bind failures
  // are reported through handlers; an unavailable dispatcher is returned here.
  // Allocation and I/O-thread startup failures may throw.
  [[nodiscard]] static std::expected<std::unique_ptr<server>, make_error> make(make_parameters parameters) {
    auto dispatcher = parameters.dispatcher.lock();
    if (!dispatcher) {
      return std::unexpected(make_error::dispatcher_unavailable);
    }
    auto result = std::unique_ptr<server>(new server(dispatcher,
                                                     std::move(parameters)));
    if (!result->attached() || !result->enqueue_to_dispatcher([state = result.get()] {
          state->bind();
        })) {
      return std::unexpected(make_error::dispatcher_unavailable);
    }
    return result;
  }

private:
  server(std::weak_ptr<dispatcher::dispatcher> weak_dispatcher, make_parameters parameters)
      : dispatcher_client(weak_dispatcher),
        callbacks_(std::make_shared<const handlers>(std::move(parameters.handlers))),
        server_socket_file_path_(std::move(parameters.server_socket_file_path)),
        options_(std::move(parameters.options)),
        server_send_entries_(std::make_shared<std::deque<not_null_shared_ptr_t<impl::send_entry>>>()),
        reconnect_timer_(*this) {
    dispatcher_client_constructor_exception_guard_.initialize();
  }

public:
  // Cancel queued notifications, finish running callbacks, and wait for the
  // I/O thread and socket cleanup before returning. Destroy before terminating
  // the dispatcher; defer destruction from this object's handlers.
  ~server() override {
    detach_from_dispatcher([this] {
      reconnect_timer_.stop();
      server_impl_.reset();
    });
  }

  void async_send(const std::vector<uint8_t>& v,
                  not_null_shared_ptr_t<asio::local::datagram_protocol::endpoint> destination_endpoint,
                  std::function<void()> processed = nullptr) {
    auto entry = std::make_shared<impl::send_entry>(impl::send_entry::type::user_data,
                                                    v,
                                                    destination_endpoint,
                                                    processed);
    async_send(entry);
  }

  void async_send(const uint8_t* p,
                  size_t length,
                  not_null_shared_ptr_t<asio::local::datagram_protocol::endpoint> destination_endpoint,
                  std::function<void()> processed = nullptr) {
    auto entry = std::make_shared<impl::send_entry>(impl::send_entry::type::user_data,
                                                    p,
                                                    length,
                                                    destination_endpoint,
                                                    processed);
    async_send(entry);
  }

private:
  // This method is executed in the dispatcher thread.
  void bind() {
    if (server_impl_) {
      return;
    }

    server_impl_ = std::make_unique<impl::server_impl>(
        weak_dispatcher_,
        server_send_entries_,
        impl::server_impl::handlers{
            .warning_reported = [this](auto&& message) {
              enqueue_to_dispatcher([this, message] {
                notify<&handlers::warning_reported>(message);
              });
            },
            .bound = [this] {
              enqueue_to_dispatcher([this] {
                notify<&handlers::bound>();
              });
            },
            .bind_failed = [this](auto&& error_code) {
              enqueue_to_dispatcher([this, error_code] {
                server_impl_.reset();
                start_reconnect_timer();
                notify<&handlers::bind_failed>(error_code);
              });
            },
            .received = [this](auto&& buffer,
                               auto&& sender_endpoint) {
              enqueue_to_dispatcher([this, buffer, sender_endpoint] {
                notify<&handlers::received>(buffer,
                                            sender_endpoint);
              });
            },
            .closed = [this] {
              enqueue_to_dispatcher([this] {
                server_impl_.reset();
                start_reconnect_timer();
                notify<&handlers::closed>();
              });
            },
            .next_heartbeat_deadline_exceeded = [this](auto&& sender_endpoint) {
              enqueue_to_dispatcher([this, sender_endpoint] {
                notify<&handlers::next_heartbeat_deadline_exceeded>(sender_endpoint);
              });
            },
        });

    // Failure and close callbacks schedule
    // teardown after the current handler returns.

    server_impl_->async_bind(server_socket_file_path_,
                             options_.buffer_size,
                             options_.server_check_interval);
  }

  // This method is executed in the dispatcher thread.
  void start_reconnect_timer() {
    if (options_.reconnect_interval) {
      enqueue_to_dispatcher(
          [this] {
            reconnect_timer_.start(
                [this] {
                  bind();
                },
                *options_.reconnect_interval);
          },
          when_now() + *options_.reconnect_interval);
    }
  }

  void async_send(not_null_shared_ptr_t<impl::send_entry> entry) {
    enqueue_to_dispatcher([this, entry] {
      if (server_impl_) {
        server_impl_->async_send(entry);
      } else {
        //
        // Call `processed`
        //

        auto&& processed = entry->get_processed();
        if (processed) {
          enqueue_to_dispatcher([processed] {
            processed();
          });
        }
      }
    });
  }

  const std::filesystem::path server_socket_file_path_;
  const server_options options_;

  not_null_shared_ptr_t<std::deque<not_null_shared_ptr_t<impl::send_entry>>> server_send_entries_;
  std::unique_ptr<impl::server_impl> server_impl_;

  // Construct after potentially throwing members; destruction requires detach.
  dispatcher::extra::timer reconnect_timer_;
};
} // namespace pqrs::local_datagram
