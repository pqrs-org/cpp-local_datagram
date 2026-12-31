#pragma once

// (C) Copyright Takayama Fumihiko 2025.
// Distributed under the Boost Software License, Version 1.0.
// (See https://www.boost.org/LICENSE_1_0.txt)

#include "../client.hpp"
#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <pqrs/gsl.hpp>
#include <thread>
#include <unordered_map>
#include <utility>

namespace pqrs::local_datagram::extra {

// Designed to manage peer clients on the server and send responses.
class peer_manager final : public dispatcher::dispatcher_client {
private:
  // Keep the guard first so member initialization failures also detach.
  pqrs::dispatcher::dispatcher_client_constructor_exception_guard dispatcher_client_constructor_exception_guard_{*this};

public:
  //
  // One handler group, installed before any asynchronous work. Handlers
  // run on the dispatcher and must not throw. Defer destruction until they return.
  struct handlers final {
    std::function<void(const std::filesystem::path& peer_socket_file_path,
                       const std::string&)>
        warning;
    std::function<void(const std::filesystem::path& peer_socket_file_path,
                       const asio::error_code&)>
        error;
    std::function<void(const std::filesystem::path& peer_socket_file_path,
                       size_t remaining_verified_peer_count)>
        peer_closed;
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

private:
  //
  // entry
  //

  class entry final {
  public:
    entry() = default;

    template <typename MakeHandlers>
    [[nodiscard]] static std::shared_ptr<entry> make(
        std::weak_ptr<dispatcher::dispatcher> dispatcher,
        const std::filesystem::path& path, size_t buffer_size,
        MakeHandlers&& make_handlers) {
      auto result = std::make_shared<entry>();
      auto created = client::make({
          .dispatcher = dispatcher,
          .server_socket_file_path = path,
          .options = {.buffer_size = buffer_size,
                      .server_check_interval = std::chrono::milliseconds(1000)},
          .handlers = std::forward<MakeHandlers>(make_handlers)(std::weak_ptr<entry>(result)),
      });
      if (!created) {
        return nullptr;
      }
      result->client_ = std::move(*created);
      return result;
    }

    // Detach callbacks before destroying the queue and connection flags.
    ~entry() { client_.reset(); }

    void set_connected(bool value) {
      connected_ = value;
    }

    [[nodiscard]] bool get_verified() const {
      return verified_;
    }

    void set_verified(bool value) {
      verified_ = value;
    }

    void async_send(const std::vector<uint8_t>& v) {
      flush();

      if (connected_ && verified_) {
        client_->async_send(v);
      } else {
        // Since we cannot verify before the connection is established,
        // enqueue pre-connection items and evaluate them after connected.
        queue_.emplace_back(v);
      }
    }

    void flush() {
      if (!connected_) {
        return;
      }

      if (verified_) {
        for (const auto& v : queue_) {
          client_->async_send(v);
        }
      }

      queue_.clear();
    }

  private:
    std::unique_ptr<client> client_;
    bool connected_{false};
    bool verified_{false};
    std::vector<std::vector<uint8_t>> queue_;
  };

public:
  peer_manager(const peer_manager&) = delete;

  peer_manager(
      std::weak_ptr<dispatcher::dispatcher> weak_dispatcher,
      size_t buffer_size,
      std::function<bool(std::optional<pid_t> peer_pid,
                         const std::filesystem::path& peer_socket_file_path)>
          verify_peer = [](auto&&,
                           auto&&) {
            return true;
          },
      handlers callbacks = {})
      : dispatcher_client(weak_dispatcher),
        callbacks_(std::make_shared<const handlers>(std::move(callbacks))),
        buffer_size_(buffer_size),
        verify_peer_(std::move(verify_peer)) {
    dispatcher_client_constructor_exception_guard_.initialize();
  }

  ~peer_manager() override {
    detach_from_dispatcher([this] {
      entries_.clear();
    });
  }

