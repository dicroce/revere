
#include "r_http/r_server_request.h"
#include "r_http/r_client_request.h"
#include "r_http/r_http_exception.h"
#include "r_http/r_utils.h"
#include "r_http/r_methods.h"
#include "r_utils/r_socket.h"
#include "r_utils/r_string_utils.h"
#include <cstdlib>
#include <sstream>
#include <algorithm>
#include <cstdint>
#include <chrono>

using namespace r_http;
using namespace r_utils;
using namespace std;

static const uint64_t DEFAULT_RECV_TIMEOUT = 10000;
static const size_t MAX_HEADER_LINE = 16384;
static const size_t MAX_TOTAL_HEADERS_SIZE = 1024 * 1024; // 1MB limit for all headers
// A body is read this much at a time, so its buffer grows only as the bytes arrive.
static const size_t BODY_READ_STEP = 64 * 1024;

// A Content-Length (or a chunk size, in hex) as a number: digits only, and no larger than a uint64_t holds. Anything
// else is not a length.
static bool _parse_length(const string& s, int base, uint64_t& out)
{
    if(s.empty())
        return false;
    uint64_t v = 0;
    for(char c : s)
    {
        int d;
        if(c >= '0' && c <= '9')
            d = c - '0';
        else if(base == 16 && c >= 'a' && c <= 'f')
            d = c - 'a' + 10;
        else if(base == 16 && c >= 'A' && c <= 'F')
            d = c - 'A' + 10;
        else
            return false;
        if(v > (UINT64_MAX - (uint64_t)d) / (uint64_t)base)
            return false;
        v = v * (uint64_t)base + (uint64_t)d;
    }
    out = v;
    return true;
}

r_server_request::r_server_request() :
    _initialLine(),
    _headerParts(),
    _postVars(),
    _body(),
    _contentType(),
    _headerOverRead(),
    _chunkCallback(),
    _chunk(),
    _maxBodySize(DEFAULT_MAX_BODY_SIZE),
    _readDeadlineMillis(0),
    _readDeadlineAt()
{
}

r_server_request::r_server_request(const r_server_request& obj) :
    _initialLine(obj._initialLine),
    _headerParts(obj._headerParts),
    _postVars(obj._postVars),
    _body(obj._body),
    _contentType(obj._contentType),
    _headerOverRead(obj._headerOverRead),
    _chunkCallback(obj._chunkCallback),
    _chunk(obj._chunk),
    _maxBodySize(obj._maxBodySize),
    _readDeadlineMillis(obj._readDeadlineMillis),
    _readDeadlineAt(obj._readDeadlineAt),
    _headerDeadlineMillis(obj._headerDeadlineMillis),
    _headerDeadlineAt(obj._headerDeadlineAt),
    _readingHeaders(obj._readingHeaders)
{
}

r_server_request::~r_server_request() noexcept
{
}

r_server_request& r_server_request::operator = (const r_server_request& obj)
{
    _initialLine = obj._initialLine;
    _headerParts = obj._headerParts;
    _postVars = obj._postVars;
    _body = obj._body;
    _contentType = obj._contentType;
    _headerOverRead = obj._headerOverRead;
    _chunkCallback = obj._chunkCallback;
    _chunk = obj._chunk;
    _maxBodySize = obj._maxBodySize;
    _readDeadlineMillis = obj._readDeadlineMillis;
    _readDeadlineAt = obj._readDeadlineAt;
    _headerDeadlineMillis = obj._headerDeadlineMillis;
    _headerDeadlineAt = obj._headerDeadlineAt;
    _readingHeaders = obj._readingHeaders;

    return *this;
}

