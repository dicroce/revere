#ifndef r_vss_r_rtsp_login_h
#define r_vss_r_rtsp_login_h

#include "r_utils/r_macro.h"
#include "r_utils/r_nullable.h"
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace r_vss
{

// Which logins a camera's RTSP server offers for its stream.
//
// The recording's stream answers whichever login the camera asks for: Digest when it offers Digest, Basic when Basic
// is all it offers. RTSP here is unencrypted, and Basic sends the password itself, so a camera that offers only Basic
// has its login cross the network readable. That is the camera's choice and the stream still works; this says so, so
// the camera's page can.
//
// It is found by asking: one DESCRIBE with no login, whose refusal (401) lists what the camera takes. Nothing of the
// login is sent. An honest camera's answer is the truth; a camera that lies about it is not what this is for.

struct r_rtsp_login_offer
{
    int status {0};                     // the answer's RTSP status; 0 when it wasn't an RTSP answer
    std::vector<std::string> schemes;   // a 401's WWW-Authenticate schemes, lower case, each once, as offered
};

// What a camera page says for a camera whose login crosses the network readable: what is wrong, and what to do.
// The only place the sentence is written; the web UI shows what /cameras gives it.
R_API const char* rtsp_login_message();

// The offer in an RTSP answer's head (its status line and headers; anything after the blank line is ignored).
R_API r_rtsp_login_offer rtsp_login_offer_of(const std::string& answer_head);

// The camera asks for a login and Basic is the best it offers: no Digest, so the stream sends the password itself.
R_API bool rtsp_login_in_the_clear(const r_rtsp_login_offer& offer);

// Where to ask, from a stream address: rtsp://[user[:password]@]host[:port][/path]. The address in the request never
// carries the login. ok is false for anything else (rtsps:// is encrypted and isn't asked).
struct r_rtsp_login_target
{
    bool ok {false};
    std::string host;
    int port {554};
    std::string url;    // the address without its login
};
R_API r_rtsp_login_target rtsp_login_target(const std::string& url);

// The DESCRIBE sent to ask.
R_API std::string rtsp_login_request(const r_rtsp_login_target& target);

// Asks the camera at url. Null when it can't be asked or gives no RTSP answer within io_timeout_ms; never throws. At
// most MAX_LOGIN_ANSWER bytes of its answer are read.
inline constexpr size_t MAX_LOGIN_ANSWER = 16384;
R_API r_utils::r_nullable<r_rtsp_login_offer> ask_rtsp_login(const std::string& url, uint64_t io_timeout_ms = 3000);

// Asks cameras on its own thread, so starting a stream never waits for it, and keeps each camera's last answer.
class r_rtsp_login_watch final
{
public:
    using ask_fn = std::function<r_utils::r_nullable<r_rtsp_login_offer>(const std::string& url)>;

    // ask: how a camera is asked (ask_rtsp_login when empty; tests give their own).
    R_API explicit r_rtsp_login_watch(ask_fn ask = ask_fn());
    r_rtsp_login_watch(const r_rtsp_login_watch&) = delete;
    r_rtsp_login_watch& operator=(const r_rtsp_login_watch&) = delete;
    R_API ~r_rtsp_login_watch() noexcept;

    // The camera's stream is starting at url: ask it. One waiting for the same camera is replaced. A camera whose
    // address changed loses its old answer at once; one that doesn't answer keeps the answer it gave before.
    R_API void check(const std::string& camera_id, const std::string& url);

    // The camera is gone, or its settings changed: its answer is dropped, one still waiting is not asked, and one
    // being asked is not kept (unless the camera is checked again at the same address meanwhile).
    R_API void forget(const std::string& camera_id);

    // The camera's last answer; null before one.
    R_API r_utils::r_nullable<r_rtsp_login_offer> offer(const std::string& camera_id) const;

    // Returns once nothing is waiting or being asked. For tests.
    R_API void wait_idle();

private:
    void _run();

    ask_fn _ask;
    mutable std::mutex _lock;
    std::condition_variable _cond;
    std::deque<std::pair<std::string, std::string>> _waiting;      // camera id, address
    std::map<std::string, std::pair<std::string, r_rtsp_login_offer>> _answers;    // camera id -> address, answer
    std::map<std::string, std::string> _address;                   // camera id -> the address last given to check()
    std::string _asking;        // the camera being asked now, "" when none
    bool _stop {false};
    std::thread _thread;
};

}

#endif
