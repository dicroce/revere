
#include "r_http/r_server_response.h"
#include "r_http/r_http_exception.h"
#include "r_utils/r_socket.h"
#include "r_utils/r_string_utils.h"
#include "r_utils/r_time_utils.h"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>

using namespace r_http;
using namespace r_utils;
using namespace std;

static const uint64_t DEFAULT_SEND_TIMEOUT = 10000; // 10 seconds

r_server_response::r_server_response(status_code status, const string& contentType) :
    _status(status),
    _connectionClose(true),
    _contentType(contentType),
    _body(),
    _headerWritten(false),
    _additionalHeaders(),
    _responseWritten(false)
{
}

r_server_response::r_server_response(const r_server_response& obj) :
    _status(obj._status),
    _connectionClose(obj._connectionClose),
    _contentType(obj._contentType),
    _body(obj._body),
    _headerWritten(obj._headerWritten),
    _additionalHeaders(obj._additionalHeaders),
    _responseWritten(obj._responseWritten)
{
}

r_server_response::~r_server_response() noexcept
{
}

r_server_response& r_server_response::operator = (const r_server_response& obj)
{
    _status = obj._status;
    _connectionClose = obj._connectionClose;
    _contentType = obj._contentType;
    _body = obj._body;
    _headerWritten = obj._headerWritten;
    _additionalHeaders = obj._additionalHeaders;
    _responseWritten = obj._responseWritten;

    return *this;
}

void r_server_response::set_status_code(status_code status)
{
    _status = status;
}

status_code r_server_response::get_status_code() const
{
    return _status;
}

void r_server_response::set_content_type(const string& contentType)
{
    _contentType = contentType;
}

string r_server_response::get_content_type() const
{
    return _contentType;
}

void r_server_response::set_body(vector<uint8_t>&& body)
{
    _body = std::move(body);
}

void r_server_response::set_body(const string& body)
{
    set_body( body.length(), body.c_str() );
}

void r_server_response::set_body( size_t bodySize, const void* bits )
{
    _body.resize( bodySize );
    // An empty body has no first byte to point at: nothing to copy.
    if( bodySize > 0 )
        memcpy( _body.data(), bits, bodySize );
}

size_t r_server_response::get_body_size() const
{
    return _body.size();
}

const void* r_server_response::get_body() const
{
    return _body.data();
}

string r_server_response::get_body_as_string() const
{
    return string((const char*)_body.data(), _body.size());
}

void r_server_response::clear_additional_headers()
{
    _additionalHeaders.clear();
}

void r_server_response::add_additional_header(const string& headerName,
                                            const string& headerValue)
{
    auto found = _additionalHeaders.find( headerName );
    if( found != _additionalHeaders.end() )
        _additionalHeaders.erase(found);

    _additionalHeaders.insert( make_pair( headerName, headerValue) );
}

string r_server_response::get_additional_header(const string& headerName)
{
    auto found = _additionalHeaders.find( headerName );
    if( found != _additionalHeaders.end() )
        return (*found).second;

    return string();
}

// The status line and headers of an answer that says how long its body is.
string r_server_response::_header_for(uint64_t body_size) const
{
    // RStrip to remove \n added by ctime
    string timeString = r_string_utils::rstrip(r_time_utils::to_ctime_string(time(0)));

    string responseHeader = r_string_utils::format("HTTP/1.1 %d %s\r\nDate: %s\r\n",
                                             _status,
                                             _get_status_message(_status).c_str(),
                                             timeString.c_str() );

    responseHeader += string("connection: close\r\n");

    if( _contentType.length() > 0 )
        responseHeader += r_string_utils::format( "Content-Type: %s\r\n",
                                            _contentType.c_str() );

    responseHeader += "Content-Length: " + to_string(body_size) + "\r\n";

    auto i = _additionalHeaders.begin(), end = _additionalHeaders.end();
    while( i != end )
    {
        responseHeader += r_string_utils::format("%s: %s\r\n", (*i).first.c_str(), (*i).second.c_str());
        i++;
    }

    responseHeader += r_string_utils::format("\r\n");
    return responseHeader;
}

void r_server_response::write_response(r_socket_base& socket, uint64_t timeout_millis)
{
    _responseWritten = true;

    if( (_body.size() > 0) && (_contentType.length() <= 0) )
        R_STHROW(r_http_exception_generic, ("Please set Content-Type: before calling write_response()."));

    const auto responseHeader = _header_for(_body.size());
    r_networking::r_send(socket, responseHeader.c_str(), responseHeader.length(), timeout_millis);
    if( !socket.valid() )
        R_STHROW( r_http_io_exception, ("Socket invalid."));

    if(_body.size() > 0)
    {
        r_networking::r_send(socket, _body.data(), _body.size(), timeout_millis);
        if( !socket.valid() )
            R_STHROW( r_http_io_exception, ("Socket invalid."));
    }
}

