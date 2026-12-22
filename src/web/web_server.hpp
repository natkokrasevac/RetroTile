// RetroTile - Embedded HTTP Web Dashboard server (port 9096).
// Copyright (C) 2026 natko
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <cstdint>
#include <pthread.h>
#include <string>

namespace fwd
{

struct WebServerConfig
{
    std::string forwarders_root;
    std::string app_template_root;
    std::string direct_template_root;
    std::string steamgriddb_key;
    bool direct_launch = true;
    bool icon_badge = false;
    int preferred_port = 9096;
};

class WebServer
{
  public:
    WebServer() = default;
    ~WebServer();

    WebServer(const WebServer &) = delete;
    WebServer &operator=(const WebServer &) = delete;

    bool start(const WebServerConfig &cfg);
    void stop();

    int port() const { return bound_port_.load(); }
    std::uint64_t revision() const { return revision_.load(); }
    std::string url() const; // e.g. "http://192.168.1.164:9096" or empty if not running

  private:
    static void *thread_entry(void *arg);
    void run_loop();
    void handle_client(int fd);

    WebServerConfig cfg_;
    int listen_fd_ = -1;
    std::atomic<int> bound_port_{0};
    std::atomic<std::uint64_t> revision_{0};
    std::atomic<bool> stop_{false};
    bool running_ = false;
    pthread_t thread_{};
};

} // namespace fwd
