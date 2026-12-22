// RetroTile - Embedded HTTP Web Dashboard server (port 9096).
// Copyright (C) 2026 natko
// SPDX-License-Identifier: GPL-3.0-or-later

#include "web/web_server.hpp"

#include "audio/at9.hpp"
#include "core/json.hpp"
#include "fwd/crux2_library.hpp"
#include "fwd/eden_library.hpp"
#include "fwd/ecam_library.hpp"
#include "fwd/image.hpp"
#include "fwd/porpoise_library.hpp"
#include "fwd/ps2_library.hpp"
#include "fwd/psswan_library.hpp"
#include "fwd/psx_library.hpp"
#include "fwd/retroarch_library.hpp"
#include "fwd/rom_library.hpp"
#include "fwd/store.hpp"
#include "fwd/x360_library.hpp"
#include "net/at9_convert.hpp"
#include "net/game_desc.hpp"
#include "net/steamgriddb.hpp"
#include "platform/app_paths.hpp"
#include "platform/ps5/system.hpp"
#include "ra/retroachievements.hpp"
#include "web/web_ui.hpp"

#include <arpa/inet.h>
#include <cctype>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
#include <vector>

namespace fwd
{

namespace
{

constexpr std::size_t kMaxBodyBytes = 12u * 1024u * 1024u; // 12 MiB upload limit

bool is_dir(const std::string &path)
{
    struct stat st = {};
    return ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool target_installed(const std::string &root, const char *tid)
{
    if (tid == nullptr || tid[0] == '\0')
        return false;
    const std::string id(tid);
    return is_dir("/user/app/" + id) || is_dir(root + "/" + id) || is_dir("/data/homebrew/" + id);
}

std::string url_decode(const std::string &s)
{
    std::string out;
    out.reserve(s.size());
    auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (std::size_t i = 0; i < s.size(); ++i)
    {
        if (s[i] == '+')
            out.push_back(' ');
        else if (s[i] == '%' && i + 2 < s.size())
        {
            const int hi = hex(s[i + 1]);
            const int lo = hex(s[i + 2]);
            if (hi >= 0 && lo >= 0)
            {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
            }
            else
                out.push_back(s[i]);
        }
        else
            out.push_back(s[i]);
    }
    return out;
}

std::string query_param(const std::string &query, const std::string &key)
{
    std::size_t pos = 0;
    while (pos < query.size())
    {
        const std::size_t amp = query.find('&', pos);
        const std::string part =
            query.substr(pos, amp == std::string::npos ? std::string::npos : amp - pos);
        pos = amp == std::string::npos ? query.size() : amp + 1;
        const std::size_t eq = part.find('=');
        if (eq != std::string::npos && part.substr(0, eq) == key)
            return url_decode(part.substr(eq + 1));
    }
    return {};
}

bool read_file_bytes(const std::string &path, std::vector<unsigned char> &out)
{
    out.clear();
    std::FILE *f = std::fopen(path.c_str(), "rb");
    if (f == nullptr)
        return false;
    unsigned char buf[16384];
    std::size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
        out.insert(out.end(), buf, buf + n);
    std::fclose(f);
    return !out.empty();
}

void send_all(int fd, const void *data, std::size_t len)
{
    const auto *p = static_cast<const unsigned char *>(data);
    std::size_t off = 0;
    while (off < len)
    {
        const ssize_t w = ::send(fd, p + off, len - off, MSG_NOSIGNAL);
        if (w <= 0)
            break;
        off += static_cast<std::size_t>(w);
    }
}

void send_response(int fd, int status, const char *ctype, const void *body, std::size_t len)
{
    char hdr[384];
    const char *reason = status == 200 ? "OK" : status == 400 ? "Bad Request" : status == 404 ? "Not Found" : "Internal Server Error";
    const int n = std::snprintf(
        hdr, sizeof(hdr),
        "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
        "Cache-Control: no-store\r\nConnection: close\r\n\r\n",
        status, reason, ctype, len);
    if (n > 0)
        send_all(fd, hdr, static_cast<std::size_t>(n));
    if (len > 0 && body != nullptr)
        send_all(fd, body, len);
}

void send_json(int fd, int status, const json::Value &v)
{
    const std::string s = v.dump(0);
    send_response(fd, status, "application/json; charset=utf-8", s.data(), s.size());
}

void send_err(int fd, int status, const std::string &msg)
{
    json::Value obj = json::Value::object();
    obj.set("ok", json::Value(false));
    obj.set("error", json::Value(msg));
    send_json(fd, status, obj);
}

std::string detect_local_ip()
{
    struct ifaddrs *ifaddr = nullptr;
    if (::getifaddrs(&ifaddr) != 0 || ifaddr == nullptr)
        return {};
    std::string ip;
    for (struct ifaddrs *ifa = ifaddr; ifa != nullptr; ifa = ifa->ifa_next)
    {
        if (ifa->ifa_addr == nullptr || ifa->ifa_addr->sa_family != AF_INET)
            continue;
        auto *sin = reinterpret_cast<sockaddr_in *>(ifa->ifa_addr);
        char buf[INET_ADDRSTRLEN] = {};
        if (::inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf)) != nullptr)
        {
            if (std::strncmp(buf, "127.", 4) != 0 && std::strncmp(buf, "0.", 2) != 0)
            {
                ip = buf;
                break;
            }
        }
    }
    ::freeifaddrs(ifaddr);
    return ip;
}

std::vector<LibraryGame> scan_library_for_target(const std::string &root, const std::string &target)
{
    const GameLibrary lib = library_of(target);
    if (lib == GameLibrary::none)
        return {};
    if (lib == GameLibrary::x360)
    {
        const std::string inst = find_x360_install(root, target);
        return read_x360_library(inst, x360_game_paths(inst));
    }
    if (lib == GameLibrary::eden) return read_eden_library();
    if (lib == GameLibrary::ecam) return read_ecam_library();
    if (lib == GameLibrary::ps2) return read_ps2_library();
    if (lib == GameLibrary::psswan) return read_psswan_library();
    if (lib == GameLibrary::porpoise) return read_porpoise_library();
    if (lib == GameLibrary::crux2) return read_crux2_library();
    if (lib == GameLibrary::retroarch) return read_retroarch_library();
    if (is_generic_rom_library(lib)) return read_rom_library(lib);
    return read_psx_library(psx_game_paths(), std::string(kPsxDataRoot) + "/covers");
}

} // namespace

