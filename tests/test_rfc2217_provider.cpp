/*
 * Standalone Out-of-Tree ABI, Wire Protocol, Conformance, and Loopback TCP Test Suite
 * for PeripheralLink-Provider-Rfc2217.
 *
 * Strictly includes ONLY public pl/extension_abi.h (zero private SDK headers).
 */

#include "pl/extension_abi.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <new>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#if defined(_WIN32)
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #include <windows.h>
  #include <winsock2.h>
  #include <ws2tcpip.h>
#else
  #include <arpa/inet.h>
  #include <dlfcn.h>
  #include <netdb.h>
  #include <netinet/in.h>
  #include <signal.h>
  #include <sys/select.h>
  #include <sys/socket.h>
  #include <unistd.h>
#endif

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

std::atomic<int> g_diag_count{0};

void test_emit_diag(void*, int32_t, const char*, const char*, int32_t, int64_t, uint64_t, const char*, const char*) {
    g_diag_count.fetch_add(1);
}

int32_t throwing_schema_validator_oom(void*, const char*, const char*, char*, size_t) {
    throw std::bad_alloc();
}

int32_t throwing_schema_validator_runtime(void*, const char*, const char*, char*, size_t) {
    throw std::runtime_error("simulated host exception");
}

bool always_cancelled(void*) { return true; }
bool never_cancelled(void*) { return false; }

struct CancelAfterCalls {
    int allow_calls{0};
    int calls{0};
};

bool cancel_after_calls(void* ctx) {
    auto* st = static_cast<CancelAfterCalls*>(ctx);
    return (++st->calls) > st->allow_calls;
}

template <typename SockT>
void close_test_socket(SockT s) {
#if defined(_WIN32)
    if (s != INVALID_SOCKET) closesocket(s);
#else
    if (s >= 0) ::close(s);
#endif
}

/* Strip Telnet / RFC 2217 control frames and unescape 0xFF 0xFF -> 0xFF */
std::vector<uint8_t> strip_telnet_wire(const std::vector<uint8_t>& wire) {
    enum class St { Data, Iac, Neg, Sb, SbIac } st = St::Data;
    std::vector<uint8_t> out;
    out.reserve(wire.size());
    for (uint8_t b : wire) {
        switch (st) {
            case St::Data:
                if (b == 0xFF) st = St::Iac;
                else out.push_back(b);
                break;
            case St::Iac:
                if (b == 0xFF) { out.push_back(0xFF); st = St::Data; }
                else if (b == 0xFB || b == 0xFC || b == 0xFD || b == 0xFE) st = St::Neg;
                else if (b == 0xFA) st = St::Sb;
                else st = St::Data;
                break;
            case St::Neg:
                st = St::Data;
                break;
            case St::Sb:
                if (b == 0xFF) st = St::SbIac;
                break;
            case St::SbIac:
                if (b == 0xFF) st = St::Sb;
                else if (b == 0xF0) st = St::Data;
                else if (b == 0xFA) st = St::Sb;
                else st = St::Data;
                break;
        }
    }
    return out;
}

bool find_bytes(const std::vector<uint8_t>& haystack, const std::vector<uint8_t>& needle) {
    if (needle.empty() || needle.size() > haystack.size()) return false;
    for (size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
        if (std::memcmp(haystack.data() + i, needle.data(), needle.size()) == 0) {
            return true;
        }
    }
    return false;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "Usage: test_rfc2217_provider <path/to/pl_provider_rfc2217.dll|.so> [--interop-uri <rfc2217:...>] \n";
        return 2;
    }
    const char* lib_path = argv[1];
    const char* interop_uri = nullptr;
    if (argc >= 4 && std::string_view(argv[2]) == "--interop-uri") {
        interop_uri = argv[3];
    }

#if defined(_WIN32)
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);

    HMODULE mod = LoadLibraryA(lib_path);
    check(mod != nullptr, "dynamic_load_library", lib_path);
    if (!mod) return 1;
    auto init_fn = reinterpret_cast<PlProviderV1InitFn>(GetProcAddress(mod, PL_PLUGIN_ENTRY_SYMBOL));
#else
    void* mod = dlopen(lib_path, RTLD_NOW | RTLD_LOCAL);
    check(mod != nullptr, "dynamic_load_library", lib_path);
    if (!mod) return 1;
    auto init_fn = reinterpret_cast<PlProviderV1InitFn>(dlsym(mod, PL_PLUGIN_ENTRY_SYMBOL));
