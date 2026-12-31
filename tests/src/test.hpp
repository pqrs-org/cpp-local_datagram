#pragma once

#include <boost/ut.hpp>
#include <future>
#include <iostream>
#include <pqrs/local_datagram.hpp>
#include <pqrs/thread_wait.hpp>
#include <stdexcept>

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

namespace test_constants {
const std::filesystem::path server_socket_file_path("tmp/server.sock");
const std::filesystem::path client_socket_file_path("tmp/client.sock");
const std::filesystem::path client_socket2_file_path("tmp/client2.sock");
const size_t server_buffer_size(32 * 1024);
const std::chrono::milliseconds server_check_interval(100);
const std::chrono::milliseconds client_socket_check_interval(100);
} // namespace test_constants

class test_server final {
public:
  test_server(std::weak_ptr<pqrs::dispatcher::dispatcher> weak_dispatcher,
              std::optional<std::chrono::milliseconds> reconnect_interval)
      : weak_dispatcher_(weak_dispatcher) {
    auto wait = pqrs::make_thread_wait();

    unlink(test_constants::server_socket_file_path.c_str());

    run_on_dispatcher(weak_dispatcher, [&] {
      auto created_server = pqrs::local_datagram::server::make({
          .dispatcher = weak_dispatcher,
          .server_socket_file_path = test_constants::server_socket_file_path,
          .options = {
              .buffer_size = test_constants::server_buffer_size,
              .server_check_interval = test_constants::server_check_interval,
              .reconnect_interval = reconnect_interval,
          },
          .handlers = {
              .warning_reported = [this](auto&& message) {
                warning_message_ = message;
              },
              .bound = [this, wait] {
                std::cout << "server bound" << std::endl;

                bound_ = true;

                wait->notify();
              },
              .bind_failed = [this, wait](auto&& error_code) {
                std::cout << "server bind_failed" << std::endl;

                bound_ = false;

                wait->notify();
              },
              .closed = [this] {
                std::cout << "server closed" << std::endl;

                closed_ = true;
              },
              .received = [this](auto&& buffer,
                                 auto&& sender_endpoint) {
                using namespace boost::ut;

                std::cout << "server received size:" << buffer->size() << std::endl;

                received_count_ += buffer->size();

                if (buffer->size() == 32) {
                  expect((*buffer)[0] == 10);
                  expect((*buffer)[1] == 20);
                  expect((*buffer)[2] == 30);
                }

                // echo
                if (pqrs::local_datagram::non_empty_filesystem_endpoint_path(*sender_endpoint)) {
                  server_->async_send(*buffer,
                                      sender_endpoint);
                }
              },
              .next_heartbeat_deadline_exceeded = [this](auto&& sender_endpoint) {
                next_heartbeat_deadline_exceeded_counts_[sender_endpoint->path()] += 1;
              },
          },
      });
      server_ = std::move(created_server).value();
    });

    wait->wait_notice();
  }

  ~test_server() {
    std::cout << "~test_server" << std::endl;

    run_on_dispatcher(weak_dispatcher_, [&] {
      server_.reset();
    });
  }

  [[nodiscard]] const std::string& get_warning_message() const {
    return warning_message_;
  }

  [[nodiscard]] std::optional<bool> get_bound() const {
    return bound_;
  }

  [[nodiscard]] bool get_closed() const {
    return closed_;
  }

  [[nodiscard]] size_t get_received_count() const {
    return received_count_;
  }

  [[nodiscard]] const std::unordered_map<std::string, int>& get_next_heartbeat_deadline_exceeded_counts() const {
    return next_heartbeat_deadline_exceeded_counts_;
  }

private:
  std::weak_ptr<pqrs::dispatcher::dispatcher> weak_dispatcher_;
  std::optional<bool> bound_;
  bool closed_{false};
  size_t received_count_{0};
  std::unique_ptr<pqrs::local_datagram::server> server_;

  std::unordered_map<std::string, int> next_heartbeat_deadline_exceeded_counts_;
  std::string warning_message_;
};

class test_client final {
public:
  test_client(std::weak_ptr<pqrs::dispatcher::dispatcher> weak_dispatcher,
              std::optional<std::chrono::milliseconds> reconnect_interval,
              bool bidirectional) {
    auto wait = pqrs::make_thread_wait();

    std::optional<std::filesystem::path> client_socket_file_path;
    if (bidirectional) {
      client_socket_file_path = test_constants::client_socket_file_path;
      unlink(client_socket_file_path->c_str());
    }

    run_on_dispatcher(weak_dispatcher, [&] {
      auto created_client = pqrs::local_datagram::client::make({
          .dispatcher = weak_dispatcher,
          .server_socket_file_path = test_constants::server_socket_file_path,
          .client_socket_file_path = client_socket_file_path,
          .options = {
              .buffer_size = test_constants::server_buffer_size,
              .server_check_interval = test_constants::server_check_interval,
              .client_socket_check_interval = test_constants::client_socket_check_interval,
              .reconnect_interval = reconnect_interval,
          },
          .handlers = {
              .connected = [this, wait](auto&& peer_pid) {
                connected_ = true;
                wait->notify();
              },
              .connect_failed = [this, wait](auto&& error_code) {
                connected_ = false;

                std::cout << error_code.message() << std::endl;

                wait->notify();
              },
              .closed = [this] {
                closed_ = true;
              },
              .received = [this](auto&& buffer,
                                 auto&& sender_endpoint) {
                received_count_ += buffer->size();
              },
          },
      });
      client_ = std::move(created_client).value();
    });

    wait->wait_notice();
  }

  ~test_client() {
    std::cout << "~test_client" << std::endl;

    client_ = nullptr;
  }

  [[nodiscard]] std::optional<bool> get_connected() const {
    return connected_;
  }

  [[nodiscard]] bool get_closed() const {
    return closed_;
  }

  void set_closed(bool value) {
    closed_ = value;
  }

  [[nodiscard]] size_t get_received_count() const {
    return received_count_;
  }

  void async_send() {
    std::vector<uint8_t> client_buffer(32);
    client_buffer[0] = 10;
    client_buffer[1] = 20;
    client_buffer[2] = 30;
    if (client_) {
      client_->async_send(client_buffer);
    }
  }

private:
  std::optional<bool> connected_;
  bool closed_{false};
  size_t received_count_{0};
  std::unique_ptr<pqrs::local_datagram::client> client_;
};
