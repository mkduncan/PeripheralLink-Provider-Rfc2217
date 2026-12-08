/*
 * PeripheralLink Out-of-Tree Transport Provider Plugin:
 * RFC 2217 (Telnet Com Port Control Option, Option 0x2C / 44) Remote Serial Transport
 *
 * Consumes ONLY the public C Extension ABI header: pl/extension_abi.h
 * Zero private PeripheralLink SDK headers, zero core SDK dependencies.
 */

#include "pl/extension_abi.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <exception>
#include <map>
#include <mutex>
#include <new>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #ifndef NOMINMAX
    #define NOMINMAX
  #endif
  #include <winsock2.h>
  #include <ws2tcpip.h>
  #define PL_RFC2217_EXPORT __declspec(dllexport)
#else
  #include <arpa/inet.h>
  #include <errno.h>
  #include <fcntl.h>
  #include <netdb.h>
  #include <netinet/in.h>
  #include <netinet/tcp.h>
  #include <poll.h>
  #include <sys/socket.h>
  #include <unistd.h>
  #define PL_RFC2217_EXPORT __attribute__((visibility("default")))
#endif

namespace {

/* ============================================================================
 * Platform Socket Helpers
 * ============================================================================ */
#if defined(_WIN32)
using NativeSocket = SOCKET;
constexpr NativeSocket kInvalidSocket = INVALID_SOCKET;
int64_t last_socket_error() { return static_cast<int64_t>(WSAGetLastError()); }
void close_socket(NativeSocket s) {
    if (s != INVALID_SOCKET) {
        closesocket(s);
    }
}
bool set_nonblocking(NativeSocket s) {
    u_long mode = 1;
    return ioctlsocket(s, FIONBIO, &mode) == 0;
}
int poll_socket(NativeSocket s, short events, int timeout_ms, short* revents_out) {
    /* Use select() rather than Vista-only WSAPoll for broad Windows portability */
    fd_set rfds{};
    fd_set wfds{};
    fd_set efds{};
    fd_set* rp = nullptr;
    fd_set* wp = nullptr;
    if ((events & POLLIN) != 0) {
        rfds.fd_count = 1;
        rfds.fd_array[0] = s;
        rp = &rfds;
    }
    if ((events & POLLOUT) != 0) {
        wfds.fd_count = 1;
        wfds.fd_array[0] = s;
        wp = &wfds;
    }
    efds.fd_count = 1;
    efds.fd_array[0] = s;
    struct timeval tv{};
    int clamped = timeout_ms < 0 ? 0 : timeout_ms;
    tv.tv_sec = clamped / 1000;
    tv.tv_usec = (clamped % 1000) * 1000;
    int rc = ::select(0, rp, wp, &efds, &tv);
    short rev = 0;
    if (rc > 0) {
        if (rp && rfds.fd_count > 0 && rfds.fd_array[0] == s) rev |= POLLIN;
        if (wp && wfds.fd_count > 0 && wfds.fd_array[0] == s) rev |= POLLOUT;
        if (efds.fd_count > 0 && efds.fd_array[0] == s) rev |= POLLERR;
    }
    if (revents_out) *revents_out = rev;
    return rc;
}
int poll_connect_socket(NativeSocket s, int timeout_ms, bool* out_failed) {
    fd_set wfds{};
    fd_set efds{};
    wfds.fd_count = 1;
    wfds.fd_array[0] = s;
    efds.fd_count = 1;
    efds.fd_array[0] = s;
    struct timeval tv{};
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    int rc = ::select(0, nullptr, &wfds, &efds, &tv);
    if (out_failed) {
        *out_failed = (rc > 0 && efds.fd_count > 0 && efds.fd_array[0] == s);
    }
    return rc;
}
bool is_would_block(int64_t err) {
    return err == WSAEWOULDBLOCK || err == WSAEINPROGRESS;
}
int send_socket_nosigpipe(NativeSocket s, const uint8_t* data, size_t len) {
    return ::send(s, reinterpret_cast<const char*>(data), static_cast<int>(len), 0);
}
#else
using NativeSocket = int;
constexpr NativeSocket kInvalidSocket = -1;
int64_t last_socket_error() { return static_cast<int64_t>(errno); }
void close_socket(NativeSocket s) {
    if (s >= 0) {
        ::close(s);
    }
}
bool set_nonblocking(NativeSocket s) {
    int flags = fcntl(s, F_GETFL, 0);
    if (flags < 0) return false;
    return fcntl(s, F_SETFL, flags | O_NONBLOCK) == 0;
}
int poll_socket(NativeSocket s, short events, int timeout_ms, short* revents_out) {
    struct pollfd pfd{};
    pfd.fd = s;
    pfd.events = events;
    int rc = ::poll(&pfd, 1, timeout_ms);
    if (revents_out) *revents_out = pfd.revents;
    return rc;
}
int poll_connect_socket(NativeSocket s, int timeout_ms, bool* out_failed) {
    short revents = 0;
    int rc = poll_socket(s, POLLOUT, timeout_ms, &revents);
    if (out_failed) {
        *out_failed = (rc > 0 && (revents & (POLLERR | POLLHUP | POLLNVAL)) != 0);
    }
    return rc;
}
bool is_would_block(int64_t err) {
    return err == EAGAIN || err == EWOULDBLOCK || err == EINPROGRESS;
}
ssize_t send_socket_nosigpipe(NativeSocket s, const uint8_t* data, size_t len) {
#if defined(MSG_NOSIGNAL)
    return ::send(s, reinterpret_cast<const char*>(data), len, MSG_NOSIGNAL);
#else
    return ::send(s, reinterpret_cast<const char*>(data), len, 0);
#endif
}
#endif

#define PL_RFC_ABI_TRY try {
#define PL_RFC_ABI_CATCH()               \
    } catch (const std::bad_alloc&) {    \
        return PL_ERR_RESOURCE_LIMIT;    \
    } catch (...) {                      \
        return PL_ERR_INTERNAL;          \
    }
#define PL_RFC_ABI_CATCH_VOID()          \
    } catch (...) {                      \
    }

/* ============================================================================
 * RFC 2217 & Telnet Protocol Constants (RFC 854, 855, 856, 858, 2217)
 * ============================================================================ */
namespace rfc2217 {

constexpr uint8_t kIac  = 0xFF; /* Interpret As Command */
constexpr uint8_t kDont = 0xFE;
constexpr uint8_t kDo   = 0xFD;
constexpr uint8_t kWont = 0xFC;
constexpr uint8_t kWill = 0xFB;
constexpr uint8_t kSb   = 0xFA; /* Subnegotiation Begin */
constexpr uint8_t kNop  = 0xF1;
constexpr uint8_t kSe   = 0xF0; /* Subnegotiation End */

constexpr uint8_t kOptBinary  = 0x00; /* RFC 856 Transmit Binary */
constexpr uint8_t kOptEcho    = 0x01; /* RFC 857 Echo */
constexpr uint8_t kOptSga     = 0x03; /* RFC 858 Suppress Go Ahead */
constexpr uint8_t kOptComPort = 0x2C; /* RFC 2217 Com Port Control (44) */

/* Client-to-server subnegotiation command codes (server replies add +100) */
constexpr uint8_t kCmdSignature          = 0;
constexpr uint8_t kCmdSetBaudrate        = 1;
constexpr uint8_t kCmdSetDatasize        = 2;
constexpr uint8_t kCmdSetParity          = 3;
constexpr uint8_t kCmdSetStopsize        = 4;
constexpr uint8_t kCmdSetControl         = 5;
constexpr uint8_t kCmdNotifyLinestate    = 6;
constexpr uint8_t kCmdNotifyModemstate   = 7;
constexpr uint8_t kCmdFlowcontrolSuspend = 8;
constexpr uint8_t kCmdFlowcontrolResume  = 9;
constexpr uint8_t kCmdSetLinestateMask   = 10;
constexpr uint8_t kCmdSetModemstateMask  = 11;
constexpr uint8_t kCmdPurgeData          = 12;
constexpr uint8_t kServerReplyOffset     = 100;

/* RFC 2217 Parity values */
constexpr uint8_t kParityRequest = 0;
constexpr uint8_t kParityNone    = 1;
constexpr uint8_t kParityOdd     = 2;
constexpr uint8_t kParityEven    = 3;
constexpr uint8_t kParityMark    = 4;
constexpr uint8_t kParitySpace   = 5;

/* RFC 2217 Stop Size values */
constexpr uint8_t kStopRequest = 0;
constexpr uint8_t kStop1       = 1;
constexpr uint8_t kStop2       = 2;
constexpr uint8_t kStop15      = 3;

/* RFC 2217 SET-CONTROL values */
constexpr uint8_t kCtrlFlowRequest  = 0;
constexpr uint8_t kCtrlFlowNone     = 1;
constexpr uint8_t kCtrlFlowXonXoff  = 2;
constexpr uint8_t kCtrlFlowHardware = 3;
constexpr uint8_t kCtrlBreakRequest = 4;
constexpr uint8_t kCtrlBreakOn      = 5;
constexpr uint8_t kCtrlBreakOff     = 6;
constexpr uint8_t kCtrlDtrRequest   = 7;
constexpr uint8_t kCtrlDtrOn        = 8;
constexpr uint8_t kCtrlDtrOff       = 9;
constexpr uint8_t kCtrlRtsRequest   = 10;
constexpr uint8_t kCtrlRtsOn        = 11;
constexpr uint8_t kCtrlRtsOff       = 12;
constexpr uint8_t kCtrlFlowDsr      = 19;

/* RFC 2217 PURGE-DATA values */
constexpr uint8_t kPurgeRx   = 1;
constexpr uint8_t kPurgeTx   = 2;
constexpr uint8_t kPurgeBoth = 3;

/* RFC 2217 Line State & Modem State bitmasks */
constexpr uint8_t kLineTxShiftEmpty = 0x40;
constexpr uint8_t kLineTxHoldEmpty  = 0x20;
constexpr uint8_t kModemDcd         = 0x80;
constexpr uint8_t kModemDsr         = 0x20;
constexpr uint8_t kModemCts         = 0x10;

constexpr size_t kMaxSubnegBytes = 4096;

uint8_t parity_char_to_wire(char p) {
    switch (std::toupper(static_cast<unsigned char>(p))) {
        case 'O': return kParityOdd;
        case 'E': return kParityEven;
        case 'M': return kParityMark;
        case 'S': return kParitySpace;
        default:  return kParityNone;
    }
}

char parity_wire_to_char(uint8_t v) {
    switch (v) {
        case kParityOdd:   return 'O';
        case kParityEven:  return 'E';
        case kParityMark:  return 'M';
        case kParitySpace: return 'S';
        default:           return 'N';
    }
}

uint8_t stop_bits_to_wire(int sb) {
    if (sb == 2)  return kStop2;
    if (sb == 15) return kStop15;
    return kStop1;
}

int stop_wire_to_bits(uint8_t v) {
    if (v == kStop2)  return 2;
    if (v == kStop15) return 15;
    return 1;
}

uint8_t flow_str_to_wire(std::string_view fc) {
    if (fc == "xonxoff") return kCtrlFlowXonXoff;
    if (fc == "rtscts")  return kCtrlFlowHardware;
    if (fc == "dtrdsr")  return kCtrlFlowDsr;
    return kCtrlFlowNone;
}

std::string flow_wire_to_str(uint8_t v) {
    switch (v) {
        case kCtrlFlowXonXoff:  return "xonxoff";
        case kCtrlFlowHardware: return "rtscts";
        case kCtrlFlowDsr:      return "dtrdsr";
        default:                return "none";
    }
}

void append_telnet_cmd(std::vector<uint8_t>& wire, uint8_t verb, uint8_t opt) {
    wire.push_back(kIac);
    wire.push_back(verb);
    wire.push_back(opt);
}

void append_escaped_byte(std::vector<uint8_t>& wire, uint8_t b, uint64_t* iac_escape_counter = nullptr) {
    wire.push_back(b);
    if (b == kIac) {
        wire.push_back(kIac);
        if (iac_escape_counter) (*iac_escape_counter)++;
    }
}

void append_com_port_subneg(std::vector<uint8_t>& wire,
                            uint8_t cmd,
                            const uint8_t* payload,
                            size_t payload_len,
                            uint64_t* iac_escape_counter = nullptr) {
    wire.push_back(kIac);
    wire.push_back(kSb);
    wire.push_back(kOptComPort);
    append_escaped_byte(wire, cmd, iac_escape_counter);
    for (size_t i = 0; i < payload_len; ++i) {
        append_escaped_byte(wire, payload[i], iac_escape_counter);
    }
    wire.push_back(kIac);
    wire.push_back(kSe);
}

void append_set_baudrate(std::vector<uint8_t>& wire, uint8_t cmd_code, uint32_t baud, uint64_t* iac_counter = nullptr) {
    uint8_t be[4] = {
        static_cast<uint8_t>((baud >> 24) & 0xFFu),
        static_cast<uint8_t>((baud >> 16) & 0xFFu),
        static_cast<uint8_t>((baud >> 8) & 0xFFu),
        static_cast<uint8_t>(baud & 0xFFu)
    };
    append_com_port_subneg(wire, cmd_code, be, sizeof(be), iac_counter);
}

void append_single_byte_cmd(std::vector<uint8_t>& wire, uint8_t cmd_code, uint8_t val, uint64_t* iac_counter = nullptr) {
    append_com_port_subneg(wire, cmd_code, &val, 1, iac_counter);
}

/* Encode raw 8-bit serial application bytes onto the Telnet wire (0xFF -> 0xFF 0xFF) */
void encode_app_bytes(const uint8_t* data, size_t len, std::vector<uint8_t>& out_wire, uint64_t* iac_counter = nullptr) {
    out_wire.reserve(out_wire.size() + len + 16);
    for (size_t i = 0; i < len; ++i) {
        append_escaped_byte(out_wire, data[i], iac_counter);
    }
}

/* Incremental streaming Telnet + RFC 2217 parser (safe across arbitrary TCP chunk splits) */
class WireParser {
public:
    enum class State {
        Data,
        Iac,
        Negotiate,
        Subneg,
        SubnegIac
    };

    struct Callbacks {
        void (*on_data)(void* ctx, uint8_t b, bool was_iac_escaped){nullptr};
        void (*on_negotiate)(void* ctx, uint8_t verb, uint8_t opt){nullptr};
        void (*on_subneg)(void* ctx, uint8_t opt, const uint8_t* payload, size_t len){nullptr};
        void* ctx{nullptr};
    };

    void reset() {
        state_ = State::Data;
        neg_verb_ = 0;
        subneg_buf_.clear();
        subneg_overflow_ = false;
    }

