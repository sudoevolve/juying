#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include "platform.h"

namespace jy {

struct ProxyTarget {
    std::string url;
    HeaderList headers;
    std::string filename;
    std::string mime;
    int64_t size = -1;
    bool send_auth_on_redirect = false;
    int64_t expires_at = 0; // Unix seconds; 0 = unknown.
    std::function<bool(ProxyTarget&, std::string& err)> refresh;
};

// Process-level 127.0.0.1 HTTP Range streaming proxy with per-session random capability token.
class StreamProxy {
public:
    StreamProxy();
    ~StreamProxy();
    bool start(std::string* err = nullptr);
    void shutdown();
    bool running() const;
    uint16_t port() const;
    // Register a media or subtitle target and return its loopback URL (http://127.0.0.1:<port>/s/<tok>/<id>/<name>).
    std::string register_target(ProxyTarget target);
    void clear_targets();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace jy
