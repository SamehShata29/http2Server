# HTTP/2 Ultra-Low-Latency (ULL) Server — Code Explanation & Guide

This document explains **what this codebase does**, **how its lock-free, queue-free reactor architecture works**, **how to use it**, and **what callers need to take care of**—mirroring the design of `TcpClient`.

---

## 1. Big Picture (In Simple Words)

This project is a **direct, lock-free, queue-free HTTP/2 cleartext (`h2c`) server** written in modern C++20 on Linux.

In **HTTP/2**, multiple clients open persistent TCP connections, and each client multiplexes many concurrent requests as odd-numbered **streams** (`Stream 1`, `Stream 3`, `Stream 5`, ...). Each request and response is exchanged as binary **frames** (`HEADERS`, `DATA`, `SETTINGS`, `PING`, `WINDOW_UPDATE`).

`Http2Server` intentionally has **no internal mutexes or application request queues**:
- A single background `epoll` reactor thread (`TcpServer`) accepts connections and reads raw bytes from all connected clients.
- Inbound bytes go directly into that connection's `NgHttp2Engine::feedData()`, which reassembles requests in `StreamManager` in $O(1)$ and invokes your synchronous `RequestCallback(ctx, request, response)` on `END_STREAM`.
- Your populated `Http2Response` is immediately serialized through `NgHttp2Engine::submitResponse()` onto `TcpServer::send()`.

---

## 2. Architecture & Folder Structure

```text
code/
├── arch/
│   └── http2Arch.puml         # PlantUML class/package diagram
│
├── tcpConnection/             # Layer 1: Raw epoll TCP Server Layer
│   ├── UniqueFd.hpp           #   RAII wrapper that auto-closes POSIX file descriptors
│   ├── TcpServerConfig.hpp    #   Bind address, port, maxConnections, socket buffers, spin-poll flags
│   └── tcpServer.hpp / .cpp   #   Non-blocking listen + 1 background epoll thread + O(1) connection slots
│
├── nghttp2/                   # Layer 2: HTTP/2 Server Framing Engine Layer
│   ├── IHttp2Engine.hpp       #   Pure C++ server engine & listener interfaces (hides C nghttp2 API)
│   └── nghttp2Engine.hpp/.cpp #   Talks to C libnghttp2 (nghttp2_session_server_new) to decode/encode frames
│
├── Http2ServerConfig.hpp      # Layer 3: High-Level HTTP/2 Server Layer
├── Http2Request.hpp           #   Pre-reserved decoded request container (pseudo-headers, headers, body)
├── Http2Response.hpp          #   Pre-reserved outbound response builder (status, headers, body)
├── StreamManager.hpp / .cpp   #   O(1) per-connection stream demultiplexer & synchronous request dispatcher
├── IHttp2Server.hpp           #   Abstract HTTP/2 server contract for upper layers (e.g. 5G SBI)
├── Http2Server.hpp / .cpp     #   Main lock-free server wiring TcpServer + per-client Engine + StreamManager
└── main.cpp                   #   Runnable CLI HTTP/2 (h2c) server example
```

### Who Does What?
| Class | Easy One-Line Job Description |
| :--- | :--- |
| **`TcpServer`** | Accepts client sockets and moves raw bytes over a single-thread `epoll` loop. Knows **nothing** about HTTP. |
| **`NgHttp2Engine`** | Translates between raw HTTP/2 binary frames (`SETTINGS`, HPACK `HEADERS`, `DATA`) and C++ stream events. |
| **`StreamManager`** | Collects pieces of incoming requests by `streamId` in $O(1)$ and invokes your handler on `END_STREAM`. |
| **`Http2Server`** | Manages one `(NgHttp2Engine + StreamManager)` session per connected client slot without locks or queues. |

---

## 3. Internal Buffers & $O(1)$ State Tables

### 1. Generation-Tagged Connection Slot Table (`TcpServer` & `Http2Server`)
* Each accepted client receives a 32-bit `ConnectionId = (generation << 16) | slotIndex`.
* Both `TcpServer` and `Http2Server` look up the client's socket and HTTP/2 session in **1 bitwise operation** (`connectionId & 0xFFFF`), avoiding `std::unordered_map` and preventing ABA/stale-handle bugs on reconnects.
* Outbound bytes take a zero-copy fast path straight to `::send(..., MSG_NOSIGNAL)`. If a slow peer fills its kernel `SO_SNDBUF`, remaining bytes spill into the slot's `EPOLLOUT` buffer so other clients on the `epoll` thread are never stalled.

### 2. `StreamManager` $O(1)$ Direct-Indexed Slot Table (`m_slots[256]`)
* Client-initiated HTTP/2 stream IDs are strictly odd (`1, 3, 5, ...`), mapped to slots via:
  ```cpp
  slotIndex = (streamId >> 1) & 255; // 1->0, 3->1, 5->2, ...
  ```
* Every slot pre-reserves contiguous `m_headerArena` and `m_body` buffers, plus a shared pre-reserved `Http2Response` builder. Normal requests and responses incur **zero heap allocations** on the hot path.

### 3. `nghttp2` Outbound Buffer + `StreamBodyBuffer` (`NgHttp2Engine`)
* When `submitResponse()` includes a payload, `NgHttp2Engine` retains a `StreamBodyBuffer` until `nghttp2` finishes streaming `DATA` frames within the peer's flow-control window, releasing it automatically on `onStreamClose`.

---

## 4. How to Use It in Your Code

```cpp
#include "Http2Server.hpp"
#include <iostream>

void onRequest(void* /*userCtx*/,
               const Http2Request& req,
               Http2Response& resp) noexcept {
    resp.statusCode = 200;
    (void)resp.addHeader("content-type", "application/json");
    if (req.method() == "POST") {
        (void)resp.setBody(req.bodyData(), req.bodySize());
    } else {
        resp.setBodyStatic(R"({"status":"ok"})");
    }
}

int main() {
    Http2ServerConfig config {};
    config.tcpConfig.bindAddress = "0.0.0.0";
    config.tcpConfig.port = 8080;

    Http2Server server(config);
    if (!server.start(&onRequest, nullptr)) {
        return 1;
    }

    std::cin.get();
    server.stop();
    return 0;
}
```

### Building & Running
```bash
# Build ./bin/http2_server and ./bin/http2_unit_tests
./build.sh

# Build and run all unit & end-to-end tests
./build.sh test

# Run the server and test with TcpClient's http2_client
./bin/http2_server 127.0.0.1 8080
/home/engtab/projects/TcpClient/bin/http2_client 127.0.0.1 8080 /echo '{"hello":"5g-sbi"}'
```

---

## 5. What the Caller Needs to Take Care Of!

1. **Keep `RequestCallback` Fast and Non-Blocking:**
   * `RequestCallback` executes directly on `TcpServer`'s single `epoll` reactor thread. Avoid blocking I/O or sleeps inside the callback so all concurrent connections maintain ultra-low latency.
2. **Copy Any Needed `Http2Request` Fields Before Returning:**
   * `Http2Request` views point into `StreamManager`'s reusable slot arena and are recycled once the stream closes.
3. **Response Buffers Are Safe by Default:**
   * `resp.addHeader()` and `resp.setBody()` copy into `Http2Response`'s pre-reserved arena, so local strings inside `onRequest` are completely safe. Use `resp.setBodyStatic()` only for static/immortal string literals.
4. **Lowercase Header Names Only:**
   * HTTP/2 (RFC 9113) requires lowercase header names (`"content-type"`, `"server"`, `"3gpp-sbi-message-priority"`).