    void feed(const uint8_t* bytes, size_t len, const Callbacks& cb) {
        for (size_t i = 0; i < len; ++i) {
            uint8_t b = bytes[i];
            switch (state_) {
                case State::Data:
                    if (b == kIac) {
                        state_ = State::Iac;
                    } else if (cb.on_data) {
                        cb.on_data(cb.ctx, b, false);
                    }
                    break;

                case State::Iac:
                    if (b == kIac) {
                        /* Escaped literal 0xFF application data byte */
                        state_ = State::Data;
                        if (cb.on_data) cb.on_data(cb.ctx, kIac, true);
                    } else if (b == kWill || b == kWont || b == kDo || b == kDont) {
                        neg_verb_ = b;
                        state_ = State::Negotiate;
                    } else if (b == kSb) {
                        subneg_buf_.clear();
                        subneg_overflow_ = false;
                        state_ = State::Subneg;
                    } else {
                        /* Two-byte Telnet command (NOP, GA, DM, etc.): ignore and return to data */
                        state_ = State::Data;
                    }
                    break;

                case State::Negotiate:
                    state_ = State::Data;
                    if (cb.on_negotiate) cb.on_negotiate(cb.ctx, neg_verb_, b);
                    break;

                case State::Subneg:
                    if (b == kIac) {
                        state_ = State::SubnegIac;
                    } else if (!subneg_overflow_) {
                        if (subneg_buf_.size() < kMaxSubnegBytes) {
                            subneg_buf_.push_back(b);
                        } else {
                            subneg_overflow_ = true;
                        }
                    }
                    break;

                case State::SubnegIac:
                    if (b == kIac) {
                        /* Escaped literal 0xFF inside subnegotiation payload */
                        if (!subneg_overflow_) {
                            if (subneg_buf_.size() < kMaxSubnegBytes) {
                                subneg_buf_.push_back(kIac);
                            } else {
                                subneg_overflow_ = true;
                            }
                        }
                        state_ = State::Subneg;
                    } else if (b == kSe) {
                        state_ = State::Data;
                        if (!subneg_overflow_ && !subneg_buf_.empty() && cb.on_subneg) {
                            uint8_t opt = subneg_buf_[0];
                            const uint8_t* body = subneg_buf_.size() > 1 ? (subneg_buf_.data() + 1) : nullptr;
                            cb.on_subneg(cb.ctx, opt, body, subneg_buf_.size() - 1);
                        }
                        subneg_buf_.clear();
                        subneg_overflow_ = false;
                    } else if (b == kSb) {
                        /* Malformed nested SB: restart subnegotiation cleanly */
                        subneg_buf_.clear();
                        subneg_overflow_ = false;
                        state_ = State::Subneg;
                    } else {
                        /* Unexpected command inside SB: abort subnegotiation cleanly */
                        subneg_buf_.clear();
                        subneg_overflow_ = false;
                        state_ = State::Data;
                    }
                    break;
            }
        }
    }

private:
    State state_{State::Data};
    uint8_t neg_verb_{0};
    std::vector<uint8_t> subneg_buf_;
    bool subneg_overflow_{false};
};

} // namespace rfc2217

/* ============================================================================
 * String, Hygiene & Minimal Self-Contained JSON Utilities
 * ============================================================================ */
bool contains_control_chars(std::string_view sv) {
    for (unsigned char c : sv) {
        if (c < 0x20u || c == 0x7Fu) return true;
    }
    return false;
}

bool contains_whitespace_or_control(std::string_view sv) {
    for (unsigned char c : sv) {
        if (c <= 0x20u || c == 0x7Fu) return true;
    }
    return false;
}

std::string to_lower_ascii(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (unsigned char c : sv) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

bool parse_strict_uint64(std::string_view sv, uint64_t& out) {
    if (sv.empty() || sv.size() > 18) return false;
    uint64_t val = 0;
    for (unsigned char c : sv) {
        if (c < '0' || c > '9') return false;
        val = val * 10u + static_cast<uint64_t>(c - '0');
    }
    out = val;
    return true;
}

std::string json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20u) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

int32_t copy_out_string(const std::string& s, char* out_buf, size_t* inout_len) {
    if (!inout_len) return PL_ERR_INVALID_ARG;
    if (!out_buf || *inout_len < s.size() + 1) {
        *inout_len = s.size() + 1;
        return PL_ERR_BUFFER_TOO_SMALL;
    }
    std::memcpy(out_buf, s.data(), s.size() + 1);
    *inout_len = s.size();
    return PL_OK;
}

/* Bounded, self-contained JSON object parser (supports strings, ints, bools, null, skipped nested values) */
struct SimpleJsonVal {
    enum class Kind { Null, Bool, Int, Double, String, Other } kind{Kind::Null};
    bool bval{false};
    int64_t ival{0};
    double dval{0.0};
    std::string sval;
};

class MinimalJsonObjectParser {
public:
    explicit MinimalJsonObjectParser(std::string_view in) : in_(in) {}

    bool parse_root_object(std::map<std::string, SimpleJsonVal>& out, std::string& err) {
        if (in_.size() > 65536u) {
            err = "Configuration JSON exceeds 64 KB safety bound";
            return false;
        }
        skip_ws();
        if (pos_ >= in_.size() || in_[pos_] != '{') {
            err = "Expected JSON object";
            return false;
        }
        ++pos_;
        skip_ws();
        if (pos_ < in_.size() && in_[pos_] == '}') {
            ++pos_;
            skip_ws();
            if (pos_ != in_.size()) { err = "Trailing characters after JSON object"; return false; }
            return true;
        }
        while (pos_ < in_.size()) {
            skip_ws();
            std::string key;
            if (!parse_string(key, err)) return false;
            skip_ws();
            if (pos_ >= in_.size() || in_[pos_] != ':') {
                err = "Expected ':' after JSON key";
                return false;
            }
            ++pos_;
            SimpleJsonVal val;
            if (!parse_value(val, 0, err)) return false;
            out[std::move(key)] = std::move(val);
            skip_ws();
            if (pos_ >= in_.size()) { err = "Unterminated JSON object"; return false; }
            if (in_[pos_] == '}') {
                ++pos_;
                skip_ws();
                if (pos_ != in_.size()) { err = "Trailing characters after JSON object"; return false; }
                return true;
            }
            if (in_[pos_] != ',') { err = "Expected ',' or '}' in JSON object"; return false; }
            ++pos_;
        }
        err = "Unterminated JSON object";
        return false;
    }

private:
    static constexpr size_t kMaxDepth = 32;

    void skip_ws() {
        while (pos_ < in_.size() &&
               (in_[pos_] == ' ' || in_[pos_] == '\t' || in_[pos_] == '\r' || in_[pos_] == '\n')) {
            ++pos_;
        }
    }

    bool parse_string(std::string& out, std::string& err) {
        if (pos_ >= in_.size() || in_[pos_] != '"') {
            err = "Expected JSON string";
            return false;
        }
        ++pos_;
        out.clear();
        while (pos_ < in_.size()) {
            unsigned char c = static_cast<unsigned char>(in_[pos_++]);
            if (c == '"') return true;
            if (c < 0x20u) {
                err = "Unescaped control character in JSON string";
                return false;
            }
            if (c == '\\') {
                if (pos_ >= in_.size()) { err = "Truncated escape sequence"; return false; }
                char esc = in_[pos_++];
                switch (esc) {
                    case '"':  out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/':  out.push_back('/'); break;
                    case 'b':  out.push_back('\b'); break;
                    case 'f':  out.push_back('\f'); break;
                    case 'n':  out.push_back('\n'); break;
                    case 'r':  out.push_back('\r'); break;
                    case 't':  out.push_back('\t'); break;
                    case 'u': {
                        if (pos_ + 4 > in_.size()) { err = "Truncated \\u escape"; return false; }
                        unsigned code = 0;
                        for (int i = 0; i < 4; ++i) {
                            char h = in_[pos_++];
                            code <<= 4;
                            if (h >= '0' && h <= '9') code |= static_cast<unsigned>(h - '0');
                            else if (h >= 'a' && h <= 'f') code |= static_cast<unsigned>(10 + (h - 'a'));
                            else if (h >= 'A' && h <= 'F') code |= static_cast<unsigned>(10 + (h - 'A'));
                            else { err = "Invalid hex digit in \\u escape"; return false; }
                        }
                        if (code < 0x80u) {
                            out.push_back(static_cast<char>(code));
                        } else if (code < 0x800u) {
                            out.push_back(static_cast<char>(0xC0u | (code >> 6)));
                            out.push_back(static_cast<char>(0x80u | (code & 0x3Fu)));
                        } else {
                            out.push_back(static_cast<char>(0xE0u | (code >> 12)));
                            out.push_back(static_cast<char>(0x80u | ((code >> 6) & 0x3Fu)));
                            out.push_back(static_cast<char>(0x80u | (code & 0x3Fu)));
                        }
                        break;
                    }
                    default:
                        err = "Invalid JSON escape character";
                        return false;
                }
            } else {
                out.push_back(static_cast<char>(c));
            }
        }
        err = "Unterminated JSON string";
        return false;
    }

    bool parse_value(SimpleJsonVal& out, size_t depth, std::string& err) {
        if (depth > kMaxDepth) { err = "JSON nesting depth exceeded"; return false; }
        skip_ws();
        if (pos_ >= in_.size()) { err = "Unexpected end of JSON"; return false; }
        char c = in_[pos_];
        if (c == '"') {
            out.kind = SimpleJsonVal::Kind::String;
            return parse_string(out.sval, err);
        }
        if (c == 't' && in_.substr(pos_, 4) == "true") {
            pos_ += 4;
            out.kind = SimpleJsonVal::Kind::Bool;
            out.bval = true;
            return true;
        }
        if (c == 'f' && in_.substr(pos_, 5) == "false") {
            pos_ += 5;
            out.kind = SimpleJsonVal::Kind::Bool;
            out.bval = false;
            return true;
        }
        if (c == 'n' && in_.substr(pos_, 4) == "null") {
            pos_ += 4;
            out.kind = SimpleJsonVal::Kind::Null;
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            return parse_number(out, err);
        }
        if (c == '[') {
            out.kind = SimpleJsonVal::Kind::Other;
            ++pos_;
            skip_ws();
            if (pos_ < in_.size() && in_[pos_] == ']') { ++pos_; return true; }
            while (pos_ < in_.size()) {
                SimpleJsonVal ignored;
                if (!parse_value(ignored, depth + 1, err)) return false;
                skip_ws();
                if (pos_ >= in_.size()) { err = "Unterminated JSON array"; return false; }
                if (in_[pos_] == ']') { ++pos_; return true; }
                if (in_[pos_] != ',') { err = "Expected ',' or ']' in array"; return false; }
                ++pos_;
            }
            err = "Unterminated JSON array";
            return false;
        }
        if (c == '{') {
            out.kind = SimpleJsonVal::Kind::Other;
            ++pos_;
            skip_ws();
            if (pos_ < in_.size() && in_[pos_] == '}') { ++pos_; return true; }
            while (pos_ < in_.size()) {
                skip_ws();
                std::string ignored_key;
                if (!parse_string(ignored_key, err)) return false;
                skip_ws();
                if (pos_ >= in_.size() || in_[pos_] != ':') { err = "Expected ':' in nested object"; return false; }
                ++pos_;
                SimpleJsonVal ignored_val;
                if (!parse_value(ignored_val, depth + 1, err)) return false;
                skip_ws();
                if (pos_ >= in_.size()) { err = "Unterminated nested object"; return false; }
                if (in_[pos_] == '}') { ++pos_; return true; }
                if (in_[pos_] != ',') { err = "Expected ',' or '}' in nested object"; return false; }
                ++pos_;
            }
            err = "Unterminated nested object";
            return false;
        }
        err = "Unexpected token in JSON";
        return false;
    }

    bool parse_number(SimpleJsonVal& out, std::string& err) {
        size_t start = pos_;
        bool is_float = false;
        if (in_[pos_] == '-') ++pos_;
        if (pos_ >= in_.size()) { err = "Invalid number"; return false; }
        if (in_[pos_] == '0') {
            ++pos_;
        } else if (in_[pos_] >= '1' && in_[pos_] <= '9') {
            while (pos_ < in_.size() && in_[pos_] >= '0' && in_[pos_] <= '9') ++pos_;
        } else {
            err = "Invalid number syntax";
            return false;
        }
        if (pos_ < in_.size() && in_[pos_] == '.') {
            is_float = true;
            ++pos_;
            if (pos_ >= in_.size() || in_[pos_] < '0' || in_[pos_] > '9') { err = "Invalid fraction"; return false; }
            while (pos_ < in_.size() && in_[pos_] >= '0' && in_[pos_] <= '9') ++pos_;
        }
        if (pos_ < in_.size() && (in_[pos_] == 'e' || in_[pos_] == 'E')) {
            is_float = true;
            ++pos_;
            if (pos_ < in_.size() && (in_[pos_] == '+' || in_[pos_] == '-')) ++pos_;
            if (pos_ >= in_.size() || in_[pos_] < '0' || in_[pos_] > '9') { err = "Invalid exponent"; return false; }
            while (pos_ < in_.size() && in_[pos_] >= '0' && in_[pos_] <= '9') ++pos_;
        }
        std::string token(in_.substr(start, pos_ - start));
        if (!is_float) {
            char* endp = nullptr;
            errno = 0;
            long long v = std::strtoll(token.c_str(), &endp, 10);
            if (errno == 0 && endp && *endp == '\0') {
                out.kind = SimpleJsonVal::Kind::Int;
                out.ival = static_cast<int64_t>(v);
                return true;
            }
        }
        char* endp = nullptr;
        errno = 0;
        double d = std::strtod(token.c_str(), &endp);
        if (errno != 0 || !endp || *endp != '\0') {
            err = "Number out of range";
            return false;
        }
        out.kind = SimpleJsonVal::Kind::Double;
        out.dval = d;
        return true;
    }

    std::string_view in_;
    size_t pos_{0};
};

/* ============================================================================
 * RFC 2217 Provider Configuration Schema (JSON Schema Draft 2020-12)
 * ============================================================================ */
constexpr const char* kRfc2217ConfigSchema = R"json({
  "$schema": "https://json-schema.org/draft/2020-12/schema",
  "title": "RFC 2217 Remote Serial Provider Configuration",
  "type": "object",
  "required": ["host"],
  "properties": {
    "host": {
      "type": "string",
      "minLength": 1,
      "maxLength": 256,
      "description": "Hostname, IPv4, or IPv6 address of the RFC 2217 remote serial server"
    },
    "port": {
      "type": "integer",
      "minimum": 1,
      "maximum": 65535,
      "default": 2217,
      "description": "TCP port of the RFC 2217 server (default 2217)"
    },
    "baud_rate": {
      "type": "integer",
      "minimum": 50,
      "maximum": 12000000,
      "default": 115200,
      "description": "Serial line baud rate negotiated via RFC 2217 SET-BAUDRATE"
    },
    "data_bits": {
      "type": "integer",
      "minimum": 5,
      "maximum": 8,
      "default": 8,
      "description": "Serial data bits per character (5..8) negotiated via SET-DATASIZE"
    },
    "parity": {
      "type": "string",
      "enum": ["N", "E", "O", "M", "S", "n", "e", "o", "m", "s"],
      "default": "N",
      "description": "Serial parity (N=None, E=Even, O=Odd, M=Mark, S=Space) negotiated via SET-PARITY"
    },
    "stop_bits": {
      "type": "integer",
      "enum": [1, 2, 15],
      "default": 1,
      "description": "Serial stop bits (1, 2, or 15 for 1.5 stop bits) negotiated via SET-STOPSIZE"
    },
    "flow_control": {
      "type": "string",
      "enum": ["none", "rtscts", "dtrdsr", "xonxoff"],
      "default": "none",
      "description": "Serial flow control mode negotiated via RFC 2217 SET-CONTROL"
    },
    "virtual": {
      "type": "boolean",
      "default": false,
      "description": "Use built-in in-process V1 simulated RFC 2217 server instead of OS TCP sockets"
    }
  },
  "additionalProperties": true
})json";

struct Rfc2217Config {
    std::string host;
    uint16_t port{2217};
    uint32_t baud_rate{115200};
    uint8_t data_bits{8};
    char parity{'N'};
    uint8_t stop_bits{1}; /* 1, 2, or 15 (1.5) */
    std::string flow_control{"none"};
    bool is_virtual{false};

    std::string format_framing() const {
        std::string s;
        s.push_back(static_cast<char>('0' + data_bits));
        s.push_back(parity);
        if (stop_bits == 15) s += "1.5";
        else s.push_back(static_cast<char>('0' + stop_bits));
        return s;
    }

    std::string to_json() const {
        std::ostringstream oss;
        oss << "{\"host\":\"" << json_escape(host) << "\""
            << ",\"port\":" << static_cast<unsigned>(port)
            << ",\"baud_rate\":" << static_cast<unsigned long>(baud_rate)
            << ",\"data_bits\":" << static_cast<unsigned>(data_bits)
            << ",\"parity\":\"" << parity << "\""
            << ",\"stop_bits\":" << static_cast<unsigned>(stop_bits)
            << ",\"flow_control\":\"" << json_escape(flow_control) << "\""
            << ",\"virtual\":" << (is_virtual ? "true" : "false")
            << "}";
        return oss.str();
    }
};

