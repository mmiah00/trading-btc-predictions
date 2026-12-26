#include "exchanges.hpp"
#include "kalshi.hpp"
#include "util.hpp"
#include <csignal>
#include <cstring>

using namespace std::chrono_literals;

static std::string clock_status() {
    std::string out;
    if (FILE* p = popen("chronyc -c tracking 2>/dev/null", "r")) {
        char b[512];
        while (fgets(b, sizeof b, p)) out += b;
        pclose(p);
    }
    while (!out.empty() && out.back() == '\n') out.pop_back();
    return out;
}

int main(int argc, char** argv) {
    std::string home = getenv("HOME") ? getenv("HOME") : ".";
    std::string data = "data/raw", key_id = home + "/.kalshi/key_id", key = home + "/.kalshi/private_key.pem";
    int duration = 0;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (i + 1 < argc && a == "--data-dir") data = argv[++i];
        else if (i + 1 < argc && a == "--key-id-file") key_id = argv[++i];
        else if (i + 1 < argc && a == "--private-key-file") key = argv[++i];
        else if (i + 1 < argc && a == "--duration") duration = std::atoi(argv[++i]);
        else {
            std::fprintf(stderr, "usage: recorder [--data-dir DIR] [--key-id-file F] [--private-key-file F] [--duration SECONDS]\n");
            return 2;
        }
    }
    try {
        Signer signer(key_id, key);
        asio::io_context io(1);
        asio::ssl::context tls(asio::ssl::context::tls_client);
        tls.set_default_verify_paths();
        Writer writer(data);
        Context ctx{io, tls, writer};

        KalshiMarkets markets(ctx, signer);
        KalshiDiscovery discovery(ctx, markets);
        KalshiReference reference(ctx, signer, [&] { discovery.poll_soon(); });
        Coinbase coinbase(ctx);
        Kraken kraken(ctx);
        auto others = make_simple_feeds(ctx);
        writer.event("start", "recorder", 0);
        markets.start();
        reference.start();
        coinbase.start();
        kraken.start();
        for (auto& f : others) f->start();
        discovery.start();

        asio::signal_set signals(io, SIGINT, SIGTERM);
        signals.async_wait([&](auto ec, int) { if (!ec) io.stop(); });
        // For testing and maintenance: SIGUSR1 requests fresh books, SIGUSR2 reconnects every feed.
        asio::signal_set control(io, SIGUSR1, SIGUSR2);
        std::function<void()> wait_control = [&] {
            control.async_wait([&](auto ec, int sig) {
                if (ec) return;
                if (sig == SIGUSR1) markets.snapshot_all("signal");
                else for (Feed* f : std::initializer_list<Feed*>{&markets, &reference, &coinbase, &kraken}) f->reconnect("signal");
                if (sig == SIGUSR2) for (auto& f : others) f->reconnect("signal");
                wait_control();
            });
        };
        wait_control();
        asio::steady_timer limit(io);
        if (duration > 0) {
            limit.expires_after(std::chrono::seconds(duration));
            limit.async_wait([&](auto ec) { if (!ec) io.stop(); });
        }

        // Once a minute: clock offset, disk space, message counts. Off the network thread.
        std::jthread upkeep([&](std::stop_token st) {
            for (int s = 0; !st.stop_requested(); ++s) {
                if (writer.failed()) { io.stop(); return; }
                if (s % 60 == 0) {
                    writer.event("clock", "chrony", 0, json_quote(clock_status()));
                    std::error_code ec;
                    auto space = std::filesystem::space(data, ec);
                    if (!ec) {
                        writer.event("disk_free_bytes", "recorder", 0, std::to_string(space.available));
                        if (space.available < (3ull << 30)) log_line("WARNING: less than 3 GB of disk space left");
                    }
                    if (s) {
                        std::string l = "last minute:";
                        for (auto& [k, v] : writer.take_counts()) l += " " + k + "=" + std::to_string(v);
                        log_line(l);
                    }
                }
                std::this_thread::sleep_for(1s);
            }
        });

        io.run();
        upkeep.request_stop();
        upkeep.join();
        writer.event("stop", "recorder", 0);
        writer.close();
        log_line(writer.failed() ? "stopped after a write failure" : "stopped cleanly");
        return writer.failed() ? 1 : 0;
    } catch (const std::exception& e) {
        log_line(std::string("FATAL: ") + e.what());
        return 1;
    }
}