// All of it, or false: the client is gone, or has taken nothing for stalled_millis.
static bool _send_all(r_socket_base& socket, const char* data, size_t size, uint64_t stalled_millis)
{
    const size_t MOST_AT_ONCE = 16384;   // so that a send doesn't wait long for room, and a TLS record at most
    auto last_taken = chrono::steady_clock::now();
    while(size > 0 && socket.valid())
    {
        const auto stalled = (uint64_t)chrono::duration_cast<chrono::milliseconds>(chrono::steady_clock::now() - last_taken).count();
        if(stalled >= stalled_millis)
            return false;
        uint64_t wait = stalled_millis - stalled;
        if(!socket.wait_till_send_wont_block(wait))
            continue;

        const int sent = socket.send(data, min(size, MOST_AT_ONCE));
        if(sent > 0)
        {
            data += sent;
            size -= (size_t)sent;
            last_taken = chrono::steady_clock::now();
            continue;
        }

        // The client may be gone. If it isn't, TLS only wants the same bytes again.
        uint64_t now = 0;
        char c;
        if(socket.wait_till_recv_wont_block(now) && socket.recv(&c, 1) <= 0)
            return false;
        this_thread::sleep_for(chrono::milliseconds(10));
    }
    return size == 0;
}

bool r_server_response::write_file(r_socket_base& socket, const string& path, uint64_t stalled_millis)
{
    const auto file = filesystem::u8path(path);
    uint64_t left = filesystem::file_size(file);
    ifstream in(file, ios::in | ios::binary);
    if(!in)
        R_THROW(("Unable to open: %s", path.c_str()));
    if(_contentType.empty())
        R_STHROW(r_http_exception_generic, ("Please set Content-Type: before calling write_file()."));

    _responseWritten = true;
    const auto header = _header_for(left);
    if(!_send_all(socket, header.data(), header.size(), stalled_millis))
        return false;

    vector<char> piece(256 * 1024);
    while(left > 0)
    {
        in.read(piece.data(), (streamsize)min<uint64_t>(left, piece.size()));
        const auto got = in.gcount();
        if(got <= 0 || !_send_all(socket, piece.data(), (size_t)got, stalled_millis))
            return false;
        left -= (uint64_t)got;
    }
    return true;
}

void r_server_response::write_chunk(r_socket_base& socket, size_t sizeChunk, const void* bits, uint64_t timeout_millis)
{
    _responseWritten = true;

    if(!_headerWritten)
        _write_header(socket, timeout_millis);

    // The size in hex and CRLF, nothing else: a ";" with no extension after it isn't valid HTTP/1.1
    // (chunk-ext = *( ";" chunk-ext-name ... )), and strict parsers stop on it.
    auto chunkSizeString = r_string_utils::format("%x\r\n", (unsigned int)sizeChunk);
    r_networking::r_send(socket, chunkSizeString.c_str(), chunkSizeString.length(), timeout_millis);
    if( !socket.valid() )
        R_STHROW( r_http_io_exception, ("Socket invalid."));

    r_networking::r_send(socket, bits, sizeChunk, timeout_millis);
    if( !socket.valid() )
        R_STHROW( r_http_io_exception, ("Socket invalid."));

    string newLine("\r\n");
    r_networking::r_send(socket, newLine.c_str(), newLine.length(), timeout_millis);
    if( !socket.valid() )
        R_STHROW( r_http_io_exception, ("Socket invalid."));
}

void r_server_response::write_chunk_finalizer(r_socket_base& socket, uint64_t timeout_millis)
{
    string finalizer("0\r\n\r\n");
    r_networking::r_send(socket, finalizer.c_str(), finalizer.length(), timeout_millis);
    if( !socket.valid() )
        R_STHROW( r_http_io_exception, ("Socket invalid."));
}

