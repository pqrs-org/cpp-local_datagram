#include "dispatcher_context.hpp"
#include "extra_peer_manager_example.hpp"
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <pqrs/local_datagram.hpp>
#include <pthread.h>

namespace {
void output_received_data(pqrs::not_null_shared_ptr_t<std::vector<uint8_t>> buffer) {
  if (!buffer->empty()) {
    std::cout << "buffer: `";
    int count = 0;
    for (const auto& c : *buffer) {
      std::cout << c;
      ++count;
      if (count > 40) {
        std::cout << "... (" << buffer->size() << "bytes)";
        break;
      }
    }
    std::cout << "`";
    std::cout << std::endl;
  }
}
} // namespace

int main() {
  // Worker threads inherit this mask. Handle SIGINT on the main thread so
  // shutdown can safely wait for callbacks and release the sockets.
  sigset_t signals;
  sigemptyset(&signals);
  sigaddset(&signals,
            SIGINT);
  if (const auto error = pthread_sigmask(SIG_BLOCK,
                                         &signals,
                                         nullptr);
      error != 0) {
    std::cerr << "pthread_sigmask failed: " << std::strerror(error) << std::endl;
    return EXIT_FAILURE;
  }

  auto time_source = std::make_shared<pqrs::dispatcher::hardware_time_source>();
  auto dispatcher = std::make_shared<pqrs::dispatcher::dispatcher>(time_source);

  std::filesystem::path server_socket_file_path("tmp/server.sock");
  std::filesystem::path client_socket_file_path("tmp/client.sock");

  // server
  size_t server_buffer_size = 32 * 1024;
  std::unique_ptr<pqrs::local_datagram::server> server;
  example::run_on_dispatcher(dispatcher, [&] {
    auto created_server = pqrs::local_datagram::server::make({
        .dispatcher = dispatcher,
        .server_socket_file_path = server_socket_file_path,
        .options = {
            .buffer_size = server_buffer_size,
            .server_check_interval = std::chrono::milliseconds(3000),
            .reconnect_interval = std::chrono::milliseconds(1000),
        },
        .handlers = {
            .bound = [] {
              std::cout << "server bound" << std::endl;
            },
            .bind_failed = [](auto&& error_code) {
              std::cout << "server bind_failed:" << error_code.message() << std::endl;
            },
            .closed = [] {
              std::cout << "server closed" << std::endl;
            },
            .received = [&server](auto&& buffer,
                                  auto&& sender_endpoint) {
              std::cout << "server received size:" << buffer->size() << std::endl;
              output_received_data(buffer);

              if (pqrs::local_datagram::non_empty_filesystem_endpoint_path(*sender_endpoint)) {
                server->async_send(*buffer,
                                   sender_endpoint);
              }
            },
            .next_heartbeat_deadline_exceeded = [](auto&& sender_endpoint) {
              std::cout << "server next_heartbeat_deadline_exceeded " << *sender_endpoint << std::endl;
            },
        },
    });
    server = std::move(created_server).value();
  });

  // client

  size_t client_buffer_size = 64 * 1024;
  std::unique_ptr<pqrs::local_datagram::client> client;
  example::run_on_dispatcher(dispatcher, [&] {
    auto created_client = pqrs::local_datagram::client::make({
        .dispatcher = dispatcher,
        .server_socket_file_path = server_socket_file_path,
        .client_socket_file_path = client_socket_file_path,
        .options = {
            .buffer_size = client_buffer_size,
            .server_check_interval = std::chrono::milliseconds(3000),
            .next_heartbeat_deadline = std::chrono::milliseconds(10000),
            .reconnect_interval = std::chrono::milliseconds(1000),
        },
        .handlers = {
            .connected = [&client](auto&& peer_pid) {
              std::cout << "client connected" << std::endl;
              std::cout << "peer_pid: " << peer_pid.value_or(-1) << std::endl;

              std::string s = "Type control-c to quit.";
              std::vector<uint8_t> buffer(std::begin(s),
                                          std::end(s));
              client->async_send(buffer);
            },
            .connect_failed = [](auto&& error_code) {
              std::cout << "client connect_failed:" << error_code.message() << std::endl;
            },
            .closed = [] {
              std::cout << "client closed" << std::endl;
            },
            .error_occurred = [](auto&& error_code) {
              std::cout << "client error_occurred:" << error_code.message() << std::endl;
            },
            .received = [](auto&& buffer,
                           auto&& sender_endpoint) {
              std::cout << "client received size:" << buffer->size() << std::endl;
              output_received_data(buffer);
            },
        },
    });
    client = std::move(created_client).value();
  });

  {
    std::vector<uint8_t> buffer;
    buffer.push_back('1');
    client->async_send(buffer, [] {
      std::cout << "processed `1`" << std::endl;
    });
  }
  {
    std::vector<uint8_t> buffer;
    buffer.push_back('1');
    buffer.push_back('2');
    client->async_send(buffer);
  }
  {
    std::vector<uint8_t> buffer(30 * 1024,
                                '3');
    client->async_send(buffer);
  }
  {
    // This message is failed since client_buffer_size > server_buffer_size.
    std::vector<uint8_t> buffer(client_buffer_size,
                                '4');
    client->async_send(buffer, [] {
      std::cout << "processed `4`" << std::endl;
    });
  }

  // ============================================================

  int received_signal = 0;
  const auto wait_error = sigwait(&signals,
                                  &received_signal);
  if (wait_error != 0) {
    std::cerr << "sigwait failed: " << std::strerror(wait_error) << std::endl;
  }

  // ============================================================

  example::run_on_dispatcher(dispatcher, [&] {
    client.reset();
    server.reset();
  });

  extra_peer_manager_example::run(dispatcher);

  dispatcher->terminate();
  dispatcher = nullptr;

  std::cout << "finished" << std::endl;

  return wait_error == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
