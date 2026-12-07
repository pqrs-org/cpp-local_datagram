[![Build Status](https://github.com/pqrs-org/cpp-local_datagram/workflows/CI/badge.svg)](https://github.com/pqrs-org/cpp-local_datagram/actions)
[![License](https://img.shields.io/badge/license-Boost%20Software%20License-blue.svg)](https://github.com/pqrs-org/cpp-local_datagram/blob/main/LICENSE.md)

# cpp-local_datagram

local datagram server and client.

- Server and client work asynchronously. (using pqrs::dispatcher)
- Server and client can be used safely in a multi-threaded environment.
- Server will restart automatically when service is down. (e.g., when the socket file is removed.)
- Client will reconnect automatically when the connection is closed unintendedly. (e.g., when the server is down.)

## Requirements

cpp-local_datagram depends the following classes.

- [asio](https://github.com/chriskohlhoff/asio/)
- [pqrs::dispatcher](https://github.com/pqrs-org/cpp-dispatcher)
- [pqrs::gsl](https://github.com/pqrs-org/cpp-gsl)
- [pqrs::signal_slot](https://github.com/pqrs-org/cpp-signal_slot)

## Install

Copy `include/pqrs` and `vendor/vendor/include` directories into your include directory.

## Refreshing vendored dependencies

Run the following command from the repository root.

```shell
make -C vendor update
```
