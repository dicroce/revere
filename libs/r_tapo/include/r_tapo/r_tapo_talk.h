#ifndef _r_tapo_r_tapo_talk_h
#define _r_tapo_r_tapo_talk_h

#include "r_tapo/r_tapo_auth.h"
#include "r_tapo/r_tapo_ts.h"
#include "r_utils/r_macro.h"
#include "r_utils/r_socket.h"
#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

// Talking to a TP-Link Tapo camera's speaker over its own protocol, for one that has no ONVIF backchannel. The protocol
// is TP-Link's and undocumented; this follows the behaviour go2rtc documents and implements for it
// (https://github.com/AlexxIT/go2rtc, MIT licence, pkg/tapo), written anew for revere.
//
//   - POST /stream on port 8800 (Content-Type: multipart/mixed; boundary=--client-stream-boundary--). The camera
//     answers 401 with its Digest challenge, then, asked again with the Authorization (r_tapo_auth.h), 200 and a
//     stream that stays open both ways, in multipart parts.
//   - The talk: a part of JSON, {"params":{"talk":{"mode":"aec"},"method":"get"},"seq":N,"type":"request"}. The
//     camera's answer is a part of its own (boundary --device-stream-boundary--) with params.session_id.
//   - The audio: parts of Content-Type audio/mp2t, X-If-Encrypt: 0, X-Session-Id: the session, each an MPEG-TS of
//     A-law (r_tapo_ts.h). Not encrypted: only what the camera sends of its picture is, and that isn't read here.
//
// What the camera sends meanwhile is read and dropped (keep_alive(), send()), at most MAX_DRAIN a call; a part bigger
// than MAX_PART, or a head bigger than MAX_HEAD, ends it. One thread at a time, except for interrupt().
namespace r_tapo
{

// The camera's first answer, before any login: what detects a Tapo camera and says how to sign in.
struct r_tapo_challenge
{
    int status {0};
    std::map<std::string, std::string> headers;     // names in lower case
    std::map<std::string, std::string> digest;      // its WWW-Authenticate's parameters (digest_params)
    bool is_tapo() const;                           // 401 Digest, realm "TP-Link IP-Camera"
};

// The camera refused the login (the hashes are wrong, or the camera wants a password it isn't being given).
class r_tapo_refused : public std::runtime_error
{
public:
    explicit r_tapo_refused(const std::string& what) : std::runtime_error(what) {}
};

class r_tapo_talk final
{
public:
    static const size_t MAX_HEAD = 8192;
    static const size_t MAX_PART = 1024 * 1024;
    static const size_t MAX_DRAIN = 4 * 1024 * 1024;
    static const int PORT = 8800;

    struct options
    {
        uint64_t io_timeout_ms {5000};
        std::string talk_mode {"aec"};  // the talk request's mode (echo cancelling)
    };

    R_API r_tapo_talk(const std::string& host, int port, const r_tapo_hashes& hashes);
    R_API r_tapo_talk(const std::string& host, int port, const r_tapo_hashes& hashes, const options& opts);
    r_tapo_talk(const r_tapo_talk&) = delete;
    r_tapo_talk& operator=(const r_tapo_talk&) = delete;
    R_API ~r_tapo_talk() noexcept;

    // Asks the camera, without logging in, on a connection of its own (closed after): its challenge.
    R_API r_tapo_challenge challenge();

    // Logs in and opens the talk: once it returns, send() goes to the speaker. r_tapo_refused for a wrong login;
    // another exception for anything else.
    R_API void start();

    // One packet of A-law audio, of samples samples (8 kHz). The program's tables go before the first.
    R_API void send(const uint8_t* alaw, size_t size, uint32_t samples);

    // Reads and drops what the camera sent since (its picture, if it sends one; anything else).
    R_API void keep_alive();

    // Closes the connection. Fine to call more than once.
    R_API void stop() noexcept;
    // From another thread: whatever start(), send() or keep_alive() is waiting on returns at once (throws).
    R_API void interrupt() noexcept;

    // What the camera said, for a log: the 200's headers, the talk's answer (JSON), and the parts it sent since (each
    // part's Content-Type and size, the first MAX_SEEN). Neither the login nor the hashes are in them.
    const std::map<std::string, std::string>& stream_headers() const { return _stream_headers; }
    const std::string& talk_answer() const { return _talk_answer; }
    const std::vector<std::string>& parts_seen() const { return _parts_seen; }
    const std::string& session_id() const { return _session_id; }
    static const size_t MAX_SEEN = 64;

private:
    struct head
    {
        std::string first_line;
        int status {0};
        std::map<std::string, std::string> headers;
    };
    struct part
    {
        std::map<std::string, std::string> headers;
        std::string body;
    };

    void _connect(r_utils::r_socket& sock);
    std::string _request_head(const std::string& authorization) const;
    void _send_all(r_utils::r_socket& sock, const uint8_t* data, size_t size);
    bool _fill(r_utils::r_socket& sock, std::string& buf, uint64_t timeout_ms);
    head _read_head(r_utils::r_socket& sock, std::string& buf);
    bool _take_part(part& p);
    part _read_part();
    void _note(const part& p);
    void _drain();

    std::string _host;
    int _port;
    r_tapo_hashes _hashes;
    options _opts;
    r_utils::r_socket _sock;
    bool _connected {false};
    std::atomic<bool> _interrupted {false};
    std::mutex _close_lock;
    std::string _buf;
    std::string _session_id;
    std::map<std::string, std::string> _stream_headers;
    std::string _talk_answer;
    std::vector<std::string> _parts_seen;
    r_tapo_ts_muxer _ts;
    bool _tables_sent {false};
    uint64_t _pts {0};
    int _seq {0};
};

}

#endif