WebServer::~WebServer()
{
    stop();
}

bool WebServer::start(const WebServerConfig &cfg)
{
    stop();
    cfg_ = cfg;
    stop_.store(false);
    bound_port_.store(0);
    std::signal(SIGPIPE, SIG_IGN);

    const int base = cfg_.preferred_port > 0 ? cfg_.preferred_port : 9096;
    int srv = -1;
    int chosen = 0;
    for (int offset = 0; offset < 32; ++offset)
    {
        const int port = base + offset;
        const int s = ::socket(AF_INET, SOCK_STREAM, 0);
        if (s < 0)
            continue;
        int one = 1;
        ::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(static_cast<std::uint16_t>(port));
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        if (::bind(s, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) == 0 &&
            ::listen(s, 8) == 0)
        {
            srv = s;
            chosen = port;
            break;
        }
        ::close(s);
    }
    if (srv < 0)
        return false;

    timeval tv{};
    tv.tv_sec = 1;
    ::setsockopt(srv, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    listen_fd_ = srv;
    bound_port_.store(chosen);

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 2u << 20); // 2 MiB stack for image/BC7/SQLite work
    if (pthread_create(&thread_, &attr, &WebServer::thread_entry, this) == 0)
    {
        running_ = true;
    }
    else
    {
        ::close(listen_fd_);
        listen_fd_ = -1;
        bound_port_.store(0);
    }
    pthread_attr_destroy(&attr);
    if (running_)
        hui::sys::log("[FWD] web dashboard listening on %s", url().c_str());
    return running_;
}

void WebServer::stop()
{
    stop_.store(true);
    if (listen_fd_ >= 0)
    {
        ::shutdown(listen_fd_, SHUT_RDWR);
        ::close(listen_fd_);
        listen_fd_ = -1;
    }
    if (running_)
    {
        pthread_join(thread_, nullptr);
        running_ = false;
    }
    bound_port_.store(0);
}

