// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.4 (playing together, net/multiplayer.h): the browser's WebSocket, as far as the game uses it –
 * text messages to a server and back.
 *
 * Two hosts implement it:
 *  - the browser (platform/web/websocket_web.cpp + library_websocket.js): `new WebSocket(url)`;
 *  - this machine and the apps (platform/native/websocket_native.cpp): the protocol (RFC 6455) spoken
 *    over a socket of its own on a thread of its own – `ws://` everywhere but Windows, `wss://` (TLS)
 *    where the system has OpenSSL 3 to lend (libssl.so.3: Linux); elsewhere a `wss://` address
 *    closes at once with code 1006 and onerror (docs/STATUS.md "Playing together").
 *
 * Every callback comes on the game's thread, from the host's loop (as the browser's events do).
 * The socket keeps itself alive while it is open: dropping the last pointer does not close it
 * (as in a browser) – close() does.
 */
#pragma once

#include <functional>
#include <memory>
#include <string>

namespace fs::plat {

class WebSocket {
 public:
  virtual ~WebSocket() = default;
  /** WebSocket.readyState: 0 connecting, 1 open, 2 closing, 3 closed */
  virtual int readyState() const = 0;
  /** a text message (dropped when the socket is not open) */
  virtual void send(const std::string& text) = 0;
  virtual void close(int code = 1000, const std::string& reason = "") = 0;

  std::function<void()> onopen;
  std::function<void(const std::string& text)> onmessage;
  /** the close event: its code (1006: the connection broke, or never came) and reason */
  std::function<void(int code, const std::string& reason)> onclose;
  std::function<void()> onerror;
};

/** `new WebSocket(url)` (ws:// or wss://); never null – a socket that cannot be made closes at once (1006). */
std::shared_ptr<WebSocket> openWebSocket(const std::string& url);

/** Can this host open `wss://` addresses at all (false: only ws://)? */
bool secureWebSocketsAvailable();

}  // namespace fs::plat
