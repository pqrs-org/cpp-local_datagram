#include "test.hpp"
#include <boost/ut.hpp>

void run_next_heartbeat_deadline_test() {
  using namespace boost::ut;
  using namespace boost::ut::literals;
  using namespace std::string_literals;

  "next_heartbeat_deadline (server)"_test = [] {
    auto time_source = std::make_shared<pqrs::dispatcher::hardware_time_source>();
    auto dispatcher = std::make_shared<pqrs::dispatcher::dispatcher>(time_source);

    // No next_heartbeat_deadline
    {
      auto server = std::make_unique<test_server>(dispatcher,
                                                  std::nullopt);

      std::unique_ptr<pqrs::local_datagram::client> client1;
      auto created_client1 = pqrs::local_datagram::client::make({
          .dispatcher = dispatcher,
          .server_socket_file_path = test_constants::server_socket_file_path,
          .client_socket_file_path = test_constants::client_socket_file_path,
          .options = {
              .buffer_size = test_constants::server_buffer_size,
              .server_check_interval = std::chrono::milliseconds(500),
          },
      });
      client1 = std::move(created_client1).value();

      std::this_thread::sleep_for(std::chrono::milliseconds(1000));

      expect(server->get_warning_message() == ""s);

      auto counts = server->get_next_heartbeat_deadline_exceeded_counts();
      expect(counts.size() == 0_i);
    }

    // Enough next_heartbeat_deadline
    {
      auto server = std::make_unique<test_server>(dispatcher,
                                                  std::nullopt);

      std::unique_ptr<pqrs::local_datagram::client> client1;
      auto created_client1 = pqrs::local_datagram::client::make({
          .dispatcher = dispatcher,
          .server_socket_file_path = test_constants::server_socket_file_path,
          .client_socket_file_path = test_constants::client_socket_file_path,
          .options = {
              .buffer_size = test_constants::server_buffer_size,
              .server_check_interval = std::chrono::milliseconds(500),
              .next_heartbeat_deadline = std::chrono::milliseconds(1500),
          },
      });
      client1 = std::move(created_client1).value();

      std::this_thread::sleep_for(std::chrono::milliseconds(1000));

      expect(server->get_warning_message() == ""s);

      auto counts = server->get_next_heartbeat_deadline_exceeded_counts();
      expect(counts.size() == 0_i);
    }

    // Small next_heartbeat_deadline
    {
      auto server = std::make_unique<test_server>(dispatcher,
                                                  std::nullopt);

      std::unique_ptr<pqrs::local_datagram::client> client1;
      auto created_client1 = pqrs::local_datagram::client::make({
          .dispatcher = dispatcher,
          .server_socket_file_path = test_constants::server_socket_file_path,
          .client_socket_file_path = test_constants::client_socket_file_path,
          .options = {
              .buffer_size = test_constants::server_buffer_size,
              .server_check_interval = std::chrono::milliseconds(500),
              .next_heartbeat_deadline = std::chrono::milliseconds(1500),
          },
      });
      client1 = std::move(created_client1).value();

      std::unique_ptr<pqrs::local_datagram::client> client2;
      auto created_client2 = pqrs::local_datagram::client::make({
          .dispatcher = dispatcher,
          .server_socket_file_path = test_constants::server_socket_file_path,
          .client_socket_file_path = test_constants::client_socket2_file_path,
          .options = {
              .buffer_size = test_constants::server_buffer_size,
              .server_check_interval = std::chrono::milliseconds(800),
              .next_heartbeat_deadline = std::chrono::milliseconds(300),
          },
      });
      client2 = std::move(created_client2).value();

      std::this_thread::sleep_for(std::chrono::milliseconds(1000));

      expect(server->get_warning_message() == ""s);

      auto counts = server->get_next_heartbeat_deadline_exceeded_counts();
      expect(counts.size() == 1_i);
      expect(counts[test_constants::client_socket_file_path] == 0_i);
      expect(counts[test_constants::client_socket2_file_path] == 1_i);
    }

    dispatcher->terminate();
    dispatcher = nullptr;
  };

  "next_heartbeat_deadline (client)"_test = [] {
    auto time_source = std::make_shared<pqrs::dispatcher::hardware_time_source>();
    auto dispatcher = std::make_shared<pqrs::dispatcher::dispatcher>(time_source);

    {
      std::unique_ptr<pqrs::local_datagram::client> client_in_server;
      std::unique_ptr<pqrs::local_datagram::server> server;
      auto created_server = pqrs::local_datagram::server::make({
          .dispatcher = dispatcher,
          .server_socket_file_path = test_constants::server_socket_file_path,
          .options = {
              .buffer_size = test_constants::server_buffer_size,
          },
          .handlers = {
              .received = [&client_in_server, &dispatcher](auto&& buffer,
                                                           auto&& sender_endpoint) {
                if (pqrs::local_datagram::non_empty_filesystem_endpoint_path(*sender_endpoint)) {
                  client_in_server = pqrs::local_datagram::client::make({
                                                                            .dispatcher = dispatcher,
                                                                            .server_socket_file_path = sender_endpoint->path(),
                                                                            .client_socket_file_path = test_constants::client_socket2_file_path,
                                                                            .options = {
                                                                                .buffer_size = test_constants::server_buffer_size,
                                                                                .server_check_interval = std::chrono::milliseconds(500),
                                                                                .next_heartbeat_deadline = std::chrono::milliseconds(100),
                                                                            },
                                                                        })
                                         .value();
                }
              },
          },
      });
      server = std::move(created_server).value();

      // Wait for a while until server is prepared
      std::this_thread::sleep_for(std::chrono::milliseconds(500));

      int next_heartbeat_deadline_exceeded_count = 0;
      std::unique_ptr<pqrs::local_datagram::client> client;
      run_on_dispatcher(dispatcher, [&] {
        auto created_client = pqrs::local_datagram::client::make({
            .dispatcher = dispatcher,
            .server_socket_file_path = test_constants::server_socket_file_path,
            .client_socket_file_path = test_constants::client_socket_file_path,
            .options = {
                .buffer_size = test_constants::server_buffer_size,
                .server_check_interval = std::chrono::milliseconds(500),
            },
            .handlers = {
                .connected = [&client](auto&& peer_pid) {
                  std::vector<uint8_t> client_buffer(32);
                  client_buffer[0] = 'c';
                  client_buffer[1] = 'o';
                  client_buffer[2] = 'n';
                  client_buffer[3] = 'n';
                  client_buffer[3] = '\0';
                  client->async_send(client_buffer);
                },
                .connect_failed = [](auto&& error_code) {
                  std::cout << error_code.message() << std::endl;
                },
                .next_heartbeat_deadline_exceeded = [&next_heartbeat_deadline_exceeded_count](auto&& sender_endpoint) {
                  if (sender_endpoint->path() == test_constants::client_socket2_file_path) {
                    ++next_heartbeat_deadline_exceeded_count;
                  }
                },
            },
        });
        client = std::move(created_client).value();
      });

      std::this_thread::sleep_for(std::chrono::milliseconds(1000));

      expect(next_heartbeat_deadline_exceeded_count > 0_i);
      run_on_dispatcher(dispatcher, [&] {
        client.reset();
        server.reset();
        client_in_server.reset();
      });
    }

    dispatcher->terminate();
    dispatcher = nullptr;
  };

  "next_heartbeat_deadline (no sender_endpoint)"_test = [] {
    auto time_source = std::make_shared<pqrs::dispatcher::hardware_time_source>();
    auto dispatcher = std::make_shared<pqrs::dispatcher::dispatcher>(time_source);

    // No next_heartbeat_deadline
    {
      auto server = std::make_unique<test_server>(dispatcher,
                                                  std::nullopt);

      std::unique_ptr<pqrs::local_datagram::client> client1;
      auto created_client1 = pqrs::local_datagram::client::make({
          .dispatcher = dispatcher,
          .server_socket_file_path = test_constants::server_socket_file_path,
          .client_socket_file_path = std::nullopt,
          .options = {
              .buffer_size = test_constants::server_buffer_size,
              .server_check_interval = std::chrono::milliseconds(500),
              .next_heartbeat_deadline = std::chrono::milliseconds(100),
          },
      });
      client1 = std::move(created_client1).value();

      std::this_thread::sleep_for(std::chrono::milliseconds(1000));

      expect(server->get_warning_message() == "sender endpoint is required when next_heartbeat_deadline is specified"s);
    }

    dispatcher->terminate();
    dispatcher = nullptr;
  };
}
