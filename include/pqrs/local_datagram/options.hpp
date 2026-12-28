#pragma once

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <optional>

namespace pqrs::local_datagram {

enum class make_error {
  dispatcher_unavailable,
};

// Unset intervals disable their respective checks or automatic reconnect.
// The defaults retain the previous constructor behavior.
struct client_options final {
  size_t buffer_size{32 * 1024};
  std::optional<std::chrono::milliseconds> server_check_interval;
  std::optional<std::chrono::milliseconds> next_heartbeat_deadline;
  std::optional<std::chrono::milliseconds> client_socket_check_interval;
  std::optional<std::chrono::milliseconds> reconnect_interval;
  // Called on the dispatcher for each connection attempt, including reconnects.
  // Must not throw. An empty resolver uses server_socket_file_path instead.
  std::function<std::filesystem::path()> server_socket_file_path_resolver;
};

struct server_options final {
  size_t buffer_size{32 * 1024};
  std::optional<std::chrono::milliseconds> server_check_interval;
  std::optional<std::chrono::milliseconds> reconnect_interval;
};

} // namespace pqrs::local_datagram