void r_server_request::read_request(r_utils::r_socket_base& socket, uint64_t timeout_millis)
{
    _headerOverRead.clear();
    const auto started = chrono::steady_clock::now();
    if(_readDeadlineMillis > 0)
        _readDeadlineAt = started + chrono::milliseconds(_readDeadlineMillis);
    if(_headerDeadlineMillis > 0)
        _headerDeadlineAt = started + chrono::milliseconds(_headerDeadlineMillis);

    _readingHeaders = true;
    string headerBlock = _read_headers(socket, timeout_millis);
    _readingHeaders = false;

    // Split header block into lines
    vector<string> lines = r_string_utils::split(headerBlock, "\n");

    if(lines.empty())
        R_STHROW(r_http_exception_generic, ("Empty HTTP request"));

    // First line is the initial/request line
    _initialLine = lines[0];
    if(!_initialLine.empty() && _initialLine.back() == '\r')
        _initialLine.pop_back();

    // Process remaining lines as headers
    list<string> requestLines;
    for(size_t i = 1; i < lines.size(); ++i)
    {
        string line = lines[i];
        // Remove trailing \r (from \r\n line endings after splitting on \n)
        if(!line.empty() && line.back() == '\r')
            line.pop_back();
        if(line.empty())
            continue;
        _add_line(requestLines, line);
    }

    _headerParts.clear();

    const vector<string> initialLineParts = r_string_utils::split(_initialLine, ' ');

    if(initialLineParts.size() != 3)
        R_STHROW(r_http_exception_generic, ("HTTP request initial line exceeded 3 parts"));

    _set_header("method", initialLineParts[0]);
    _set_header("uri", initialLineParts[1]);
    _set_header("http_version", r_string_utils::strip_eol(initialLineParts[2]));

    _process_request_lines(requestLines);

    const string method = r_string_utils::to_lower(initialLineParts[0]);
    if( method == r_string_utils::to_lower(method_text( METHOD_POST )) ||
        method == r_string_utils::to_lower(method_text( METHOD_PUT )) ||
        method == r_string_utils::to_lower(method_text( METHOD_PATCH )) ||
        method == r_string_utils::to_lower(method_text( METHOD_DELETE )) )
        _process_body(socket, timeout_millis);
}

bool r_server_request::is_patch_request() const
{
    return get_method() == METHOD_PATCH;
}

bool r_server_request::is_post_request() const
{
    return get_method() == METHOD_POST;
}

bool r_server_request::is_get_request() const
{
    return get_method() == METHOD_GET;
}

bool r_server_request::is_put_request() const
{
    return get_method() == METHOD_PUT;
}

bool r_server_request::is_delete_request() const
{
    return get_method() == METHOD_DELETE;
}

int r_server_request::get_method() const
{
    auto h = get_header("method");
    if(h.is_null())
        R_STHROW(r_http_exception_generic, ("request has no method."));
    
    return method_type(h.value());
}

r_uri r_server_request::get_uri() const
{
    auto h = get_header("uri");
    if(h.is_null())
        R_STHROW(r_http_exception_generic, ("request has no uri."));

    return r_uri(h.value());
}

string r_server_request::get_content_type() const
{
    return _contentType;
}

void r_server_request::_set_header(const string& name, const string& value)
{
    const string adjName = adjust_header_name(name);
    const string adjValue = adjust_header_value(value);

    _headerParts[adjName] = adjValue;
}

r_nullable<string> r_server_request::get_header( const std::string& key ) const
{
    r_nullable<string> result;

    auto found = _headerParts.find( r_string_utils::to_lower(key) );
    if( found != _headerParts.end() )
        result.set_value(found->second);

    return result;
}

map<string,string> r_server_request::get_headers() const
{
    return _headerParts;
}

const uint8_t* r_server_request::get_body() const
{
    return _body.empty() ? nullptr : _body.data();
}

size_t r_server_request::get_body_size() const
{
    return _body.size();
}

string r_server_request::get_body_as_string() const
{
    if(_body.empty())
        return string();
    return string((char*)_body.data(), _body.size());
}

map<string,string> r_server_request::get_post_vars() const
{
    return _postVars;
}