bool parse_and_validate_config(const char* json_cfg, Rfc2217Config& out, std::string& err) {
    if (!json_cfg || json_cfg[0] == '\0') {
        err = "Empty configuration JSON";
        return false;
    }
    std::map<std::string, SimpleJsonVal> fields;
    MinimalJsonObjectParser parser(json_cfg);
    if (!parser.parse_root_object(fields, err)) {
        return false;
    }

    auto it_host = fields.find("host");
    if (it_host == fields.end() || it_host->second.kind != SimpleJsonVal::Kind::String) {
        err = "Missing or non-string required property 'host'";
        return false;
    }
    if (it_host->second.sval.empty() || it_host->second.sval.size() > 256 ||
        contains_whitespace_or_control(it_host->second.sval)) {
        err = "Invalid 'host': must be 1..256 printable non-whitespace characters";
        return false;
    }
    out.host = it_host->second.sval;

    if (auto it = fields.find("port"); it != fields.end()) {
        if (it->second.kind != SimpleJsonVal::Kind::Int || it->second.ival < 1 || it->second.ival > 65535) {
            err = "Invalid 'port': must be integer in 1..65535";
            return false;
        }
        out.port = static_cast<uint16_t>(it->second.ival);
    }

    if (auto it = fields.find("baud_rate"); it != fields.end()) {
        if (it->second.kind != SimpleJsonVal::Kind::Int || it->second.ival < 50 || it->second.ival > 12000000) {
            err = "Invalid 'baud_rate': must be integer in 50..12000000";
            return false;
        }
        out.baud_rate = static_cast<uint32_t>(it->second.ival);
    }

    if (auto it = fields.find("data_bits"); it != fields.end()) {
        if (it->second.kind != SimpleJsonVal::Kind::Int || it->second.ival < 5 || it->second.ival > 8) {
            err = "Invalid 'data_bits': must be integer in 5..8";
            return false;
        }
        out.data_bits = static_cast<uint8_t>(it->second.ival);
    }

    if (auto it = fields.find("parity"); it != fields.end()) {
        if (it->second.kind != SimpleJsonVal::Kind::String || it->second.sval.size() != 1) {
            err = "Invalid 'parity': must be one of N, E, O, M, S";
            return false;
        }
        char p = static_cast<char>(std::toupper(static_cast<unsigned char>(it->second.sval[0])));
        if (p != 'N' && p != 'E' && p != 'O' && p != 'M' && p != 'S') {
            err = "Invalid 'parity': must be one of N, E, O, M, S";
            return false;
        }
        out.parity = p;
    }

    if (auto it = fields.find("stop_bits"); it != fields.end()) {
        if (it->second.kind != SimpleJsonVal::Kind::Int ||
            (it->second.ival != 1 && it->second.ival != 2 && it->second.ival != 15)) {
            err = "Invalid 'stop_bits': must be 1, 2, or 15";
            return false;
        }
        out.stop_bits = static_cast<uint8_t>(it->second.ival);
    }

    if (auto it = fields.find("flow_control"); it != fields.end()) {
        if (it->second.kind != SimpleJsonVal::Kind::String) {
            err = "Invalid 'flow_control': expected string";
            return false;
        }
        std::string fc = to_lower_ascii(it->second.sval);
        if (fc != "none" && fc != "rtscts" && fc != "dtrdsr" && fc != "xonxoff") {
            err = "Invalid 'flow_control': must be none, rtscts, dtrdsr, or xonxoff";
            return false;
        }
        out.flow_control = std::move(fc);
    }

    if (auto it = fields.find("virtual"); it != fields.end()) {
        if (it->second.kind != SimpleJsonVal::Kind::Bool) {
            err = "Invalid 'virtual': expected boolean";
            return false;
        }
        out.is_virtual = it->second.bval;
    }

    return true;
}

/* ============================================================================
 * Embedded IEEE CRC-32 + In-Process Simulated RFC 2217 Server (V1 Fidelity)
 * Speaks genuine RFC 2217 wire protocol + PLDL-1 commands over the wire!
 * ============================================================================ */
uint32_t crc32_ieee(const std::vector<uint8_t>& data) {
    static constexpr uint32_t kTable[16] = {
        0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu,
        0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
        0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu,
        0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu
    };
    uint32_t crc = 0xFFFFFFFFu;
    for (uint8_t b : data) {
        crc ^= b;
        crc = (crc >> 4) ^ kTable[crc & 0x0Fu];
        crc = (crc >> 4) ^ kTable[crc & 0x0Fu];
    }
    return crc ^ 0xFFFFFFFFu;
}

class SimulatedRfc2217Server {
public:
    void reset() {
        parser_.reset();
        wire_out_.clear();
        line_buf_.clear();
        in_binary_put_ = false;
        put_name_.clear();
        expected_bin_len_ = 0;
        bin_buf_.clear();
        skip_lf_after_cr_ = false;
        objects_.clear();
        vars_.clear();
        vars_["media.darkness"] = "12";
        vars_["media.speed"] = "4";
        vars_["device.name"] = "PL-REF-LP1";
        baud_rate_ = 115200;
        data_bits_ = 8;
        parity_wire_ = rfc2217::kParityNone;
        stop_wire_ = rfc2217::kStop1;
        flow_wire_ = rfc2217::kCtrlFlowNone;
        break_on_ = false;
        dtr_on_ = true;
        rts_on_ = true;
        line_state_ = rfc2217::kLineTxShiftEmpty | rfc2217::kLineTxHoldEmpty;
        modem_state_ = rfc2217::kModemDcd | rfc2217::kModemDsr | rfc2217::kModemCts;
        linestate_mask_ = 0xFF;
        modemstate_mask_ = 0xFF;
        subneg_handled_ = 0;
        iac_unescaped_ = 0;
        iac_escaped_ = 0;
        will_sent_.fill(false);
        do_sent_.fill(false);
    }

    void feed_client_wire(const uint8_t* bytes, size_t len) {
        rfc2217::WireParser::Callbacks cb{};
        cb.ctx = this;
        cb.on_data = &SimulatedRfc2217Server::s_on_data;
        cb.on_negotiate = &SimulatedRfc2217Server::s_on_negotiate;
        cb.on_subneg = &SimulatedRfc2217Server::s_on_subneg;
        parser_.feed(bytes, len, cb);
    }

    std::vector<uint8_t> take_server_wire() {
        std::vector<uint8_t> out;
        out.swap(wire_out_);
        return out;
    }

    uint64_t subneg_handled() const { return subneg_handled_; }

private:
    static void s_on_data(void* ctx, uint8_t b, bool was_escaped) {
        static_cast<SimulatedRfc2217Server*>(ctx)->on_app_byte(b, was_escaped);
    }
    static void s_on_negotiate(void* ctx, uint8_t verb, uint8_t opt) {
        static_cast<SimulatedRfc2217Server*>(ctx)->on_negotiate(verb, opt);
    }
    static void s_on_subneg(void* ctx, uint8_t opt, const uint8_t* body, size_t len) {
        static_cast<SimulatedRfc2217Server*>(ctx)->on_subneg(opt, body, len);
    }

    bool option_supported(uint8_t opt) const {
        return opt == rfc2217::kOptBinary || opt == rfc2217::kOptSga || opt == rfc2217::kOptComPort;
    }

    void on_negotiate(uint8_t verb, uint8_t opt) {
        if (verb == rfc2217::kWill) {
            if (option_supported(opt)) {
                if (!do_sent_[opt]) {
                    rfc2217::append_telnet_cmd(wire_out_, rfc2217::kDo, opt);
                    do_sent_[opt] = true;
                }
            } else {
                rfc2217::append_telnet_cmd(wire_out_, rfc2217::kDont, opt);
            }
        } else if (verb == rfc2217::kDo) {
            if (option_supported(opt)) {
                if (!will_sent_[opt]) {
                    rfc2217::append_telnet_cmd(wire_out_, rfc2217::kWill, opt);
                    will_sent_[opt] = true;
                }
            } else {
                rfc2217::append_telnet_cmd(wire_out_, rfc2217::kWont, opt);
            }
        }
    }

    void on_subneg(uint8_t opt, const uint8_t* body, size_t len) {
        if (opt != rfc2217::kOptComPort || !body || len == 0) return;
        subneg_handled_++;
        uint8_t cmd = body[0];
        const uint8_t* arg = (len > 1) ? (body + 1) : nullptr;
        size_t arg_len = len - 1;

        switch (cmd) {
            case rfc2217::kCmdSignature: {
                const char* sig = "PL-RFC2217-SIM-1.0";
                rfc2217::append_com_port_subneg(
                    wire_out_,
                    static_cast<uint8_t>(rfc2217::kCmdSignature + rfc2217::kServerReplyOffset),
                    reinterpret_cast<const uint8_t*>(sig), std::strlen(sig), &iac_escaped_);
                break;
            }
            case rfc2217::kCmdSetBaudrate: {
                if (arg && arg_len >= 4) {
                    uint32_t req = (static_cast<uint32_t>(arg[0]) << 24) |
                                   (static_cast<uint32_t>(arg[1]) << 16) |
                                   (static_cast<uint32_t>(arg[2]) << 8) |
                                   static_cast<uint32_t>(arg[3]);
                    if (req >= 50u && req <= 12000000u) baud_rate_ = req;
                }
                rfc2217::append_set_baudrate(
                    wire_out_,
                    static_cast<uint8_t>(rfc2217::kCmdSetBaudrate + rfc2217::kServerReplyOffset),
                    baud_rate_, &iac_escaped_);
                break;
            }
            case rfc2217::kCmdSetDatasize: {
                if (arg && arg_len >= 1 && arg[0] >= 5 && arg[0] <= 8) {
                    data_bits_ = arg[0];
                }
                rfc2217::append_single_byte_cmd(
                    wire_out_,
                    static_cast<uint8_t>(rfc2217::kCmdSetDatasize + rfc2217::kServerReplyOffset),
                    data_bits_, &iac_escaped_);
                break;
            }
            case rfc2217::kCmdSetParity: {
                if (arg && arg_len >= 1 && arg[0] >= 1 && arg[0] <= 5) {
                    parity_wire_ = arg[0];
                }
                rfc2217::append_single_byte_cmd(
                    wire_out_,
                    static_cast<uint8_t>(rfc2217::kCmdSetParity + rfc2217::kServerReplyOffset),
                    parity_wire_, &iac_escaped_);
                break;
            }
            case rfc2217::kCmdSetStopsize: {
                if (arg && arg_len >= 1 && arg[0] >= 1 && arg[0] <= 3) {
                    stop_wire_ = arg[0];
                }
                rfc2217::append_single_byte_cmd(
                    wire_out_,
                    static_cast<uint8_t>(rfc2217::kCmdSetStopsize + rfc2217::kServerReplyOffset),
                    stop_wire_, &iac_escaped_);
                break;
            }
            case rfc2217::kCmdSetControl: {
                uint8_t reply_val = flow_wire_;
                if (arg && arg_len >= 1) {
                    uint8_t v = arg[0];
                    if (v == rfc2217::kCtrlFlowNone || v == rfc2217::kCtrlFlowXonXoff ||
                        v == rfc2217::kCtrlFlowHardware || v == rfc2217::kCtrlFlowDsr) {
                        flow_wire_ = v;
                        reply_val = flow_wire_;
                    } else if (v == rfc2217::kCtrlFlowRequest) {
                        reply_val = flow_wire_;
                    } else if (v == rfc2217::kCtrlBreakOn) {
                        break_on_ = true;
                        reply_val = rfc2217::kCtrlBreakOn;
                    } else if (v == rfc2217::kCtrlBreakOff) {
                        break_on_ = false;
                        reply_val = rfc2217::kCtrlBreakOff;
                    } else if (v == rfc2217::kCtrlBreakRequest) {
                        reply_val = break_on_ ? rfc2217::kCtrlBreakOn : rfc2217::kCtrlBreakOff;
                    } else if (v == rfc2217::kCtrlDtrOn) {
                        dtr_on_ = true;
                        reply_val = rfc2217::kCtrlDtrOn;
                    } else if (v == rfc2217::kCtrlDtrOff) {
                        dtr_on_ = false;
                        reply_val = rfc2217::kCtrlDtrOff;
                    } else if (v == rfc2217::kCtrlDtrRequest) {
                        reply_val = dtr_on_ ? rfc2217::kCtrlDtrOn : rfc2217::kCtrlDtrOff;
                    } else if (v == rfc2217::kCtrlRtsOn) {
                        rts_on_ = true;
                        reply_val = rfc2217::kCtrlRtsOn;
                    } else if (v == rfc2217::kCtrlRtsOff) {
                        rts_on_ = false;
                        reply_val = rfc2217::kCtrlRtsOff;
                    } else if (v == rfc2217::kCtrlRtsRequest) {
                        reply_val = rts_on_ ? rfc2217::kCtrlRtsOn : rfc2217::kCtrlRtsOff;
                    }
                }
                rfc2217::append_single_byte_cmd(
                    wire_out_,
                    static_cast<uint8_t>(rfc2217::kCmdSetControl + rfc2217::kServerReplyOffset),
                    reply_val, &iac_escaped_);
                break;
            }
            case rfc2217::kCmdSetLinestateMask: {
                if (arg && arg_len >= 1) linestate_mask_ = arg[0];
                rfc2217::append_single_byte_cmd(
                    wire_out_,
                    static_cast<uint8_t>(rfc2217::kCmdSetLinestateMask + rfc2217::kServerReplyOffset),
                    linestate_mask_, &iac_escaped_);
                if ((line_state_ & linestate_mask_) != 0) {
                    rfc2217::append_single_byte_cmd(
                        wire_out_,
                        static_cast<uint8_t>(rfc2217::kCmdNotifyLinestate + rfc2217::kServerReplyOffset),
                        static_cast<uint8_t>(line_state_ & linestate_mask_), &iac_escaped_);
                }
                break;
            }
            case rfc2217::kCmdSetModemstateMask: {
                if (arg && arg_len >= 1) modemstate_mask_ = arg[0];
                rfc2217::append_single_byte_cmd(
                    wire_out_,
                    static_cast<uint8_t>(rfc2217::kCmdSetModemstateMask + rfc2217::kServerReplyOffset),
                    modemstate_mask_, &iac_escaped_);
                if ((modem_state_ & modemstate_mask_) != 0) {
                    rfc2217::append_single_byte_cmd(
                        wire_out_,
                        static_cast<uint8_t>(rfc2217::kCmdNotifyModemstate + rfc2217::kServerReplyOffset),
                        static_cast<uint8_t>(modem_state_ & modemstate_mask_), &iac_escaped_);
                }
                break;
            }
            case rfc2217::kCmdPurgeData: {
                uint8_t mode = (arg && arg_len >= 1) ? arg[0] : rfc2217::kPurgeBoth;
                if (mode == rfc2217::kPurgeRx || mode == rfc2217::kPurgeBoth) {
                    line_buf_.clear();
                    in_binary_put_ = false;
                    bin_buf_.clear();
                    expected_bin_len_ = 0;
                    skip_lf_after_cr_ = false;
                }
                rfc2217::append_single_byte_cmd(
                    wire_out_,
                    static_cast<uint8_t>(rfc2217::kCmdPurgeData + rfc2217::kServerReplyOffset),
                    mode, &iac_escaped_);
                break;
            }
            default:
                break;
        }
    }

    void emit_app_reply(std::string_view line) {
        std::string full(line);
        full += "\r\n";
        rfc2217::encode_app_bytes(
            reinterpret_cast<const uint8_t*>(full.data()), full.size(), wire_out_, &iac_escaped_);
    }

