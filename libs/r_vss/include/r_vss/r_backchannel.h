#ifndef _r_vss_r_backchannel_h
#define _r_vss_r_backchannel_h

#include "r_vss/r_talk_audio.h"
#include "r_utils/r_macro.h"
#include "r_utils/r_nullable.h"
#include "r_utils/r_socket.h"
#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace r_vss
{

// A camera's ONVIF RTSP backchannel (ONVIF Streaming Specification, "Back channel connection"): its own RTSP session,
// separate from the recording's, that sets up only the camera's sendonly audio track and sends RTP to it interleaved
// on the TCP connection. Nothing else is set up, so the camera sends no video or audio on it: a doorbell that's
// already streaming to the recorder isn't asked for a second copy of its picture while someone talks.
//
// Digest (with or without qop=auth), or Basic only when the camera asks for Basic. One thread at a time, except for
// interrupt().
//
// What a camera can make it hold is bounded (it's sent to every doorbell by the capability probe, unasked): an answer's
// head is at most MAX_HEAD bytes and its body MAX_BODY, everything read and not yet used at most MAX_BUFFERED, and
// send() and keep_alive() read at most MAX_DRAIN of what the camera sent meanwhile. Past any of them it throws.
class r_backchannel final
{
public:
    static constexpr size_t MAX_HEAD = 16384;
    static constexpr size_t MAX_BODY = 65536;
    static constexpr size_t MAX_BUFFERED = 262144;
    static constexpr size_t MAX_DRAIN = 65536;

    // url: the camera's stream address (any user:password in it is used when user is empty, and never sent in a
    // request line). io_timeout_ms bounds connecting and each answer.
    R_API r_backchannel(const std::string& url, const std::string& user, const std::string& password, uint64_t io_timeout_ms = 5000);
    r_backchannel(const r_backchannel&) = delete;
    r_backchannel& operator=(const r_backchannel&) = delete;
    // stop()s.
    R_API ~r_backchannel() noexcept;

    // Connects and DESCRIBEs the stream with "Require: www.onvif.org/ver20/backchannel". The track to send to, or
    // null when the camera answered without one we can send (or refused the Require: 551 Option not supported).
    // Throws when it can't connect, isn't let in, or gives another answer.
    R_API r_utils::r_nullable<r_backchannel_track> describe();

    // SETUPs track (RTP/AVP/TCP, interleaved) and PLAYs. Throws if the camera refuses either.
    R_API void start(const r_backchannel_track& track);

    // One RTP packet to the camera: payload holds samples samples. marker: the first packet of a talk spurt (after a
    // gap). Reads and drops whatever the camera has sent meanwhile (RTCP, answers to keep_alive()). Throws when the
    // connection is gone.
    R_API void send(const uint8_t* payload, size_t size, uint32_t samples, bool marker);

    // Moves the RTP clock on by samples without sending: time that passed with no audio.
    void skip(uint32_t samples) { _rtp_ts += samples; }

    // Keeps the session from timing out on the camera (an OPTIONS on it), without waiting for the answer. Throws when
    // the connection is gone.
    R_API void keep_alive();

    // Whether each payload goes out as it's sent (Nagle's algorithm off on the connection). For tests.
    R_API bool sends_at_once() const;

    // TEARDOWN (if started, without waiting long for the answer) and close.
    R_API void stop() noexcept;

    // From another thread: whatever this is waiting on ends, and the call throws, as does every call after it (stop()
    // then closes without a TEARDOWN). A connect that's under way still waits out its timeout. Safe at any time.
    R_API void interrupt() noexcept;

    bool started() const { return _started; }
    // The session's timeout the camera gave at SETUP, in seconds (60 if it gave none).
    int session_timeout_s() const { return _session_timeout_s; }

private:
    struct answer
    {
        std::string first_line;
        int status {0};
        std::map<std::string, std::vector<std::string>> headers;    // names in lower case
        std::string body;
        std::string header(const std::string& name) const;
    };

    void _connect();
    answer _request(const std::string& method, const std::string& uri, const std::vector<std::string>& extra);
    void _send_request(const std::string& method, const std::string& uri, const std::vector<std::string>& extra);
    answer _read_answer();
    bool _take_head(answer& a, size_t& head_end, size_t& length);
    bool _fill(uint64_t timeout_ms);
    void _drain();
    bool _drop_interleaved();
    std::string _authorization(const std::string& method, const std::string& uri);
    void _send_all(const uint8_t* data, size_t size);

    std::string _url;           // without any user:password
    std::string _host;
    int _port {554};
    std::string _user;
    std::string _password;
    uint64_t _io_timeout_ms;
    r_utils::r_socket _sock;
    bool _connected {false};
    std::atomic<bool> _interrupted {false};
    std::mutex _close_lock;     // so interrupt() never shuts a descriptor stop() has just closed (and the OS reused)
    int _cseq {0};
    std::string _buf;           // read, not yet consumed
    std::string _auth_scheme;   // "", "basic" or "digest"
    std::map<std::string, std::string> _digest;
    uint32_t _nc {0};
    std::string _session;
    int _session_timeout_s {60};
    uint8_t _channel {0};
    int _payload_type {0};
    bool _started {false};
    uint16_t _rtp_seq {0};
    uint32_t _rtp_ts {0};
    uint32_t _ssrc {0};
};

// Whether a camera offers a backchannel we can send to: one DESCRIBE, as r_backchannel::describe() (and its throws).
R_API r_utils::r_nullable<r_backchannel_track> probe_backchannel(const std::string& url, const std::string& user, const std::string& password, uint64_t io_timeout_ms = 5000);

}

#endif