  void async_send(const std::filesystem::path& peer_socket_file_path,
                  const std::vector<uint8_t>& v) {
    enqueue_to_dispatcher([this, peer_socket_file_path, v] {
      auto it = entries_.find(peer_socket_file_path);
      if (it == entries_.end()) {
        auto value = entry::make(weak_dispatcher_,
                                 peer_socket_file_path,
                                 buffer_size_,
                                 [this, peer_socket_file_path](std::weak_ptr<entry> weak_entry) {
                                   return client::handlers{
                                       .warning_reported = [this, peer_socket_file_path](auto&& message) {
                                         enqueue_to_dispatcher([this, peer_socket_file_path, message] {
                                           notify<&handlers::warning>(peer_socket_file_path,
                                                                      message);
                                         });
                                       },
                                       .connected = [this, peer_socket_file_path, weak_entry](auto&& peer_pid) {
                                         if (auto e = weak_entry.lock()) {
                                           e->set_connected(true);
                                           e->set_verified(verify_peer_(peer_pid,
                                                                        peer_socket_file_path));
                                           e->flush();
                                         }
                                       },
                                       .connect_failed = [this, peer_socket_file_path, weak_entry](auto&& error_code) {
                                         enqueue_to_dispatcher([this, peer_socket_file_path, weak_entry, error_code] {
                                           if (auto e = weak_entry.lock()) {
                                             if (auto it = entries_.find(peer_socket_file_path);
                                                 it != entries_.end() && it->second.get() == e) {
                                               entries_.erase(it);
                                               erase_shared_secret(peer_socket_file_path);
                                               notify<&handlers::error>(peer_socket_file_path,
                                                                        error_code);
                                             }
                                           }
                                         });
                                       },
                                       .closed = [this, peer_socket_file_path, weak_entry] {
                                         enqueue_to_dispatcher([this, peer_socket_file_path, weak_entry] {
                                           if (auto e = weak_entry.lock()) {
                                             if (auto it = entries_.find(peer_socket_file_path);
                                                 it != entries_.end() && it->second.get() == e) {
                                               entries_.erase(it);
                                               erase_shared_secret(peer_socket_file_path);
                                               auto remaining_verified_peer_count = std::ranges::count_if(entries_, [](const auto& pair) {
                                                 return pair.second->get_verified();
                                               });
                                               notify<&handlers::peer_closed>(peer_socket_file_path,
                                                                              remaining_verified_peer_count);
                                             }
                                           }
                                         });
                                       },
                                       .error_occurred = [this, peer_socket_file_path](auto&& error_code) {
                                         enqueue_to_dispatcher([this, peer_socket_file_path, error_code] {
                                           notify<&handlers::error>(peer_socket_file_path,
                                                                    error_code);
                                         });
                                       },
                                   };
                                 });
        if (!value) {
          notify<&handlers::error>(peer_socket_file_path,
                                   asio::error::operation_aborted);
          return;
        }
        it = entries_.emplace(peer_socket_file_path,
                              std::move(value))
                 .first;
      }

      it->second->async_send(v);
    });
  }

  void insert_shared_secret(const std::filesystem::path& peer_socket_file_path,
                            const std::vector<uint8_t>& shared_secret) {
    std::lock_guard<std::mutex> lock(shared_secrets_mutex_);

    shared_secrets_[peer_socket_file_path] = shared_secret;
  }

  [[nodiscard]] bool verify_shared_secret(const std::filesystem::path& peer_socket_file_path,
                                          const std::vector<uint8_t>& shared_secret) const {
    std::lock_guard<std::mutex> lock(shared_secrets_mutex_);

    if (auto it = shared_secrets_.find(peer_socket_file_path);
        it == std::end(shared_secrets_)) {
      return false;
    } else {
      return constant_time_equal(it->second,
                                 shared_secret);
    }
  }

  [[nodiscard]] std::optional<std::vector<uint8_t>> find_shared_secret(const std::filesystem::path& peer_socket_file_path) const {
    std::lock_guard<std::mutex> lock(shared_secrets_mutex_);

    if (auto it = shared_secrets_.find(peer_socket_file_path);
        it == std::end(shared_secrets_)) {
      return std::nullopt;
    } else {
      return it->second;
    }
  }

private:
  [[nodiscard]] bool constant_time_equal(const std::vector<uint8_t>& a,
                                         const std::vector<uint8_t>& b) const {
    if (a.size() != b.size()) {
      return false;
    }

    uint8_t diff = 0;
    for (size_t i = 0; i < a.size(); ++i) {
      diff |= static_cast<uint8_t>(a[i] ^ b[i]);
    }

    return diff == 0;
  }

  void erase_shared_secret(const std::filesystem::path& peer_socket_file_path) {
    std::lock_guard<std::mutex> lock(shared_secrets_mutex_);

    shared_secrets_.erase(peer_socket_file_path);
  }

  size_t buffer_size_;
  std::function<bool(std::optional<pid_t> peer_pid,
                     const std::filesystem::path& peer_socket_file_path)>
      verify_peer_;

  std::unordered_map<std::filesystem::path, not_null_shared_ptr_t<entry>> entries_;

  // Optional: Use this to store shared secrets.
  std::unordered_map<std::filesystem::path, std::vector<uint8_t>> shared_secrets_;
  mutable std::mutex shared_secrets_mutex_;
};

} // namespace pqrs::local_datagram::extra