#endif
    check(init_fn != nullptr, "resolve_entry_symbol", PL_PLUGIN_ENTRY_SYMBOL);
    if (!init_fn) return 1;

    /* 1. Reject mismatched host ABI version */
    {
        PlHostApiV1 bad_host{};
        bad_host.struct_size = sizeof(PlHostApiV1);
        bad_host.abi_version = 99;
        PlProviderDescriptorV1 tmp{};
        check(init_fn(&bad_host, &tmp) == PL_ERR_VERSION_MISMATCH, "rejects_abi_version_mismatch");
    }

    /* 2. Initialize provider cleanly */
    PlHostApiV1 host{};
    host.struct_size = sizeof(PlHostApiV1);
    host.abi_version = PL_EXTENSION_ABI_VERSION;
    host.emit_diagnostic = &test_emit_diag;

    PlProviderDescriptorV1 desc{};
    int32_t rc = init_fn(&host, &desc);
    check(rc == PL_OK, "provider_v1_init_ok");
    check(desc.struct_size == sizeof(PlProviderDescriptorV1), "descriptor_struct_size");
    check(desc.abi_version == PL_EXTENSION_ABI_VERSION, "descriptor_abi_version");
    check(std::string_view(desc.provider_id) == "io.github.mkduncan.peripherallink.ext.rfc2217", "provider_id");
    check(std::string_view(desc.transport_kind) == "rfc2217", "transport_kind");
    check(desc.uri_schemes && std::string_view(desc.uri_schemes[0]) == "rfc2217" &&
          std::string_view(desc.uri_schemes[1]) == "sim-rfc2217" && desc.uri_schemes[2] == nullptr,
          "uri_schemes");
    check(desc.capabilities && std::string_view(desc.capabilities[0]) == "device" &&
          std::string_view(desc.capabilities[1]) == "stream" && desc.capabilities[2] == nullptr,
          "capabilities");
    check(desc.config_schema_json &&
          std::string_view(desc.config_schema_json).find("2020-12") != std::string_view::npos,
          "schema_draft_2020_12");
    check(g_diag_count.load() > 0, "emitted_init_diagnostic");

    /* Optional third-party RFC 2217 server interop mode (e.g., ser2net over Linux PTY) */
    if (interop_uri != nullptr) {
        char cfg[1024] = {};
        size_t len = sizeof(cfg);
        check(desc.parse_uri(desc.provider_ctx, interop_uri, cfg, &len) == PL_OK,
              "interop_parse_uri", interop_uri);
        PlTransportHandle h = nullptr;
        check(desc.create_instance(desc.provider_ctx, cfg, &h) == PL_OK && h != nullptr,
              "interop_create_instance");
        int64_t os_err = 0;
        int32_t orc = desc.device_vtable->open(h, 4000, &never_cancelled, nullptr, &os_err);
        check(orc == PL_OK, "interop_open_external_rfc2217_server",
              "rc=" + std::to_string(orc) + " os_err=" + std::to_string(os_err));
        if (orc == PL_OK) {
            int32_t st = desc.device_vtable->get_state(h);
            char info[2048] = {};
            size_t ilen = sizeof(info);
            check(desc.device_vtable->get_info_json(h, info, &ilen) == PL_OK, "interop_get_info_json");
            std::string_view info_sv(info, ilen);
            check(st == 1 && info_sv.find("\"com_port_negotiated\":true") != std::string_view::npos,
                  "interop_rfc2217_com_port_negotiated", std::string(info_sv));

            /* 1. ASCII PLDL round-trip through external RFC 2217 server -> kernel PTY -> responder */
            const char* req = "@ID?\r\n";
            size_t written = 0;
            check(desc.stream_vtable->write(
                      h, reinterpret_cast<const uint8_t*>(req), std::strlen(req),
                      &written, 2000, &never_cancelled, nullptr, &os_err) == PL_OK &&
                  written == std::strlen(req),
                  "interop_write_id_query");

            std::string acc;
            auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(3000);
            while (acc.find('\n') == std::string::npos && std::chrono::steady_clock::now() < deadline) {
                uint8_t rb[256] = {};
                size_t got = 0;
                int32_t rrc = desc.stream_vtable->read(h, rb, sizeof(rb), &got, 500, &never_cancelled, nullptr, &os_err);
                if (rrc == PL_OK && got > 0) {
                    acc.append(reinterpret_cast<const char*>(rb), got);
                } else if (rrc != PL_ERR_TIMEOUT) {
                    break;
                }
            }
            check(acc.find("OK PL-REF-LP1") != std::string::npos, "interop_read_id_reply", acc);

            /* 2. 8-bit binary transparency with literal 0xFF (IAC) bytes through external RFC 2217 server */
            const std::vector<uint8_t> bin_req = {'B', 'I', 'N', ':', 0x01, 0xFF, 0xFF, 0xFE, 0x55, '\n'};
            written = 0;
            check(desc.stream_vtable->write(
                      h, bin_req.data(), bin_req.size(),
                      &written, 2000, &never_cancelled, nullptr, &os_err) == PL_OK &&
                  written == bin_req.size(),
                  "interop_write_binary_with_0xFF");

            std::vector<uint8_t> bin_rx;
            deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(3000);
            while (bin_rx.size() < bin_req.size() && std::chrono::steady_clock::now() < deadline) {
                uint8_t rb[256] = {};
                size_t got = 0;
                int32_t rrc = desc.stream_vtable->read(h, rb, sizeof(rb), &got, 500, &never_cancelled, nullptr, &os_err);
                if (rrc == PL_OK && got > 0) {
                    bin_rx.insert(bin_rx.end(), rb, rb + got);
                } else if (rrc != PL_ERR_TIMEOUT) {
                    break;
                }
            }
            check(bin_rx == bin_req, "interop_binary_0xFF_roundtrip_exact",
                  "rx_bytes=" + std::to_string(bin_rx.size()));

            ilen = sizeof(info);
            check(desc.device_vtable->get_info_json(h, info, &ilen) == PL_OK, "interop_final_info_json");
            std::string_view final_info(info, ilen);
            check(final_info.find("\"iac_escapes_tx\":0") == std::string_view::npos &&
                  final_info.find("\"iac_unescapes_rx\":0") == std::string_view::npos,
                  "interop_iac_escape_counters_nonzero", std::string(final_info));

            check(desc.stream_vtable->flush(h, &os_err) == PL_OK, "interop_flush");
            check(desc.device_vtable->reset(h, 2000, &os_err) == PL_OK, "interop_reset");
            check(desc.device_vtable->close(h) == PL_OK, "interop_close");
        }
        desc.destroy_instance(desc.provider_ctx, h);
        check(desc.shutdown(desc.provider_ctx) == PL_OK, "interop_provider_shutdown");
#if defined(_WIN32)
        FreeLibrary(mod);
        WSACleanup();
#else
        dlclose(mod);
#endif
        std::cout << "\nInterop Summary: " << g_pass << " passed, " << g_fail << " failed.\n";
        return g_fail == 0 ? 0 : 1;
    }

    /* 3. Discovery */
    {
        char buf[4096] = {};
        size_t len = sizeof(buf);
        rc = desc.discover(desc.provider_ctx, "{}", buf, &len);
        check(rc == PL_OK && std::string_view(buf, len).find("sim-rfc2217") != std::string_view::npos,
              "discover_virtual_endpoint");
    }

    /* 4. URI parser positive & negative tests */
    {
        char cfg[1024] = {};
        size_t len = sizeof(cfg);
        rc = desc.parse_uri(desc.provider_ctx, "sim-rfc2217:192.0.2.10:2217@115200,8N1,none", cfg, &len);
        check(rc == PL_OK && std::string_view(cfg, len).find("\"virtual\":true") != std::string_view::npos,
              "parse_sim_uri");

        len = sizeof(cfg);
        rc = desc.parse_uri(desc.provider_ctx, "rfc2217:[2001:db8::10]:2218@9600,7E2,rtscts", cfg, &len);
        check(rc == PL_OK &&
              std::string_view(cfg, len).find("\"host\":\"2001:db8::10\"") != std::string_view::npos &&
              std::string_view(cfg, len).find("\"port\":2218") != std::string_view::npos &&
              std::string_view(cfg, len).find("\"baud_rate\":9600") != std::string_view::npos &&
              std::string_view(cfg, len).find("\"parity\":\"E\"") != std::string_view::npos &&
              std::string_view(cfg, len).find("\"flow_control\":\"rtscts\"") != std::string_view::npos,
              "parse_ipv6_and_serial_params");

        /* Buffer-too-small behavior */
        size_t tiny = 4;
        rc = desc.parse_uri(desc.provider_ctx, "rfc2217:192.0.2.10", cfg, &tiny);
        check(rc == PL_ERR_BUFFER_TOO_SMALL && tiny > 4, "parse_uri_buffer_too_small");

        /* Negative URI cases */
        const char* bad_uris[] = {
            "",
            "rfc2217:",
            "rfc2217://",
            "sim-rfc2217:",
            "rfc2217:192.0.2.10:2217\r\nINJECT",
            "rfc2217:192.0.2.10:0",
            "rfc2217:192.0.2.10:70000",
            "rfc2217:192.0.2.10:abc",
            "rfc2217:192.0.2.10:",
            "rfc2217:192.0.2.10:2217@",
            "rfc2217:192.0.2.10:2217@99999999",
            "rfc2217:192.0.2.10:2217@115200,9N1",
            "rfc2217:192.0.2.10:2217@115200,8N1,bogus",
            "rfc2217:2001:db8::10",
            "rfc2217:[invalid"
        };
        bool all_bad_rejected = true;
        for (const char* u : bad_uris) {
            size_t bl = sizeof(cfg);
            if (desc.parse_uri(desc.provider_ctx, u, cfg, &bl) == PL_OK) {
                all_bad_rejected = false;
                std::cerr << "  Unexpectedly accepted bad URI: " << u << "\n";
            }
        }
        check(all_bad_rejected, "rejects_all_malformed_and_injected_uris");
    }

    /* 5. Config validation rejection */
    {
        char err[256] = {};
        check(desc.validate_config(desc.provider_ctx, "{}", err, sizeof(err)) != PL_OK, "rejects_empty_config");
        check(desc.validate_config(desc.provider_ctx, "{\"__invalid_empty__\":true}", err, sizeof(err)) != PL_OK,
              "rejects_missing_host_config");
        check(desc.validate_config(desc.provider_ctx, "{\"host\":\"192.0.2.10\",\"port\":99999}", err, sizeof(err)) != PL_OK,
              "rejects_out_of_range_port");
        check(desc.validate_config(desc.provider_ctx, "{\"host\":\"192.0.2.10\",\"parity\":\"Z\"}", err, sizeof(err)) != PL_OK,
              "rejects_invalid_parity");
    }

    /* 6. Virtual V1 RFC 2217 full lifecycle + 0xFF IAC escaping in BOTH baud subneg (115199 = 0x0001C1FF) and 256-byte binary data */
    {
        char cfg[1024] = {};
        size_t len = sizeof(cfg);
        rc = desc.parse_uri(desc.provider_ctx, "sim-rfc2217:192.0.2.10:2217@115199,7E2,rtscts", cfg, &len);
        check(rc == PL_OK, "parse_sim_uri_with_0xff_baud");

        PlTransportHandle h = nullptr;
        check(desc.create_instance(desc.provider_ctx, cfg, &h) == PL_OK && h != nullptr, "create_virtual_instance");
        int64_t os_err = 0;
        check(desc.device_vtable->open(h, 1000, &never_cancelled, nullptr, &os_err) == PL_OK, "open_virtual_clean");
        check(desc.device_vtable->open(h, 500, &never_cancelled, nullptr, &os_err) == PL_ERR_ALREADY_OPEN, "rejects_double_open");
        check(desc.device_vtable->get_state(h) == 1, "state_connected");

        /* Inspect negotiated RFC 2217 telemetry (proving 0xFF baud subneg escaped & decoded!) */
        char info[4096] = {};
        size_t info_len = sizeof(info);
        check(desc.device_vtable->get_info_json(h, info, &info_len) == PL_OK, "get_info_json");
        std::string_view info_sv(info, info_len);
        check(info_sv.find("\"com_port_negotiated\":true") != std::string_view::npos &&
              info_sv.find("\"binary_negotiated\":true") != std::string_view::npos &&
              info_sv.find("\"baud_rate\":115199") != std::string_view::npos &&
              info_sv.find("\"data_bits\":7") != std::string_view::npos &&
              info_sv.find("\"parity\":\"E\"") != std::string_view::npos &&
              info_sv.find("\"stop_bits\":2") != std::string_view::npos &&
              info_sv.find("\"flow_control\":\"rtscts\"") != std::string_view::npos &&
              info_sv.find("\"modem_state\":176") != std::string_view::npos,
              "rfc2217_subnegotiation_state_verified", std::string(info_sv));

        /* @ID? command */
        const char* id_cmd = "@ID?\r\n";
        size_t written = 0;
        check(desc.stream_vtable->write(h, reinterpret_cast<const uint8_t*>(id_cmd), std::strlen(id_cmd),
                                        &written, 1000, &never_cancelled, nullptr, &os_err) == PL_OK &&
              written == std::strlen(id_cmd), "write_id_cmd");
        uint8_t rx[512] = {};
        size_t nread = 0;
        check(desc.stream_vtable->read(h, rx, sizeof(rx), &nread, 1000, &never_cancelled, nullptr, &os_err) == PL_OK &&
              std::string_view(reinterpret_cast<const char*>(rx), nread).find("PL-REF-LP1") != std::string_view::npos,
              "read_id_reply");

        /* Full 8-bit binary transparency 0x00..0xFF TX + CRC-32 + RX round-trip */
        std::vector<uint8_t> put_cmd;
        std::string hdr = "@PUT bin256 256\r\n";
        put_cmd.insert(put_cmd.end(), hdr.begin(), hdr.end());
        for (int b = 0; b < 256; ++b) put_cmd.push_back(static_cast<uint8_t>(b));

        written = 0;
        check(desc.stream_vtable->write(h, put_cmd.data(), put_cmd.size(), &written, 1000,
                                        &never_cancelled, nullptr, &os_err) == PL_OK &&
              written == put_cmd.size(), "write_256_binary_payload");

        nread = 0;
        check(desc.stream_vtable->read(h, rx, sizeof(rx), &nread, 1000, &never_cancelled, nullptr, &os_err) == PL_OK &&
              std::string_view(reinterpret_cast<const char*>(rx), nread).find("OK STORED bin256 256 29058C73") != std::string_view::npos,
              "verify_256_binary_crc32_tx");

        /* Fetch back raw 256 bytes over IAC-escaped server->client wire */
        const char* getbin = "@GETBIN bin256\r\n";
        check(desc.stream_vtable->write(h, reinterpret_cast<const uint8_t*>(getbin), std::strlen(getbin),
                                        &written, 1000, &never_cancelled, nullptr, &os_err) == PL_OK,
              "write_getbin_cmd");
        uint8_t bin_rx[256] = {};
        size_t bin_got = 0;
        check(desc.stream_vtable->read(h, bin_rx, sizeof(bin_rx), &bin_got, 1000, &never_cancelled, nullptr, &os_err) == PL_OK &&
              bin_got == 256, "read_256_binary_rx");
        bool exact_256 = (bin_got == 256);
        for (size_t i = 0; i < 256 && exact_256; ++i) {
            if (bin_rx[i] != static_cast<uint8_t>(i)) exact_256 = false;
        }
        check(exact_256, "binary_transparency_0x00_to_0xFF_bit_exact");

        /* Pre-cancelled cancellation check */
        nread = 0;
        check(desc.stream_vtable->read(h, rx, sizeof(rx), &nread, 1000, &always_cancelled, nullptr, &os_err) == PL_ERR_CANCELLED,
              "stream_read_cancellation");

        /* Drain, flush, reset, double-close */
        check(desc.stream_vtable->drain(h, 1000, &never_cancelled, nullptr, &os_err) == PL_OK, "stream_drain");
        check(desc.stream_vtable->flush(h, &os_err) == PL_OK, "stream_flush");
        check(desc.device_vtable->reset(h, 1000, &os_err) == PL_OK, "device_reset");
        check(desc.device_vtable->close(h) == PL_OK, "device_close");
        check(desc.device_vtable->close(h) == PL_OK, "device_idempotent_reclose");
        desc.destroy_instance(desc.provider_ctx, h);
    }

    /* 7. Real OS Loopback TCP RFC 2217 Test (virtual=false) */
    {
        auto listen_fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        check(listen_fd >= 0
#if defined(_WIN32)
              && listen_fd != INVALID_SOCKET
#endif
              , "loopback_server_socket");

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        int brc = bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        int lrc = listen(listen_fd, 1);
        socklen_t alen = sizeof(addr);
        getsockname(listen_fd, reinterpret_cast<sockaddr*>(&addr), &alen);
        uint16_t port = ntohs(addr.sin_port);
        check(brc == 0 && lrc == 0 && port != 0, "loopback_server_listening", "127.0.0.1:" + std::to_string(port));

        std::vector<uint8_t> captured_wire;
        std::atomic<bool> server_saw_ff_escaped{false};

        std::thread srv([&]() {
            auto client = accept(listen_fd, nullptr, nullptr);
#if defined(_WIN32)
            if (client == INVALID_SOCKET) return;
#else
            if (client < 0) return;
#endif
            /* Send server RFC 2217 handshake + modemstate notification */
            const uint8_t srv_init[] = {
                0xFF, 0xFB, 0x2C,                         /* IAC WILL COM-PORT */
                0xFF, 0xFD, 0x2C,                         /* IAC DO COM-PORT */
                0xFF, 0xFB, 0x00,                         /* IAC WILL BINARY */
                0xFF, 0xFD, 0x00,                         /* IAC DO BINARY */
                0xFF, 0xFA, 0x2C, 101, 0x00, 0x00, 0xE1, 0x00, 0xFF, 0xF0, /* SET-BAUDRATE ack 57600 */
                0xFF, 0xFA, 0x2C, 107, 0xB0, 0xFF, 0xF0   /* NOTIFY-MODEMSTATE DCD|DSR|CTS */
            };
            (void)::send(client, reinterpret_cast<const char*>(srv_init), static_cast<int>(sizeof(srv_init)), 0);

            /* Receive client handshake + 256-byte binary payload (257 wire bytes with 0xFF 0xFF) */
            uint8_t buf[2048];
            while (true) {
                auto got = ::recv(client, reinterpret_cast<char*>(buf), sizeof(buf), 0);
                if (got <= 0) break;
                captured_wire.insert(captured_wire.end(), buf, buf + got);
                /* Detect 256-byte sequence ending with 0xFE 0xFF 0xFF */
                const std::vector<uint8_t> tail = {0xFC, 0xFD, 0xFE, 0xFF, 0xFF};
                if (find_bytes(captured_wire, tail)) {
                    server_saw_ff_escaped.store(true);
                    /* Echo back all 256 byte values (0x00..0xFF) with 0xFF escaped as 0xFF 0xFF! */
                    std::vector<uint8_t> echo_wire;
                    echo_wire.reserve(257);
                    for (int b = 0; b < 256; ++b) {
                        echo_wire.push_back(static_cast<uint8_t>(b));
                        if (b == 0xFF) echo_wire.push_back(0xFF);
                    }
                    (void)::send(client, reinterpret_cast<const char*>(echo_wire.data()),
                                 static_cast<int>(echo_wire.size()), 0);
                    break;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
#if defined(_WIN32)
            closesocket(client);
            closesocket(listen_fd);
#else
            ::close(client);
            ::close(listen_fd);
#endif
        });

        std::string uri = "rfc2217:127.0.0.1:" + std::to_string(port) + "@57600,8E1,rtscts";
        char cfg[1024] = {};
        size_t len = sizeof(cfg);
        check(desc.parse_uri(desc.provider_ctx, uri.c_str(), cfg, &len) == PL_OK, "parse_live_tcp_uri");

        PlTransportHandle h = nullptr;
        check(desc.create_instance(desc.provider_ctx, cfg, &h) == PL_OK && h != nullptr, "create_live_tcp_instance");
        int64_t os_err = 0;
        check(desc.device_vtable->open(h, 2000, &never_cancelled, nullptr, &os_err) == PL_OK, "open_live_tcp_rfc2217");

        std::vector<uint8_t> payload(256);
        for (int b = 0; b < 256; ++b) payload[static_cast<size_t>(b)] = static_cast<uint8_t>(b);
        size_t written = 0;
        check(desc.stream_vtable->write(h, payload.data(), payload.size(), &written, 2000,
                                        &never_cancelled, nullptr, &os_err) == PL_OK &&
              written == 256, "live_tcp_write_256_bytes");

        std::vector<uint8_t> received;
        while (received.size() < 256) {
            uint8_t chunk[256] = {};
            size_t got = 0;
            int32_t rrc = desc.stream_vtable->read(h, chunk, sizeof(chunk), &got, 2000,
                                                   &never_cancelled, nullptr, &os_err);
            if (rrc != PL_OK || got == 0) break;
            received.insert(received.end(), chunk, chunk + got);
        }
        check(received == payload, "live_tcp_256_binary_roundtrip_exact");

        srv.join();

        /* Verify wire bytes sent by client contained genuine RFC 2217 commands */
        check(find_bytes(captured_wire, {0xFF, 0xFB, 0x2C}), "live_wire_has_WILL_COM_PORT");
        check(find_bytes(captured_wire, {0xFF, 0xFA, 0x2C, 0x01, 0x00, 0x00, 0xE1, 0x00, 0xFF, 0xF0}),
              "live_wire_has_SET_BAUDRATE_57600");
        check(find_bytes(captured_wire, {0xFF, 0xFA, 0x2C, 0x02, 0x08, 0xFF, 0xF0}),
              "live_wire_has_SET_DATASIZE_8");
        check(find_bytes(captured_wire, {0xFF, 0xFA, 0x2C, 0x03, 0x03, 0xFF, 0xF0}),
              "live_wire_has_SET_PARITY_EVEN");
        check(find_bytes(captured_wire, {0xFF, 0xFA, 0x2C, 0x04, 0x01, 0xFF, 0xF0}),
              "live_wire_has_SET_STOPSIZE_1");
        check(find_bytes(captured_wire, {0xFF, 0xFA, 0x2C, 0x05, 0x03, 0xFF, 0xF0}),
              "live_wire_has_SET_CONTROL_HARDWARE");
        check(server_saw_ff_escaped.load(), "live_wire_escaped_0xFF_to_0xFF_0xFF");

        check(desc.device_vtable->close(h) == PL_OK, "live_tcp_close");
        desc.destroy_instance(desc.provider_ctx, h);
    }

    /* 7b. Pre-cancelled, mid-write cancelled, and 0xFF-boundary chunking leave zero stale pending_tx_wire */
    {
        auto listen_fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        int brc = bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        int lrc = listen(listen_fd, 1);
        socklen_t alen = sizeof(addr);
        getsockname(listen_fd, reinterpret_cast<sockaddr*>(&addr), &alen);
        uint16_t port = ntohs(addr.sin_port);
        check(brc == 0 && lrc == 0 && port != 0, "audit019_1_cancel_server_listening");

        std::vector<uint8_t> captured_wire;
        std::thread srv([&]() {
            auto client = accept(listen_fd, nullptr, nullptr);
#if defined(_WIN32)
            if (client == INVALID_SOCKET) { close_test_socket(listen_fd); return; }
#else
            if (client < 0) { close_test_socket(listen_fd); return; }
#endif
            uint8_t buf[4096];
            while (true) {
                auto got = ::recv(client, reinterpret_cast<char*>(buf), sizeof(buf), 0);
                if (got <= 0) break;
                captured_wire.insert(captured_wire.end(), buf, buf + got);
            }
            close_test_socket(client);
            close_test_socket(listen_fd);
        });

        std::string uri = "rfc2217:127.0.0.1:" + std::to_string(port);
        char cfg[1024] = {};
        size_t len = sizeof(cfg);
        check(desc.parse_uri(desc.provider_ctx, uri.c_str(), cfg, &len) == PL_OK, "audit019_1_parse_uri");
        PlTransportHandle h = nullptr;
        check(desc.create_instance(desc.provider_ctx, cfg, &h) == PL_OK && h != nullptr, "audit019_1_create");
        int64_t os_err = 0;
        check(desc.device_vtable->open(h, 2000, &never_cancelled, nullptr, &os_err) == PL_OK, "audit019_1_open");

        std::vector<uint8_t> expected_app;

        /* (i) Pre-cancelled write: 0 bytes sent, must roll back with zero leakage */
        const char* poison_cancel = "POISON_PRE_CANCEL_DATA";
        size_t written = 999;
        int32_t wrc = desc.stream_vtable->write(
            h, reinterpret_cast<const uint8_t*>(poison_cancel), std::strlen(poison_cancel),
            &written, 1000, &always_cancelled, nullptr, &os_err);
        check(wrc == PL_ERR_CANCELLED && written == 0, "audit019_1_pre_cancel_returns_cancelled_zero");

        const char* clean1 = "CLEAN_AFTER_PRECANCEL|";
        written = 0;
        wrc = desc.stream_vtable->write(
            h, reinterpret_cast<const uint8_t*>(clean1), std::strlen(clean1),
            &written, 2000, &never_cancelled, nullptr, &os_err);
        check(wrc == PL_OK && written == std::strlen(clean1), "audit019_1_clean_after_precancel");
        expected_app.insert(expected_app.end(), clean1, clean1 + std::strlen(clean1));

        /* (ii) Mid-write cancellation after 1st 4096-byte chunk: partial write PL_OK, unsent tail discarded */
        std::vector<uint8_t> big_payload(16384, static_cast<uint8_t>('Z'));
        std::fill(big_payload.begin(), big_payload.begin() + 4096, static_cast<uint8_t>('A'));
        CancelAfterCalls cancel_st{2, 0}; /* allow entry check + 1st chunk check, cancel before 2nd chunk */
        written = 0;
        wrc = desc.stream_vtable->write(
            h, big_payload.data(), big_payload.size(),
            &written, 2000, &cancel_after_calls, &cancel_st, &os_err);
        check(wrc == PL_OK && written > 0 && written < big_payload.size(),
              "audit019_1_mid_cancel_partial_write_ok", "written=" + std::to_string(written));
        expected_app.insert(expected_app.end(), big_payload.begin(), big_payload.begin() + static_cast<ptrdiff_t>(written));

        const char* after_mid = "|AFTER_MID_CANCEL|";
        written = 0;
        wrc = desc.stream_vtable->write(
            h, reinterpret_cast<const uint8_t*>(after_mid), std::strlen(after_mid),
            &written, 2000, &never_cancelled, nullptr, &os_err);
        check(wrc == PL_OK && written == std::strlen(after_mid), "audit019_1_write_after_mid_cancel");
        expected_app.insert(expected_app.end(), after_mid, after_mid + std::strlen(after_mid));

        /* (iii) Mid-write cancellation with 0xFF at offset 4095: chunking must step back and NOT split 0xFF 0xFF */
        std::vector<uint8_t> ff_boundary_payload(16384, static_cast<uint8_t>('Y'));
        std::fill(ff_boundary_payload.begin(), ff_boundary_payload.begin() + 4095, static_cast<uint8_t>('B'));
        ff_boundary_payload[4095] = 0xFF;
        CancelAfterCalls cancel_ff{2, 0};
        written = 0;
        wrc = desc.stream_vtable->write(
            h, ff_boundary_payload.data(), ff_boundary_payload.size(),
            &written, 2000, &cancel_after_calls, &cancel_ff, &os_err);
        check(wrc == PL_OK && written == 4095,
              "audit019_1_ff_boundary_avoids_split_escape", "written=" + std::to_string(written));
        expected_app.insert(expected_app.end(), ff_boundary_payload.begin(),
                            ff_boundary_payload.begin() + static_cast<ptrdiff_t>(written));

        const char* after_ff = "|AFTER_FF_BOUNDARY";
        written = 0;
        wrc = desc.stream_vtable->write(
            h, reinterpret_cast<const uint8_t*>(after_ff), std::strlen(after_ff),
            &written, 2000, &never_cancelled, nullptr, &os_err);
        check(wrc == PL_OK && written == std::strlen(after_ff), "audit019_1_write_after_ff_boundary");
        expected_app.insert(expected_app.end(), after_ff, after_ff + std::strlen(after_ff));

        check(desc.device_vtable->close(h) == PL_OK, "audit019_1_cancel_close");
        desc.destroy_instance(desc.provider_ctx, h);
        srv.join();

        auto actual_app = strip_telnet_wire(captured_wire);
        check(actual_app == expected_app, "audit019_1_zero_stale_pending_tx_after_cancellations",
              "expected=" + std::to_string(expected_app.size()) + " actual=" + std::to_string(actual_app.size()));
    }

    /* 7c. Backpressured TCP timeout rollback & non-blocking 0ms write poll */
    {
        auto listen_fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        int small_rcv = 4096;
        setsockopt(listen_fd, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&small_rcv), sizeof(small_rcv));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        int brc = bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        int lrc = listen(listen_fd, 1);
        socklen_t alen = sizeof(addr);
        getsockname(listen_fd, reinterpret_cast<sockaddr*>(&addr), &alen);
        uint16_t port = ntohs(addr.sin_port);
        check(brc == 0 && lrc == 0 && port != 0, "audit019_1_backpressure_server_listening");

        std::atomic<bool> allow_drain{false};
        std::vector<uint8_t> captured_wire;
        std::thread srv([&]() {
            auto client = accept(listen_fd, nullptr, nullptr);
#if defined(_WIN32)
            if (client == INVALID_SOCKET) { close_test_socket(listen_fd); return; }
#else
            if (client < 0) { close_test_socket(listen_fd); return; }
#endif
            setsockopt(client, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&small_rcv), sizeof(small_rcv));
            while (!allow_drain.load()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            uint8_t buf[8192];
            while (true) {
                auto got = ::recv(client, reinterpret_cast<char*>(buf), sizeof(buf), 0);
                if (got <= 0) break;
                captured_wire.insert(captured_wire.end(), buf, buf + got);
            }
            close_test_socket(client);
            close_test_socket(listen_fd);
        });

        std::string uri = "rfc2217:127.0.0.1:" + std::to_string(port);
        char cfg[1024] = {};
        size_t len = sizeof(cfg);
        desc.parse_uri(desc.provider_ctx, uri.c_str(), cfg, &len);
        PlTransportHandle h = nullptr;
        desc.create_instance(desc.provider_ctx, cfg, &h);
        int64_t os_err = 0;
        check(desc.device_vtable->open(h, 2000, &never_cancelled, nullptr, &os_err) == PL_OK,
              "audit019_1_backpressure_open");

        /* Saturate loopback TCP send buffer completely while server is paused.
         * Require two consecutive timeouts so in-flight Linux loopback ACK window updates settle. */
        std::vector<uint8_t> fill_chunk(65536, static_cast<uint8_t>('M'));
        std::vector<uint8_t> expected_app;
        bool saturated = false;
        int consecutive_timeouts = 0;
        for (int iter = 0; iter < 512; ++iter) {
            size_t written = 0;
            int32_t wrc = desc.stream_vtable->write(
                h, fill_chunk.data(), fill_chunk.size(), &written, 25, &never_cancelled, nullptr, &os_err);
            if (wrc == PL_OK) {
                consecutive_timeouts = 0;
                expected_app.insert(expected_app.end(), fill_chunk.begin(),
                                    fill_chunk.begin() + static_cast<ptrdiff_t>(written));
            } else if (wrc == PL_ERR_TIMEOUT) {
                if (consecutive_timeouts == 0) {
                    check(written == 0, "audit019_1_timeout_reports_zero_written");
                }
                if (++consecutive_timeouts >= 2) {
                    saturated = true;
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(15));
            } else {
                break;
            }
        }
        check(saturated, "audit019_1_tcp_pipe_saturated");

        /* Poison write with deadline_ms == 0 MUST fail immediately (not 2000ms!) and roll back pending_tx_wire */
        std::vector<uint8_t> poison_chunk(16384, static_cast<uint8_t>('X'));
        size_t p_written = 999;
        auto t0 = std::chrono::steady_clock::now();
        int32_t prc = desc.stream_vtable->write(
            h, poison_chunk.data(), poison_chunk.size(), &p_written, 0, &never_cancelled, nullptr, &os_err);
        auto dt_zero_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        check(prc == PL_ERR_TIMEOUT && p_written == 0 && dt_zero_ms < 250,
              "audit024_write_zero_ms_nonblocking_timeout",
              "rc=" + std::to_string(prc) + " dt_ms=" + std::to_string(dt_zero_ms));

        /* Second poison write with short deadline_ms == 20 must also roll back cleanly */
        p_written = 999;
        prc = desc.stream_vtable->write(
            h, poison_chunk.data(), poison_chunk.size(), &p_written, 20, &never_cancelled, nullptr, &os_err);
        check(prc == PL_ERR_TIMEOUT && p_written == 0, "audit019_1_timed_out_poison_write_zero");

        /* Resume server draining, send final sentinel, and verify byte-exact stream with zero 'X' leakage */
        allow_drain.store(true);
        const char* sentinel = "FINAL_CLEAN_SENTINEL\r\n";
        size_t s_written = 0;
        int32_t src = desc.stream_vtable->write(
            h, reinterpret_cast<const uint8_t*>(sentinel), std::strlen(sentinel),
            &s_written, 3000, &never_cancelled, nullptr, &os_err);
        check(src == PL_OK && s_written == std::strlen(sentinel), "audit019_1_sentinel_write_ok");
        expected_app.insert(expected_app.end(), sentinel, sentinel + std::strlen(sentinel));

        check(desc.device_vtable->close(h) == PL_OK, "audit019_1_backpressure_close");
        desc.destroy_instance(desc.provider_ctx, h);
        srv.join();

        auto actual_app = strip_telnet_wire(captured_wire);
        bool leaked_poison = false;
        for (uint8_t b : actual_app) {
            if (b == static_cast<uint8_t>('X')) { leaked_poison = true; break; }
        }
        check(!leaked_poison, "audit019_1_no_timed_out_poison_bytes_leaked");
        check(actual_app == expected_app, "audit019_1_backpressure_stream_byte_exact",
              "expected=" + std::to_string(expected_app.size()) + " actual=" + std::to_string(actual_app.size()));
    }

    /* 7d. Dual-stack getaddrinfo iteration (localhost -> IPv4-only listener) & 0ms read/open polls */
    {
        auto listen_fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        int brc = bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        int lrc = listen(listen_fd, 1);
        socklen_t alen = sizeof(addr);
        getsockname(listen_fd, reinterpret_cast<sockaddr*>(&addr), &alen);
        uint16_t port = ntohs(addr.sin_port);
        check(brc == 0 && lrc == 0 && port != 0, "audit019_2_ipv4_only_listener_ready");

        std::atomic<bool> send_delayed_reply{false};
        std::thread srv([&]() {
            auto client = accept(listen_fd, nullptr, nullptr);
#if defined(_WIN32)
            if (client == INVALID_SOCKET) { close_test_socket(listen_fd); return; }
#else
            if (client < 0) { close_test_socket(listen_fd); return; }
#endif
            /* Wait until client finishes its 0ms empty-read poll test */
            while (!send_delayed_reply.load()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            const char* msg = "DUALSTACK_AND_ZERO_POLL_OK";
            (void)::send(client, msg, static_cast<int>(std::strlen(msg)), 0);
            uint8_t tmp[512];
            while (::recv(client, reinterpret_cast<char*>(tmp), sizeof(tmp), 0) > 0) {}
            close_test_socket(client);
            close_test_socket(listen_fd);
        });

        /* Connect via hostname 'localhost' which resolves to ::1 and 127.0.0.1 on dual-stack hosts */
        std::string uri = "rfc2217:localhost:" + std::to_string(port) + "@115200,8N1,none";
        char cfg[1024] = {};
        size_t len = sizeof(cfg);
        check(desc.parse_uri(desc.provider_ctx, uri.c_str(), cfg, &len) == PL_OK, "audit019_2_parse_localhost_uri");

        PlTransportHandle h = nullptr;
        check(desc.create_instance(desc.provider_ctx, cfg, &h) == PL_OK && h != nullptr, "audit019_2_create_localhost");
        int64_t os_err = 0;
        check(desc.device_vtable->open(h, 2500, &never_cancelled, nullptr, &os_err) == PL_OK,
              "audit019_2_localhost_connect_falls_back_to_ipv4");

        /* read(..., deadline_ms = 0) with no data ready must return PL_ERR_TIMEOUT immediately (< 150ms, not 500ms) */
        uint8_t rbuf[128] = {};
        size_t ngot = 999;
        auto r0 = std::chrono::steady_clock::now();
        int32_t rrc = desc.stream_vtable->read(h, rbuf, sizeof(rbuf), &ngot, 0, &never_cancelled, nullptr, &os_err);
        auto rdt_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - r0).count();
        check(rrc == PL_ERR_TIMEOUT && ngot == 0 && rdt_ms < 150,
              "audit024_read_zero_ms_nonblocking_timeout",
              "rc=" + std::to_string(rrc) + " dt_ms=" + std::to_string(rdt_ms));

        /* Now have server send bytes, wait briefly for loopback delivery, and verify read(..., deadline_ms = 0) returns PL_OK */
        send_delayed_reply.store(true);
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        ngot = 0;
        rrc = desc.stream_vtable->read(h, rbuf, sizeof(rbuf), &ngot, 0, &never_cancelled, nullptr, &os_err);
        check(rrc == PL_OK && std::string_view(reinterpret_cast<const char*>(rbuf), ngot) == "DUALSTACK_AND_ZERO_POLL_OK",
              "audit024_read_zero_ms_returns_ready_bytes");

        check(desc.device_vtable->close(h) == PL_OK, "audit019_2_close");
        desc.destroy_instance(desc.provider_ctx, h);
        srv.join();

        /* Also verify IPv6-only loopback listener via [::1] (and via 'localhost' when host resolves localhost to ::1) */
        auto run_ipv6_loopback_case = [&](const char* host_token, const char* label_prefix) {
            auto listen6_fd = socket(AF_INET6, SOCK_STREAM, IPPROTO_TCP);
#if defined(_WIN32)
            if (listen6_fd == INVALID_SOCKET) return;
#else
            if (listen6_fd < 0) return;
#endif
            int v6only = 1;
            setsockopt(listen6_fd, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&v6only), sizeof(v6only));
            sockaddr_in6 addr6{};
            addr6.sin6_family = AF_INET6;
            addr6.sin6_addr = in6addr_loopback;
            addr6.sin6_port = 0;
            if (bind(listen6_fd, reinterpret_cast<sockaddr*>(&addr6), sizeof(addr6)) == 0 &&
                listen(listen6_fd, 1) == 0) {
                socklen_t alen6 = sizeof(addr6);
                getsockname(listen6_fd, reinterpret_cast<sockaddr*>(&addr6), &alen6);
                uint16_t port6 = ntohs(addr6.sin6_port);
                std::thread srv6([&]() {
                    fd_set rfds{};
                    FD_ZERO(&rfds);
                    FD_SET(listen6_fd, &rfds);
                    struct timeval tv{3, 0};
                    if (::select(static_cast<int>(listen6_fd) + 1, &rfds, nullptr, nullptr, &tv) <= 0) {
                        close_test_socket(listen6_fd);
                        return;
                    }
                    auto c6 = accept(listen6_fd, nullptr, nullptr);
#if defined(_WIN32)
                    if (c6 == INVALID_SOCKET) { close_test_socket(listen6_fd); return; }
#else
                    if (c6 < 0) { close_test_socket(listen6_fd); return; }
#endif
                    const char* ok6 = "IPV6_OK";
                    (void)::send(c6, ok6, static_cast<int>(std::strlen(ok6)), 0);
                    uint8_t tmp[256];
                    while (::recv(c6, reinterpret_cast<char*>(tmp), sizeof(tmp), 0) > 0) {}
                    close_test_socket(c6);
                    close_test_socket(listen6_fd);
                });
                std::string uri6 = std::string("rfc2217:") + host_token + ":" + std::to_string(port6);
                size_t len6 = sizeof(cfg);
                desc.parse_uri(desc.provider_ctx, uri6.c_str(), cfg, &len6);
                PlTransportHandle h6 = nullptr;
                desc.create_instance(desc.provider_ctx, cfg, &h6);
                std::string lbl_conn = std::string(label_prefix) + "_connect_ipv6_listener";
                std::string lbl_read = std::string(label_prefix) + "_ipv6_read_ok";
                std::string lbl_close = std::string(label_prefix) + "_ipv6_close";
                check(desc.device_vtable->open(h6, 2500, &never_cancelled, nullptr, &os_err) == PL_OK,
                      lbl_conn.c_str());
                uint8_t b6[64] = {};
                size_t n6 = 0;
                check(desc.stream_vtable->read(h6, b6, sizeof(b6), &n6, 2000, &never_cancelled, nullptr, &os_err) == PL_OK &&
                      std::string_view(reinterpret_cast<const char*>(b6), n6) == "IPV6_OK",
                      lbl_read.c_str());
                check(desc.device_vtable->close(h6) == PL_OK, lbl_close.c_str());
                desc.destroy_instance(desc.provider_ctx, h6);
                srv6.join();
            } else {
                close_test_socket(listen6_fd);
            }
        };
        run_ipv6_loopback_case("[::1]", "ipv6_literal");
        {
            addrinfo hints{};
            hints.ai_family = AF_UNSPEC;
            hints.ai_socktype = SOCK_STREAM;
            addrinfo* res = nullptr;
            bool localhost_has_v6 = false;
            if (::getaddrinfo("localhost", "80", &hints, &res) == 0 && res != nullptr) {
                for (addrinfo* cur = res; cur != nullptr; cur = cur->ai_next) {
                    if (cur->ai_family == AF_INET6) {
                        localhost_has_v6 = true;
                        break;
                    }
                }
                ::freeaddrinfo(res);
            }
            if (localhost_has_v6) {
                run_ipv6_loopback_case("localhost", "localhost_dualstack");
            }
        }

        /* open(..., deadline_ms = 0) to closed ephemeral port must NOT block for 3000ms */
        auto probe_fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in closed_addr{};
        closed_addr.sin_family = AF_INET;
        closed_addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        closed_addr.sin_port = 0;
        bind(probe_fd, reinterpret_cast<sockaddr*>(&closed_addr), sizeof(closed_addr));
        socklen_t clen = sizeof(closed_addr);
        getsockname(probe_fd, reinterpret_cast<sockaddr*>(&closed_addr), &clen);
        uint16_t closed_port = ntohs(closed_addr.sin_port);
        close_test_socket(probe_fd);

        std::string closed_uri = "rfc2217:127.0.0.1:" + std::to_string(closed_port);
        len = sizeof(cfg);
        desc.parse_uri(desc.provider_ctx, closed_uri.c_str(), cfg, &len);
        PlTransportHandle hc = nullptr;
        desc.create_instance(desc.provider_ctx, cfg, &hc);
        auto o0 = std::chrono::steady_clock::now();
        int32_t orc = desc.device_vtable->open(hc, 0, &never_cancelled, nullptr, &os_err);
        auto odt_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - o0).count();
        check((orc == PL_ERR_TIMEOUT || orc == PL_ERR_DISCONNECTED) && odt_ms < 500,
              "audit024_open_zero_ms_does_not_expand_to_3000ms",
              "rc=" + std::to_string(orc) + " dt_ms=" + std::to_string(odt_ms));
        desc.destroy_instance(desc.provider_ctx, hc);
    }

    /* 7e. Peer reset during active write never raises uncaught SIGPIPE on POSIX and reports disconnect cleanly */
    {
#if !defined(_WIN32)
        /* Explicitly preserve default SIGPIPE termination so missing MSG_NOSIGNAL/SO_NOSIGPIPE fails loudly */
        ::signal(SIGPIPE, SIG_DFL);
#endif
        bool all_clean_disconnect = true;
        for (int round = 0; round < 12; ++round) {
            auto listen_fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            addr.sin_port = 0;
            if (bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
                listen(listen_fd, 1) != 0) {
                close_test_socket(listen_fd);
                all_clean_disconnect = false;
                break;
            }
            socklen_t alen = sizeof(addr);
            getsockname(listen_fd, reinterpret_cast<sockaddr*>(&addr), &alen);
            uint16_t port = ntohs(addr.sin_port);

            std::thread srv([listen_fd]() {
                auto client = accept(listen_fd, nullptr, nullptr);
#if defined(_WIN32)
                if (client != INVALID_SOCKET) {
#else
                if (client >= 0) {
#endif
                    /* Complete negotiation quickly then drop peer with immediate TCP RST during write */
                    const uint8_t do_com[3] = {0xFF, 0xFD, 0x2C};
                    (void)::send(client, reinterpret_cast<const char*>(do_com), 3, 0);
                    char tmp[64];
                    (void)::recv(client, tmp, sizeof(tmp), 0);
                    struct linger lg{};
                    lg.l_onoff = 1;
                    lg.l_linger = 0;
                    setsockopt(client, SOL_SOCKET, SO_LINGER, reinterpret_cast<const char*>(&lg), sizeof(lg));
                    close_test_socket(client);
                }
                close_test_socket(listen_fd);
            });

            std::string uri = "rfc2217:127.0.0.1:" + std::to_string(port);
            char cfg[1024] = {};
            size_t len = sizeof(cfg);
            desc.parse_uri(desc.provider_ctx, uri.c_str(), cfg, &len);
            PlTransportHandle hr = nullptr;
            desc.create_instance(desc.provider_ctx, cfg, &hr);
            int64_t os_err = 0;
            int32_t orc = desc.device_vtable->open(hr, 2000, &never_cancelled, nullptr, &os_err);
            bool saw_disconnect = (orc == PL_ERR_DISCONNECTED || orc == PL_ERR_IO);
            if (orc == PL_OK) {
                std::vector<uint8_t> burst(65536, static_cast<uint8_t>('R'));
                for (int w = 0; w < 32; ++w) {
                    size_t nw = 0;
                    int32_t wrc = desc.stream_vtable->write(
                        hr, burst.data(), burst.size(), &nw, 200, &never_cancelled, nullptr, &os_err);
                    if (wrc == PL_ERR_DISCONNECTED || wrc == PL_ERR_IO) {
                        saw_disconnect = true;
                        break;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                }
            }
            desc.device_vtable->close(hr);
            desc.destroy_instance(desc.provider_ctx, hr);
            srv.join();
            if (!saw_disconnect) {
                all_clean_disconnect = false;
                break;
            }
        }
        check(all_clean_disconnect, "peer_reset_during_write_safe_no_sigpipe");
    }

    /* 7f. C ABI exception firewall converts C++ exceptions to error codes instead of crossing C ABI */
    {
        PlHostApiV1 host_oom{};
        host_oom.struct_size = sizeof(PlHostApiV1);
        host_oom.abi_version = PL_EXTENSION_ABI_VERSION;
        host_oom.validate_json_schema = &throwing_schema_validator_oom;
        PlProviderDescriptorV1 desc_oom{};
        check(init_fn(&host_oom, &desc_oom) == PL_OK, "exception_firewall_init_oom_provider");
        char err_buf[128] = {};
        int32_t oom_rc = desc_oom.validate_config(
            desc_oom.provider_ctx, "{\"host\":\"127.0.0.1\"}", err_buf, sizeof(err_buf));
        check(oom_rc == PL_ERR_RESOURCE_LIMIT, "exception_firewall_catches_bad_alloc",
              "rc=" + std::to_string(oom_rc));
        desc_oom.shutdown(desc_oom.provider_ctx);

        PlHostApiV1 host_rt{};
        host_rt.struct_size = sizeof(PlHostApiV1);
        host_rt.abi_version = PL_EXTENSION_ABI_VERSION;
        host_rt.validate_json_schema = &throwing_schema_validator_runtime;
        PlProviderDescriptorV1 desc_rt{};
        check(init_fn(&host_rt, &desc_rt) == PL_OK, "exception_firewall_init_runtime_provider");
        int32_t rt_rc = desc_rt.validate_config(
            desc_rt.provider_ctx, "{\"host\":\"127.0.0.1\"}", err_buf, sizeof(err_buf));
        check(rt_rc == PL_ERR_INTERNAL, "exception_firewall_catches_std_exception",
              "rc=" + std::to_string(rt_rc));
        desc_rt.shutdown(desc_rt.provider_ctx);
    }

    /* 7g. RFC 854/855/2217 negotiation conformance, DONT 44 refusal, silent Unverified state,
     * server SIGNATURE request reply, and FLOWCONTROL-SUSPEND (108) / RESUME (109) pacing */
    {
        /* (a) Server waits 40ms before sending DO 44: client must NOT send DO 44 or any SB 44 beforehand */
        auto listen_fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        listen(listen_fd, 1);
        socklen_t alen = sizeof(addr);
        getsockname(listen_fd, reinterpret_cast<sockaddr*>(&addr), &alen);
        uint16_t port = ntohs(addr.sin_port);

        std::vector<uint8_t> pre_do_wire;
        std::vector<uint8_t> post_do_wire;
        std::atomic<bool> saw_client_sig_reply{false};
        std::atomic<bool> saw_data_during_suspend{false};
        std::atomic<bool> saw_data_after_resume{false};
        std::atomic<bool> suspend_sent{false};
        std::atomic<bool> write_starting{false};

        std::thread srv([&]() {
            auto client = accept(listen_fd, nullptr, nullptr);
#if defined(_WIN32)
            if (client == INVALID_SOCKET) { close_test_socket(listen_fd); return; }
#else
            if (client < 0) { close_test_socket(listen_fd); return; }
#endif
            /* Read initial negotiation burst (15 bytes) and wait 40ms BEFORE sending DO 44 */
            auto wait_until = std::chrono::steady_clock::now() + std::chrono::milliseconds(40);
            while (std::chrono::steady_clock::now() < wait_until) {
                fd_set rfds{};
                FD_ZERO(&rfds);
                FD_SET(client, &rfds);
                struct timeval tv{0, 5000};
                if (::select(static_cast<int>(client) + 1, &rfds, nullptr, nullptr, &tv) > 0) {
                    uint8_t b[512];
                    auto n = ::recv(client, reinterpret_cast<char*>(b), sizeof(b), 0);
                    if (n <= 0) break;
                    pre_do_wire.insert(pre_do_wire.end(), b, b + n);
                }
            }

            /* Send DO 44 + WONT 44 (must keep com_port_negotiated=true) + empty SIGNATURE request (100) */
            const uint8_t srv_accept[] = {
                0xFF, 0xFD, 0x2C,                 /* IAC DO COM-PORT */
                0xFF, 0xFC, 0x2C,                 /* IAC WONT COM-PORT */
                0xFF, 0xFB, 0x00, 0xFF, 0xFD, 0x00, /* WILL/DO BINARY */
                0xFF, 0xFA, 0x2C, 100, 0xFF, 0xF0 /* Empty SIGNATURE request */
            };
            (void)::send(client, reinterpret_cast<const char*>(srv_accept), static_cast<int>(sizeof(srv_accept)), 0);

            /* Wait up to 400ms for client SB 44 config + SIGNATURE reply */
            auto cfg_end = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
            const std::vector<uint8_t> sig_prefix = {0xFF, 0xFA, 0x2C, 0x00, 'P', 'e', 'r', 'i'};
            while (std::chrono::steady_clock::now() < cfg_end) {
                fd_set rfds{};
                FD_ZERO(&rfds);
                FD_SET(client, &rfds);
                struct timeval tv{0, 10000};
                if (::select(static_cast<int>(client) + 1, &rfds, nullptr, nullptr, &tv) > 0) {
                    uint8_t b[1024];
                    auto n = ::recv(client, reinterpret_cast<char*>(b), sizeof(b), 0);
                    if (n <= 0) break;
                    post_do_wire.insert(post_do_wire.end(), b, b + n);
                    if (find_bytes(post_do_wire, sig_prefix)) {
                        saw_client_sig_reply.store(true);
                        break;
                    }
                }
            }

            /* Send FLOWCONTROL-SUSPEND (108), wait for client write() to begin, then hold 120ms and verify no app marker arrives while suspended */
            const uint8_t suspend_cmd[] = {0xFF, 0xFA, 0x2C, 108, 0xFF, 0xF0};
            (void)::send(client, reinterpret_cast<const char*>(suspend_cmd), static_cast<int>(sizeof(suspend_cmd)), 0);
            suspend_sent.store(true);

            auto start_wait_end = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
            while (!write_starting.load() && std::chrono::steady_clock::now() < start_wait_end) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            std::vector<uint8_t> during_susp;
            auto susp_end = std::chrono::steady_clock::now() + std::chrono::milliseconds(120);
            while (std::chrono::steady_clock::now() < susp_end) {
                fd_set rfds{};
                FD_ZERO(&rfds);
                FD_SET(client, &rfds);
                struct timeval tv{0, 10000};
                if (::select(static_cast<int>(client) + 1, &rfds, nullptr, nullptr, &tv) > 0) {
                    uint8_t b[512];
                    auto n = ::recv(client, reinterpret_cast<char*>(b), sizeof(b), 0);
                    if (n <= 0) break;
                    during_susp.insert(during_susp.end(), b, b + n);
                }
            }
            const std::vector<uint8_t> marker = {'R', 'E', 'S', 'U', 'M', 'E', '_', 'O', 'K'};
            if (find_bytes(strip_telnet_wire(during_susp), marker)) {
                saw_data_during_suspend.store(true);
            }

            /* Now send FLOWCONTROL-RESUME (109) and verify client immediately delivers the held marker */
            const uint8_t resume_cmd[] = {0xFF, 0xFA, 0x2C, 109, 0xFF, 0xF0};
            (void)::send(client, reinterpret_cast<const char*>(resume_cmd), static_cast<int>(sizeof(resume_cmd)), 0);

            std::vector<uint8_t> after_res = during_susp;
            auto res_end = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
            while (std::chrono::steady_clock::now() < res_end) {
                fd_set rfds{};
                FD_ZERO(&rfds);
                FD_SET(client, &rfds);
                struct timeval tv{0, 10000};
                if (::select(static_cast<int>(client) + 1, &rfds, nullptr, nullptr, &tv) > 0) {
                    uint8_t b[512];
                    auto n = ::recv(client, reinterpret_cast<char*>(b), sizeof(b), 0);
                    if (n <= 0) break;
                    after_res.insert(after_res.end(), b, b + n);
                    if (find_bytes(strip_telnet_wire(after_res), marker)) {
                        saw_data_after_resume.store(true);
                        break;
                    }
                }
            }
            close_test_socket(client);
            close_test_socket(listen_fd);
        });

        std::string uri = "rfc2217:127.0.0.1:" + std::to_string(port) + "@38400,8N1,none";
        char cfg[1024] = {};
        size_t len = sizeof(cfg);
        desc.parse_uri(desc.provider_ctx, uri.c_str(), cfg, &len);
        PlTransportHandle hn = nullptr;
        desc.create_instance(desc.provider_ctx, cfg, &hn);
        int64_t os_err = 0;
        check(desc.device_vtable->open(hn, 2000, &never_cancelled, nullptr, &os_err) == PL_OK,
              "negotiation_conformance_open_ok");
        check(desc.device_vtable->get_state(hn) == 1, "negotiation_state_connected_despite_wont44");

        /* Wait until server has pushed FLOWCONTROL-SUSPEND, then write (must block until RESUME 109!) */
        for (int i = 0; i < 100 && !suspend_sent.load(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        const char* msg = "RESUME_OK";
        size_t nw = 0;
        write_starting.store(true);
        auto w_t0 = std::chrono::steady_clock::now();
        int32_t wrc = desc.stream_vtable->write(
            hn, reinterpret_cast<const uint8_t*>(msg), std::strlen(msg), &nw, 1000, &never_cancelled, nullptr, &os_err);
        auto w_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - w_t0).count();
        check(wrc == PL_OK && nw == std::strlen(msg) && w_ms >= 60,
              "flowcontrol_suspend_delayed_write_until_resume",
              "rc=" + std::to_string(wrc) + " dt_ms=" + std::to_string(w_ms));

        desc.device_vtable->close(hn);
        desc.destroy_instance(desc.provider_ctx, hn);
        srv.join();

        check(find_bytes(pre_do_wire, {0xFF, 0xFB, 0x2C}), "initial_burst_sends_WILL_44");
        check(!find_bytes(pre_do_wire, {0xFF, 0xFD, 0x2C}), "initial_burst_never_sends_DO_44");
        check(!find_bytes(pre_do_wire, {0xFF, 0xFA, 0x2C}), "initial_burst_sends_zero_SB_44_before_DO_44");
        check(find_bytes(post_do_wire, {0xFF, 0xFA, 0x2C, 0x01}), "post_do_sends_SET_BAUDRATE_after_DO_44");
        check(saw_client_sig_reply.load(), "client_answers_server_empty_SIGNATURE_request");
        check(!saw_data_during_suspend.load(), "zero_app_bytes_sent_while_suspended_108");
        check(saw_data_after_resume.load(), "app_bytes_delivered_after_resume_109");

        /* (b) Server refuses with IAC DONT 44 -> open() must fail with PL_ERR_PROTOCOL */
        auto ref_fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in raddr{};
        raddr.sin_family = AF_INET;
        raddr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        raddr.sin_port = 0;
        bind(ref_fd, reinterpret_cast<sockaddr*>(&raddr), sizeof(raddr));
        listen(ref_fd, 1);
        socklen_t rlen = sizeof(raddr);
        getsockname(ref_fd, reinterpret_cast<sockaddr*>(&raddr), &rlen);
        uint16_t rport = ntohs(raddr.sin_port);

        std::thread ref_srv([ref_fd]() {
            auto c = accept(ref_fd, nullptr, nullptr);
#if defined(_WIN32)
            if (c != INVALID_SOCKET) {
#else
            if (c >= 0) {
#endif
                const uint8_t dont44[] = {0xFF, 0xFE, 0x2C};
                (void)::send(c, reinterpret_cast<const char*>(dont44), 3, 0);
                std::this_thread::sleep_for(std::chrono::milliseconds(40));
                close_test_socket(c);
            }
            close_test_socket(ref_fd);
        });
        std::string ruri = "rfc2217:127.0.0.1:" + std::to_string(rport);
        len = sizeof(cfg);
        desc.parse_uri(desc.provider_ctx, ruri.c_str(), cfg, &len);
        PlTransportHandle href = nullptr;
        desc.create_instance(desc.provider_ctx, cfg, &href);
        int32_t rrc = desc.device_vtable->open(href, 1000, &never_cancelled, nullptr, &os_err);
        check(rrc == PL_ERR_PROTOCOL, "server_DONT_44_fails_open_with_protocol_error", "rc=" + std::to_string(rrc));
        desc.destroy_instance(desc.provider_ctx, href);
        ref_srv.join();

        /* (c) Silent plain TCP listener (no DO 44) -> open() returns PL_OK with get_state() == 2 (Unverified) */
        auto sil_fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in saddr{};
        saddr.sin_family = AF_INET;
        saddr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        saddr.sin_port = 0;
        bind(sil_fd, reinterpret_cast<sockaddr*>(&saddr), sizeof(saddr));
        listen(sil_fd, 1);
        socklen_t slen = sizeof(saddr);
        getsockname(sil_fd, reinterpret_cast<sockaddr*>(&saddr), &slen);
        uint16_t sport = ntohs(saddr.sin_port);

        std::atomic<bool> stop_sil{false};
        std::thread sil_srv([sil_fd, &stop_sil]() {
            auto c = accept(sil_fd, nullptr, nullptr);
            while (!stop_sil.load()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            close_test_socket(c);
            close_test_socket(sil_fd);
        });
        std::string suri = "rfc2217:127.0.0.1:" + std::to_string(sport);
        len = sizeof(cfg);
        desc.parse_uri(desc.provider_ctx, suri.c_str(), cfg, &len);
        PlTransportHandle hsil = nullptr;
        desc.create_instance(desc.provider_ctx, cfg, &hsil);
        check(desc.device_vtable->open(hsil, 1000, &never_cancelled, nullptr, &os_err) == PL_OK,
              "silent_tcp_peer_opens_unverified");
        check(desc.device_vtable->get_state(hsil) == 2, "silent_tcp_peer_reports_state_2_unverified");
        stop_sil.store(true);
        desc.device_vtable->close(hsil);
        desc.destroy_instance(desc.provider_ctx, hsil);
        sil_srv.join();
    }

    /* 8. Shutdown provider and unload library cleanly */
    check(desc.shutdown(desc.provider_ctx) == PL_OK, "provider_shutdown");

#if defined(_WIN32)
    FreeLibrary(mod);
    WSACleanup();
#else
    dlclose(mod);
#endif

    std::cout << "\nSummary: " << g_pass << " passed, " << g_fail << " failed.\n";
    return g_fail == 0 ? 0 : 1;
}
