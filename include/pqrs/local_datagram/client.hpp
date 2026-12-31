#pragma once

// (C) Copyright Takayama Fumihiko 2018.
// Distributed under the Boost Software License, Version 1.0.
// (See https://www.boost.org/LICENSE_1_0.txt)

#include <functional>
#include <memory>
#include <pqrs/gsl.hpp>
// `pqrs::local_datagram::client` can be used safely in a multi-threaded environment.

#include "impl/client_impl.hpp"
#include "options.hpp"
#include <expected>
#include <filesystem>
#include <pqrs/dispatcher.hpp>

namespace pqrs::local_datagram {
class client final : public dispatcher::dispatcher_client {
private:
  // Keep the guard first so member initialization failures also detach.
  pqrs::dispatcher::dispatcher_client_constructor_exception_guard dispatcher_client_constructor_exception_guard_{*this};

public:
  // One handler group, installed before any asynchronous work. Handlers
  // run on the dispatcher and must not throw. Defer destruction until they return.
  struct handlers final {
    std::function<void(const std::string&)> warning_reported;
    std::function<void(std::optional<pid_t> peer_pid)> connected;
    std::function<void(const asio::error_code&)> connect_failed;
    std::function<void()> closed;
    std::function<void(const asio::error_code&)> error_occurred;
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

  client(const client&) = delete;

  struct make_parameters final {
    // Keep the dispatcher alive until destruction finishes.
    std::weak_ptr<pqrs::dispatcher::dispatcher> dispatcher;
    std::filesystem::path server_socket_file_path;
    // Set a client socket path for bidirectional communication.
    std::optional<std::filesystem::path> client_socket_file_path;
    client_options options{};
    client::handlers handlers{};
  };

  // Install settings and handlers before automatic asynchronous startup.
  // Handlers may run before make returns. Create and assign on the dispatcher
  // when a handler references its owning variable. Connection/bind failures
  // are reported through handlers; an unavailable dispatcher is returned here.
  // Allocation and I/O-thread startup failures may throw.
  [[nodiscard]] static std::expected<std::unique_ptr<client>, make_error> make(make_parameters parameters) {
    auto dispatcher = parameters.dispatcher.lock();
    if (!dispatcher) {
      return std::unexpected(make_error::dispatcher_unavailable);
    }
    auto result = std::unique_ptr<client>(new client(dispatcher,
                                                     std::move(parameters)));
    if (!result->attached() || !result->enqueue_to_dispatcher([state = result.get()] {
          state->connect();
        })) {
      return std::unexpected(make_error::dispatcher_unavailable);
    }
    return result;
  }

private:
  client(std::weak_ptr<dispatcher::dispatcher> weak_dispatcher, make_parameters parameters)
      : dispatcher_client(weak_dispatcher),
        callbacks_(std::make_shared<const handlers>(std::move(parameters.handlers))),
        server_socket_file_path_(std::move(parameters.server_socket_file_path)),
        client_socket_file_path_(std::move(parameters.client_socket_file_path)),
        options_(std::move(parameters.options)),
        client_send_entries_(std::make_shared<std::deque<not_null_shared_ptr_t<impl::send_entry>>>()),
        reconnect_timer_(*this) {
    dispatcher_client_constructor_exception_guard_.initialize(
        [&] {
          auto connect_failed_handler = [this](auto&& error_code) {
            enqueue_to_dispatcher([this, error_code] {
              notify<&handlers::connect_failed>(error_code);
            });

            client_impl_->async_close();

            start_reconnect_timer();
          };

          client_impl_ = std::make_unique<impl::client_impl>(
              weak_dispatcher_,
              client_send_entries_,
              impl::client_impl::handlers{
                  .warning_reported = [this](auto&& message) {
                    enqueue_to_dispatcher([this, message] {
                      notify<&handlers::warning_reported>(message);
                    });
                  },
                  .bind_failed = [connect_failed_handler](auto&& error_code) {
                    connect_failed_handler(error_code);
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
                      notify<&handlers::closed>();
                    });

                    start_reconnect_timer();
                  },
                  .next_heartbeat_deadline_exceeded = [this](auto&& sender_endpoint) {
                    enqueue_to_dispatcher([this, sender_endpoint] {
                      notify<&handlers::next_heartbeat_deadline_exceeded>(sender_endpoint);
                    });
                  },
                  .error_occurred = [this](auto&& error_code) {
                    enqueue_to_dispatcher([this, error_code] {
                      notify<&handlers::error_occurred>(error_code);
                    });
                  },
                  .connected = [this](auto&& peer_pid) {
                    enqueue_to_dispatcher([this, peer_pid] {
                      notify<&handlers::connected>(peer_pid);
                    });
                  },
                  .connect_failed = [connect_failed_handler](auto&& error_code) {
                    connect_failed_handler(error_code);
                  },
              });

          // The initial handlers remain installed across reconnects.
        });
  }

public:
  // Cancel queued notifications, finish running callbacks, and wait for the
  // I/O thread and socket cleanup before returning. Destroy before terminating
  // the dispatcher; defer destruction from this object's handlers.
  ~client() override {
    detach_from_dispatcher([this] {
      reconnect_timer_.stop();
      client_impl_.reset();
    });
  }

  void async_send(const std::vector<uint8_t>& v,
                  std::function<void()> processed = nullptr) {
    auto entry = std::make_shared<impl::send_entry>(impl::send_entry::type::user_data,
                                                    v,
                                                    nullptr,
                                                    processed);
    async_send(entry);
  }

  void async_send(const uint8_t* p,
                  size_t length,
                  std::function<void()> processed = nullptr) {
    auto entry = std::make_shared<impl::send_entry>(impl::send_entry::type::user_data,
                                                    p,
                                                    length,
                                                    nullptr,
                                                    processed);
    async_send(entry);
  }

private:
  // This method is executed in the dispatcher thread.
  void connect() {
    const auto path = options_.server_socket_file_path_resolver
                          ? options_.server_socket_file_path_resolver()
                          : server_socket_file_path_;
    client_impl_->async_connect(path,
                                client_socket_file_path_,
                                options_.buffer_size,
                                options_.server_check_interval,
                                options_.next_heartbeat_deadline,
                                options_.client_socket_check_interval);
  }

  // This method is executed in the dispatcher thread.
  void start_reconnect_timer() {
    if (options_.reconnect_interval) {
      enqueue_to_dispatcher(
          [this] {
            reconnect_timer_.start(
                [this] {
                  connect();
                },
                *options_.reconnect_interval);
          },
          when_now() + *options_.reconnect_interval);
    }
  }

  void async_send(not_null_shared_ptr_t<impl::send_entry> entry) {
    enqueue_to_dispatcher([this, entry] {
      client_impl_->async_send(entry);
    });
  }

  const std::filesystem::path server_socket_file_path_;
  const std::optional<std::filesystem::path> client_socket_file_path_;
  const client_options options_;

  not_null_shared_ptr_t<std::deque<not_null_shared_ptr_t<impl::send_entry>>> client_send_entries_;
  std::unique_ptr<impl::client_impl> client_impl_;

  // Construct after potentially throwing members; destruction requires detach.
  dispatcher::extra::timer reconnect_timer_;
};
} // namespace pqrs::local_datagram
