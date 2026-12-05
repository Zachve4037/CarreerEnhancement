# Component Diagram

```mermaid
flowchart TB
    subgraph Network["Network I/O thread"]
        C1["Client A"]
        C2["Client B"]
        GW["TCP Gateway event loop\npoll() + authentication + parsing"]
    end

    subgraph Async["Asynchronous processing boundary"]
        RQ["Bounded request queue\ntry_push / FIFO"]
        MW["Single MatchingWorker thread"]
        CQ["Bounded completion queue"]
        EFD["eventfd notification"]
    end

    subgraph Domain["Single-writer deterministic domain"]
        RP["RequestProcessor"]
        OB["Order Book"]
        RISK["Risk ledger"]
        AUDIT["Command history + audit events"]
    end

    C1 --> GW
    C2 --> GW
    GW -->|"accepted request"| RQ
    RQ --> MW
    MW --> RP
    RP --> OB
    RP --> RISK
    RP --> AUDIT
    RP -->|"result"| CQ
    CQ --> EFD
    EFD -->|"wake poll loop"| GW
    GW -->|"ordered response"| C1
    GW -->|"ordered response"| C2
```

## Responsibilities

- **TCP Gateway event loop:** owns sockets and client sessions; performs authentication, framing, parsing, rate limiting and non-blocking queue admission. It never calls the matching processor directly.
- **Bounded request queue:** preserves FIFO admission order and applies backpressure. A full queue causes an immediate `SERVER_BUSY` response rather than blocking the event loop.
- **MatchingWorker:** the single consumer and sole runtime caller of `RequestProcessor::process()`. Keeping one worker preserves a single ordered mutation path.
- **RequestProcessor:** validates commands, applies risk policy, updates the order book and records deterministic command/audit history.
- **Bounded completion queue:** returns results to the network thread without sharing mutable client-session state with the worker.
- **eventfd:** wakes the `poll()` loop when completions are available.

## Ordering and lifecycle guarantees

- Request IDs are assigned by the gateway only after successful queue admission. The worker processes admitted requests in FIFO order.
- Every connection receives a logical client ID; socket descriptor reuse cannot redirect an old completion to a new connection.
- Per-connection response sequence numbers prevent immediate errors such as `SERVER_BUSY` from overtaking earlier asynchronous responses.
- Graceful shutdown stops new admission, closes the request queue, drains accepted requests and routes their completions. Final network delivery is best-effort.
- The request queue and completion queue are bounded. The matching worker can wait for completion-queue capacity, but the network event loop never waits for request-queue capacity.

## Dependency rule

The order book and request processor do not depend on networking, sockets, `poll()`, `eventfd` or queue implementation details. The gateway and worker are application/infrastructure components around the deterministic domain core.
