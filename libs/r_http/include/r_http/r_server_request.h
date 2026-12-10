
#ifndef r_http_r_server_request_h
#define r_http_r_server_request_h

#include <list>
#include <map>
#include <memory>
#include <vector>
#include <chrono>
#include <functional>
#include "r_utils/interfaces/r_socket_base.h"
#include "r_utils/r_string_utils.h"
#include "r_utils/r_nullable.h"
#include "r_utils/r_macro.h"
#include "r_http/r_uri.h"
#include "r_http/r_methods.h"

namespace r_http
{

class r_server_request;

typedef std::function<void(const std::vector<uint8_t>&, const r_server_request&)> server_chunk_callback;

class r_server_request
{
public:
    R_API r_server_request();

    R_API r_server_request(const r_server_request& rhs);

    R_API virtual ~r_server_request() noexcept;

    R_API r_server_request& operator = (const r_server_request& rhs);

    R_API void read_request(r_utils::r_socket_base& socket, uint64_t timeout_millis = 10000);

    R_API int get_method() const;

    R_API r_uri get_uri() const;

    R_API std::string get_content_type() const;

    R_API r_utils::r_nullable<std::string> get_header( const std::string& key ) const;
    R_API std::map<std::string,std::string> get_headers() const;

    R_API const uint8_t* get_body() const;
    R_API size_t get_body_size() const;
    R_API std::string get_body_as_string() const;

    R_API std::map<std::string,std::string> get_post_vars() const;

    R_API bool is_patch_request() const;
    R_API bool is_put_request() const;
    R_API bool is_post_request() const;
    R_API bool is_get_request() const;
    R_API bool is_delete_request() const;

    R_API void register_chunk_callback(server_chunk_callback cb);

    // The largest body read_request() reads, from a Content-Length or from chunks together (with or without a chunk
    // callback). A request declaring more, or sending more chunked, gets r_http_413_exception, thrown before the body
    // past the limit is read or any room is made for it.
    static constexpr size_t DEFAULT_MAX_BODY_SIZE = 100 * 1024 * 1024;
    R_API void set_max_body_size(size_t max_body_size);
    R_API size_t get_max_body_size() const;

    // How long read_request() may take in all, headers and body, from when it's called (0, the default: no limit,
    // only timeout_millis between bytes). Past it, it throws r_http_408_exception, however steadily bytes are coming.
    R_API void set_read_deadline(uint64_t deadline_millis);
    R_API uint64_t get_read_deadline() const;

    // How long the request line and headers may take to arrive, from when read_request() is called (0, the default:
    // no limit of their own). Past it, r_http_408_exception. A client sends its headers at once, so this can be much
    // shorter than the read deadline, which also covers a body that may be large.
    R_API void set_header_deadline(uint64_t deadline_millis);
    R_API uint64_t get_header_deadline() const;

private:
    void _set_header(const std::string& name, const std::string& value);
    std::string _read_headers(r_utils::r_socket_base& socket, uint64_t timeout_millis);
    bool _add_line(std::list<std::string>& lines, const std::string& line);
    void _process_request_lines(const std::list<std::string>& requestLines);
    void _process_body(r_utils::r_socket_base& socket, uint64_t timeout_millis);
    void _read_chunked_body(r_utils::r_socket_base& socket, uint64_t timeout_millis);
    bool _read_line(r_utils::r_socket_base& socket, std::string& line, uint64_t timeout_millis);
    void _consume_footer(r_utils::r_socket_base& socket, uint64_t timeout_millis);
    // Waits for bytes (at most timeout_millis, and never past the read deadline, or the header deadline while the
    // headers are read), then takes what has come, up to len: > 0 bytes read, <= 0 the peer closed. Throws
    // r_http_408_exception past either deadline.
    int _recv_some(r_utils::r_socket_base& socket, void* buf, size_t len, uint64_t timeout_millis);

    std::string _initialLine;
    std::map<std::string,std::string> _headerParts;
    std::map<std::string,std::string> _postVars;
    std::vector<uint8_t> _body;
    std::string _contentType;
    std::vector<uint8_t> _headerOverRead;
    server_chunk_callback _chunkCallback;
    std::vector<uint8_t> _chunk;
    size_t _maxBodySize;
    uint64_t _readDeadlineMillis;
    std::chrono::steady_clock::time_point _readDeadlineAt;
    uint64_t _headerDeadlineMillis {0};
    std::chrono::steady_clock::time_point _headerDeadlineAt;
    bool _readingHeaders {false};
};

}

#endif
