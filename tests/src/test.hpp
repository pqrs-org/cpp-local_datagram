#pragma once

#include <boost/ut.hpp>
#include <iostream>
#include <pqrs/local_datagram.hpp>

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
              std::optional<std::chrono::milliseconds> reconnect_interval) {
    auto wait = pqrs::make_thread_wait();

    unlink(test_constants::server_socket_file_path.c_str());

    server_ = std::make_unique<pqrs::local_datagram::server>(weak_dispatcher,
                                                             test_constants::server_socket_file_path,
                                                             test_constants::server_buffer_size);
    server_->set_server_check_interval(test_constants::server_check_interval);
    server_->set_reconnect_interval(reconnect_interval);

    (void)server_->warning_reported.connect([this](auto&& message) {
                                     warning_message_ = message;
                                   })
        .release();

    (void)server_->bound.connect([this, wait] {
                          std::cout << "server bound" << std::endl;

                          bound_ = true;

                          wait->notify();
                        })
        .release();

    (void)server_->bind_failed.connect([this, wait](auto&& error_code) {
                                std::cout << "server bind_failed" << std::endl;

                                bound_ = false;

                                wait->notify();
                              })
        .release();

    (void)server_->closed.connect([this] {
                           std::cout << "server closed" << std::endl;

                           closed_ = true;
                         })
        .release();

    (void)server_->received.connect([this](auto&& buffer, auto&& sender_endpoint) {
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
                               server_->async_send(*buffer, sender_endpoint);
                             }
                           })
        .release();

    (void)server_->next_heartbeat_deadline_exceeded.connect([this](auto&& sender_endpoint) {
                                                     next_heartbeat_deadline_exceeded_counts_[sender_endpoint->path()] += 1;
                                                   })
        .release();

    server_->async_start();

    wait->wait_notice();
  }

  ~test_server() {
    std::cout << "~test_server" << std::endl;

    server_ = nullptr;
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

    client_ = std::make_unique<pqrs::local_datagram::client>(weak_dispatcher,
                                                             test_constants::server_socket_file_path,
                                                             client_socket_file_path,
                                                             test_constants::server_buffer_size);
    client_->set_server_check_interval(test_constants::server_check_interval);
    client_->set_client_socket_check_interval(test_constants::client_socket_check_interval);
    client_->set_reconnect_interval(reconnect_interval);

    (void)client_->connected.connect([this, wait](auto&& peer_pid) {
                              connected_ = true;
                              wait->notify();
                            })
        .release();

    (void)client_->connect_failed.connect([this, wait](auto&& error_code) {
                                   connected_ = false;

                                   std::cout << error_code.message() << std::endl;

                                   wait->notify();
                                 })
        .release();

    (void)client_->closed.connect([this] {
                           closed_ = true;
                         })
        .release();

    (void)client_->received.connect([this](auto&& buffer, auto&& sender_endpoint) {
                             received_count_ += buffer->size();
                           })
        .release();

    client_->async_start();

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