    void emit_raw_app_bytes(const std::vector<uint8_t>& raw) {
        if (!raw.empty()) {
            rfc2217::encode_app_bytes(raw.data(), raw.size(), wire_out_, &iac_escaped_);
        }
    }

    void on_app_byte(uint8_t b, bool was_escaped) {
        if (was_escaped) iac_unescaped_++;

        if (skip_lf_after_cr_) {
            skip_lf_after_cr_ = false;
            if (b == '\n') return;
        }

        if (in_binary_put_) {
            bin_buf_.push_back(b);
            if (bin_buf_.size() >= expected_bin_len_) {
                uint32_t crc = crc32_ieee(bin_buf_);
                objects_[put_name_] = StoredObj{bin_buf_, crc};
                char hex[16];
                std::snprintf(hex, sizeof(hex), "%08X", crc);
                emit_app_reply("OK STORED " + put_name_ + " " + std::to_string(bin_buf_.size()) + " " + hex);
                in_binary_put_ = false;
                put_name_.clear();
                bin_buf_.clear();
                expected_bin_len_ = 0;
            }
            return;
        }

        if (b == '\r' || b == '\n') {
            if (line_buf_.empty()) return;
            std::string cmd = std::move(line_buf_);
            line_buf_.clear();
            process_pldl_command(cmd, b == '\r');
            return;
        }

        if (line_buf_.size() < 4096u) {
            line_buf_.push_back(static_cast<char>(b));
        }
    }

    void process_pldl_command(std::string_view raw_cmd, bool ended_with_cr) {
        while (!raw_cmd.empty() && (raw_cmd.front() == ' ' || raw_cmd.front() == '\t')) raw_cmd.remove_prefix(1);
        while (!raw_cmd.empty() && (raw_cmd.back() == ' ' || raw_cmd.back() == '\t')) raw_cmd.remove_suffix(1);
        if (raw_cmd.empty()) return;

        if (raw_cmd == "@ID?") {
            emit_app_reply("PL-REF-LP1 FW=1.0.0 SN=PLREF-RFC2217 PROTO=PLDL-1");
            return;
        }
        if (raw_cmd == "@STAT?") {
            std::ostringstream oss;
            oss << "STATE=READY PAPER=OK COVER=CLOSED RIBBON=OK IFACE=rfc2217"
                << " BAUD=" << baud_rate_
                << " FRAME=" << static_cast<unsigned>(data_bits_)
                << rfc2217::parity_wire_to_char(parity_wire_)
                << (stop_wire_ == rfc2217::kStop15 ? "1.5" : std::to_string(rfc2217::stop_wire_to_bits(stop_wire_)))
                << " FLOW=" << rfc2217::flow_wire_to_str(flow_wire_);
            emit_app_reply(oss.str());
            return;
        }
        if (raw_cmd.starts_with("@PUT ")) {
            std::istringstream iss(std::string(raw_cmd.substr(5)));
            std::string name;
            size_t len = 0;
            if ((iss >> name >> len) && len <= 2u * 1024u * 1024u && !contains_control_chars(name)) {
                if (ended_with_cr) skip_lf_after_cr_ = true;
                if (len == 0) {
                    objects_[name] = StoredObj{{}, 0u};
                    emit_app_reply("OK STORED " + name + " 0 00000000");
                } else {
                    in_binary_put_ = true;
                    put_name_ = name;
                    expected_bin_len_ = len;
                    bin_buf_.clear();
                    bin_buf_.reserve(len);
                }
            } else {
                emit_app_reply("ERR INVALID_PUT");
            }
            return;
        }
        if (raw_cmd.starts_with("@FETCH ")) {
            std::string name(raw_cmd.substr(7));
            auto it = objects_.find(name);
            if (it == objects_.end()) {
                emit_app_reply("ERR NOT_FOUND " + name);
                return;
            }
            char hex[16];
            std::snprintf(hex, sizeof(hex), "%08X", it->second.crc32);
            emit_app_reply("OK OBJECT " + name + " " + std::to_string(it->second.data.size()) + " " + hex);
            return;
        }
        if (raw_cmd.starts_with("@GETBIN ")) {
            std::string name(raw_cmd.substr(8));
            auto it = objects_.find(name);
            if (it == objects_.end()) {
                emit_app_reply("ERR NOT_FOUND " + name);
                return;
            }
            emit_raw_app_bytes(it->second.data);
            return;
        }
        if (raw_cmd == "@LIST") {
            if (objects_.empty()) {
                emit_app_reply("OBJ NONE");
                return;
            }
            std::ostringstream oss;
            bool first = true;
            for (const auto& [name, obj] : objects_) {
                if (!first) oss << "\r\n";
                first = false;
                char hex[16];
                std::snprintf(hex, sizeof(hex), "%08X", obj.crc32);
                oss << "OBJ " << name << " " << obj.data.size() << " " << hex;
            }
            emit_app_reply(oss.str());
            return;
        }
        if (raw_cmd.starts_with("@DEL ")) {
            std::string name(raw_cmd.substr(5));
            if (objects_.erase(name) == 0) emit_app_reply("ERR NOT_FOUND " + name);
            else emit_app_reply("OK DELETED " + name);
            return;
        }
        if (raw_cmd.starts_with("@GET ")) {
            std::string key(raw_cmd.substr(5));
            auto it = vars_.find(key);
            if (it == vars_.end()) emit_app_reply("ERR NOT_FOUND " + key);
            else emit_app_reply(key + "=" + it->second);
            return;
        }
        if (raw_cmd.starts_with("@SET ")) {
            auto body = raw_cmd.substr(5);
            auto eq = body.find('=');
            if (eq == std::string_view::npos || eq == 0) {
                emit_app_reply("ERR SYNTAX");
                return;
            }
            std::string key(body.substr(0, eq));
            std::string val(body.substr(eq + 1));
            if (contains_control_chars(key) || contains_control_chars(val)) {
                emit_app_reply("ERR INVALID_VALUE");
                return;
            }
            vars_[key] = val;
            emit_app_reply("OK " + key + "=" + val);
            return;
        }
        if (raw_cmd.starts_with("@PRINT")) {
            uint64_t copies = 1;
            if (raw_cmd.size() > 7) {
                uint64_t parsed = 0;
                if (!parse_strict_uint64(raw_cmd.substr(7), parsed) || parsed < 1 || parsed > 1000) {
                    emit_app_reply("ERR INVALID_COPIES");
                    return;
                }
                copies = parsed;
            }
            emit_app_reply("OK PRINTED " + std::to_string(copies));
            return;
        }
        if (raw_cmd.starts_with("@ECHO ")) {
            emit_app_reply(raw_cmd.substr(6));
            return;
        }
        if (raw_cmd == "@RESET") {
            emit_app_reply("OK RESETTING");
            return;
        }
        emit_app_reply("ERR UNKNOWN_CMD");
    }

    struct StoredObj {
        std::vector<uint8_t> data;
        uint32_t crc32{0};
    };

    rfc2217::WireParser parser_;
    std::vector<uint8_t> wire_out_;
    std::string line_buf_;
    bool in_binary_put_{false};
    bool skip_lf_after_cr_{false};
    std::string put_name_;
    size_t expected_bin_len_{0};
    std::vector<uint8_t> bin_buf_;
    std::map<std::string, StoredObj> objects_;
    std::map<std::string, std::string> vars_;

    uint32_t baud_rate_{115200};
    uint8_t data_bits_{8};
    uint8_t parity_wire_{rfc2217::kParityNone};
    uint8_t stop_wire_{rfc2217::kStop1};
    uint8_t flow_wire_{rfc2217::kCtrlFlowNone};
    bool break_on_{false};
    bool dtr_on_{true};
    bool rts_on_{true};
    uint8_t line_state_{rfc2217::kLineTxShiftEmpty | rfc2217::kLineTxHoldEmpty};
    uint8_t modem_state_{rfc2217::kModemDcd | rfc2217::kModemDsr | rfc2217::kModemCts};
    uint8_t linestate_mask_{0xFF};
    uint8_t modemstate_mask_{0xFF};
    uint64_t subneg_handled_{0};
    uint64_t iac_unescaped_{0};
    uint64_t iac_escaped_{0};
    std::array<bool, 256> will_sent_{};
    std::array<bool, 256> do_sent_{};
};

/* ============================================================================
 * Provider Context & Transport Instance State
 * ============================================================================ */
struct Rfc2217ProviderCtx {
    PlHostApiV1 host_api{};
    bool has_host_api{false};
#if defined(_WIN32)
    bool wsa_initialized{false};
#endif

    void emit_diag(int32_t level, const char* op, int32_t pl_err, int64_t os_err,
                   const char* dev_id, const std::string& msg) const {
        if (has_host_api && host_api.emit_diagnostic) {
            host_api.emit_diagnostic(host_api.host_ctx,
                                     level,
                                     "io.github.mkduncan.peripherallink.ext.rfc2217",
                                     op,
                                     pl_err,
                                     os_err,
                                     0,
                                     dev_id ? dev_id : "",
                                     msg.c_str());
        }
    }
};

struct Rfc2217Instance {
    Rfc2217ProviderCtx* pctx{nullptr};
    Rfc2217Config cfg{};
    std::string device_id;

    std::mutex mu;
    bool opened{false};
    bool faulted{false};
    bool stream_desynced{false};
    NativeSocket sock{kInvalidSocket};

    /* Client-side RFC 2217 wire state */
    rfc2217::WireParser rx_parser;
    std::deque<uint8_t> app_rx_buf;
    std::vector<uint8_t> tx_ctrl_queue;
    std::deque<uint8_t> pending_tx_wire;

    /* Telnet & RFC 2217 negotiated state / telemetry */
    std::array<bool, 256> local_will_sent{};
    std::array<bool, 256> local_enabled{};
    std::array<bool, 256> remote_do_sent{};
    std::array<bool, 256> remote_enabled{};
    bool com_port_negotiated{false};
    bool com_port_refused{false};
    bool com_port_subneg_sent{false};
    bool remote_suspended{false};
    bool binary_negotiated{false};
    uint32_t negotiated_baud{115200};
    uint8_t negotiated_data_bits{8};
    char negotiated_parity{'N'};
    uint8_t negotiated_stop_bits{1};
    std::string negotiated_flow{"none"};
    uint8_t line_state{0};
    uint8_t modem_state{0};
    std::string server_signature;

    uint64_t tx_wire_bytes{0};
    uint64_t rx_wire_bytes{0};
    uint64_t iac_escapes_tx{0};
    uint64_t iac_unescapes_rx{0};
    uint64_t subneg_sent{0};
    uint64_t subneg_received{0};

    /* Built-in V1 simulated RFC 2217 server (used when cfg.is_virtual == true) */
    SimulatedRfc2217Server sim_server;

    ~Rfc2217Instance() {
        if (sock != kInvalidSocket) {
            close_socket(sock);
            sock = kInvalidSocket;
        }
    }

    static void s_client_on_data(void* ctx, uint8_t b, bool was_escaped) {
        auto* self = static_cast<Rfc2217Instance*>(ctx);
        if (was_escaped) self->iac_unescapes_rx++;
        self->app_rx_buf.push_back(b);
    }

    static void s_client_on_negotiate(void* ctx, uint8_t verb, uint8_t opt) {
        static_cast<Rfc2217Instance*>(ctx)->handle_server_negotiate(verb, opt);
    }

    static void s_client_on_subneg(void* ctx, uint8_t opt, const uint8_t* body, size_t len) {
        static_cast<Rfc2217Instance*>(ctx)->handle_server_subneg(opt, body, len);
    }

    void reset_protocol_state_locked() {
        rx_parser.reset();
        app_rx_buf.clear();
        tx_ctrl_queue.clear();
        pending_tx_wire.clear();
        stream_desynced = false;
        local_will_sent.fill(false);
        local_enabled.fill(false);
        remote_do_sent.fill(false);
        remote_enabled.fill(false);
        com_port_negotiated = false;
        com_port_refused = false;
        com_port_subneg_sent = false;
        remote_suspended = false;
        binary_negotiated = false;
        negotiated_baud = cfg.baud_rate;
        negotiated_data_bits = cfg.data_bits;
        negotiated_parity = cfg.parity;
        negotiated_stop_bits = cfg.stop_bits;
        negotiated_flow = cfg.flow_control;
        line_state = 0;
        modem_state = 0;
        server_signature.clear();
        tx_wire_bytes = 0;
        rx_wire_bytes = 0;
        iac_escapes_tx = 0;
        iac_unescapes_rx = 0;
        subneg_sent = 0;
        subneg_received = 0;
    }

    bool local_option_supported(uint8_t opt) const {
        return opt == rfc2217::kOptBinary || opt == rfc2217::kOptSga || opt == rfc2217::kOptComPort;
    }

    bool remote_option_supported(uint8_t opt) const {
        /* RFC 2217 option 44 is negotiated client-WILL / server-DO only */
        return opt == rfc2217::kOptBinary || opt == rfc2217::kOptSga;
    }

    void append_com_port_config_subnegs_locked(std::vector<uint8_t>& wire) {
        if (com_port_subneg_sent) return;
        com_port_subneg_sent = true;
        rfc2217::append_com_port_subneg(wire, rfc2217::kCmdSignature, nullptr, 0, &iac_escapes_tx);
        subneg_sent++;
        rfc2217::append_set_baudrate(wire, rfc2217::kCmdSetBaudrate, cfg.baud_rate, &iac_escapes_tx);
        subneg_sent++;
        rfc2217::append_single_byte_cmd(wire, rfc2217::kCmdSetDatasize, cfg.data_bits, &iac_escapes_tx);
        subneg_sent++;
        rfc2217::append_single_byte_cmd(wire, rfc2217::kCmdSetParity, rfc2217::parity_char_to_wire(cfg.parity), &iac_escapes_tx);
        subneg_sent++;
        rfc2217::append_single_byte_cmd(wire, rfc2217::kCmdSetStopsize, rfc2217::stop_bits_to_wire(cfg.stop_bits), &iac_escapes_tx);
        subneg_sent++;
        rfc2217::append_single_byte_cmd(wire, rfc2217::kCmdSetControl, rfc2217::flow_str_to_wire(cfg.flow_control), &iac_escapes_tx);
        subneg_sent++;
        rfc2217::append_single_byte_cmd(wire, rfc2217::kCmdSetControl, rfc2217::kCtrlDtrOn, &iac_escapes_tx);
        subneg_sent++;
        rfc2217::append_single_byte_cmd(wire, rfc2217::kCmdSetControl, rfc2217::kCtrlRtsOn, &iac_escapes_tx);
        subneg_sent++;
        rfc2217::append_single_byte_cmd(wire, rfc2217::kCmdSetLinestateMask, 0xFFu, &iac_escapes_tx);
        subneg_sent++;
        rfc2217::append_single_byte_cmd(wire, rfc2217::kCmdSetModemstateMask, 0xFFu, &iac_escapes_tx);
        subneg_sent++;
    }

