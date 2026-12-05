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

## Gateway behavior

- Non-blocking sockets and `poll()` multiplex multiple client connections.
- A client with an incomplete line does not block other clients.
- Per-connection and per-account token buckets are enforced.
- Account-level buckets survive disconnects for the lifetime of the gateway process.
- The matching engine's mutable order-book state is still processed on one event-loop thread. This preserves deterministic command ordering and avoids unsynchronized access; it does not mean one client connection monopolizes the gateway.
- Output is buffered per client and bounded to prevent a slow reader from causing unbounded memory growth.

## Current limitations / next work

- Credentials are configured in memory and authentication is not encrypted; use TLS and a secure credential store before deployment.
- Account rate-limit state is in-memory and resets on process restart.
- The account credential map is static for the gateway lifetime; account provisioning/rotation is not implemented.
- `poll()` is suitable for this prototype and moderate connection counts; a larger deployment may need `epoll`/`io_uring` and explicit connection lifecycle/metrics.
- Request IDs are assigned by the gateway process, not supplied by clients. Durable idempotency across restarts is not implemented.
- The processor remains single-thread-owned. If processing is moved to worker threads, commands must pass through an ordered bounded queue and processor state must not be accessed concurrently.
