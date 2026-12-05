# Asynchronous request processing

## Why split the gateway and matching engine?

The gateway event loop owns every client socket. If it calls
`RequestProcessor::process()` directly, matching work runs on the same thread
that must read other clients, flush their responses and accept connections.
Non-blocking sockets do not prevent this application-level blocking.

The current design separates the responsibilities:

1. The gateway reads and frames commands, authenticates the connection, applies
   token-bucket rate limits, parses the command and verifies the session account.
2. The gateway submits a `QueuedRequest` to the bounded request queue using
   `try_push()`.
3. One `MatchingWorker` thread removes requests in FIFO order and calls
   `RequestProcessor::process()`.
4. The worker publishes a `RequestCompletion` to the bounded completion queue.
5. The worker writes to a Linux `eventfd`. The gateway includes that descriptor
   in `poll()`, drains completions and queues responses for the corresponding
   client.

## Why only one matching worker?

`RequestProcessor` owns mutable order-book state, request-idempotency state,
command history, risk ledgers and sequence counters. These structures form one
ordered state machine. A single worker provides one writer and a clear command
order. Adding more workers without partitioning or redesigning that state would
introduce races or nondeterministic ordering.

## Queue admission and overload

`GatewayConfig::request_queue_capacity` defaults to 1,024. The gateway calls
`try_push()` and never waits for request-queue capacity. If the queue is full,
the request receives `ERROR SERVER_BUSY` and is not assigned a processor request
ID or command sequence.

The queue's mutex can still experience brief lock contention. “Non-blocking
admission” here means the gateway does not sleep waiting for queue space; it is
not a lock-free queue.

The completion queue is also bounded. If it fills, the matching worker waits for
space using `wait_push()`. The event loop is responsible for draining completions
and is woken by `eventfd`. This keeps memory bounded without making the shared
network event loop wait for request admission.

## Ordering guarantees

- Successful queue insertion defines the global FIFO admission order.
- The gateway assigns a monotonically increasing processor request ID only after
  successful insertion.
- The single worker processes those accepted requests in FIFO order.
- Every connection has a logical client ID. A socket descriptor is not used as
  the identity because the operating system can reuse descriptor numbers.
- Every complete line receives a per-client sequence number. Immediate gateway
  responses (for example `SERVER_BUSY`) are held until all earlier responses
  have become available. This prevents a later rejection from overtaking an
  earlier accepted request on the same TCP connection.
- A disconnected client's accepted request is still processed. Its completion
  is discarded if its logical client session no longer exists.

## Shutdown

When `stop()` is requested, the gateway stops accepting new connections and new
commands, closes the request queue, and continues polling for worker completions.
Closing the queue prevents new submissions but allows already queued requests to
drain. The worker exits after processing those requests and publishing their
completions. The gateway then performs a best-effort final socket flush and
closes client sockets. A peer that stops reading cannot hold shutdown forever.

If the gateway encounters an exceptional teardown, the worker destructor closes
both channels to ensure a thread blocked on completion-queue capacity can exit.
That abnormal path may discard a completion; normal shutdown drains completions
first.

## Thread ownership rule

While `TcpGateway::run()` is active, the matching worker is the only code that
may access the mutable `RequestProcessor`. Do not inspect `processor.history()`,
`processor.audit_log()` or the order book concurrently from another thread.
Inspect them only after the gateway has stopped and its server thread has joined,
or add an explicit thread-safe snapshot/metrics interface.

## Tests

The project includes tests for:

- queue FIFO, capacity, close/drain and producer/consumer wakeups;
- worker FIFO processing and graceful queue draining;
- gateway response ordering when the request queue is full;
- half-closed TCP clients;
- disconnect/reconnect completion routing;
- existing concurrent-client, authentication and rate-limit behavior.

Build production targets without fetching GoogleTest:

```bash
cmake -S . -B build -DMATCHING_ENGINE_BUILD_TESTS=OFF
cmake --build build -j$(nproc)
```

Build and run all tests when GoogleTest is available:

```bash
cmake -S . -B build -DMATCHING_ENGINE_BUILD_TESTS=ON
cmake --build build -j$(nproc)
ctest --test-dir build --output-on-failure
```

## Remaining production work

This is still a prototype. It needs queue-depth and latency metrics, structured
logs, durable audit storage, TLS, stronger credential handling, explicit
request deadlines/cancellation policy, and load tests under sustained overload.
The current request IDs and audit history are process-local and are not durable
across restarts.