    void handle_server_negotiate(uint8_t verb, uint8_t opt) {
        if (verb == rfc2217::kWill) {
            if (remote_option_supported(opt)) {
                remote_enabled[opt] = true;
                if (!remote_do_sent[opt]) {
                    rfc2217::append_telnet_cmd(tx_ctrl_queue, rfc2217::kDo, opt);
                    remote_do_sent[opt] = true;
                }
            } else {
                remote_enabled[opt] = false;
                remote_do_sent[opt] = false;
                rfc2217::append_telnet_cmd(tx_ctrl_queue, rfc2217::kDont, opt);
            }
        } else if (verb == rfc2217::kDo) {
            if (local_option_supported(opt)) {
                local_enabled[opt] = true;
                if (!local_will_sent[opt]) {
                    rfc2217::append_telnet_cmd(tx_ctrl_queue, rfc2217::kWill, opt);
                    local_will_sent[opt] = true;
                }
                if (opt == rfc2217::kOptComPort) {
                    com_port_refused = false;
                    com_port_negotiated = true;
                    /* RFC 855: transmit COM-PORT-OPTION subnegotiations only after DO 44 is received */
                    append_com_port_config_subnegs_locked(tx_ctrl_queue);
                }
            } else {
                local_enabled[opt] = false;
                local_will_sent[opt] = false;
                rfc2217::append_telnet_cmd(tx_ctrl_queue, rfc2217::kWont, opt);
            }
        } else if (verb == rfc2217::kWont) {
            /* Remote peer disables or refuses its WILL for opt (distinct from client local WILL) */
            if (remote_enabled[opt]) {
                rfc2217::append_telnet_cmd(tx_ctrl_queue, rfc2217::kDont, opt);
            }
            remote_enabled[opt] = false;
            remote_do_sent[opt] = false;
        } else if (verb == rfc2217::kDont) {
            /* Remote peer refuses or disables client's local WILL for opt */
            if (local_enabled[opt]) {
                rfc2217::append_telnet_cmd(tx_ctrl_queue, rfc2217::kWont, opt);
            }
            local_enabled[opt] = false;
            local_will_sent[opt] = false;
            if (opt == rfc2217::kOptComPort) {
                com_port_negotiated = false;
                com_port_refused = true;
            }
        }
        binary_negotiated = local_enabled[rfc2217::kOptBinary] && remote_enabled[rfc2217::kOptBinary];
    }

    void handle_server_subneg(uint8_t opt, const uint8_t* body, size_t len) {
        if (opt != rfc2217::kOptComPort || !body || len == 0) return;
        subneg_received++;
        com_port_negotiated = true;
        uint8_t cmd = body[0];
        const uint8_t* arg = (len > 1) ? (body + 1) : nullptr;
        size_t arg_len = len - 1;

        /* Normalize server-to-client (+100) and direct notification codes */
        uint8_t base = (cmd >= rfc2217::kServerReplyOffset)
                     ? static_cast<uint8_t>(cmd - rfc2217::kServerReplyOffset)
                     : cmd;
        switch (base) {
            case rfc2217::kCmdSignature:
                if (arg && arg_len > 0) {
                    server_signature.assign(reinterpret_cast<const char*>(arg), arg_len);
                } else {
                    /* RFC 2217 SIGNATURE request from server: answer with client signature */
                    const char* client_sig = "PeripheralLink-RFC2217-0.1.0";
                    rfc2217::append_com_port_subneg(
                        tx_ctrl_queue,
                        rfc2217::kCmdSignature,
                        reinterpret_cast<const uint8_t*>(client_sig),
                        std::strlen(client_sig),
                        &iac_escapes_tx);
                    subneg_sent++;
                }
                break;
            case rfc2217::kCmdSetBaudrate:
                if (arg && arg_len >= 4) {
                    negotiated_baud = (static_cast<uint32_t>(arg[0]) << 24) |
                                      (static_cast<uint32_t>(arg[1]) << 16) |
                                      (static_cast<uint32_t>(arg[2]) << 8) |
                                      static_cast<uint32_t>(arg[3]);
                }
                break;
            case rfc2217::kCmdSetDatasize:
                if (arg && arg_len >= 1) negotiated_data_bits = arg[0];
                break;
            case rfc2217::kCmdSetParity:
                if (arg && arg_len >= 1) negotiated_parity = rfc2217::parity_wire_to_char(arg[0]);
                break;
            case rfc2217::kCmdSetStopsize:
                if (arg && arg_len >= 1) negotiated_stop_bits = static_cast<uint8_t>(rfc2217::stop_wire_to_bits(arg[0]));
                break;
            case rfc2217::kCmdSetControl:
                if (arg && arg_len >= 1) {
                    uint8_t v = arg[0];
                    if (v == rfc2217::kCtrlFlowNone || v == rfc2217::kCtrlFlowXonXoff ||
                        v == rfc2217::kCtrlFlowHardware || v == rfc2217::kCtrlFlowDsr) {
                        negotiated_flow = rfc2217::flow_wire_to_str(v);
                    }
                }
                break;
            case rfc2217::kCmdNotifyLinestate:
                if (arg && arg_len >= 1) line_state = arg[0];
                break;
            case rfc2217::kCmdNotifyModemstate:
                if (arg && arg_len >= 1) modem_state = arg[0];
                break;
            case rfc2217::kCmdFlowcontrolSuspend:
                remote_suspended = true;
                break;
            case rfc2217::kCmdFlowcontrolResume:
                remote_suspended = false;
                break;
            default:
                break;
        }
    }

    void feed_rx_wire_locked(const uint8_t* bytes, size_t len) {
        if (len == 0) return;
        rx_wire_bytes += len;
        rfc2217::WireParser::Callbacks cb{};
        cb.ctx = this;
        cb.on_data = &Rfc2217Instance::s_client_on_data;
        cb.on_negotiate = &Rfc2217Instance::s_client_on_negotiate;
        cb.on_subneg = &Rfc2217Instance::s_client_on_subneg;
        rx_parser.feed(bytes, len, cb);
    }

    std::vector<uint8_t> build_initial_handshake_locked() {
        std::vector<uint8_t> wire;
        wire.reserve(32);

        /* Telnet option negotiations only: RFC 855 requires waiting for server DO 44 before any SB 44,
         * and RFC 2217 defines client WILL 44 / server DO 44 (never client DO 44). */
        auto send_will = [&](uint8_t opt) {
            rfc2217::append_telnet_cmd(wire, rfc2217::kWill, opt);
            local_will_sent[opt] = true;
        };
        auto send_do = [&](uint8_t opt) {
            rfc2217::append_telnet_cmd(wire, rfc2217::kDo, opt);
            remote_do_sent[opt] = true;
        };

        send_will(rfc2217::kOptBinary);
        send_do(rfc2217::kOptBinary);
        send_will(rfc2217::kOptSga);
        send_do(rfc2217::kOptSga);
        send_will(rfc2217::kOptComPort);

        return wire;
    }

    /* Send wire bytes over virtual server OR live TCP socket */
    int32_t transmit_wire_locked(const uint8_t* wire_data,
                                 size_t wire_len,
                                 uint32_t deadline_ms,
                                 PlCancelCheckFn cancel_fn,
                                 void* cancel_ctx,
                                 int64_t* out_os_err) {
        if (cfg.is_virtual) {
            if (wire_len > 0) {
                tx_wire_bytes += wire_len;
                sim_server.feed_client_wire(wire_data, wire_len);
            }
            /* Pump server wire responses and any follow-up client Telnet responses */
            for (int round = 0; round < 4; ++round) {
                auto srv_wire = sim_server.take_server_wire();
                if (!srv_wire.empty()) {
                    feed_rx_wire_locked(srv_wire.data(), srv_wire.size());
                }
                if (!tx_ctrl_queue.empty()) {
                    std::vector<uint8_t> ctrl;
                    ctrl.swap(tx_ctrl_queue);
                    tx_wire_bytes += ctrl.size();
                    sim_server.feed_client_wire(ctrl.data(), ctrl.size());
                } else {
                    break;
                }
            }
            return PL_OK;
        }

        /* Live TCP socket mode: enqueue pending control + payload bytes */
        if (!tx_ctrl_queue.empty()) {
            pending_tx_wire.insert(pending_tx_wire.end(), tx_ctrl_queue.begin(), tx_ctrl_queue.end());
            tx_ctrl_queue.clear();
        }
        if (wire_len > 0) {
            pending_tx_wire.insert(pending_tx_wire.end(), wire_data, wire_data + wire_len);
        }
        return flush_pending_tx_socket_locked(deadline_ms, cancel_fn, cancel_ctx, out_os_err);
    }

    int32_t flush_pending_tx_until_locked(
        std::chrono::steady_clock::time_point end,
        bool nonblocking_poll,
        PlCancelCheckFn cancel_fn,
        void* cancel_ctx,
        int64_t* out_os_err,
        size_t* out_wire_bytes_sent = nullptr,
        const std::vector<std::pair<size_t, size_t>>* app_wire_spans = nullptr) {
        if (out_wire_bytes_sent) *out_wire_bytes_sent = 0;
        if (cfg.is_virtual || pending_tx_wire.empty()) return PL_OK;
        if (sock == kInvalidSocket) return PL_ERR_DISCONNECTED;

        std::vector<uint8_t> chunk;
        chunk.reserve(4096);
        size_t total_sent = 0;

        while (!pending_tx_wire.empty()) {
            if (cancel_fn && cancel_fn(cancel_ctx)) {
                if (out_wire_bytes_sent) *out_wire_bytes_sent = total_sent;
                return PL_ERR_CANCELLED;
            }

            /* Honor RFC 2217 server FLOWCONTROL-SUSPEND (108): poll RX for RESUME (109) before sending */
            while (remote_suspended) {
                if (cancel_fn && cancel_fn(cancel_ctx)) {
                    if (out_wire_bytes_sent) *out_wire_bytes_sent = total_sent;
                    return PL_ERR_CANCELLED;
                }
                int rx_slice = 0;
                if (!nonblocking_poll) {
                    auto now = std::chrono::steady_clock::now();
                    if (now >= end) {
                        if (out_wire_bytes_sent) *out_wire_bytes_sent = total_sent;
                        return PL_ERR_TIMEOUT;
                    }
                    int64_t rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(end - now).count();
                    rx_slice = static_cast<int>(std::min<int64_t>(25, std::max<int64_t>(1, rem_ms)));
                }
                short rrev = 0;
                int rpr = poll_socket(sock, POLLIN, rx_slice, &rrev);
                if (rpr == 0) {
                    if (nonblocking_poll || std::chrono::steady_clock::now() >= end) {
                        if (out_wire_bytes_sent) *out_wire_bytes_sent = total_sent;
                        return PL_ERR_TIMEOUT;
                    }
                    continue;
                }
                if (rpr < 0) {
                    if (out_os_err) *out_os_err = last_socket_error();
                    faulted = true;
                    if (out_wire_bytes_sent) *out_wire_bytes_sent = total_sent;
                    return PL_ERR_IO;
                }
                std::array<uint8_t, 1024> rx_tmp{};
                auto got = ::recv(sock, reinterpret_cast<char*>(rx_tmp.data()), static_cast<int>(rx_tmp.size()), 0);
                if (got == 0) {
                    faulted = true;
                    if (out_wire_bytes_sent) *out_wire_bytes_sent = total_sent;
                    return PL_ERR_DISCONNECTED;
                }
                if (got < 0) {
                    int64_t err = last_socket_error();
                    if (is_would_block(err)) {
                        if (nonblocking_poll) {
                            if (out_wire_bytes_sent) *out_wire_bytes_sent = total_sent;
                            return PL_ERR_TIMEOUT;
                        }
                        continue;
                    }
                    if (out_os_err) *out_os_err = err;
                    faulted = true;
                    if (out_wire_bytes_sent) *out_wire_bytes_sent = total_sent;
                    return PL_ERR_DISCONNECTED;
                }
                feed_rx_wire_locked(rx_tmp.data(), static_cast<size_t>(got));
            }

            int slice = 0;
            if (!nonblocking_poll) {
                auto now = std::chrono::steady_clock::now();
                if (now >= end) {
                    if (out_wire_bytes_sent) *out_wire_bytes_sent = total_sent;
                    return PL_ERR_TIMEOUT;
                }
                int64_t rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(end - now).count();
                slice = static_cast<int>(std::min<int64_t>(25, std::max<int64_t>(1, rem_ms)));
            }

            short revents = 0;
            int pr = poll_socket(sock, POLLOUT, slice, &revents);
            if (pr == 0) {
                if (nonblocking_poll || std::chrono::steady_clock::now() >= end) {
                    if (out_wire_bytes_sent) *out_wire_bytes_sent = total_sent;
                    return PL_ERR_TIMEOUT;
                }
                continue;
            }
            if (pr < 0) {
                if (out_os_err) *out_os_err = last_socket_error();
                faulted = true;
                if (out_wire_bytes_sent) *out_wire_bytes_sent = total_sent;
                return PL_ERR_IO;
            }
            if (revents & (POLLERR | POLLHUP | POLLNVAL)) {
                faulted = true;
                if (out_wire_bytes_sent) *out_wire_bytes_sent = total_sent;
                return PL_ERR_DISCONNECTED;
            }

            size_t take = std::min<size_t>(pending_tx_wire.size(), 4096u);
            if (app_wire_spans && take > 1 && take < pending_tx_wire.size()) {
                size_t cand_end = total_sent + take;
                auto it = std::upper_bound(
                    app_wire_spans->begin(), app_wire_spans->end(), cand_end,
                    [](size_t pos, const std::pair<size_t, size_t>& span) {
                        return pos < span.second;
                    });
                if (it != app_wire_spans->end() && cand_end > it->first && cand_end < it->second) {
                    /* Avoid artificially splitting a 2-byte 0xFF 0xFF IAC escape across our chunk boundary */
                    --take;
                }
            }
            chunk.clear();
            for (size_t i = 0; i < take; ++i) chunk.push_back(pending_tx_wire[i]);

            auto sent = send_socket_nosigpipe(sock, chunk.data(), chunk.size());
            if (sent < 0) {
                int64_t err = last_socket_error();
                if (is_would_block(err)) {
                    if (nonblocking_poll) {
                        if (out_wire_bytes_sent) *out_wire_bytes_sent = total_sent;
                        return PL_ERR_TIMEOUT;
                    }
                    continue;
                }
                if (out_os_err) *out_os_err = err;
                faulted = true;
                if (out_wire_bytes_sent) *out_wire_bytes_sent = total_sent;
                return PL_ERR_DISCONNECTED;
            }
            if (sent == 0) {
                faulted = true;
                if (out_wire_bytes_sent) *out_wire_bytes_sent = total_sent;
                return PL_ERR_DISCONNECTED;
            }
            pending_tx_wire.erase(pending_tx_wire.begin(), pending_tx_wire.begin() + static_cast<ptrdiff_t>(sent));
            tx_wire_bytes += static_cast<uint64_t>(sent);
            total_sent += static_cast<size_t>(sent);
        }
        if (out_wire_bytes_sent) *out_wire_bytes_sent = total_sent;
        return PL_OK;
    }

    int32_t flush_pending_tx_socket_locked(
        uint32_t deadline_ms,
        PlCancelCheckFn cancel_fn,
        void* cancel_ctx,
        int64_t* out_os_err,
        size_t* out_wire_bytes_sent = nullptr,
        const std::vector<std::pair<size_t, size_t>>* app_wire_spans = nullptr) {
        auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(deadline_ms);
        return flush_pending_tx_until_locked(
            end, deadline_ms == 0, cancel_fn, cancel_ctx, out_os_err, out_wire_bytes_sent, app_wire_spans);
    }

    /* Non-blocking single drain of already-readable bytes from TCP socket */
    void drain_ready_socket_nonblocking_locked() {
        if (cfg.is_virtual || sock == kInvalidSocket) return;
        std::array<uint8_t, 4096> tmp{};
        for (int iter = 0; iter < 8; ++iter) {
            short revents = 0;
            int pr = poll_socket(sock, POLLIN, 0, &revents);
            if (pr <= 0 || !(revents & POLLIN)) break;
            auto got = ::recv(sock, reinterpret_cast<char*>(tmp.data()), static_cast<int>(tmp.size()), 0);
            if (got <= 0) break;
            feed_rx_wire_locked(tmp.data(), static_cast<size_t>(got));
            if (!tx_ctrl_queue.empty() && !stream_desynced && !remote_suspended) {
                int64_t ignored_os = 0;
                (void)transmit_wire_locked(nullptr, 0, 0u, nullptr, nullptr, &ignored_os);
            }
        }
    }
};

/* ============================================================================
 * Provider Descriptor Callbacks (PlProviderDescriptorV1)
 * ============================================================================ */