std::string WebServer::url() const
{
    const int p = bound_port_.load();
    if (p <= 0)
        return {};
    const std::string ip = detect_local_ip();
    return "http://" + (ip.empty() ? std::string("ps5") : ip) + ":" + std::to_string(p);
}

void *WebServer::thread_entry(void *arg)
{
    static_cast<WebServer *>(arg)->run_loop();
    return nullptr;
}

void WebServer::run_loop()
{
    while (!stop_.load())
    {
        const int c = ::accept(listen_fd_, nullptr, nullptr);
        if (c < 0)
            continue;
        timeval tv{};
        tv.tv_sec = 10;
        ::setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        ::setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        handle_client(c);
        ::close(c);
    }
}

void WebServer::handle_client(int fd)
{
    // Read HTTP headers
    std::string req;
    req.reserve(4096);
    char buf[4096];
    std::size_t header_end = std::string::npos;
    while (header_end == std::string::npos && req.size() < 32768)
    {
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0)
            return;
        req.append(buf, static_cast<std::size_t>(n));
        header_end = req.find("\r\n\r\n");
    }
    if (header_end == std::string::npos)
        return;

    const std::size_t line_end = req.find("\r\n");
    if (line_end == std::string::npos)
        return;
    const std::string line = req.substr(0, line_end);
    const std::size_t sp1 = line.find(' ');
    const std::size_t sp2 = sp1 != std::string::npos ? line.find(' ', sp1 + 1) : std::string::npos;
    if (sp1 == std::string::npos || sp2 == std::string::npos)
        return;
    const std::string method = line.substr(0, sp1);
    const std::string full_target = line.substr(sp1 + 1, sp2 - sp1 - 1);
    const std::size_t qpos = full_target.find('?');
    const std::string path = qpos == std::string::npos ? full_target : full_target.substr(0, qpos);
    const std::string query = qpos == std::string::npos ? std::string{} : full_target.substr(qpos + 1);

    // Parse Content-Length
    std::size_t content_len = 0;
    {
        std::size_t p = line_end + 2;
        while (p < header_end)
        {
            const std::size_t nl = req.find("\r\n", p);
            const std::string hl = req.substr(p, nl == std::string::npos ? header_end - p : nl - p);
            p = nl == std::string::npos ? header_end : nl + 2;
            const std::size_t col = hl.find(':');
            if (col != std::string::npos)
            {
                std::string k = hl.substr(0, col);
                for (char &c : k)
                    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                if (k == "content-length")
                    content_len = static_cast<std::size_t>(std::strtoull(hl.c_str() + col + 1, nullptr, 10));
            }
        }
    }
    if (content_len > kMaxBodyBytes)
    {
        send_err(fd, 400, "upload too large (max 12 MB)");
        return;
    }

    std::vector<unsigned char> body;
    const std::size_t body_start = header_end + 4;
    if (req.size() > body_start)
        body.assign(req.begin() + static_cast<std::ptrdiff_t>(body_start), req.end());
    while (body.size() < content_len)
    {
        const std::size_t want = std::min<std::size_t>(sizeof(buf), content_len - body.size());
        const ssize_t n = ::recv(fd, buf, want, 0);
        if (n <= 0)
            break;
        body.insert(body.end(), reinterpret_cast<unsigned char *>(buf),
                    reinterpret_cast<unsigned char *>(buf) + n);
    }

    const std::string direct_tpl = cfg_.direct_launch ? cfg_.direct_template_root : std::string{};

    if (method == "GET" && (path == "/" || path == "/index.html"))
    {
        send_response(fd, 200, "text/html; charset=utf-8", web_ui::kIndexHtml,
                      std::strlen(web_ui::kIndexHtml));
        return;
    }
    if (method == "GET" && path == "/api/status")
    {
        json::Value o = json::Value::object();
        o.set("ok", json::Value(true));
        o.set("port", json::Value(bound_port_.load()));
        o.set("root", json::Value(cfg_.forwarders_root));
        o.set("has_sgdb_key", json::Value(!cfg_.steamgriddb_key.empty()));
        send_json(fd, 200, o);
        return;
    }
    if (method == "GET" && path == "/api/tiles")
    {
        const std::vector<Forwarder> tiles = scan_forwarders(cfg_.forwarders_root);
        json::Value arr = json::Value::array();
        for (const Forwarder &t : tiles)
        {
            json::Value item = json::Value::object();
            item.set("title_id", json::Value(t.title_id));
            item.set("display_name", json::Value(t.display_name));
            item.set("target", json::Value(t.target));
            item.set("target_name", json::Value(target_display_name(t.target)));
            item.set("rom", json::Value(t.rom));
            item.set("description", json::Value(t.description));
            item.set("badge", json::Value(t.badge));
            item.set("exit_after_game", json::Value(t.exit_after_game));
            item.set("has_icon", json::Value(t.has_icon));
            item.set("has_backgrounds", json::Value(t.has_backgrounds));
            item.set("has_logo", json::Value(t.has_logo));
            item.set("has_music", json::Value(t.has_music));
            item.set("ra_supported", json::Value(ra::supports_retroachievements(t.target)));
            arr.push(std::move(item));
        }
        json::Value o = json::Value::object();
        o.set("ok", json::Value(true));
        o.set("tiles", std::move(arr));
        send_json(fd, 200, o);
        return;
    }
    if (method == "GET" && path.rfind("/api/tiles/", 0) == 0)
    {
        const std::string rest = path.substr(11);
        const std::size_t sl = rest.find('/');
        if (sl != std::string::npos)
        {
            const std::string tid = rest.substr(0, sl);
            const std::string asset = rest.substr(sl + 1);
            if (valid_title_id(tid))
            {
                if (asset == "background")
                {
                    std::vector<unsigned char> dds;
                    if (read_file_bytes(cfg_.forwarders_root + "/" + tid + "/sce_sys/pic0.dds", dds))
                    {
                        int w = 0, h = 0;
                        std::vector<unsigned char> rgba;
                        if (decode_bc7_dds(dds.data(), dds.size(), w, h, rgba, 960))
                        {
                            const std::vector<unsigned char> png = encode_png_rgba(rgba.data(), w, h);
                            if (!png.empty())
                            {
                                send_response(fd, 200, "image/png", png.data(), png.size());
                                return;
                            }
                        }
                    }
                }
                else
                {
                    std::vector<unsigned char> img;
                    const std::string fpath =
                        asset == "icon" ? (cfg_.forwarders_root + "/" + tid + "/sce_sys/icon0.png")
                        : asset == "logo" ? (cfg_.forwarders_root + "/" + tid + "/logo.png")
                                          : std::string{};
                    if (!fpath.empty() && read_file_bytes(fpath, img))
                    {
                        send_response(fd, 200, "image/png", img.data(), img.size());
                        return;
                    }
                }
            }
        }
        send_err(fd, 404, "asset not found");
        return;
    }
    if (method == "GET" && path == "/api/targets")
    {
        json::Value arr = json::Value::array();
        for (const Target &t : known_targets())
        {
            if (t.title_id[0] == '\0' || !target_installed(cfg_.forwarders_root, t.title_id))
                continue;
            json::Value item = json::Value::object();
            item.set("title_id", json::Value(std::string(t.title_id)));
            item.set("name", json::Value(std::string(t.name)));
            item.set("has_library", json::Value(t.library != GameLibrary::none));
            item.set("ra_supported", json::Value(ra::supports_retroachievements(t.title_id)));
            arr.push(std::move(item));
        }
        json::Value o = json::Value::object();
        o.set("ok", json::Value(true));
        o.set("targets", std::move(arr));
        send_json(fd, 200, o);
        return;
    }
    if (method == "GET" && path == "/api/library")
    {
        const std::string target = query_param(query, "target");
        const std::vector<LibraryGame> games = scan_library_for_target(cfg_.forwarders_root, target);
        const std::vector<Forwarder> existing = scan_forwarders(cfg_.forwarders_root);
        json::Value arr = json::Value::array();
        for (const LibraryGame &g : games)
        {
            bool has_tile = false;
            for (const Forwarder &t : existing)
                if (t.target == target && !g.path.empty() && t.rom == g.path)
                    has_tile = true;
            json::Value item = json::Value::object();
            item.set("name", json::Value(g.name));
            item.set("path", json::Value(g.path));
            item.set("kind", json::Value(g.kind));
            item.set("has_tile", json::Value(has_tile));
            arr.push(std::move(item));
        }
        json::Value o = json::Value::object();
        o.set("ok", json::Value(true));
        o.set("games", std::move(arr));
        send_json(fd, 200, o);
        return;
    }
    if (method == "GET" && path == "/api/desc")
    {
        const std::string q = query_param(query, "q");
        json::Value o = json::Value::object();
        o.set("ok", json::Value(true));
        o.set("description", json::Value(net::fetch_game_description(q)));
        send_json(fd, 200, o);
        return;
    }
    if (method == "GET" && path == "/api/sgdb/search")
    {
        if (cfg_.steamgriddb_key.empty())
        {
            send_err(fd, 400, "SteamGridDB API key not configured");
            return;
        }
        std::vector<sgdb::Game> games;
        const sgdb::Result r = sgdb::search(cfg_.steamgriddb_key, query_param(query, "q"), games);
        if (!r.ok)
        {
            send_err(fd, 500, r.error);
            return;
        }
        json::Value arr = json::Value::array();
        for (const sgdb::Game &g : games)
        {
            json::Value item = json::Value::object();
            item.set("id", json::Value(static_cast<double>(g.id)));
            item.set("name", json::Value(g.name));
            arr.push(std::move(item));
        }
        json::Value o = json::Value::object();
        o.set("ok", json::Value(true));
        o.set("games", std::move(arr));
        send_json(fd, 200, o);
        return;
    }
    if (method == "GET" && path == "/api/sgdb/assets")
    {
        if (cfg_.steamgriddb_key.empty())
        {
            send_err(fd, 400, "SteamGridDB API key not configured");
            return;
        }
        const long gid = std::strtol(query_param(query, "game_id").c_str(), nullptr, 10);
        const std::string kind_s = query_param(query, "kind");
        const sgdb::Kind k = kind_s == "background" ? sgdb::Kind::background
                             : kind_s == "logo"     ? sgdb::Kind::logo
                                                    : sgdb::Kind::icon;
        std::vector<sgdb::Asset> assets;
        const sgdb::Result r = sgdb::assets(cfg_.steamgriddb_key, k, gid, assets);
        if (!r.ok)
        {
            send_err(fd, 500, r.error);
            return;
        }
        json::Value arr = json::Value::array();
        for (const sgdb::Asset &a : assets)
        {
            json::Value item = json::Value::object();
            item.set("url", json::Value(a.url));
            item.set("thumb", json::Value(a.thumb));
            item.set("width", json::Value(a.width));
            item.set("height", json::Value(a.height));
            item.set("style", json::Value(a.style));
            arr.push(std::move(item));
        }
        json::Value o = json::Value::object();
        o.set("ok", json::Value(true));
        o.set("assets", std::move(arr));
        send_json(fd, 200, o);
        return;
    }
    if (method == "POST" && path == "/api/tiles/upload")
    {
        const std::string tid = query_param(query, "tid");
        const std::string kind = query_param(query, "kind");
        const std::string fname = query_param(query, "name");
        Forwarder f;
        if (!valid_title_id(tid) || !load_forwarder(cfg_.forwarders_root + "/" + tid, f))
        {
            send_err(fd, 404, "tile not found");
            return;
        }
        Assets a;
        bool media_changed = false;
        if (kind == "icon")
        {
            a.icon_png = make_icon_png(body.data(), body.size());
            if (a.icon_png.empty()) { send_err(fd, 400, "invalid image"); return; }
            if (cfg_.icon_badge)
                a.icon_png = stamp_platform_badge_png(a.icon_png, f.target,
                                                      paths::assets() + "/badges", f.badge);
            media_changed = true;
        }
        else if (kind == "background")
        {
            a.pic0_dds = make_background_dds(body.data(), body.size());
            if (a.pic0_dds.empty()) { send_err(fd, 400, "invalid image"); return; }
            a.pic1_dds = a.pic0_dds;
            media_changed = true;
        }
        else if (kind == "logo")
        {
            a.logo_png = make_logo_png(body.data(), body.size());
            if (a.logo_png.empty()) { send_err(fd, 400, "invalid logo image"); return; }
        }
        else if (kind == "music")
        {
            const bool is_at9 = body.size() > 12 && body[0] == 'R' && body[1] == 'I' &&
                                body[2] == 'F' && body[3] == 'F' &&
                                fname.size() > 4 && fname.compare(fname.size() - 4, 4, ".at9") == 0;
            if (is_at9)
                a.music_at9 = at9::trim(body, at9::kMaxMusicSeconds);
            else
            {
                std::string err;
                if (!net::convert_to_at9(body, fname.empty() ? "upload.mp3" : fname, a.music_at9, err))
                {
                    send_err(fd, 500, "audio conversion failed: " + err);
                    return;
                }
                a.music_at9 = at9::trim(a.music_at9, at9::kMaxMusicSeconds);
            }
            media_changed = true;
        }
        else
        {
            send_err(fd, 400, "invalid kind");
            return;
        }
        const WriteResult wr =
            write_forwarder(cfg_.forwarders_root, cfg_.app_template_root, f, a, direct_tpl);
        if (!wr.ok) { send_err(fd, 500, wr.error); return; }
        if (media_changed)
            uninstall_ps5_title(f.title_id);
        revision_.fetch_add(1);
        json::Value o = json::Value::object();
        o.set("ok", json::Value(true));
        send_json(fd, 200, o);
        return;
    }

    // Remaining POST endpoints take JSON body
    json::Value jbody;
    const std::string body_str(reinterpret_cast<const char *>(body.data()), body.size());
    if (method == "POST" && (!json::parse(body_str, jbody) || !jbody.is_object()))
    {
        send_err(fd, 400, "invalid JSON body");
        return;
    }

    if (method == "POST" && path == "/api/tiles/create")
    {
        Forwarder f;
        f.title_id = new_title_id(cfg_.forwarders_root);
        f.target = std::string(jbody.get("target").as_string());
        f.display_name = std::string(jbody.get("display_name").as_string());
        f.rom = std::string(jbody.get("rom").as_string());
        f.description = std::string(jbody.get("description").as_string());
        f.exit_after_game = jbody.get("exit_after_game").as_bool(true);
        const bool auto_art = jbody.get("auto_art").as_bool(true);
        if (f.target.empty() || f.display_name.empty())
        {
            send_err(fd, 400, "target and display_name are required");
            return;
        }
        Assets a;
        if (auto_art && !cfg_.steamgriddb_key.empty())
        {
            std::vector<sgdb::Game> games;
            if (sgdb::search(cfg_.steamgriddb_key, f.display_name, games).ok && !games.empty())
            {
                const long gid = games.front().id;
                std::vector<sgdb::Asset> list;
                std::vector<unsigned char> raw;
                if (sgdb::assets(cfg_.steamgriddb_key, sgdb::Kind::icon, gid, list).ok &&
                    !list.empty() && sgdb::download(list.front().url, raw).ok)
                {
                    a.icon_png = make_icon_png(raw.data(), raw.size());
                }
                raw.clear();
                list.clear();
                if (sgdb::assets(cfg_.steamgriddb_key, sgdb::Kind::background, gid, list).ok &&
                    !list.empty() && sgdb::download(list.front().url, raw).ok)
                {
                    a.pic0_dds = make_background_dds(raw.data(), raw.size());
                    a.pic1_dds = a.pic0_dds;
                }
                raw.clear();
                list.clear();
                if (sgdb::assets(cfg_.steamgriddb_key, sgdb::Kind::logo, gid, list).ok &&
                    !list.empty() && sgdb::download(list.front().url, raw).ok)
                {
                    a.logo_png = make_logo_png(raw.data(), raw.size());
                }
            }
            if (f.description.empty())
                f.description = net::fetch_game_description(f.display_name);
        }
        if (a.icon_png.empty())
        {
            // Fallback solid icon if SteamGridDB had none so creation never fails
            std::vector<unsigned char> rgba(64u * 64u * 4u, 255);
            for (std::size_t i = 0; i < 64u * 64u; ++i)
            {
                rgba[i * 4 + 0] = 24;
                rgba[i * 4 + 1] = 36;
                rgba[i * 4 + 2] = 68;
            }
            a.icon_png = make_icon_png_rgba(rgba.data(), 64, 64);
        }
        if (cfg_.icon_badge && !a.icon_png.empty())
            a.icon_png = stamp_platform_badge_png(a.icon_png, f.target,
                                                  paths::assets() + "/badges", f.badge);
        const WriteResult wr =
            write_forwarder(cfg_.forwarders_root, cfg_.app_template_root, f, a, direct_tpl);
        if (!wr.ok) { send_err(fd, 500, wr.error); return; }
        std::string attached_npwr;
        if (ra::supports_retroachievements(f.target))
            (void)ra::try_attach_existing_trophy_set(f, cfg_.forwarders_root, attached_npwr);
        revision_.fetch_add(1);
        json::Value o = json::Value::object();
        o.set("ok", json::Value(true));
        o.set("title_id", json::Value(f.title_id));
        send_json(fd, 200, o);
        return;
    }
    if (method == "POST" && path == "/api/tiles/update")
    {
        const std::string tid(jbody.get("title_id").as_string());
        Forwarder f;
        if (!valid_title_id(tid) || !load_forwarder(cfg_.forwarders_root + "/" + tid, f))
        {
            send_err(fd, 404, "tile not found");
            return;
        }
        const std::string name(jbody.get("display_name").as_string());
        if (!name.empty())
            f.display_name = name;
        if (jbody.find("description") != nullptr)
            f.description = std::string(jbody.get("description").as_string());
        const WriteResult wr =
            write_forwarder(cfg_.forwarders_root, cfg_.app_template_root, f, Assets{}, direct_tpl);
        if (!wr.ok) { send_err(fd, 500, wr.error); return; }
        revision_.fetch_add(1);
        json::Value o = json::Value::object();
        o.set("ok", json::Value(true));
        send_json(fd, 200, o);
        return;
    }
    if (method == "POST" && path == "/api/tiles/autofill")
    {
        const std::string tid(jbody.get("title_id").as_string());
        Forwarder f;
        if (!valid_title_id(tid) || !load_forwarder(cfg_.forwarders_root + "/" + tid, f))
        {
            send_err(fd, 404, "tile not found");
            return;
        }
        if (cfg_.steamgriddb_key.empty())
        {
            send_err(fd, 400, "SteamGridDB API key missing");
            return;
        }
        Assets a;
        std::string summary;
        std::vector<sgdb::Game> games;
        if (sgdb::search(cfg_.steamgriddb_key, f.display_name, games).ok && !games.empty())
        {
            const long gid = games.front().id;
            std::vector<sgdb::Asset> list;
            std::vector<unsigned char> raw;
            if (sgdb::assets(cfg_.steamgriddb_key, sgdb::Kind::icon, gid, list).ok &&
                !list.empty() && sgdb::download(list.front().url, raw).ok)
            {
                a.icon_png = make_icon_png(raw.data(), raw.size());
                if (!a.icon_png.empty())
                {
                    if (cfg_.icon_badge)
                        a.icon_png = stamp_platform_badge_png(a.icon_png, f.target,
                                                              paths::assets() + "/badges", f.badge);
                    summary += "Icon";
                }
            }
            raw.clear();
            list.clear();
            if (sgdb::assets(cfg_.steamgriddb_key, sgdb::Kind::background, gid, list).ok &&
                !list.empty() && sgdb::download(list.front().url, raw).ok)
            {
                a.pic0_dds = make_background_dds(raw.data(), raw.size());
                a.pic1_dds = a.pic0_dds;
                if (!a.pic0_dds.empty())
                    summary += summary.empty() ? "BG" : " + BG";
            }
            raw.clear();
            list.clear();
            if (sgdb::assets(cfg_.steamgriddb_key, sgdb::Kind::logo, gid, list).ok &&
                !list.empty() && sgdb::download(list.front().url, raw).ok)
            {
                a.logo_png = make_logo_png(raw.data(), raw.size());
                if (!a.logo_png.empty())
                    summary += summary.empty() ? "Logo" : " + Logo";
            }
        }
        const std::string desc = net::fetch_game_description(f.display_name);
        if (!desc.empty())
        {
            f.description = desc;
            summary += summary.empty() ? "Desc" : " + Desc";
        }
        const WriteResult wr =
            write_forwarder(cfg_.forwarders_root, cfg_.app_template_root, f, a, direct_tpl);
        if (!wr.ok) { send_err(fd, 500, wr.error); return; }
        if (!a.icon_png.empty() || !a.pic0_dds.empty())
            uninstall_ps5_title(f.title_id);
        revision_.fetch_add(1);
        json::Value o = json::Value::object();
        o.set("ok", json::Value(true));
        o.set("summary", json::Value(summary));
        send_json(fd, 200, o);
        return;
    }
    if (method == "POST" && path == "/api/tiles/apply-sgdb")
    {
        const std::string tid(jbody.get("title_id").as_string());
        const std::string kind(jbody.get("kind").as_string());
        const std::string url(jbody.get("url").as_string());
        Forwarder f;
        if (!valid_title_id(tid) || !load_forwarder(cfg_.forwarders_root + "/" + tid, f))
        {
            send_err(fd, 404, "tile not found");
            return;
        }
        std::vector<unsigned char> raw;
        const sgdb::Result dr = sgdb::download(url, raw);
        if (!dr.ok || raw.empty())
        {
            send_err(fd, 500, dr.error.empty() ? "download failed" : dr.error);
            return;
        }
        Assets a;
        bool media_changed = false;
        if (kind == "icon")
        {
            a.icon_png = make_icon_png(raw.data(), raw.size());
            if (a.icon_png.empty()) { send_err(fd, 400, "failed to decode icon image"); return; }
            if (cfg_.icon_badge)
                a.icon_png = stamp_platform_badge_png(a.icon_png, f.target,
                                                      paths::assets() + "/badges", f.badge);
            media_changed = true;
        }
        else if (kind == "background")
        {
            a.pic0_dds = make_background_dds(raw.data(), raw.size());
            if (a.pic0_dds.empty()) { send_err(fd, 400, "failed to decode background image"); return; }
            a.pic1_dds = a.pic0_dds;
            media_changed = true;
        }
        else if (kind == "logo")
        {
            a.logo_png = make_logo_png(raw.data(), raw.size());
            if (a.logo_png.empty()) { send_err(fd, 400, "failed to decode logo image"); return; }
        }
        const WriteResult wr =
            write_forwarder(cfg_.forwarders_root, cfg_.app_template_root, f, a, direct_tpl);
        if (!wr.ok) { send_err(fd, 500, wr.error); return; }
        if (media_changed)
            uninstall_ps5_title(f.title_id);
        revision_.fetch_add(1);
        json::Value o = json::Value::object();
        o.set("ok", json::Value(true));
        send_json(fd, 200, o);
        return;
    }
    if (method == "POST" && path == "/api/tiles/clear-art")
    {
        const std::string tid(jbody.get("title_id").as_string());
        const std::string kind(jbody.get("kind").as_string());
        Forwarder f;
        if (!valid_title_id(tid) || !load_forwarder(cfg_.forwarders_root + "/" + tid, f))
        {
            send_err(fd, 404, "tile not found");
            return;
        }
        Assets a;
        bool media_changed = false;
        if (kind == "background" || kind == "all")
        {
            a.remove_backgrounds = true;
            media_changed = true;
        }
        if (kind == "music" || kind == "all")
        {
            a.remove_music = true;
            media_changed = true;
        }
        if (kind == "logo" || kind == "all")
            a.remove_logo = true;
        if (kind == "description" || kind == "all")
            f.description.clear();
        const WriteResult wr =
            write_forwarder(cfg_.forwarders_root, cfg_.app_template_root, f, a, direct_tpl);
        if (!wr.ok) { send_err(fd, 500, wr.error); return; }
        if (media_changed)
            uninstall_ps5_title(f.title_id);
        revision_.fetch_add(1);
        json::Value o = json::Value::object();
        o.set("ok", json::Value(true));
        send_json(fd, 200, o);
        return;
    }
    if (method == "POST" && path == "/api/tiles/delete")
    {
        const std::string tid(jbody.get("title_id").as_string());
        if (!valid_title_id(tid) || !remove_forwarder(cfg_.forwarders_root, tid))
        {
            send_err(fd, 500, "could not delete tile");
            return;
        }
        revision_.fetch_add(1);
        json::Value o = json::Value::object();
        o.set("ok", json::Value(true));
        send_json(fd, 200, o);
        return;
    }

    send_err(fd, 404, "not found");
}

} // namespace fwd
