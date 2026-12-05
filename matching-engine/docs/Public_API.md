# Public API

The TCP gateway accepts newline-delimited text commands. A connection must authenticate before submitting order commands.

## Authentication

The first command on a connection must be:

```text
AUTH <account_id> <account_token>
```

A successful response is `OK AUTHENTICATED`. Credentials are configured by the server, not chosen by the client. The account ID in every later order command must match the authenticated session account.

**Security limitation:** this prototype sends credentials in plaintext over TCP. Bind to loopback or a trusted network only. Do not expose it publicly until TLS and a proper credential-management mechanism are implemented.

## Order commands

```text
NEW <account_id> <order_id> <BUY|SELL> <price> <quantity>
CANCEL <account_id> <order_id>
```

Examples:

```text
AUTH 1 example-token
NEW 1 101 BUY 10500 10
CANCEL 1 101
```

`account_id` must match the authenticated connection. The request processor independently verifies order ownership for cancellation and replacement operations.

## Pre-trade risk configuration

The matching processor accepts a `RiskConfig` when constructed:

```cpp
RequestProcessor processor(RiskConfig{max_order_size, max_position});
```

`max_order_size` limits the quantity of one new or replacement order.
`max_position` limits the account's projected long or short exposure, including
filled net position and remaining quantities in resting orders. Rejections are
returned as `MAX_ORDER_SIZE_EXCEEDED` or `POSITION_LIMIT_EXCEEDED`. The
default prototype limits are 1,000,000 units per order and 10,000,000 units of
position. Configuration requires both limits to be positive, the order limit
not to exceed the position limit, and the position limit to fit the processor's
signed 64-bit position representation.

## Gateway behavior

- Non-blocking sockets and `poll()` multiplex multiple client connections.
- A client with an incomplete line does not block other clients.
- Per-connection and per-account token buckets are enforced. Defaults are a
  capacity/refill rate of 10/5 messages for each connection and 50/20 messages
  for each authenticated account. These are token-bucket rates, not strict
  fixed-window counts. The connection bucket applies to every complete line,
  including authentication and malformed commands; the account bucket applies
  after authentication.
- Account-level buckets survive disconnects for the lifetime of the gateway process.
- The gateway event loop handles socket I/O, authentication, parsing and ingress rate limits. It submits valid requests to a bounded FIFO request queue without waiting for capacity.
- A dedicated single matching worker is the only thread that calls `RequestProcessor::process()`. It preserves one ordered mutation path for the order book, request cache, audit history and sequence counters.
- The default request queue capacity is 1,024 and can be changed through `GatewayConfig::request_queue_capacity`. A full queue returns `ERROR SERVER_BUSY`; the gateway never blocks waiting for request-queue space.
- Worker completions are transferred through a bounded completion queue. Linux `eventfd` wakes the gateway's `poll()` loop when results are ready.
- Each connection has a logical client ID independent of its socket descriptor. Responses are also sequenced per connection, so an immediate overload rejection cannot overtake an earlier request still being processed.
- On graceful shutdown, the gateway stops accepting new work, closes the request queue, drains already accepted requests and routes their completions. Final socket writes are best-effort so a client that stops reading cannot prevent server shutdown.
- Output and out-of-order pending responses are bounded per client to prevent a slow reader from causing unbounded memory growth.

## Audit and deterministic rejection records

`RequestProcessor::audit_log()` exposes an append-only in-memory audit sequence.
It records each in-order processor command, including business and risk
rejections, with request ID, command sequence, account ID, payload and result.
Retries with the same request ID and payload return the cached result without
creating a second audit entry. Transport-level failures (authentication,
malformed framing, gateway token-bucket rejection and `SERVER_BUSY` queue
admission rejection) occur before the processor and are not part of this
deterministic command audit.

The audit log is currently in memory only. It is not a durable compliance log.
A production-grade implementation would need append-only persistence, recovery,
retention, access controls and tamper-evidence. Replay recordings now include
the risk configuration in their input checksum; replay with different limits is
rejected as a configuration/input mismatch.

## Building without downloading GoogleTest

The project builds tests by default. On an offline machine, configure only the
production targets with:

```bash
cmake -S . -B build -DMATCHING_ENGINE_BUILD_TESTS=OFF
cmake --build build -j$(nproc)
```

To build the complete project and tests when GoogleTest can be fetched, use the
default option or set `-DMATCHING_ENGINE_BUILD_TESTS=ON`.

## Current limitations / next work

- Credentials are configured in memory and authentication is not encrypted; use TLS and a secure credential store before deployment.
- Account rate-limit state is in-memory and resets on process restart.
- The account credential map is static for the gateway lifetime; account provisioning/rotation is not implemented.
- `poll()` and Linux `eventfd` are suitable for this Linux prototype and moderate connection counts; a larger deployment may need `epoll`/`io_uring` and explicit connection lifecycle/metrics.
- Request IDs are assigned by the gateway process, not supplied by clients. Durable idempotency across restarts is not implemented.
- There is intentionally one matching worker. Adding more workers would require partitioning or redesigning the order-book state and its global sequencing semantics; simply increasing thread count would be unsafe.
- The completion queue can backpressure the matching worker if the gateway cannot drain results. This does not block the gateway event loop on request admission, but sustained slow-client pressure still needs operational policies and metrics.
- The in-memory audit log and request cache currently grow for the lifetime of the processor; durable storage and retention/compaction remain future work.
