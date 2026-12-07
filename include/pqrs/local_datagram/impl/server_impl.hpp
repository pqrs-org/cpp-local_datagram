#pragma once

// (C) Copyright Takayama Fumihiko 2018.
// Distributed under the Boost Software License, Version 1.0.
// (See https://www.boost.org/LICENSE_1_0.txt)

// `pqrs::local_datagram::impl::server_impl` can be used safely in a multi-threaded environment.

#include "base_impl.hpp"
#include "client_impl.hpp"
#include <filesystem>
#include <pqrs/dispatcher.hpp>
#include <unistd.h>

namespace pqrs::local_datagram::impl {
class server_impl final : public base_impl {
private:
  // Keep the guard first so member initialization failures also detach.
  pqrs::dispatcher::extra::dispatcher_client_constructor_exception_guard dispatcher_client_constructor_exception_guard_{*this};

public:
  // Methods

  server_impl(const server_impl&) = delete;

  server_impl(std::weak_ptr<dispatcher::dispatcher> weak_dispatcher,
              not_null_shared_ptr_t<std::deque<not_null_shared_ptr_t<send_entry>>> send_entries)
      : base_impl(weak_dispatcher,
                  base_impl::mode::server,
                  send_entries),
        server_check_client_send_entries_(std::make_shared<std::deque<not_null_shared_ptr_t<impl::send_entry>>>()),
        server_check_timer_(*this) {
    dispatcher_client_constructor_exception_guard_.initialize();
  }

  ~server_impl() override {
    async_close();

    terminate_base_impl();
  }

  void async_bind(const std::filesystem::path& server_socket_file_path,
                  size_t buffer_size,
                  std::optional<std::chrono::milliseconds> server_check_interval) {
    async_close();

    asio::post(io_ctx_, [this, server_socket_file_path, buffer_size, server_check_interval] {
      socket_ready_ = false;

      // Remove existing file before `bind`.

      {
        std::error_code error_code;
        std::filesystem::remove(server_socket_file_path, error_code);
      }

      // Open

      socket_ = std::make_unique<asio::local::datagram_protocol::socket>(io_ctx_);

      {
        asio::error_code error_code;
        socket_->open(asio::local::datagram_protocol::socket::protocol_type(),
                      error_code);
        if (error_code) {
          enqueue_to_dispatcher([this, error_code] {
            bind_failed(error_code);
          });
          return;
        }
      }

      set_socket_options(buffer_size);

      // Bind

      {
        asio::error_code error_code;
        socket_->bind(asio::local::datagram_protocol::endpoint(server_socket_file_path),
                      error_code);

        if (error_code) {
          enqueue_to_dispatcher([this, error_code] {
            bind_failed(error_code);
          });
          return;
        }

        bound_path_ = server_socket_file_path;
      }

      // Signal

      socket_ready_ = true;
      ++next_heartbeat_deadline_timers_generation_;

      start_server_check(server_socket_file_path,
                         server_check_interval);

      enqueue_to_dispatcher([this] {
        bound();
      });

      start_actors();
    });
  }

private:
  // This method is executed in `io_ctx_thread_`.
  void start_server_check(const std::filesystem::path& server_socket_file_path,
                          std::optional<std::chrono::milliseconds> server_check_interval) {
    if (server_check_interval) {
      server_check_timer_.start(
          [this, server_socket_file_path] {
            asio::post(io_ctx_, [this, server_socket_file_path] {
              check_server(server_socket_file_path);
            });
          },
          *server_check_interval);
    }
  }

  // This method is executed in `io_ctx_thread_`.
  void stop_server_check() {
    server_check_timer_.stop();
    server_check_client_impl_ = nullptr;
  }

  // This method is executed in `io_ctx_thread_`.
  void check_server(const std::filesystem::path& server_socket_file_path) {
    if (!socket_ ||
        !socket_ready_) {
      stop_server_check();
      return;
    }

    if (!server_check_client_impl_) {
      server_check_client_impl_ = std::make_unique<client_impl>(
          weak_dispatcher_,
          server_check_client_send_entries_);

      // The check client owns these subscriptions until it is reset on the I/O thread.
      (void)server_check_client_impl_->connected.connect([this](auto&& peer_pid) {
                                                  asio::post(io_ctx_, [this] {
                                                    server_check_client_impl_ = nullptr;
                                                  });
                                                })
          .release();

      (void)server_check_client_impl_->connect_failed.connect([this](auto&& error_code) {
                                                       async_close();
                                                     })
          .release();

      size_t buffer_size = 32;
      server_check_client_impl_->async_connect(server_socket_file_path,
                                               std::nullopt, // client_socket_file_path
                                               buffer_size,
                                               std::nullopt, // server_check_interval
                                               std::nullopt, // next_heartbeat_deadline
                                               std::nullopt  // client_socket_check_interval
      );
    }
  }

  std::unique_ptr<client_impl> server_check_client_impl_;
  not_null_shared_ptr_t<std::deque<not_null_shared_ptr_t<send_entry>>> server_check_client_send_entries_;

  // Construct after potentially throwing members; destruction requires detach.
  dispatcher::extra::timer server_check_timer_;
};
} // namespace pqrs::local_datagram::impl