void r_server_response::write_part(r_socket_base& socket,
                                   const string& boundary,
                                   const map<string,string>& partHeaders,
                                   void* chunk,
                                   uint32_t size,
                                   uint64_t timeout_millis)
{
    _responseWritten = true;

    auto boundaryLine = r_string_utils::format("--%s\r\n", boundary.c_str());
    r_networking::r_send(socket, boundaryLine.c_str(), boundaryLine.length(), timeout_millis);
    if( !socket.valid() )
        R_STHROW( r_http_io_exception, ("Socket invalid."));

    for( auto i = partHeaders.begin(); i != partHeaders.end(); i++ )
    {
        string headerName = (*i).first;
        string headerValue = (*i).second;
        string headerLine = r_string_utils::format("%s: %s\r\n",headerName.c_str(),headerValue.c_str());

        r_networking::r_send(socket, headerLine.c_str(), headerLine.length(), timeout_millis);
        if( !socket.valid() )
            R_STHROW( r_http_io_exception, ("Socket invalid."));
    }

    auto contentLength = r_string_utils::format("Content-Length: %d\r\n", size);
    r_networking::r_send(socket, contentLength.c_str(), contentLength.length(), timeout_millis);
    if( !socket.valid() )
        R_STHROW( r_http_io_exception, ("Socket invalid."));

    string newLine("\r\n");
    r_networking::r_send(socket, newLine.c_str(), newLine.length(), timeout_millis);
    if( !socket.valid() )
        R_STHROW( r_http_io_exception, ("Socket invalid."));

    r_networking::r_send(socket, chunk, size, timeout_millis);
    if( !socket.valid() )
        R_STHROW( r_http_io_exception, ("Socket invalid."));

    r_networking::r_send(socket, newLine.c_str(), newLine.length(), timeout_millis);
    if( !socket.valid() )
        R_STHROW( r_http_io_exception, ("Socket invalid."));
}

void r_server_response::write_part_finalizer(r_socket_base& socket, const string& boundary, uint64_t timeout_millis)
{
    auto finalizerLine = r_string_utils::format("--%s--\r\n", boundary.c_str());
    r_networking::r_send(socket, finalizerLine.c_str(), finalizerLine.length(), timeout_millis);
    if( !socket.valid() )
        R_STHROW( r_http_io_exception, ("Socket invalid."));
}

string r_server_response::_get_status_message(status_code sc) const
{
    switch(sc)
    {
    case response_continue:
        return string("Continue");

    case response_switching_protocols:
        return string("Switching Protocols");

    case response_ok:
        return string("OK");

    case response_created:
        return string("Created");

    case response_accepted:
        return string("Accepted");

    case response_no_content:
        return string("No Content");

    case response_reset_content:
        return string("Reset Content");

    case response_multiple_choices:
        return string("Multiple Choices");

    case response_moved:
        return string("Moved Permanently");

    case response_found:
        return string("Found");

    case response_not_modified:
        return string("Not Modified");

    case response_bad_request:
        return string("Bad Request");

    case response_unauthorized:
        return string("Unauthorized");

    case response_forbidden:
        return string("Forbidden");

    case response_not_found:
        return string("Not Found");

    case response_method_not_allowed:
        return string("Method Not Allowed");

    case response_request_timeout:
        return string("Request Timeout");

    case response_payload_too_large:
        return string("Payload Too Large");

    case response_too_many_requests:
        return string("Too Many Requests");

    case response_conflict:
        return string("Conflict");

    case response_gone:
        return string("Gone");

    case response_length_required:
        return string("Length Required");

    case response_internal_server_error:
        return string("Internal Server Error");

    case response_not_implemented:
        return string("Not Implemented");

    case response_bad_gateway:
        return string("Bad Gateway");

    case response_service_unavailable:
        return string("Service Unavailable");

    case response_insufficient_storage:
        return string("Insufficient Storage");

    case response_http_version_not_supported:
        return string("HTTP Version Not Supported");

    default:
        break;
    };

    R_STHROW(r_http_exception_generic, ("Unknown status code."));
}

bool r_server_response::_write_header(r_socket_base& socket, uint64_t timeout_millis)
{
    // RStrip to remove \n added by ctime
    string timeString = r_string_utils::rstrip(r_time_utils::to_ctime_string(time(0)));

    if(_contentType.length() <= 0)
        R_STHROW(r_http_exception_generic, ("Please set Content-Type: before calling WriteChunk()."));

    string responseHeader = r_string_utils::format("HTTP/1.1 %d %s\r\nDate: %s\r\nContent-Type: %s\r\nTransfer-Encoding: chunked\r\n",
                                             _status,
                                             _get_status_message(_status).c_str(),
                                             timeString.c_str(),
                                             _contentType.c_str());

    for( auto h : _additionalHeaders )
    {
        responseHeader += r_string_utils::format("%s: %s\r\n",h.first.c_str(), h.second.c_str());
    }

    responseHeader += r_string_utils::format("\r\n");

    r_networking::r_send(socket, responseHeader.c_str(), responseHeader.length(), timeout_millis);
    if( !socket.valid() )
        R_STHROW( r_http_io_exception, ("Socket invalid."));

    _headerWritten = true;

    return true;
}