string r_server_request::_read_headers(r_socket_base& socket, uint64_t timeout_millis)
{
    static const size_t CHUNK_SIZE = 4096;
    string buffer;
    buffer.reserve(CHUNK_SIZE);

    char chunk[CHUNK_SIZE];

    while(buffer.size() < MAX_TOTAL_HEADERS_SIZE)
    {
        // Whatever has come, up to a chunk (headers end somewhere inside one).
        int received = _recv_some(socket, chunk, CHUNK_SIZE, timeout_millis);
        if(!socket.valid())
            R_STHROW(r_http_io_exception, ("Socket invalid."));

        if(received <= 0)
            R_STHROW(r_http_io_exception, ("Connection closed while reading headers."));

        buffer.append(chunk, received);

        // Look for end of headers: \r\n\r\n or \n\n
        size_t endPos = buffer.find("\r\n\r\n");
        size_t endLen = 4;
        if(endPos == string::npos)
        {
            endPos = buffer.find("\n\n");
            endLen = 2;
        }

        if(endPos != string::npos)
        {
            // Found end of headers - save any leftover bytes for body
            size_t headerEnd = endPos + endLen;
            if(headerEnd < buffer.size())
            {
                size_t leftoverSize = buffer.size() - headerEnd;
                _headerOverRead.resize(leftoverSize);
                memcpy(_headerOverRead.data(), buffer.data() + headerEnd, leftoverSize);
            }

            return buffer.substr(0, endPos);
        }
    }

    R_STHROW(r_http_exception_generic, ("HTTP headers exceeded maximum size."));
}

bool r_server_request::_add_line(std::list<string>& lines, const string& line)
{
    if(r_string_utils::starts_with(line, "\r\n") || r_string_utils::starts_with(line, "\n"))
        return true;

    if(r_string_utils::starts_with(line, " ") || r_string_utils::starts_with(line, "\t"))
    {
        if(!lines.empty())
            lines.back() += line;
        else
            R_STHROW(r_http_exception_generic, ("First line of header missing needed seperator."));
    }
    else
        lines.push_back(line);

    return false;
}

void r_server_request::_process_request_lines(const list<string>& requestLines)
{
    for(auto iter = requestLines.begin(), end = requestLines.end(); iter != end; ++iter)
    {
        const size_t firstColon = iter->find(':');

        if(firstColon != string::npos)
        {
            const string key = iter->substr(0, firstColon);
            const string val = firstColon + 1 < iter->size() ? iter->substr(firstColon + 1) : "";

            // The request line's parts are kept among the headers under these names, so a header with one of them
            // would replace what the request line said, after it was read. No client has a reason to send one.
            const string name = r_string_utils::to_lower(key);
            if(name == "method" || name == "uri" || name == "http_version")
                R_STHROW(r_http_400_exception, ("A request header can't be named %s.", name.c_str()));

            _set_header(key, r_string_utils::strip_eol(val));
        }
    }
}