/*
 * URI Grammar:
 *   rfc2217:<host>[:<port>][@<baud>[,<framing>[,<flow>]]]
 *   rfc2217://<host>[:<port>][@<baud>[,<framing>[,<flow>]]]
 *   sim-rfc2217:<host>[:<port>][@<baud>[,<framing>[,<flow>]]]
 *   sim-rfc2217://<host>[:<port>][@<baud>[,<framing>[,<flow>]]]
 *   IPv6 hosts must be bracketed: rfc2217:[2001:db8::10]:2217@115200,8N1,none
 */
int32_t rfc2217_parse_uri(void*, const char* uri_c, char* out_json_cfg, size_t* inout_len) {
    PL_RFC_ABI_TRY
    if (!uri_c || !inout_len) return PL_ERR_INVALID_ARG;
    std::string_view uri(uri_c);
    if (uri.empty() || uri.size() > 1024u || contains_control_chars(uri)) {
        return PL_ERR_INVALID_ARG;
    }

    auto colon = uri.find(':');
    if (colon == std::string_view::npos || colon == 0) {
        return PL_ERR_INVALID_ARG;
    }

    std::string scheme = to_lower_ascii(uri.substr(0, colon));
    bool is_virtual = false;
    if (scheme == "rfc2217") {
        is_virtual = false;
    } else if (scheme == "sim-rfc2217") {
        is_virtual = true;
    } else {
        return PL_ERR_INVALID_ARG;
    }

    std::string_view rest = uri.substr(colon + 1);
    if (rest.starts_with("//")) {
        rest.remove_prefix(2);
    }
    if (rest.empty() || contains_whitespace_or_control(rest)) {
        return PL_ERR_INVALID_ARG;
    }
    if (rest.find('/') != std::string_view::npos || rest.find('\\') != std::string_view::npos) {
        return PL_ERR_INVALID_ARG;
    }

    /* Optional '@<baud>[,<8N1>[,<flow>]]' serial parameters */
    std::string_view endpoint_part = rest;
    std::string_view params_part;
    bool has_params = false;
    auto at_pos = rest.find('@');
    if (at_pos != std::string_view::npos) {
        endpoint_part = rest.substr(0, at_pos);
        params_part = rest.substr(at_pos + 1);
        has_params = true;
        if (params_part.empty() || params_part.find('@') != std::string_view::npos) {
            return PL_ERR_INVALID_ARG;
        }
    }
    if (endpoint_part.empty()) {
        return PL_ERR_INVALID_ARG;
    }

    Rfc2217Config cfg;
    cfg.is_virtual = is_virtual;

    /* Parse host and optional :port */
    if (endpoint_part.front() == '[') {
        auto close_b = endpoint_part.find(']');
        if (close_b == std::string_view::npos || close_b <= 1) {
            return PL_ERR_INVALID_ARG;
        }
        std::string_view ipv6 = endpoint_part.substr(1, close_b - 1);
        if (ipv6.size() > 256u) return PL_ERR_INVALID_ARG;
        for (unsigned char c : ipv6) {
            bool ok = std::isxdigit(c) || c == ':' || c == '.' || c == '%' || std::isalnum(c) || c == '-' || c == '_';
            if (!ok) return PL_ERR_INVALID_ARG;
        }
        cfg.host = std::string(ipv6);

        std::string_view after = endpoint_part.substr(close_b + 1);
        if (!after.empty()) {
            if (!after.starts_with(":")) return PL_ERR_INVALID_ARG;
            uint64_t parsed_port = 0;
            if (!parse_strict_uint64(after.substr(1), parsed_port) || parsed_port < 1 || parsed_port > 65535) {
                return PL_ERR_INVALID_ARG;
            }
            cfg.port = static_cast<uint16_t>(parsed_port);
        }
    } else {
        if (endpoint_part.find('[') != std::string_view::npos || endpoint_part.find(']') != std::string_view::npos) {
            return PL_ERR_INVALID_ARG;
        }
        auto first_col = endpoint_part.find(':');
        auto last_col = endpoint_part.rfind(':');
        if (first_col != last_col) {
            /* Unbracketed multiple colons (malformed or unbracketed IPv6) */
            return PL_ERR_INVALID_ARG;
        }
        if (first_col != std::string_view::npos) {
            std::string_view h = endpoint_part.substr(0, first_col);
            std::string_view p = endpoint_part.substr(first_col + 1);
            if (h.empty() || h.size() > 256u) return PL_ERR_INVALID_ARG;
            uint64_t parsed_port = 0;
            if (!parse_strict_uint64(p, parsed_port) || parsed_port < 1 || parsed_port > 65535) {
                return PL_ERR_INVALID_ARG;
            }
            cfg.host = std::string(h);
            cfg.port = static_cast<uint16_t>(parsed_port);
        } else {
            if (endpoint_part.size() > 256u) return PL_ERR_INVALID_ARG;
            cfg.host = std::string(endpoint_part);
        }
    }

    if (cfg.host.empty()) return PL_ERR_INVALID_ARG;

    /* Parse optional serial parameters: <baud>[,<framing>[,<flow>]] */
    if (has_params) {
        std::vector<std::string_view> tokens;
        size_t start = 0;
        while (true) {
            size_t comma = params_part.find(',', start);
            if (comma == std::string_view::npos) {
                tokens.push_back(params_part.substr(start));
                break;
            }
            tokens.push_back(params_part.substr(start, comma - start));
            start = comma + 1;
        }
        if (tokens.empty() || tokens.size() > 3) {
            return PL_ERR_INVALID_ARG;
        }

        /* Token 0: baud_rate */
        uint64_t baud = 0;
        if (!parse_strict_uint64(tokens[0], baud) || baud < 50u || baud > 12000000u) {
            return PL_ERR_INVALID_ARG;
        }
        cfg.baud_rate = static_cast<uint32_t>(baud);

        /* Token 1: framing e.g. 8N1, 7E2, 8N1.5 */
        if (tokens.size() >= 2) {
            std::string_view f = tokens[1];
            if (f.size() != 3 && f.size() != 5) return PL_ERR_INVALID_ARG;
            if (f[0] < '5' || f[0] > '8') return PL_ERR_INVALID_ARG;
            char par = static_cast<char>(std::toupper(static_cast<unsigned char>(f[1])));
            if (par != 'N' && par != 'E' && par != 'O' && par != 'M' && par != 'S') {
                return PL_ERR_INVALID_ARG;
            }
            std::string_view sb_str = f.substr(2);
            uint8_t sb = 0;
            if (sb_str == "1") sb = 1;
            else if (sb_str == "2") sb = 2;
            else if (sb_str == "1.5") sb = 15;
            else return PL_ERR_INVALID_ARG;

            cfg.data_bits = static_cast<uint8_t>(f[0] - '0');
            cfg.parity = par;
            cfg.stop_bits = sb;
        }

        /* Token 2: flow_control */
        if (tokens.size() == 3) {
            std::string fc = to_lower_ascii(tokens[2]);
            if (fc != "none" && fc != "rtscts" && fc != "dtrdsr" && fc != "xonxoff") {
                return PL_ERR_INVALID_ARG;
            }
            cfg.flow_control = std::move(fc);
        }
    }

    return copy_out_string(cfg.to_json(), out_json_cfg, inout_len);
    PL_RFC_ABI_CATCH()
}

int32_t rfc2217_validate_config(void* ctx, const char* json_cfg, char* err_buf, size_t err_cap) {
    PL_RFC_ABI_TRY
    auto* pctx = static_cast<Rfc2217ProviderCtx*>(ctx);
    if (!json_cfg) {
        if (err_buf && err_cap > 0) std::snprintf(err_buf, err_cap, "Null configuration JSON");
        return PL_ERR_SCHEMA_INVALID;
    }

    /* Delegate to host's Draft 2020-12 JSON Schema validator when provided */
    if (pctx && pctx->has_host_api && pctx->host_api.validate_json_schema) {
        int32_t s_rc = pctx->host_api.validate_json_schema(
            pctx->host_api.host_ctx, kRfc2217ConfigSchema, json_cfg, err_buf, err_cap);
        if (s_rc != PL_OK) {
            return s_rc;
        }
    }

    Rfc2217Config cfg;
    std::string err;
    if (!parse_and_validate_config(json_cfg, cfg, err)) {
        if (err_buf && err_cap > 0) std::snprintf(err_buf, err_cap, "%s", err.c_str());
        return PL_ERR_SCHEMA_INVALID;
    }
    return PL_OK;
    PL_RFC_ABI_CATCH()
}

int32_t rfc2217_create_instance(void* ctx, const char* json_cfg, PlTransportHandle* out_handle) {
    PL_RFC_ABI_TRY
    if (!ctx || !json_cfg || !out_handle) return PL_ERR_INVALID_ARG;
    *out_handle = nullptr;

    Rfc2217Config cfg;
    std::string err;
    if (!parse_and_validate_config(json_cfg, cfg, err)) {
        return PL_ERR_SCHEMA_INVALID;
    }

    auto* inst = new Rfc2217Instance();
    inst->pctx = static_cast<Rfc2217ProviderCtx*>(ctx);
    inst->cfg = std::move(cfg);
    inst->device_id = (inst->cfg.is_virtual ? "sim-rfc2217:" : "rfc2217:") +
                      inst->cfg.host + ":" + std::to_string(inst->cfg.port);
    *out_handle = static_cast<PlTransportHandle>(inst);
    return PL_OK;
    PL_RFC_ABI_CATCH()
}

void rfc2217_destroy_instance(void*, PlTransportHandle handle) {
    PL_RFC_ABI_TRY
    auto* inst = static_cast<Rfc2217Instance*>(handle);
    delete inst;
    PL_RFC_ABI_CATCH_VOID()
}

int32_t rfc2217_discover(void*, const char*, char* out_devices_json, size_t* inout_len) {
    PL_RFC_ABI_TRY
    if (!inout_len) return PL_ERR_INVALID_ARG;
    const std::string json =
        "[{"
        "\"logical_device_id\":\"sim-rfc2217-ref-lp1\","
        "\"topology_key\":\"virtual:rfc2217:192.0.2.10:2217\","
        "\"transport_kind\":\"rfc2217\","
        "\"display_name\":\"PL-REF-LP1 (Simulated RFC 2217 Remote Serial)\","
        "\"manufacturer\":\"PeripheralLink Reference Lab\","
        "\"model\":\"PL-REF-LP1\","
        "\"serial_number\":\"PLREF-RFC2217\","
        "\"is_virtual\":true,"
        "\"bindings\":[{"
            "\"scheme\":\"sim-rfc2217\","
            "\"locator\":\"192.0.2.10:2217@115200,8N1,none\","
            "\"driver_binding\":\"out-of-tree-rfc2217-v1\","
            "\"is_virtual\":true,"
            "\"priority\":45,"
            "\"capabilities\":[\"device\",\"stream\"]"
        "}]"
        "}]";
    return copy_out_string(json, out_devices_json, inout_len);
    PL_RFC_ABI_CATCH()
}

int32_t rfc2217_shutdown(void* ctx) {
    PL_RFC_ABI_TRY
    auto* pctx = static_cast<Rfc2217ProviderCtx*>(ctx);
    if (pctx) {
        pctx->emit_diag(PL_DIAG_INFO, "shutdown", PL_OK, 0, "", "Shutting down RFC 2217 out-of-tree provider");
#if defined(_WIN32)
        if (pctx->wsa_initialized) {
            WSACleanup();
            pctx->wsa_initialized = false;
        }
#endif
        delete pctx;
    }
    return PL_OK;
    PL_RFC_ABI_CATCH()
}

/* ============================================================================
 * Device Capability VTable (PlDeviceVTableV1)
 * ============================================================================ */
int32_t rfc2217_open(PlTransportHandle h,
                     uint32_t deadline_ms,
                     PlCancelCheckFn cancel_fn,
                     void* cancel_ctx,
                     int64_t* out_os_err) {
    PL_RFC_ABI_TRY
    auto* inst = static_cast<Rfc2217Instance*>(h);
    if (!inst) return PL_ERR_INVALID_ARG;
    if (out_os_err) *out_os_err = 0;

    std::lock_guard lk(inst->mu);
    if (inst->opened) return PL_ERR_ALREADY_OPEN;
    if (cancel_fn && cancel_fn(cancel_ctx)) return PL_ERR_CANCELLED;

    inst->reset_protocol_state_locked();
    inst->faulted = false;

    if (inst->cfg.is_virtual) {
        inst->sim_server.reset();
        auto handshake = inst->build_initial_handshake_locked();
        int32_t rc = inst->transmit_wire_locked(
            handshake.data(), handshake.size(), deadline_ms, cancel_fn, cancel_ctx, out_os_err);
        if (rc != PL_OK) return rc;
        inst->opened = true;
        if (inst->pctx) {
            inst->pctx->emit_diag(PL_DIAG_INFO, "open", PL_OK, 0, inst->device_id.c_str(),
                                  "Opened virtual RFC 2217 session (" + std::to_string(inst->negotiated_baud) +
                                  " " + inst->cfg.format_framing() + " " + inst->negotiated_flow + ")");
        }
        return PL_OK;
    }

    /* Real OS TCP socket connect (IPv4 + IPv6 dual-stack iteration) with strict deadline & cancellation */
    struct addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    std::string port_str = std::to_string(inst->cfg.port);
    struct addrinfo* res = nullptr;
    int gai_rc = getaddrinfo(inst->cfg.host.c_str(), port_str.c_str(), &hints, &res);
    if (gai_rc != 0 || !res) {
        if (out_os_err) *out_os_err = last_socket_error();
        return PL_ERR_NOT_FOUND;
    }

    size_t remaining_addrs = 0;
    for (struct addrinfo* p = res; p != nullptr; p = p->ai_next) {
        ++remaining_addrs;
    }

    const bool nonblocking_poll = (deadline_ms == 0);
    auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(deadline_ms);

    NativeSocket connected_sock = kInvalidSocket;
    int32_t last_rc = PL_ERR_DISCONNECTED;
    int64_t last_err = 0;

    for (struct addrinfo* rp = res; rp != nullptr; rp = rp->ai_next, --remaining_addrs) {
        if (cancel_fn && cancel_fn(cancel_ctx)) {
            freeaddrinfo(res);
            return PL_ERR_CANCELLED;
        }
        auto now = std::chrono::steady_clock::now();
        if (!nonblocking_poll && now >= end) {
            last_rc = PL_ERR_TIMEOUT;
            last_err = 0;
            break;
        }

        NativeSocket s = ::socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (s == kInvalidSocket) {
            last_err = last_socket_error();
            last_rc = PL_ERR_IO;
            continue;
        }

        if (!set_nonblocking(s)) {
            last_err = last_socket_error();
            last_rc = PL_ERR_IO;
            close_socket(s);
            continue;
        }

        auto attempt_end = end;
        if (!nonblocking_poll && remaining_addrs > 1) {
            auto rem_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(end - now).count();
            attempt_end = now + std::chrono::nanoseconds(
                std::max<int64_t>(1, rem_ns / static_cast<int64_t>(remaining_addrs)));
        }

        int crc = ::connect(s, rp->ai_addr, static_cast<int>(rp->ai_addrlen));
        if (crc == 0) {
            connected_sock = s;
            break;
        }

        int64_t err = last_socket_error();
        if (!is_would_block(err)) {
            last_err = err;
            last_rc = PL_ERR_DISCONNECTED;
            close_socket(s);
            continue;
        }

        bool attempt_connected = false;
        bool polled_once = false;
        while (true) {
            if (cancel_fn && cancel_fn(cancel_ctx)) {
                close_socket(s);
                freeaddrinfo(res);
                return PL_ERR_CANCELLED;
            }
            int slice = 0;
            if (nonblocking_poll) {
                if (polled_once) {
                    last_rc = PL_ERR_TIMEOUT;
                    last_err = 0;
                    break;
                }
                slice = 0;
            } else {
                auto loop_now = std::chrono::steady_clock::now();
                if (loop_now >= attempt_end) {
                    last_rc = PL_ERR_TIMEOUT;
                    last_err = 0;
                    break;
                }
                int64_t rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(attempt_end - loop_now).count();
                slice = static_cast<int>(std::min<int64_t>(25, std::max<int64_t>(1, rem_ms)));
            }
            polled_once = true;

            bool connect_failed = false;
            int pr = poll_connect_socket(s, slice, &connect_failed);
            if (pr > 0) {
                int so_err = 0;
                socklen_t slen = sizeof(so_err);
                getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_err), &slen);
                if (so_err != 0 || connect_failed) {
                    last_err = (so_err != 0) ? so_err : last_socket_error();
                    last_rc = PL_ERR_DISCONNECTED;
                    break;
                }
                attempt_connected = true;
                break;
            }
            if (pr < 0) {
                last_err = last_socket_error();
                last_rc = PL_ERR_IO;
                break;
            }
        }

        if (attempt_connected) {
            connected_sock = s;
            break;
        }
        close_socket(s);
    }

    freeaddrinfo(res);
    if (connected_sock == kInvalidSocket) {
        if (out_os_err) *out_os_err = last_err;
        return last_rc;
    }

    NativeSocket s = connected_sock;
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof(one));
    setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, reinterpret_cast<const char*>(&one), sizeof(one));
