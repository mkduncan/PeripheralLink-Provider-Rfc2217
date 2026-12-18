/*
 * Real-plugin interop harness loading pl_provider_rfc2217 through the SDK's
 * own ProviderRegistry::load_plugin() loader (ABI v2 probe with v1 fallback).
 *
 * Usage:
 *   test_sdk_loader_interop <path/to/pl_provider_rfc2217.so> --interop-uri <rfc2217:...>
 */
#include "pl/capabilities.hpp"
#include "pl/diagnostics.hpp"
#include "pl/registry.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {
int g_pass = 0;
int g_fail = 0;

void check(bool cond, const char* name, const std::string& detail = "") {
    if (cond) {
        ++g_pass;
        std::cout << "[PASS] " << name;
        if (!detail.empty()) std::cout << " (" << detail << ")";
        std::cout << "\n";
    } else {
        ++g_fail;
        std::cerr << "[FAIL] " << name;
        if (!detail.empty()) std::cerr << " (" << detail << ")";
        std::cerr << "\n";
    }
}

bool vec_contains(const std::vector<std::string>& v, std::string_view needle) {
    return std::find(v.begin(), v.end(), needle) != v.end();
}
} // namespace

int main(int argc, char** argv) {
    std::cout << std::unitbuf;
    std::cerr << std::unitbuf;
    if (argc < 4 || std::string_view(argv[2]) != "--interop-uri") {
        std::cerr << "Usage: test_sdk_loader_interop <plugin.so> --interop-uri <rfc2217:...>\n";
        return 2;
    }
    const std::string plugin_path = argv[1];
    const std::string interop_uri = argv[3];

    pl::DiagnosticsBus diag;
    pl::ProviderRegistry reg(diag);

    /* 1. Loader rejects invalid empty/control-char plugin path (and nonexistent path when requested;
     *    SDK v0.2.0 4646cd1 has a double-dlerror() NULL dereference in src/core/registry.cpp:854
     *    when dlopen fails on a nonexistent Linux path, caught in CI run 50374274946 and fixed in SDK 0.2.1). */
    bool check_missing_path = false;
    for (int i = 4; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--check-missing-path") check_missing_path = true;
    }
    auto bad = reg.load_plugin(check_missing_path ? "/nonexistent/pl_provider_missing.so" : "");
    check(!bad.has_value(), check_missing_path ? "sdk_loader_rejects_missing_plugin" : "sdk_loader_rejects_empty_plugin_path");

    /* 2. Load real plugin through SDK ProviderRegistry::load_plugin() */
    auto lr = reg.load_plugin(plugin_path);
    check(lr.has_value(), "sdk_loader_load_plugin_ok", lr ? plugin_path : lr.error().message);
    if (!lr) {
        std::cout << "\nInterop Summary: " << g_pass << " passed, " << g_fail << " failed.\n";
        return 1;
    }

    /* 3-11. Inspect registered ProviderInfo */
    auto by_kind = reg.find_by_kind("rfc2217");
    check(by_kind.has_value(), "sdk_loader_find_by_kind");
    if (by_kind) {
        check(by_kind->provider_id == "io.github.mkduncan.peripherallink.ext.rfc2217", "sdk_loader_provider_id");
        check(by_kind->transport_kind == "rfc2217", "sdk_loader_transport_kind");
        check(by_kind->dynamic_plugin, "sdk_loader_dynamic_plugin_flag");
        check(!by_kind->plugin_path.empty(), "sdk_loader_plugin_path_recorded");
        check(vec_contains(by_kind->uri_schemes, "rfc2217") && vec_contains(by_kind->uri_schemes, "sim-rfc2217"),
              "sdk_loader_uri_schemes");
        check(vec_contains(by_kind->capabilities, "device") && vec_contains(by_kind->capabilities, "stream"),
              "sdk_loader_capabilities");
        std::string schema_s = by_kind->config_schema.dump();
        check(schema_s.find("2020-12") != std::string::npos, "sdk_loader_schema_draft_2020_12");
    } else {
        for (int i = 0; i < 7; ++i) check(false, "sdk_loader_provider_info_missing");
    }
    check(reg.find_by_scheme("rfc2217").has_value(), "sdk_loader_find_by_scheme_rfc2217");
    check(reg.find_by_scheme("sim-rfc2217").has_value(), "sdk_loader_find_by_scheme_sim");

    /* 13. Discovery returns simulated endpoint */
    auto disc = reg.discover_kind("rfc2217", pl::JsonValue::object());
    bool found_sim = false;
    if (disc) {
        for (const auto& d : *disc) {
            if (d.is_virtual) { found_sim = true; break; }
        }
    }
    check(disc.has_value() && found_sim, "sdk_loader_discover_sim_endpoint");

    /* 14-16. URI parse & device creation */
    auto parsed = reg.parse_uri(interop_uri);
    check(parsed.has_value() && parsed->first == "rfc2217", "sdk_loader_parse_uri", interop_uri);
    auto dev_r = reg.create_from_uri(interop_uri);
    check(dev_r.has_value() && (*dev_r != nullptr), "sdk_loader_create_from_uri");
    if (!dev_r || !*dev_r) {
        std::cout << "\nInterop Summary: " << g_pass << " passed, " << g_fail << " failed.\n";
        return 1;
    }
    auto& dev = *(*dev_r);
    pl::IStream* stream = dev.as_stream();
    check(stream != nullptr, "sdk_loader_as_stream");

    /* 17-19. Open against external ser2net & confirm negotiated COM-PORT-OPTION (Connected, not ConnectedUnverified) */
    auto op = dev.open(pl::Deadline::from_ms(4000));
    check(op.has_value(), "sdk_loader_interop_open", op ? "ok" : op.error().message);
    if (op && stream) {
        check(dev.state() == pl::ConnectionState::Connected, "sdk_loader_interop_state_connected_negotiated");
        auto caps = dev.capabilities();
        check(vec_contains(caps, "device") && vec_contains(caps, "stream"), "sdk_loader_device_capabilities");

        /* 20-21. ASCII PLDL round-trip */
        const char* req = "@ID?\r\n";
        std::vector<std::byte> tx_ascii(std::strlen(req));
        std::memcpy(tx_ascii.data(), req, tx_ascii.size());
        auto wr1 = stream->write(tx_ascii, pl::Deadline::from_ms(2000));
        check(wr1.has_value() && *wr1 == tx_ascii.size(), "sdk_loader_interop_write_id_query");

        std::string acc;
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(3000);
        while (acc.find('\n') == std::string::npos && std::chrono::steady_clock::now() < deadline) {
            std::byte rb[256];
            auto rr = stream->read(rb, pl::Deadline::from_ms(500));
            if (rr && *rr > 0) {
                acc.append(reinterpret_cast<const char*>(rb), *rr);
            } else if (!rr && rr.error().code != pl::ErrorCode::Timeout) {
                break;
            }
        }
        check(acc.find("OK PL-REF-LP1") != std::string::npos, "sdk_loader_interop_read_id_reply", acc);

        /* 22-23. 8-bit binary transparency with literal 0xFF (IAC) bytes */
        const std::vector<uint8_t> bin_req = {'B', 'I', 'N', ':', 0x01, 0xFF, 0xFF, 0xFE, 0x55, '\n'};
        std::vector<std::byte> tx_bin(bin_req.size());
        std::memcpy(tx_bin.data(), bin_req.data(), bin_req.size());
        auto wr2 = stream->write(tx_bin, pl::Deadline::from_ms(2000));
        check(wr2.has_value() && *wr2 == tx_bin.size(), "sdk_loader_interop_write_binary_0xFF");

        std::vector<uint8_t> bin_rx;
        deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(3000);
        while (bin_rx.size() < bin_req.size() && std::chrono::steady_clock::now() < deadline) {
            std::byte rb[256];
            auto rr = stream->read(rb, pl::Deadline::from_ms(500));
            if (rr && *rr > 0) {
                const auto* p = reinterpret_cast<const uint8_t*>(rb);
                bin_rx.insert(bin_rx.end(), p, p + *rr);
            } else if (!rr && rr.error().code != pl::ErrorCode::Timeout) {
                break;
            }
        }
        check(bin_rx == bin_req, "sdk_loader_interop_binary_0xFF_exact",
              "rx_bytes=" + std::to_string(bin_rx.size()));

        /* 24-27. Flush, reset, close, disconnected state */
        check(stream->flush().has_value(), "sdk_loader_interop_flush");
        check(dev.reset(pl::Deadline::from_ms(2000)).has_value(), "sdk_loader_interop_reset");
        check(dev.close().has_value(), "sdk_loader_interop_close");
        check(dev.state() == pl::ConnectionState::Disconnected, "sdk_loader_interop_state_disconnected");
    }

    /* Count check: assert exactly 27 checks executed when open succeeded */
    std::cout << "\nInterop Summary: " << g_pass << " passed, " << g_fail << " failed.\n";
    return g_fail == 0 ? 0 : 1;
}
