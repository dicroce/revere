#ifndef _r_vss_r_backchannel_h
#define _r_vss_r_backchannel_h

#include "r_vss/r_talk_audio.h"
#include "r_utils/r_macro.h"
#include "r_utils/r_nullable.h"
#include "r_utils/r_socket.h"
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace r_vss
{

// A camera's ONVIF RTSP backchannel (ONVIF Streaming Specification, "Back channel connection"): its own RTSP session,
// separate from the recording's, that sets up only the camera's sendonly audio track and sends RTP to it interleaved
// on the TCP connection. Nothing else is set up, so the camera sends no video or audio on it: a doorbell that's
// already streaming to the recorder isn't asked for a second copy of its picture while someone talks.
//
// Digest (with or without qop=auth) or Basic, as the camera asks. One thread at a time.
class r_backchannel final
{
public:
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

    // TEARDOWN (if started, without waiting long for the answer) and close.
    R_API void stop() noexcept;

    bool started() const { return _started; }
    // The session's timeout the camera gave at SETUP, in seconds (60 if it gave none).
    int session_timeout_s() const { return _session_timeout_s; }

private:
    struct answer
    {
        int status {0};
        std::map<std::string, std::vector<std::string>> headers;    // names in lower case
        std::string body;
        std::string header(const std::string& name) const;
    };

    void _connect();
    answer _request(const std::string& method, const std::string& uri, const std::vector<std::string>& extra);
    void _send_request(const std::string& method, const std::string& uri, const std::vector<std::string>& extra);
    answer _read_answer();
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