void r_server_request::_process_body(r_socket_base& socket, uint64_t timeout_millis)
{
    // Check for chunked transfer encoding first
    auto te = get_header("Transfer-Encoding");
    if(!te.is_null() && r_string_utils::contains(r_string_utils::to_lower(te.value()), "chunked"))
    {
        _read_chunked_body(socket, timeout_millis);
        return;
    }

    auto cl = get_header("Content-Length");

    if(!cl.is_null())
    {
        uint64_t contentLength = 0;
        if(!_parse_length(r_string_utils::strip(cl.value()), 10, contentLength))
            R_STHROW(r_http_400_exception, ("Bad Content-Length."));

        if(!contentLength)
            return;

        // Refused before any of it is read, or any room made for it.
        if(contentLength > _maxBodySize)
            R_STHROW(r_http_413_exception, ("Request body of %llu bytes is over this server's %llu.",
                                            (unsigned long long)contentLength, (unsigned long long)_maxBodySize));

        _body.clear();
        size_t totalReceived = 0;

        // First, use any leftover bytes from header reading
        if(!_headerOverRead.empty())
        {
            size_t toCopy = min(_headerOverRead.size(), (size_t)contentLength);
            _body.assign(_headerOverRead.begin(), _headerOverRead.begin() + toCopy);
            totalReceived = toCopy;
            _headerOverRead.clear();
        }

        // Then the rest from the socket, a step at a time: the buffer grows as the bytes come, not to what was
        // declared.
        while(totalReceived < contentLength && socket.valid())
        {
            size_t step = (size_t)min((uint64_t)BODY_READ_STEP, contentLength - totalReceived);
            _body.resize(totalReceived + step);
            int received = _recv_some(socket, _body.data() + totalReceived, step, timeout_millis);
            if(received <= 0)
                break;
            totalReceived += received;
        }

        _body.resize(totalReceived);

        if(!socket.valid())
            R_STHROW(r_http_io_exception, ("Socket invalid."));

        auto ct = get_header("Content-Type");

        if(!ct.is_null())
        {
            _contentType = r_string_utils::lstrip(ct.value());

            if(r_string_utils::contains(_contentType, "x-www-form-urlencoded"))
            {
                // A form body that never arrived is an empty string, not a read of a byte that isn't there.
                string rawBody((const char*)_body.data(), _body.size());

                vector<string> parts = r_string_utils::split(rawBody, "&");

                for(size_t i = 0; i < parts.size(); ++i)
                {
                    string nvPair = parts[i];

                    vector<string> nameAndValue = r_string_utils::split(nvPair, "=");

                    if(nameAndValue.size() == 2)
                        _postVars.insert( make_pair( (string)nameAndValue[0], nameAndValue[1] ) );
                }
            }
        }
    }
}

void r_server_request::register_chunk_callback(server_chunk_callback cb)
{
    _chunkCallback = cb;
}

void r_server_request::set_max_body_size(size_t max_body_size)
{
    _maxBodySize = max_body_size;
}

size_t r_server_request::get_max_body_size() const
{
    return _maxBodySize;
}

void r_server_request::set_read_deadline(uint64_t deadline_millis)
{
    _readDeadlineMillis = deadline_millis;
}

uint64_t r_server_request::get_read_deadline() const
{
    return _readDeadlineMillis;
}

void r_server_request::set_header_deadline(uint64_t deadline_millis)
{
    _headerDeadlineMillis = deadline_millis;
}

uint64_t r_server_request::get_header_deadline() const
{
    return _headerDeadlineMillis;
}

int r_server_request::_recv_some(r_socket_base& socket, void* buf, size_t len, uint64_t timeout_millis)
{
    uint64_t wait = timeout_millis;
    // The wait ends at the nearer deadline (rounded up to a whole ms): nothing by then is that deadline's, not a
    // timeout.
    const char* missed = nullptr;   // what the deadline the wait ends at is for, when it ends at one
    uint64_t missed_ms = 0;
    auto bound = [&](chrono::steady_clock::time_point at, uint64_t ms, const char* what) {
        auto left_us = chrono::duration_cast<chrono::microseconds>(at - chrono::steady_clock::now()).count();
        if(left_us <= 0)
            R_STHROW(r_http_408_exception, ("%s not read within %llu ms.", what, (unsigned long long)ms));
        uint64_t left = ((uint64_t)left_us + 999) / 1000;
        if(left <= wait)
        {
            wait = left;
            missed = what;
            missed_ms = ms;
        }
    };
    if(_readingHeaders && _headerDeadlineMillis > 0)
        bound(_headerDeadlineAt, _headerDeadlineMillis, "Request headers");
    if(_readDeadlineMillis > 0)
        bound(_readDeadlineAt, _readDeadlineMillis, "Request");
    if(!socket.wait_till_recv_wont_block(wait))
    {
        if(missed)
            R_STHROW(r_http_408_exception, ("%s not read within %llu ms.", missed, (unsigned long long)missed_ms));
        R_STHROW(r_socket_exception, ("recv timeout"));
    }
    return socket.recv(buf, len);
}