#if !defined(_WIN32) && defined(SO_NOSIGPIPE)
    setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif

    inst->sock = s;

    /* Phase 1: Transmit Telnet option negotiations (WILL/DO BINARY, WILL/DO SGA, WILL COM-PORT) */
    auto handshake = inst->build_initial_handshake_locked();
    inst->pending_tx_wire.insert(inst->pending_tx_wire.end(), handshake.begin(), handshake.end());
    int32_t hrc = inst->flush_pending_tx_until_locked(end, nonblocking_poll, cancel_fn, cancel_ctx, out_os_err);
    if (hrc != PL_OK) {
        inst->pending_tx_wire.clear();
        inst->tx_ctrl_queue.clear();
        close_socket(inst->sock);
        inst->sock = kInvalidSocket;
        return hrc;
    }

    /* Phase 2: Wait briefly within deadline for server DO 44 (confirm) or DONT 44 (refuse).
     * Silent non-RFC2217 TCP listeners remain open in Unverified state (get_state() == 2). */
    auto probe_end = end;
    if (!nonblocking_poll) {
        auto cap_end = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
        if (cap_end < probe_end) probe_end = cap_end;
    }
    std::array<uint8_t, 2048> probe_rx{};
    while (!inst->com_port_negotiated && !inst->com_port_refused) {
        if (cancel_fn && cancel_fn(cancel_ctx)) {
            close_socket(inst->sock);
            inst->sock = kInvalidSocket;
            return PL_ERR_CANCELLED;
        }
        int slice = 0;
        if (!nonblocking_poll) {
            auto now = std::chrono::steady_clock::now();
            if (now >= probe_end) break;
            int64_t rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(probe_end - now).count();
            slice = static_cast<int>(std::min<int64_t>(25, std::max<int64_t>(1, rem_ms)));
        }
        short revents = 0;
        int pr = poll_socket(inst->sock, POLLIN, slice, &revents);
        if (pr == 0) {
            if (nonblocking_poll || std::chrono::steady_clock::now() >= probe_end) break;
            continue;
        }
        if (pr < 0) {
            if (out_os_err) *out_os_err = last_socket_error();
            close_socket(inst->sock);
            inst->sock = kInvalidSocket;
            return PL_ERR_IO;
        }
        auto got = ::recv(inst->sock, reinterpret_cast<char*>(probe_rx.data()), static_cast<int>(probe_rx.size()), 0);
        if (got == 0) {
            close_socket(inst->sock);
            inst->sock = kInvalidSocket;
            return PL_ERR_DISCONNECTED;
        }
        if (got < 0) {
            int64_t err = last_socket_error();
            if (is_would_block(err)) {
                if (nonblocking_poll) break;
                continue;
            }
            if (out_os_err) *out_os_err = err;
            close_socket(inst->sock);
            inst->sock = kInvalidSocket;
            return PL_ERR_DISCONNECTED;
        }
        inst->feed_rx_wire_locked(probe_rx.data(), static_cast<size_t>(got));
        if (!inst->tx_ctrl_queue.empty()) {
            inst->pending_tx_wire.insert(inst->pending_tx_wire.end(),
                                         inst->tx_ctrl_queue.begin(), inst->tx_ctrl_queue.end());
            inst->tx_ctrl_queue.clear();
            int32_t crc = inst->flush_pending_tx_until_locked(end, nonblocking_poll, cancel_fn, cancel_ctx, out_os_err);
            if (crc != PL_OK) {
                inst->pending_tx_wire.clear();
                close_socket(inst->sock);
                inst->sock = kInvalidSocket;
                return crc;
            }
        }
        if (nonblocking_poll) break;
    }

    if (inst->com_port_refused) {
        inst->pending_tx_wire.clear();
        inst->tx_ctrl_queue.clear();
        close_socket(inst->sock);
        inst->sock = kInvalidSocket;
        return PL_ERR_PROTOCOL;
    }

    /* Flush any follow-up COM-PORT subnegotiations queued on DO 44 and drain immediate replies */
    if (!inst->tx_ctrl_queue.empty()) {
        inst->pending_tx_wire.insert(inst->pending_tx_wire.end(),
                                     inst->tx_ctrl_queue.begin(), inst->tx_ctrl_queue.end());
        inst->tx_ctrl_queue.clear();
        int32_t src = inst->flush_pending_tx_until_locked(end, nonblocking_poll, cancel_fn, cancel_ctx, out_os_err);
        if (src != PL_OK) {
            inst->pending_tx_wire.clear();
            close_socket(inst->sock);
            inst->sock = kInvalidSocket;
            return src;
        }
    }
    inst->drain_ready_socket_nonblocking_locked();

    inst->opened = true;
    if (inst->pctx) {
        inst->pctx->emit_diag(PL_DIAG_INFO, "open", PL_OK, 0, inst->device_id.c_str(),
                              "Opened TCP RFC 2217 session to " + inst->cfg.host + ":" +
                              std::to_string(inst->cfg.port));
    }
    return PL_OK;
    PL_RFC_ABI_CATCH()
}

int32_t rfc2217_close(PlTransportHandle h) {
    PL_RFC_ABI_TRY
    auto* inst = static_cast<Rfc2217Instance*>(h);
    if (!inst) return PL_ERR_INVALID_ARG;
    std::lock_guard lk(inst->mu);
    if (!inst->opened) return PL_OK; /* Idempotent close */

    if (inst->sock != kInvalidSocket) {
        close_socket(inst->sock);
        inst->sock = kInvalidSocket;
    }
    inst->pending_tx_wire.clear();
    inst->tx_ctrl_queue.clear();
    inst->app_rx_buf.clear();
    inst->opened = false;
    inst->faulted = false;
    inst->stream_desynced = false;
    return PL_OK;
    PL_RFC_ABI_CATCH()
}

int32_t rfc2217_reset(PlTransportHandle h, uint32_t deadline_ms, int64_t* out_os_err) {
    PL_RFC_ABI_TRY
    auto* inst = static_cast<Rfc2217Instance*>(h);
    if (!inst) return PL_ERR_INVALID_ARG;
    if (out_os_err) *out_os_err = 0;
    std::lock_guard lk(inst->mu);

    inst->app_rx_buf.clear();
    inst->faulted = false;
    if (!inst->opened) return PL_OK;
    if (inst->stream_desynced) return PL_ERR_DISCONNECTED;

    /* RFC 2217 BREAK pulse (SET-CONTROL ON -> OFF) + PURGE-DATA (both RX/TX) */
    std::vector<uint8_t> wire;
    rfc2217::append_single_byte_cmd(wire, rfc2217::kCmdSetControl, rfc2217::kCtrlBreakOn, &inst->iac_escapes_tx);
    inst->subneg_sent++;
    rfc2217::append_single_byte_cmd(wire, rfc2217::kCmdSetControl, rfc2217::kCtrlBreakOff, &inst->iac_escapes_tx);
    inst->subneg_sent++;
    rfc2217::append_single_byte_cmd(wire, rfc2217::kCmdPurgeData, rfc2217::kPurgeBoth, &inst->iac_escapes_tx);
    inst->subneg_sent++;

    return inst->transmit_wire_locked(wire.data(), wire.size(), deadline_ms, nullptr, nullptr, out_os_err);
    PL_RFC_ABI_CATCH()
}

int32_t rfc2217_get_info_json(PlTransportHandle h, char* out_json, size_t* inout_len) {
    PL_RFC_ABI_TRY
    auto* inst = static_cast<Rfc2217Instance*>(h);
    if (!inst || !inout_len) return PL_ERR_INVALID_ARG;
    std::lock_guard lk(inst->mu);

    std::string disp = inst->cfg.host + ":" + std::to_string(inst->cfg.port) + "@" +
                       std::to_string(inst->cfg.baud_rate) + "," + inst->cfg.format_framing() +
                       "," + inst->cfg.flow_control;
    std::string topo = (inst->cfg.is_virtual ? "virtual:rfc2217:" : "native:rfc2217:") +
                       inst->cfg.host + ":" + std::to_string(inst->cfg.port);

    std::ostringstream oss;
    oss << "{\"display_name\":\"" << json_escape(disp) << "\""
        << ",\"topology_key\":\"" << json_escape(topo) << "\"";
    if (inst->cfg.is_virtual) {
        oss << ",\"serial_number\":\"PLREF-RFC2217\""
            << ",\"ieee1284_id\":\"MFG:PeripheralLink Reference Lab;MDL:PL-REF-LP1;CMD:PLDL-1;CLS:PRINTER;CONN:RFC2217;\"";
    }
    oss << ",\"rfc2217\":{"
        << "\"com_port_negotiated\":" << (inst->com_port_negotiated ? "true" : "false")
        << ",\"binary_negotiated\":" << (inst->binary_negotiated ? "true" : "false")
        << ",\"baud_rate\":" << inst->negotiated_baud
        << ",\"data_bits\":" << static_cast<unsigned>(inst->negotiated_data_bits)
        << ",\"parity\":\"" << inst->negotiated_parity << "\""
        << ",\"stop_bits\":" << static_cast<unsigned>(inst->negotiated_stop_bits)
        << ",\"flow_control\":\"" << json_escape(inst->negotiated_flow) << "\""
        << ",\"line_state\":" << static_cast<unsigned>(inst->line_state)
        << ",\"modem_state\":" << static_cast<unsigned>(inst->modem_state)
        << ",\"signature\":\"" << json_escape(inst->server_signature) << "\""
        << ",\"tx_wire_bytes\":" << inst->tx_wire_bytes
        << ",\"rx_wire_bytes\":" << inst->rx_wire_bytes
        << ",\"iac_escapes_tx\":" << inst->iac_escapes_tx
        << ",\"iac_unescapes_rx\":" << inst->iac_unescapes_rx
        << ",\"subnegotiations_sent\":" << inst->subneg_sent
        << ",\"subnegotiations_received\":" << inst->subneg_received
        << "}}";

    return copy_out_string(oss.str(), out_json, inout_len);
    PL_RFC_ABI_CATCH()
}

int32_t rfc2217_get_state(PlTransportHandle h) {
    try {
        auto* inst = static_cast<Rfc2217Instance*>(h);
        if (!inst) return 0;
        std::lock_guard lk(inst->mu);
        if (inst->faulted || inst->stream_desynced) return 3;
        if (!inst->opened) return 0;
        if (!inst->cfg.is_virtual && !inst->com_port_negotiated) return 2;
        return 1;
    } catch (...) {
        return 3;
    }
}

/* ============================================================================
 * Stream Capability VTable (PlStreamVTableV1)
 * ============================================================================ */
int32_t rfc2217_write(PlTransportHandle h,
                      const uint8_t* data,
                      size_t len,
                      size_t* out_written,
                      uint32_t deadline_ms,
                      PlCancelCheckFn cancel_fn,
                      void* cancel_ctx,
                      int64_t* out_os_err) {
    PL_RFC_ABI_TRY
    auto* inst = static_cast<Rfc2217Instance*>(h);
    if (!inst || !out_written) return PL_ERR_INVALID_ARG;
    if (len > 0 && !data) return PL_ERR_INVALID_ARG;
    *out_written = 0;
    if (out_os_err) *out_os_err = 0;

    std::lock_guard lk(inst->mu);
    if (!inst->opened) return PL_ERR_NOT_OPEN;
    if (inst->stream_desynced) return PL_ERR_DISCONNECTED;
    if (cancel_fn && cancel_fn(cancel_ctx)) return PL_ERR_CANCELLED;
    if (len == 0) return PL_OK;

    /* Virtual mode: synchronous in-process RFC 2217 server */
    if (inst->cfg.is_virtual) {
        std::vector<uint8_t> wire;
        rfc2217::encode_app_bytes(data, len, wire, &inst->iac_escapes_tx);
        int32_t rc = inst->transmit_wire_locked(
            wire.data(), wire.size(), deadline_ms, cancel_fn, cancel_ctx, out_os_err);
        if (rc != PL_OK) {
            return rc;
        }
        *out_written = len;
        return PL_OK;
    }

    /* Live TCP mode: observe any already-queued server control frames (e.g. FLOWCONTROL-SUSPEND 108)
     * before putting new application bytes on the wire, strictly honoring deadline_ms. */
    inst->drain_ready_socket_nonblocking_locked();
    const bool nonblocking_poll = (deadline_ms == 0);
    auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(deadline_ms);

    /* Flush any pre-existing queued Telnet control bytes before appending application data */
    if (!inst->tx_ctrl_queue.empty()) {
        inst->pending_tx_wire.insert(inst->pending_tx_wire.end(),
                                     inst->tx_ctrl_queue.begin(), inst->tx_ctrl_queue.end());
        inst->tx_ctrl_queue.clear();
    }
    if (!inst->pending_tx_wire.empty()) {
        int32_t ctrl_rc = inst->flush_pending_tx_until_locked(
            end, nonblocking_poll, cancel_fn, cancel_ctx, out_os_err);
        if (ctrl_rc != PL_OK) {
            return ctrl_rc;
        }
    }

    /* Encode application payload with exact app-byte to wire-byte [start, end) boundary mapping */
    std::vector<uint8_t> wire;
    wire.reserve(len + 16);
    std::vector<std::pair<size_t, size_t>> app_wire_spans;
    app_wire_spans.reserve(len);
    for (size_t i = 0; i < len; ++i) {
        size_t w_start = wire.size();
        wire.push_back(data[i]);
        if (data[i] == rfc2217::kIac) {
            wire.push_back(rfc2217::kIac);
        }
        app_wire_spans.emplace_back(w_start, wire.size());
    }

    const size_t pre_pending_len = inst->pending_tx_wire.size();
    inst->pending_tx_wire.insert(inst->pending_tx_wire.end(), wire.begin(), wire.end());

    size_t wire_sent = 0;
    int32_t rc = inst->flush_pending_tx_until_locked(
        end, nonblocking_poll, cancel_fn, cancel_ctx, out_os_err, &wire_sent, &app_wire_spans);

    if (rc == PL_OK) {
        for (size_t i = 0; i < len; ++i) {
            if (data[i] == rfc2217::kIac) inst->iac_escapes_tx++;
        }
        *out_written = len;
        return PL_OK;
    }

    if (rc == PL_ERR_TIMEOUT || rc == PL_ERR_CANCELLED) {
        if (wire_sent == 0) {
            /* Zero bytes hit the wire: roll back pending_tx_wire to pre-call length so no stale bytes leak */
            inst->pending_tx_wire.resize(pre_pending_len);
            *out_written = 0;
            return rc;
        }

        /* Map wire_sent back to exact complete application bytes and detect any split 0xFF 0xFF IAC escape */
        auto it = std::upper_bound(
            app_wire_spans.begin(), app_wire_spans.end(), wire_sent,
            [](size_t sent_pos, const std::pair<size_t, size_t>& span) {
                return sent_pos < span.second;
            });
        size_t app_bytes_sent = static_cast<size_t>(it - app_wire_spans.begin());
        bool split_escape = (it != app_wire_spans.end() && wire_sent > it->first && wire_sent < it->second);

        for (size_t i = 0; i < app_bytes_sent; ++i) {
            if (data[i] == rfc2217::kIac) inst->iac_escapes_tx++;
        }

        if (split_escape) {
            /* Unrecoverable split 0xFF 0xFF escape on wire: discard pending queue and mark stream desynced */
            inst->pending_tx_wire.clear();
            inst->stream_desynced = true;
            if (inst->pctx) {
                inst->pctx->emit_diag(PL_DIAG_ERROR, "write", PL_ERR_DISCONNECTED, 0, inst->device_id.c_str(),
                                      "RFC 2217 TX framing desynced: 0xFF 0xFF IAC escape split on timeout/cancellation");
            }
            *out_written = 0;
            return PL_ERR_DISCONNECTED;
        }

        /* Clean partial write: discard unsent tail from pending_tx_wire and report exact complete app bytes sent */
        inst->pending_tx_wire.clear();
        *out_written = app_bytes_sent;
        return PL_OK;
    }

    /* Fatal socket error: drop unsent payload bytes */
    inst->pending_tx_wire.clear();
    *out_written = 0;
    return rc;
    PL_RFC_ABI_CATCH()
}

