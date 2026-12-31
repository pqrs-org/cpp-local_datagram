#include "test.hpp"
#include <boost/ut.hpp>
#include <pqrs/thread_wait.hpp>

void run_extra_peer_manager_test() {
  using namespace boost::ut;
  using namespace boost::ut::literals;

  "peer_manager_test"_test = [] {
    auto time_source = std::make_shared<pqrs::dispatcher::hardware_time_source>();
    auto dispatcher = std::make_shared<pqrs::dispatcher::dispatcher>(time_source);

    size_t expected_remaining_verified_peer_count = 0;
    std::shared_ptr<pqrs::local_datagram::extra::peer_manager> peer_manager = std::make_shared<pqrs::local_datagram::extra::peer_manager>(
        dispatcher,
        test_constants::server_buffer_size, [](auto&& peer_pid,
                                               auto&& peer_socket_file_path) {
          expect(test_constants::client_socket_file_path == peer_socket_file_path);

          // verified
          return true;
        },
        pqrs::local_datagram::extra::peer_manager::handlers{
            .peer_closed = [&expected_remaining_verified_peer_count](auto&& peer_socket_file_path,
                                                                     auto&& remaining_verified_peer_count) {
              expect(expected_remaining_verified_peer_count == remaining_verified_peer_count);
            },
        });

    expect(!peer_manager->find_shared_secret(test_constants::client_socket_file_path));

    const auto shared_secret = std::vector<uint8_t>({1,
                                                     2,
                                                     3,
                                                     4});
    peer_manager->insert_shared_secret(test_constants::client_socket_file_path,
                                       shared_secret);
    expect(peer_manager->verify_shared_secret(test_constants::client_socket_file_path,
                                              shared_secret));

    {
      auto found_shared_secret = peer_manager->find_shared_secret(test_constants::client_socket_file_path);
      expect(static_cast<bool>(found_shared_secret));
      expect(shared_secret == *found_shared_secret);
    }

    //
    // Create server
    //

    auto wait = pqrs::make_thread_wait();
    std::unique_ptr<pqrs::local_datagram::server> server;
    auto created_server = pqrs::local_datagram::server::make({
        .dispatcher = dispatcher,
        .server_socket_file_path = test_constants::server_socket_file_path,
        .options = {
            .buffer_size = test_constants::server_buffer_size,
        },
        .handlers = {
            .bound = [wait] {
              wait->notify();
            },
            .received = [peer_manager](auto&& buffer,
                                       auto&& sender_endpoint) {
              peer_manager->async_send(sender_endpoint->path(),
                                       {42});
            },
        },
    });
    server = std::move(created_server).value();

    {

      wait->wait_notice();
    }

    //
    // Create client
    //

    {
      auto connected_wait = pqrs::make_thread_wait();
      int received_count = 0;
      auto received_wait = pqrs::make_thread_wait();
      std::unique_ptr<pqrs::local_datagram::client> client;
      auto created_client = pqrs::local_datagram::client::make({
          .dispatcher = dispatcher,
          .server_socket_file_path = test_constants::server_socket_file_path,
          .client_socket_file_path = test_constants::client_socket_file_path,
          .options = {
              .buffer_size = test_constants::server_buffer_size,
          },
          .handlers = {
              .connected = [connected_wait](auto&& peer_pid) {
                connected_wait->notify();
              },
              .received = [received_wait, &received_count](auto&& buffer,
                                                           auto&& sender_endpoint) {
                expect(1 == buffer->size());
                expect(42 == (*buffer)[0]);

                ++received_count;
                if (received_count == 2) {
                  received_wait->notify();
                }
              },
          },
      });
      client = std::move(created_client).value();

      connected_wait->wait_notice();

      client->async_send(std::vector<uint8_t>({0}));
      client->async_send(std::vector<uint8_t>({0}));

      received_wait->wait_notice();
    }

    // Wait peer_closed
    std::this_thread::sleep_for(std::chrono::milliseconds(5000));

    server = nullptr;
    peer_manager = nullptr;

    dispatcher->terminate();
    dispatcher = nullptr;
  };
}
