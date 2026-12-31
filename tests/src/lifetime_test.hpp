#pragma once

#include "test.hpp"
#include <atomic>
#include <future>

template <typename T>
concept has_async_start = requires(T& object) { object.async_start(); };
template <typename T>
concept has_async_stop = requires(T& object) { object.async_stop(); };
static_assert(!has_async_start<pqrs::local_datagram::client>);
static_assert(!has_async_start<pqrs::local_datagram::server>);
static_assert(!has_async_stop<pqrs::local_datagram::client>);
static_assert(!has_async_stop<pqrs::local_datagram::server>);

void run_lifetime_test() {
  using namespace boost::ut;
  using namespace std::chrono_literals;
  using client = pqrs::local_datagram::client;
  using server = pqrs::local_datagram::server;
  using make_error = pqrs::local_datagram::make_error;

  "make rejects an expired or terminated dispatcher and releases handlers"_test = [] {
    auto source = std::make_shared<pqrs::dispatcher::hardware_time_source>();
    auto dispatcher = std::make_shared<pqrs::dispatcher::dispatcher>(source);
    dispatcher->terminate();
    for (bool expired : {false,
                         true}) {
      if (expired) {
        dispatcher.reset();
      }
      auto capture = std::make_shared<int>(42);
      std::weak_ptr<int> weak = capture;
      auto c = client::make({
          .dispatcher = dispatcher,
          .handlers = {.closed = [capture] {}},
      });
      auto s = server::make({
          .dispatcher = dispatcher,
          .handlers = {.closed = [capture] {}},
      });
      capture.reset();
      expect(!c.has_value());
      expect(!s.has_value());
      expect(c.error() == make_error::dispatcher_unavailable);
      expect(s.error() == make_error::dispatcher_unavailable);
      expect(weak.expired());
    }
  };

  "immediate destruction on dispatcher cancels automatic startup"_test = [] {
    auto source = std::make_shared<pqrs::dispatcher::hardware_time_source>();
    auto dispatcher = std::make_shared<pqrs::dispatcher::dispatcher>(source);
    const std::filesystem::path path("tmp/cancelled-start.sock");
    std::filesystem::remove(path);
    std::atomic<int> notifications{0};
    run_on_dispatcher(dispatcher, [&] {
      auto c = client::make({
                                .dispatcher = dispatcher,
                                .server_socket_file_path = path,
                                .client_socket_file_path = "tmp/cancelled-client.sock",
                                .options = {
                                    .reconnect_interval = 10ms,
                                },
                                .handlers = {.connect_failed = [&](const auto&) {
                                  ++notifications;
                                }},
                            })
                   .value();
      auto s = server::make({
                                .dispatcher = dispatcher,
                                .server_socket_file_path = path,
                                .options = {
                                    .reconnect_interval = 10ms,
                                },
                                .handlers = {.bound = [&] {
                                  ++notifications;
                                }},
                            })
                   .value();
    });
    expect(!std::filesystem::exists(path));
    expect(!std::filesystem::exists("tmp/cancelled-client.sock"));
    expect(notifications == 0);
    dispatcher->terminate();
  };

  "destruction waits for running handlers and native socket cleanup"_test = [] {
    for (bool is_server : {false,
                           true}) {
      auto source = std::make_shared<pqrs::dispatcher::hardware_time_source>();
      auto dispatcher = std::make_shared<pqrs::dispatcher::dispatcher>(source);
      std::promise<void> entered, release, destroying;
      auto entered_result = entered.get_future();
      auto released = release.get_future().share();
      auto capture = std::make_shared<int>(42);
      std::weak_ptr<int> weak = capture;
      const std::filesystem::path path("tmp/destructor-wait.sock");
      std::filesystem::remove(path);
      std::function<void()> handler = [&, capture] {
        entered.set_value();
        released.wait();
      };
      std::unique_ptr<client> c;
      std::unique_ptr<server> s;
      if (is_server) {
        s = server::make({
                             .dispatcher = dispatcher,
                             .server_socket_file_path = path,
                             .handlers = {.bound = handler},
                         })
                .value();
      } else {
        c = client::make({
                             .dispatcher = dispatcher,
                             .server_socket_file_path = "tmp/no-such-server.sock",
                             .client_socket_file_path = path,
                             .handlers = {.connect_failed = [handler](const auto&) {
                               handler();
                             }},
                         })
                .value();
      }
      handler = nullptr;
      capture.reset();
      const auto started = entered_result.wait_for(3s);
      auto destruction = std::async(std::launch::async, [&] {
        destroying.set_value();
        c.reset();
        s.reset();
      });
      destroying.get_future().wait();
      const auto before_release = destruction.wait_for(100ms);
      release.set_value();
      expect(started == std::future_status::ready);
      expect(before_release == std::future_status::timeout);
      expect(destruction.wait_for(3s) == std::future_status::ready) << fatal;
      destruction.get();
      expect(!std::filesystem::exists(path));
      expect(weak.expired());
      dispatcher->terminate();
    }
  };

  "automatic reconnect resolves the server path on each attempt"_test = [] {
    auto source = std::make_shared<pqrs::dispatcher::hardware_time_source>();
    auto dispatcher = std::make_shared<pqrs::dispatcher::dispatcher>(source);
    const std::filesystem::path path("tmp/reconnect-resolver.sock");
    std::filesystem::remove(path);
    std::atomic<bool> use_server_path{false};
    std::atomic<int> attempts{0};
    std::promise<void> failed, connected, bound;
    bool reported_failure = false;
    auto c = client::make({
                              .dispatcher = dispatcher,
                              .server_socket_file_path = "unused.sock",
                              .options = {
                                  .server_check_interval = 20ms,
                                  .reconnect_interval = 20ms,
                                  .server_socket_file_path_resolver = [&] {
                                    ++attempts;
                                    return use_server_path ? path : std::filesystem::path("tmp/no-such-server.sock");
                                  },
                              },
                              .handlers = {.connected = [&](auto) {
                                             connected.set_value();
                                           },
                                           .connect_failed = [&](const auto&) {
                                             if (!reported_failure) {
                                               reported_failure = true;
                                               failed.set_value();
                                             }
                                           }},
                          })
                 .value();
    expect(failed.get_future().wait_for(3s) == std::future_status::ready);
    auto s = server::make({
                              .dispatcher = dispatcher,
                              .server_socket_file_path = path,
                              .handlers = {.bound = [&] {
                                bound.set_value();
                              }},
                          })
                 .value();
    expect(bound.get_future().wait_for(3s) == std::future_status::ready);
    use_server_path = true;
    expect(connected.get_future().wait_for(3s) == std::future_status::ready);
    c.reset();
    s.reset();
    expect(attempts >= 2);
    dispatcher->terminate();
  };
}