bool r_server_request::_read_line(r_socket_base& socket, string& line, uint64_t timeout_millis)
{
    line.clear();
    char ch;

    // First consume any leftover bytes from header reading
    while(!_headerOverRead.empty())
    {
        ch = _headerOverRead[0];
        _headerOverRead.erase(_headerOverRead.begin());

        if(ch == '\n')
            return true;
        if(ch != '\r')
            line += ch;
    }

    // Read from socket
    while(socket.valid())
    {
        int received = _recv_some(socket, &ch, 1, timeout_millis);
        if(received <= 0)
            return false;

        if(ch == '\n')
            return true;
        if(ch != '\r')
            line += ch;

        if(line.size() > MAX_HEADER_LINE)
            R_STHROW(r_http_exception_generic, ("Chunk size line too long."));
    }

    return false;
}

void r_server_request::_consume_footer(r_socket_base& socket, uint64_t timeout_millis)
{
    // After the final 0-size chunk, there's a trailing CRLF that terminates the chunked body.
    // Per HTTP/1.1 spec, there may also be trailer headers before this final CRLF, but they're rare.
    // We need to consume at least the final CRLF.
    string line;
    if(_read_line(socket, line, timeout_millis))
    {
        // If we got a non-empty line, it's a trailer header - keep reading until empty line
        while(!line.empty() && _read_line(socket, line, timeout_millis))
        {
            // Continue consuming trailer headers
        }
    }
}

void r_server_request::_read_chunked_body(r_socket_base& socket, uint64_t timeout_millis)
{
    string line;
    // The chunks so far, together: held to the same limit as a Content-Length.
    uint64_t bodyTotal = 0;

    while(true)
    {
        // Read chunk size line
        if(!_read_line(socket, line, timeout_millis))
            R_STHROW(r_http_io_exception, ("Failed to read chunk size line."));

        // Strip any chunk extensions (everything after semicolon)
        size_t semicolonPos = line.find(';');
        if(semicolonPos != string::npos)
            line = line.substr(0, semicolonPos);

        // Parse hex chunk size
        uint64_t chunkLen = 0;
        if(!_parse_length(r_string_utils::strip(line), 16, chunkLen))
            R_STHROW(r_http_400_exception, ("Bad chunk size."));

        // Zero-length chunk signals end of body
        if(chunkLen == 0)
        {
            _consume_footer(socket, timeout_millis);
            return;
        }

        // Refused before the chunk is read, or any room made for it.
        if(chunkLen > _maxBodySize - bodyTotal)
            R_STHROW(r_http_413_exception, ("Chunked request body is over this server's %llu bytes.", (unsigned long long)_maxBodySize));
        bodyTotal += chunkLen;

        // Read chunk data
        _chunk.clear();
        size_t totalReceived = 0;

        // Use any leftover bytes first
        while(!_headerOverRead.empty() && totalReceived < chunkLen)
        {
            _chunk.push_back(_headerOverRead[0]);
            ++totalReceived;
            _headerOverRead.erase(_headerOverRead.begin());
        }

        // Read remaining from socket a step at a time, as for a Content-Length body.
        while(totalReceived < chunkLen && socket.valid())
        {
            size_t step = (size_t)min((uint64_t)BODY_READ_STEP, chunkLen - totalReceived);
            _chunk.resize(totalReceived + step);
            int received = _recv_some(socket, &_chunk[totalReceived], step, timeout_millis);
            if(received <= 0)
                break;
            totalReceived += received;
        }
        _chunk.resize(totalReceived);

        if(totalReceived < chunkLen)
            R_STHROW(r_http_io_exception, ("Failed to read complete chunk data."));

        // Call callback if registered, otherwise accumulate
        if(_chunkCallback)
            _chunkCallback(_chunk, *this);
        else
        {
            size_t oldSize = _body.size();
            _body.resize(oldSize + _chunk.size());
            memcpy(&_body[oldSize], &_chunk[0], _chunk.size());
        }

        // Consume trailing CRLF after chunk data
        if(!_read_line(socket, line, timeout_millis))
            R_STHROW(r_http_io_exception, ("Failed to read chunk trailing line."));
    }
}