int32_t rfc2217_read(PlTransportHandle h,
                     uint8_t* buf,
                     size_t cap,
                     size_t* out_read,
                     uint32_t deadline_ms,
                     PlCancelCheckFn cancel_fn,
                     void* cancel_ctx,
                     int64_t* out_os_err) {
    PL_RFC_ABI_TRY
    auto* inst = static_cast<Rfc2217Instance*>(h);
    if (!inst || !out_read) return PL_ERR_INVALID_ARG;
    if (cap > 0 && !buf) return PL_ERR_INVALID_ARG;
    *out_read = 0;
    if (out_os_err) *out_os_err = 0;

    std::lock_guard lk(inst->mu);
    if (!inst->opened) return PL_ERR_NOT_OPEN;
    /* Honor cooperative cancellation immediately before returning buffered bytes */
    if (cancel_fn && cancel_fn(cancel_ctx)) return PL_ERR_CANCELLED;
    if (cap == 0) return PL_OK;

    if (!inst->app_rx_buf.empty()) {
        size_t n = std::min(cap, inst->app_rx_buf.size());
        for (size_t i = 0; i < n; ++i) {
            buf[i] = inst->app_rx_buf.front();
            inst->app_rx_buf.pop_front();
        }
        *out_read = n;
        return PL_OK;
    }

    if (inst->cfg.is_virtual) {
        /* Pump any pending virtual server wire frames first */
        auto srv_wire = inst->sim_server.take_server_wire();
        if (!srv_wire.empty()) {
            inst->feed_rx_wire_locked(srv_wire.data(), srv_wire.size());
        }
        if (!inst->app_rx_buf.empty()) {
            size_t n = std::min(cap, inst->app_rx_buf.size());
            for (size_t i = 0; i < n; ++i) {
                buf[i] = inst->app_rx_buf.front();
                inst->app_rx_buf.pop_front();
            }
            *out_read = n;
            return PL_OK;
        }
        if (deadline_ms > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(std::min<uint32_t>(deadline_ms, 5u)));
            if (cancel_fn && cancel_fn(cancel_ctx)) return PL_ERR_CANCELLED;
        }
        return PL_ERR_TIMEOUT;
    }

    /* Live TCP socket read loop: strip Telnet/RFC 2217 frames transparently until app bytes arrive */
    const bool nonblocking_poll = (deadline_ms == 0);
    auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(deadline_ms);
    std::array<uint8_t, 4096> raw_wire{};
    int nonblocking_ctrl_iters = 0;

    while (true) {
        if (cancel_fn && cancel_fn(cancel_ctx)) return PL_ERR_CANCELLED;

        int slice = 0;
        if (!nonblocking_poll) {
            auto now = std::chrono::steady_clock::now();
            if (now >= end) return PL_ERR_TIMEOUT;
            int64_t rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(end - now).count();
            slice = static_cast<int>(std::min<int64_t>(25, std::max<int64_t>(1, rem_ms)));
        }

        short revents = 0;
        int pr = poll_socket(inst->sock, POLLIN, slice, &revents);
        if (pr == 0) {
            if (nonblocking_poll || std::chrono::steady_clock::now() >= end) {
                return PL_ERR_TIMEOUT;
            }
            continue;
        }
        if (pr < 0) {
            if (out_os_err) *out_os_err = last_socket_error();
            inst->faulted = true;
            return PL_ERR_IO;
        }

        auto got = ::recv(inst->sock, reinterpret_cast<char*>(raw_wire.data()), static_cast<int>(raw_wire.size()), 0);
        if (got == 0) {
            inst->faulted = true;
            return PL_ERR_DISCONNECTED;
        }
        if (got < 0) {
            int64_t err = last_socket_error();
            if (is_would_block(err)) {
                if (nonblocking_poll) return PL_ERR_TIMEOUT;
                continue;
            }
            if (out_os_err) *out_os_err = err;
            inst->faulted = true;
            return PL_ERR_DISCONNECTED;
        }

        inst->feed_rx_wire_locked(raw_wire.data(), static_cast<size_t>(got));

        /* Flush any Telnet negotiation replies prompted by server requests (bounded by remaining read deadline) */
        if (!inst->tx_ctrl_queue.empty() && !inst->stream_desynced) {
            int64_t ctrl_os = 0;
            uint32_t ctrl_ms = 0u;
            if (!nonblocking_poll) {
                auto now = std::chrono::steady_clock::now();
                if (now < end) {
                    auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(end - now).count();
                    ctrl_ms = static_cast<uint32_t>(std::min<int64_t>(100, std::max<int64_t>(1, rem)));
                }
            }
            (void)inst->transmit_wire_locked(nullptr, 0, ctrl_ms, cancel_fn, cancel_ctx, &ctrl_os);
        }

        if (!inst->app_rx_buf.empty()) {
            size_t n = std::min(cap, inst->app_rx_buf.size());
            for (size_t i = 0; i < n; ++i) {
                buf[i] = inst->app_rx_buf.front();
                inst->app_rx_buf.pop_front();
            }
            *out_read = n;
            return PL_OK;
        }
        /* Control-only TCP frame received: continue waiting within deadline for application bytes */
        if (nonblocking_poll && ++nonblocking_ctrl_iters >= 64) {
            return PL_ERR_TIMEOUT;
        }
    }
    PL_RFC_ABI_CATCH()
}

int32_t rfc2217_drain(PlTransportHandle h,
                      uint32_t deadline_ms,
                      PlCancelCheckFn cancel_fn,
                      void* cancel_ctx,
                      int64_t* out_os_err) {
    PL_RFC_ABI_TRY
    auto* inst = static_cast<Rfc2217Instance*>(h);
    if (!inst) return PL_ERR_INVALID_ARG;
    if (out_os_err) *out_os_err = 0;
    if (cancel_fn && cancel_fn(cancel_ctx)) return PL_ERR_CANCELLED;
    std::lock_guard lk(inst->mu);
    if (!inst->opened) return PL_ERR_NOT_OPEN;
    if (inst->stream_desynced) return PL_ERR_DISCONNECTED;
    if (inst->cfg.is_virtual) return PL_OK;
    if (!inst->tx_ctrl_queue.empty()) {
        inst->pending_tx_wire.insert(inst->pending_tx_wire.end(),
                                     inst->tx_ctrl_queue.begin(), inst->tx_ctrl_queue.end());
        inst->tx_ctrl_queue.clear();
    }
    return inst->flush_pending_tx_socket_locked(deadline_ms, cancel_fn, cancel_ctx, out_os_err);
    PL_RFC_ABI_CATCH()
}

int32_t rfc2217_flush(PlTransportHandle h, int64_t* out_os_err) {
    PL_RFC_ABI_TRY
    auto* inst = static_cast<Rfc2217Instance*>(h);
    if (!inst) return PL_ERR_INVALID_ARG;
    if (out_os_err) *out_os_err = 0;
    std::lock_guard lk(inst->mu);
    inst->app_rx_buf.clear();
    if (!inst->opened) return PL_OK;
    if (inst->stream_desynced) return PL_ERR_DISCONNECTED;

    /* Send RFC 2217 PURGE-DATA (3 = purge both receive and transmit buffers) */
    std::vector<uint8_t> wire;
    rfc2217::append_single_byte_cmd(wire, rfc2217::kCmdPurgeData, rfc2217::kPurgeBoth, &inst->iac_escapes_tx);
    inst->subneg_sent++;
    int32_t rc = inst->transmit_wire_locked(wire.data(), wire.size(), 250u, nullptr, nullptr, out_os_err);
    inst->app_rx_buf.clear();
    return rc;
    PL_RFC_ABI_CATCH()
}

int32_t rfc2217_available(PlTransportHandle h, size_t* out_bytes) {
    PL_RFC_ABI_TRY
    auto* inst = static_cast<Rfc2217Instance*>(h);
    if (!inst || !out_bytes) return PL_ERR_INVALID_ARG;
    std::lock_guard lk(inst->mu);
    if (!inst->opened) {
        *out_bytes = 0;
        return PL_OK;
    }
    if (!inst->cfg.is_virtual && inst->app_rx_buf.empty()) {
        inst->drain_ready_socket_nonblocking_locked();
    }
    *out_bytes = inst->app_rx_buf.size();
    return PL_OK;
    PL_RFC_ABI_CATCH()
}

/* ============================================================================
 * Static Descriptor Tables
 * ============================================================================ */
constexpr const char* kRfc2217UriSchemes[] = {"rfc2217", "sim-rfc2217", nullptr};
constexpr const char* kRfc2217Capabilities[] = {"device", "stream", nullptr};

constexpr PlDeviceVTableV1 kRfc2217DeviceVTable = {
    &rfc2217_open,
    &rfc2217_close,
    &rfc2217_reset,
    &rfc2217_get_info_json,
    &rfc2217_get_state
};

constexpr PlStreamVTableV1 kRfc2217StreamVTable = {
    &rfc2217_write,
    &rfc2217_read,
    &rfc2217_drain,
    &rfc2217_flush,
    &rfc2217_available
};

} // namespace

/* ============================================================================
 * Exported Dynamic Plugin Entry Point (`PL_PLUGIN_ENTRY_SYMBOL`)
 * ============================================================================ */
extern "C" PL_RFC2217_EXPORT int32_t pl_provider_v1_init(
    const PlHostApiV1* host_api,
    PlProviderDescriptorV1* out_desc) {
    PL_RFC_ABI_TRY
    if (!out_desc) return PL_ERR_INVALID_ARG;

    if (host_api) {
        if (host_api->abi_version != PL_EXTENSION_ABI_VERSION ||
            host_api->struct_size < sizeof(PlHostApiV1)) {
            return PL_ERR_VERSION_MISMATCH;
        }
    }

    auto* pctx = new Rfc2217ProviderCtx();
    if (host_api) {
        pctx->host_api = *host_api;
        pctx->has_host_api = true;
    }

#if defined(_WIN32)
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        delete pctx;
        return PL_ERR_IO;
    }
    pctx->wsa_initialized = true;
#endif

    std::memset(out_desc, 0, sizeof(*out_desc));
    out_desc->struct_size             = sizeof(PlProviderDescriptorV1);
    out_desc->abi_version             = PL_EXTENSION_ABI_VERSION;
    out_desc->provider_id             = "io.github.mkduncan.peripherallink.ext.rfc2217";
    out_desc->transport_kind          = "rfc2217";
    out_desc->display_name            = "RFC 2217 Remote Serial over Telnet (Com Port Control)";
    out_desc->version                 = "0.1.0";
    out_desc->uri_schemes             = kRfc2217UriSchemes;
    out_desc->capabilities            = kRfc2217Capabilities;
    out_desc->config_schema_json      = kRfc2217ConfigSchema;
    out_desc->supported_fidelity_mask = PL_FIDELITY_V1 | PL_FIDELITY_V2;
    out_desc->provider_ctx            = pctx;

    out_desc->parse_uri               = &rfc2217_parse_uri;
    out_desc->validate_config         = &rfc2217_validate_config;
    out_desc->create_instance         = &rfc2217_create_instance;
    out_desc->destroy_instance        = &rfc2217_destroy_instance;
    out_desc->discover                = &rfc2217_discover;
    out_desc->shutdown                = &rfc2217_shutdown;

    out_desc->device_vtable           = &kRfc2217DeviceVTable;
    out_desc->stream_vtable           = &kRfc2217StreamVTable;

    pctx->emit_diag(PL_DIAG_INFO, "init", PL_OK, 0, "",
                    "Initialized out-of-tree RFC 2217 provider plugin v0.1.0 (ABI v1)");
    return PL_OK;
    PL_RFC_ABI_CATCH()
}

#if defined(PL_RFC2217_ENABLE_FUZZ_HOOK)
extern "C" void pl_rfc2217_fuzz_one_input(const uint8_t* data, size_t size) {
    if (!data || size == 0) return;

    /* 1. Fuzz streaming Telnet/RFC 2217 WireParser (whole-buffer & 1-byte chunk splits) */
    struct Sink {
        size_t data_bytes{0};
        size_t neg_count{0};
        size_t subneg_count{0};
    };
    auto on_data = [](void* ctx, uint8_t, bool) { static_cast<Sink*>(ctx)->data_bytes++; };
    auto on_neg  = [](void* ctx, uint8_t, uint8_t) { static_cast<Sink*>(ctx)->neg_count++; };
    auto on_sub  = [](void* ctx, uint8_t, const uint8_t*, size_t) { static_cast<Sink*>(ctx)->subneg_count++; };

    Sink whole_sink{};
    rfc2217::WireParser::Callbacks cb_whole{on_data, on_neg, on_sub, &whole_sink};
    rfc2217::WireParser p_whole;
    p_whole.feed(data, size, cb_whole);

    Sink chunk_sink{};
    rfc2217::WireParser::Callbacks cb_chunk{on_data, on_neg, on_sub, &chunk_sink};
    rfc2217::WireParser p_chunk;
    for (size_t i = 0; i < size; ++i) {
        p_chunk.feed(data + i, 1, cb_chunk);
    }
    if (whole_sink.data_bytes != chunk_sink.data_bytes ||
        whole_sink.neg_count != chunk_sink.neg_count ||
        whole_sink.subneg_count != chunk_sink.subneg_count) {
        std::abort();
    }

    /* 2. Fuzz in-process RFC 2217 + PLDL wire server parser */
    SimulatedRfc2217Server sim;
    sim.reset();
    sim.feed_client_wire(data, size);
    (void)sim.take_server_wire();

    /* 3. Fuzz bounded JSON configuration object parser and semantic validator */
    const size_t str_len = std::min<size_t>(size, 8192u);
    std::string text(reinterpret_cast<const char*>(data), str_len);
    std::map<std::string, SimpleJsonVal> fields;
    std::string err;
    MinimalJsonObjectParser jp(text);
    (void)jp.parse_root_object(fields, err);

    Rfc2217Config cfg;
    (void)parse_and_validate_config(text.c_str(), cfg, err);

    /* 4. Fuzz RFC 2217 URI parser */
    char out_json[1024];
    size_t out_len = sizeof(out_json);
    (void)rfc2217_parse_uri(nullptr, text.c_str(), out_json, &out_len);
}
#endif
