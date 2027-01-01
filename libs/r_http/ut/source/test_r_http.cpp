
#include "test_r_http.h"
#include "r_utils/r_socket.h"
#include "r_utils/r_ssl_socket.h"
#include "r_utils/r_ssl_server_socket.h"
#include "r_http/r_client_request.h"
#include "r_http/r_server_request.h"
#include "r_http/r_client_response.h"
#include "r_http/r_server_response.h"
#include "r_http/r_web_server.h"

#include <filesystem>
#include <fstream>
#include <chrono>
#include <cstring>
#include <thread>
#ifndef IS_WINDOWS
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#endif
#include <atomic>
#include <mutex>
#include <condition_variable>
#include <functional>
#include <climits>
#include <numeric>

using namespace std;
using namespace std::chrono;
using namespace r_utils;
using namespace r_http;

REGISTER_TEST_FIXTURE(test_r_http);

void test_r_http::setup()
{
    r_raw_socket::socket_startup();
}

void test_r_http::teardown()
{
    r_raw_socket::socket_cleanup();
}

void test_r_http::test_client_request_default_ctor()
{
    int port = RTF_NEXT_PORT();
    r_client_request request("127.0.0.1", port);
}

void test_r_http::test_client_request_copy_ctor()
{
    int port = RTF_NEXT_PORT();
    r_client_request ra("127.0.0.1", port);
    ra.set_uri("/vmas/device/status/?a=1");
    r_client_request rb(ra);
    RTF_ASSERT(rb._uri.get_full_raw_uri() == "/vmas/device/status?a=1");
}

void test_r_http::test_client_request_assignment_op()
{
    int port = RTF_NEXT_PORT();
    r_client_request ra("127.0.0.1", port);
    ra.set_uri("/vmas/device/status/");
    r_client_request rb("127.0.0.1", port);
    rb = ra;
    RTF_ASSERT(rb._uri.get_full_raw_uri() == "/vmas/device/status");
}

void test_r_http::test_client_request_write_request()
{
    int port = RTF_NEXT_PORT();
    std::exception_ptr serverException;

    auto th = std::thread([port, &serverException](){
        try {
            r_socket socket;
            socket.bind(port);
            socket.listen();

            auto clientSocket = socket.accept();

            r_server_request request;

            request.read_request(clientSocket);

            RTF_ASSERT(request.get_method() == METHOD_GET);

            r_uri u = request.get_uri();

            RTF_ASSERT(u.get_full_raw_uri() == "/vmas/device/status");
        } catch(...) {
            serverException = std::current_exception();
        }
    });

    std::this_thread::sleep_for(std::chrono::seconds(2));

    r_socket socket;
    socket.connect("127.0.0.1", port);

    r_client_request request("127.0.0.1", port);

    request.set_uri("/vmas/device/status");

    request.write_request(socket);

    th.join();

    if(serverException)
        std::rethrow_exception(serverException);
}

void test_r_http::test_client_response_default_constructor()
{
    r_client_response response;
}

void test_r_http::test_client_response_receive()
{
    int port = RTF_NEXT_PORT();
    std::exception_ptr serverException;

    auto th = thread([&](){
        try {
            r_socket socket;
            socket.bind(port);
            socket.listen();

            auto clientSocket = socket.accept();

            r_server_request ssRequest;
            ssRequest.read_request(clientSocket);

            auto body = ssRequest.get_body_as_string();

            r_server_response ssResponse;
            ssResponse.set_body(body);
            RTF_ASSERT_NO_THROW(ssResponse.write_response(clientSocket));

            clientSocket.close();

            socket.close();
        } catch(...) {
            serverException = std::current_exception();
        }
    });

    std::this_thread::sleep_for(std::chrono::seconds(2));

    r_socket socket;
    socket.connect("127.0.0.1", port);

    string message = "Hello, Webby!";

    r_client_request request("127.0.0.1", port);

    request.set_method(METHOD_POST);
    request.set_body((uint8_t*)message.c_str(), message.length());

    RTF_ASSERT_NO_THROW(request.write_request(socket));

    r_client_response response;
    response.read_response(socket);

    auto responseBody = response.get_body_as_string();

    RTF_ASSERT(responseBody == "Hello, Webby!");

    th.join();

    if(serverException)
        std::rethrow_exception(serverException);
}

void test_r_http::test_client_response_streaming()
{
    int port = RTF_NEXT_PORT();
    std::exception_ptr serverException;

    auto th = thread([&](){
        try {
            r_socket socket;
            socket.bind(port);
            socket.listen();

            auto clientSocket = socket.accept();

            r_server_request ssRequest;
            ssRequest.read_request(clientSocket);

            r_server_response ssResponse;
            ssResponse.set_content_type("application/x-rtsp-tunnelled");

            for(uint8_t i = 0; i < 10; ++i)
                ssResponse.write_chunk(clientSocket, 1, &i);

            ssResponse.write_chunk_finalizer(clientSocket);
        } catch(...) {
            serverException = std::current_exception();
        }
    });

    std::this_thread::sleep_for(std::chrono::seconds(2));

    r_socket socket;
    socket.connect("127.0.0.1", port);

    string message = "Hello, Webby!";

    r_client_request request("127.0.0.1", port);
    request.set_method(METHOD_POST);
    request.set_body(message);

    request.write_request(socket);

    uint8_t sum = 0;

    r_client_response response;
    response.register_chunk_callback([&](const vector<uint8_t>& chunk, const r_client_response&){
        sum += chunk[0];
    },
    true);
    response.read_response(socket);

    // For this test the server sends back 10 chunks, each 1 byte long... Containing the values
    // 9 down to 0. The sum of 0 .. 9 == 45. Our callback just sums them, so at this point our
    // _total should == 45.
    RTF_ASSERT(sum == 45);

    th.join();

    if(serverException)
        std::rethrow_exception(serverException);
}

void test_r_http::test_server_response_chunk_framing()
{
    // Each chunk's size line is the size in hex and CRLF, nothing more: a bare ";" after it stops
    // strict parsers (aiohttp's C parser waits there for good).
    int port = RTF_NEXT_PORT();
    std::exception_ptr serverException;
    const string big(300, 'x');

    auto th = thread([&](){
        try {
            r_socket socket;
            socket.bind(port);
            socket.listen();

            auto clientSocket = socket.accept();

            r_server_request ssRequest;
            ssRequest.read_request(clientSocket);

            r_server_response ssResponse;
            ssResponse.set_content_type("text/event-stream");
            ssResponse.write_chunk(clientSocket, 5, "hello");
            ssResponse.write_chunk(clientSocket, big.size(), big.data());
            ssResponse.write_chunk_finalizer(clientSocket);
        } catch(...) {
            serverException = std::current_exception();
        }
    });

    std::this_thread::sleep_for(std::chrono::seconds(2));

    r_socket socket;
    socket.connect("127.0.0.1", port);
    r_client_request request("127.0.0.1", port);
    request.set_method(METHOD_GET);
    request.write_request(socket);

    // The raw bytes, until the server closes.
    string raw;
    char buf[4096];
    while(true)
    {
        uint64_t millis = 5000;
        if(!socket.wait_till_recv_wont_block(millis))
            break;
        auto n = socket.recv(buf, sizeof(buf));
        if(n <= 0)
            break;
        raw.append(buf, n);
    }
    th.join();

    if(serverException)
        std::rethrow_exception(serverException);

    auto body = raw.find("\r\n\r\n");
    RTF_ASSERT(body != string::npos);
    RTF_ASSERT(raw.substr(0, body).find("Transfer-Encoding: chunked") != string::npos);
    RTF_ASSERT(raw.substr(body + 4) == "5\r\nhello\r\n12c\r\n" + big + "\r\n0\r\n\r\n");
}

void test_r_http::test_client_response_100_continue()
{
    int port = RTF_NEXT_PORT();
    std::exception_ptr serverException;

    auto th = thread([&](){
        try {
            r_socket socket;
            socket.bind(port);
            socket.listen();

            auto clientSocket = socket.accept();

            r_server_request ssRequest;
            ssRequest.read_request(clientSocket);

            auto body = ssRequest.get_body_as_string();

            string cont = "HTTP/1.1 100 Continue\r\n\r\n";
            clientSocket.send(cont.c_str(), cont.length());

            r_server_response ssResponse;
            ssResponse.set_body(body);
            ssResponse.write_response(clientSocket);
        } catch(...) {
            serverException = std::current_exception();
        }
    });

    std::this_thread::sleep_for(std::chrono::seconds(2));

    r_socket socket;
    socket.connect("127.0.0.1", port);

    string message = "Hello, Webby!";

    r_client_request request("127.0.0.1", port);
    request.set_method(METHOD_POST);
    request.set_body(message);

    request.write_request(socket);

    r_client_response response;
    response.read_response(socket);

    auto responseBody = response.get_body_as_string();

    RTF_ASSERT(responseBody == "Hello, Webby!");

    th.join();

    if(serverException)
        std::rethrow_exception(serverException);
}

void test_r_http::test_client_response_multi_part()
{
    int port = RTF_NEXT_PORT();
    std::exception_ptr serverException;
    std::exception_ptr clientException;

    auto th = thread([&](){
        try {
            r_socket socket;
            socket.bind(port);
            socket.listen();

            auto clientSocket = socket.accept();

            r_server_request ssRequest;
            ssRequest.read_request(clientSocket);

            r_server_response ssResponse;
            ssResponse.set_content_type("multipart/x-mixed-replace; boundary=\"foo\"");

            ssResponse.write_response(clientSocket);

            for(uint8_t i = 0; i < 10; ++i)
            {
                map<string,string> headers;
                headers.insert(make_pair("Content-Type", "image/jpeg"));
                ssResponse.write_part(clientSocket, "foo", headers, &i, 1);
            }

            ssResponse.write_part_finalizer( clientSocket, "foo");
        } catch(...) {
            serverException = std::current_exception();
        }
    });

    std::this_thread::sleep_for(std::chrono::seconds(2));

    try {
        r_socket socket;
        socket.connect("127.0.0.1", port);

        string message = "Hello, Webby!";

        r_client_request request("127.0.0.1", port);
        request.set_method(METHOD_POST);
        request.set_body(message);

        request.write_request(socket);

        uint8_t sum = 0;

        r_client_response response;
        response.register_part_callback([&](const std::vector<uint8_t>& chunk, const std::map<std::string, string>&, const r_client_response&){
            sum += chunk[0];
        });

        response.read_response(socket);

        RTF_ASSERT(sum == 45);
    } catch(...) {
        clientException = std::current_exception();
    }

    th.join();

    if(serverException)
        std::rethrow_exception(serverException);
    if(clientException)
        std::rethrow_exception(clientException);
}

void test_r_http::test_client_request_chunked_single()
{
    // Tests r_client_request chunked sending AND r_server_request chunked receiving
    int port = RTF_NEXT_PORT();
    std::exception_ptr serverException;

    auto th = thread([&](){
        try {
            r_socket socket;
            socket.bind(port);
            socket.listen();

            auto clientSocket = socket.accept();

            // Use r_server_request to parse the chunked request
            r_server_request ssRequest;
            ssRequest.read_request(clientSocket);

            // Verify the request was parsed correctly
            RTF_ASSERT(ssRequest.get_method() == METHOD_POST);
            RTF_ASSERT(ssRequest.get_uri().get_full_raw_uri() == "/chunked-test");
            RTF_ASSERT(ssRequest.get_body_as_string() == "Hello, Chunked!");

            // Send response
            r_server_response ssResponse;
            ssResponse.set_body("OK");
            ssResponse.write_response(clientSocket);
        } catch(...) {
            serverException = std::current_exception();
        }
    });

    std::this_thread::sleep_for(std::chrono::seconds(2));

    r_socket socket;
    socket.connect("127.0.0.1", port);

    r_client_request request("127.0.0.1", port);
    request.set_method(METHOD_POST);
    request.set_uri("/chunked-test");
    request.set_content_type("text/plain");

    string message = "Hello, Chunked!";
    request.write_chunk(socket, message.length(), message.c_str());
    request.write_chunk_finalizer(socket);

    r_client_response response;
    response.read_response(socket);

    RTF_ASSERT(response.get_body_as_string() == "OK");

    th.join();

    if(serverException)
        std::rethrow_exception(serverException);
}

void test_r_http::test_client_request_chunked_multiple()
{
    // Tests r_client_request sending multiple chunks AND r_server_request receiving with callback
    int port = RTF_NEXT_PORT();
    std::exception_ptr serverException;

    auto th = thread([&](){
        try {
            r_socket socket;
            socket.bind(port);
            socket.listen();

            auto clientSocket = socket.accept();

            // Use r_server_request with callback to verify each chunk arrives correctly
            r_server_request ssRequest;

            int chunkCount = 0;
            char expectedChar = 'A';
            ssRequest.register_chunk_callback([&](const vector<uint8_t>& chunk, const r_server_request&){
                RTF_ASSERT(chunk.size() == 1);
                RTF_ASSERT(chunk[0] == expectedChar);
                expectedChar++;
                chunkCount++;
            });

            ssRequest.read_request(clientSocket);

            // Verify all 10 chunks were received
            RTF_ASSERT(chunkCount == 10);
            RTF_ASSERT(ssRequest.get_method() == METHOD_PUT);

            // Send response
            r_server_response ssResponse;
            ssResponse.set_body("OK");
            ssResponse.write_response(clientSocket);
        } catch(...) {
            serverException = std::current_exception();
        }
    });

    std::this_thread::sleep_for(std::chrono::seconds(2));

    r_socket socket;
    socket.connect("127.0.0.1", port);

    r_client_request request("127.0.0.1", port);
    request.set_method(METHOD_PUT);
    request.set_uri("/multi-chunk");
    request.set_content_type("application/octet-stream");

    // Send 10 single-byte chunks
    for(char c = 'A'; c <= 'J'; ++c)
    {
        request.write_chunk(socket, 1, &c);
    }
    request.write_chunk_finalizer(socket);

    r_client_response response;
    response.read_response(socket);

    RTF_ASSERT(response.get_body_as_string() == "OK");

    th.join();

    if(serverException)
        std::rethrow_exception(serverException);
}

void test_r_http::test_server_request_chunked_accumulate()
{
    // Test that r_server_request properly accumulates chunked body when no callback is registered
    int port = RTF_NEXT_PORT();
    std::exception_ptr serverException;

    auto th = thread([&](){
        try {
            r_socket socket;
            socket.bind(port);
            socket.listen();

            auto clientSocket = socket.accept();

            // Use r_server_request to read the chunked request (no callback = accumulate)
            r_server_request ssRequest;
            ssRequest.read_request(clientSocket);

            // Verify the accumulated body
            RTF_ASSERT(ssRequest.get_method() == METHOD_POST);
            RTF_ASSERT(ssRequest.get_body_as_string() == "Hello, Chunked!");

            // Send response
            r_server_response ssResponse;
            ssResponse.set_body("OK");
            ssResponse.write_response(clientSocket);
        } catch(...) {
            serverException = std::current_exception();
        }
    });

    std::this_thread::sleep_for(std::chrono::seconds(2));

    r_socket socket;
    socket.connect("127.0.0.1", port);

    r_client_request request("127.0.0.1", port);
    request.set_method(METHOD_POST);
    request.set_uri("/chunked-test");
    request.set_content_type("text/plain");

    string message = "Hello, Chunked!";
    request.write_chunk(socket, message.length(), message.c_str());
    request.write_chunk_finalizer(socket);

    r_client_response response;
    response.read_response(socket);

    RTF_ASSERT(response.get_body_as_string() == "OK");

    th.join();

    if(serverException)
        std::rethrow_exception(serverException);
}

void test_r_http::test_server_request_chunked_callback()
{
    // Test that r_server_request properly calls callback for each chunk
    int port = RTF_NEXT_PORT();
    std::exception_ptr serverException;

    auto th = thread([&](){
        try {
            r_socket socket;
            socket.bind(port);
            socket.listen();

            auto clientSocket = socket.accept();

            // Use r_server_request with a callback
            r_server_request ssRequest;

            uint16_t sum = 0;
            ssRequest.register_chunk_callback([&](const vector<uint8_t>& chunk, const r_server_request&){
                // Each chunk is a single byte 'A' through 'J'
                sum += chunk[0];
            });

            ssRequest.read_request(clientSocket);

            // Verify callback was called correctly
            // 'A'=65, 'B'=66, ..., 'J'=74
            // Sum = 65+66+67+68+69+70+71+72+73+74 = 695
            RTF_ASSERT(sum == 695);

            // Verify body is empty (callback mode doesn't accumulate)
            RTF_ASSERT(ssRequest.get_body_size() == 0);

            // Send response
            r_server_response ssResponse;
            ssResponse.set_body("OK");
            ssResponse.write_response(clientSocket);
        } catch(...) {
            serverException = std::current_exception();
        }
    });

    std::this_thread::sleep_for(std::chrono::seconds(2));

    r_socket socket;
    socket.connect("127.0.0.1", port);

    r_client_request request("127.0.0.1", port);
    request.set_method(METHOD_PUT);
    request.set_uri("/chunked-callback");
    request.set_content_type("application/octet-stream");

    // Send 10 single-byte chunks
    for(char c = 'A'; c <= 'J'; ++c)
    {
        request.write_chunk(socket, 1, &c);
    }
    request.write_chunk_finalizer(socket);

    r_client_response response;
    response.read_response(socket);

    RTF_ASSERT(response.get_body_as_string() == "OK");

    th.join();

    if(serverException)
        std::rethrow_exception(serverException);
}

static bool _wait_for(std::function<bool()> pred, int millis = 3000)
{
    auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(millis);
    while(!pred())
    {
        if(std::chrono::steady_clock::now() > until)
            return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return true;
}

// A one-worker server whose /block route waits until released, and whose
// /count route counts the requests it runs.
struct blocking_server
{
    std::mutex m;
    std::condition_variable cv;
    bool release {false};
    std::atomic<int> blocked {0}, counted {0};
    r_web_server<r_socket> ws;

    blocking_server(int port, size_t max_pending, size_t workers = 1, std::function<void(r_web_server<r_socket>&)> setup = {}) :
        ws(port, "127.0.0.1", workers, max_pending)
    {
        if(setup)
            setup(ws);
        ws.add_route(METHOD_GET, "/block", [this](const r_web_server<r_socket>&, r_socket&, const r_server_request&){
            ++blocked;
            std::unique_lock<std::mutex> g(m);
            cv.wait(g, [this](){ return release; });
            return r_server_response();
        });
        ws.add_route(METHOD_GET, "/count", [this](const r_web_server<r_socket>&, r_socket&, const r_server_request&){
            ++counted;
            return r_server_response();
        });
        ws.start();
    }
    ~blocking_server()
    {
        unblock();
        ws.stop();
    }
    void unblock()
    {
        {
            std::lock_guard<std::mutex> g(m);
            release = true;
        }
        cv.notify_all();
    }
};

static void _send_get(r_socket& sok, int port, const std::string& path)
{
    sok.connect("127.0.0.1", port);
    r_client_request request("127.0.0.1", port);
    request.set_uri(path);
    request.write_request(sok);
}

// A request that waited in the queue while its client gave up is not run:
// nobody would read the response.
void test_r_http::test_web_server_skips_abandoned_request()
{
    int port = RTF_NEXT_PORT();
    blocking_server server(port, 4);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    r_socket a;
    _send_get(a, port, "/block");
    RTF_ASSERT(_wait_for([&](){ return server.blocked == 1; }));

    // Queued behind /block, then abandoned.
    {
        r_socket gone;
        _send_get(gone, port, "/count");
        gone.close();
    }

    // Queued behind /block, and still waiting for its answer.
    r_socket waiting;
    _send_get(waiting, port, "/count");

    server.unblock();

    r_client_response response;
    response.read_response(waiting);
    RTF_ASSERT(response.get_status() == 200);
    RTF_ASSERT(server.counted == 1);
}

// The request check runs before any route, on every method; what it throws is the answer, and the route never
// runs. A request it lets through is routed as before.
void test_r_http::test_web_server_request_check()
{
    int port = RTF_NEXT_PORT();
    std::atomic<int> routed{0}, checked{0};
    r_web_server<r_socket> server(port, "127.0.0.1");
    auto route = [&](const r_web_server<r_socket>&, r_socket&, const r_server_request&) {
        ++routed;
        r_server_response response;
        response.set_content_type("text/plain");
        response.set_body("ok");
        return response;
    };
    server.add_route(METHOD_GET, "/thing", route);
    server.add_route(METHOD_POST, "/thing", route);
    server.set_request_check([&](r_socket&, const r_server_request& request) {
        ++checked;
        auto marker = request.get_header("x-refuse");
        if(!marker.is_null())
            R_STHROW(r_http_403_exception, ("refused by the check"));
    });
    server.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    auto status_of = [&](int method, const char* path, bool refuse) {
        r_socket sok;
        sok.connect("127.0.0.1", port);
        r_client_request request("127.0.0.1", port);
        request.set_method(method);
        request.set_uri(path);
        if(refuse)
            request.add_header("X-Refuse", "1");
        if(method == METHOD_POST)
        {
            request.set_content_type("text/plain");
            request.set_body("x");
        }
        request.write_request(sok);
        r_client_response response;
        response.read_response(sok);
        return response.get_status();
    };

    RTF_ASSERT(status_of(METHOD_GET, "/thing", false) == 200);
    RTF_ASSERT(routed == 1 && checked == 1);

    RTF_ASSERT(status_of(METHOD_GET, "/thing", true) == 403);
    RTF_ASSERT(status_of(METHOD_POST, "/thing", true) == 403);
    RTF_ASSERT(routed == 1 && checked == 3);

    // Before the route is looked up: a path with no route is refused by the check, not answered 404.
    RTF_ASSERT(status_of(METHOD_GET, "/nothing-here", true) == 403);
    RTF_ASSERT(status_of(METHOD_GET, "/nothing-here", false) == 404);

    RTF_ASSERT(status_of(METHOD_POST, "/thing", false) == 200);
    RTF_ASSERT(routed == 2);

    server.stop();
}

// With the worker busy and the queue full, a new connection is answered with
// 503 and Retry-After instead of waiting.
void test_r_http::test_web_server_busy_503()
{
    int port = RTF_NEXT_PORT();
    blocking_server server(port, 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    r_socket a;
    _send_get(a, port, "/block");
    RTF_ASSERT(_wait_for([&](){ return server.blocked == 1; }));

    r_socket queued;
    _send_get(queued, port, "/count");
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    // Refused with nothing sent yet...
    r_socket refused;
    refused.connect("127.0.0.1", port);
    r_client_response busy;
    busy.read_response(refused);
    RTF_ASSERT(busy.get_status() == 503);
    RTF_ASSERT(busy.get_header("Retry-After") == "1");

    // ...and after sending a request (the usual case): the server reads it
    // before answering, so the client gets the 503 rather than a reset.
    r_socket refused2;
    _send_get(refused2, port, "/count");
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    r_client_response busy2;
    busy2.read_response(refused2);
    RTF_ASSERT(busy2.get_status() == 503);
    // The server closed in order (FIN, read returns 0), not with a reset.
    char c;
    uint64_t wait_ms = 2000;
    RTF_ASSERT(refused2.wait_till_recv_wont_block(wait_ms));
    RTF_ASSERT(refused2.recv(&c, 1) == 0);

    server.unblock();

    r_client_response ok;
    ok.read_response(queued);
    RTF_ASSERT(ok.get_status() == 200);
    RTF_ASSERT(server.counted == 1);
}

// Started and stopped (or destroyed) straight away, over and over, including
// before the accept loop is listening: no hang, no std::terminate.
void test_r_http::test_web_server_immediate_start_stop()
{
    int port = RTF_NEXT_PORT();
    for(int i = 0; i < 20; ++i)
    {
        r_web_server<r_socket> ws(port, "127.0.0.1");
        ws.start();
        if(i % 2)
            ws.stop();
    }
    {
        r_web_server<r_socket> never_started(port, "127.0.0.1");
    }

    // And it still serves afterwards.
    r_web_server<r_socket> ws(port, "127.0.0.1");
    std::atomic<int> counted {0};
    ws.add_route(METHOD_GET, "/count", [&](const r_web_server<r_socket>&, r_socket&, const r_server_request&){
        ++counted;
        return r_server_response();
    });
    ws.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    r_socket sok;
    _send_get(sok, port, "/count");
    r_client_response response;
    response.read_response(sok);
    RTF_ASSERT(response.get_status() == 200);
    RTF_ASSERT(counted == 1);
}

// The port is already taken, so the server never comes up. Destroying it must
// still join its thread: a joinable std::thread member aborted revere on quit.
void test_r_http::test_web_server_port_taken()
{
    int port = RTF_NEXT_PORT();
    r_socket holder;
    holder.bind(port, "127.0.0.1");
    holder.listen();

    {
        r_web_server<r_socket> ws(port, "127.0.0.1");
        ws.start();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    {
        r_web_server<r_socket> ws(port, "127.0.0.1");
        ws.start();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        ws.stop();
        ws.stop();
    }
}

// Destroyed while a handler is still working: the destructor waits for it
// (so the handler never outlives the server's state) and doesn't throw.
void test_r_http::test_web_server_destroyed_with_request_in_flight()
{
    int port = RTF_NEXT_PORT();
    std::atomic<int> entered {0}, finished {0};
    r_socket a, b;
    {
        r_web_server<r_socket> ws(port, "127.0.0.1", 1, 4);
        ws.add_route(METHOD_GET, "/slow", [&](const r_web_server<r_socket>&, r_socket&, const r_server_request&){
            ++entered;
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            ++finished;
            return r_server_response();
        });
        ws.start();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));

        _send_get(a, port, "/slow");                 // running
        RTF_ASSERT(_wait_for([&](){ return entered == 1; }));
        _send_get(b, port, "/slow");                 // queued behind it
        std::this_thread::sleep_for(std::chrono::milliseconds(50));

        // stop() returns only once the running handler is done (r_ws relies on
        // this to tear down state its handlers use); the queued one is dropped.
        ws.stop();
        RTF_ASSERT(finished == 1);
    }
    RTF_ASSERT(finished == 1);
    RTF_ASSERT(entered == 1);
}

// The busy answer reads what a refused client has sent, on the accept thread,
// for at most 50 ms. A client trickling a byte every half millisecond mustn't
// stretch that: the next refused client still gets its 503 straight away.
void test_r_http::test_web_server_busy_503_trickling_client()
{
    int port = RTF_NEXT_PORT();
    blocking_server server(port, 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    r_socket a;
    _send_get(a, port, "/block");
    RTF_ASSERT(_wait_for([&](){ return server.blocked == 1; }));
    r_socket queued;
    _send_get(queued, port, "/count");
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    // Refused, and sends one byte every 0.5 ms for 3 s.
    std::atomic<bool> trickling {true};
    std::thread slow([&](){
        r_socket s;
        s.connect("127.0.0.1", port);
#ifndef IS_WINDOWS
        int one = 1;
        setsockopt(s.get_sok_id(), IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
#endif
        auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        char b = 'x';
        while(trickling && std::chrono::steady_clock::now() < until)
        {
            if(s.send(&b, 1) <= 0)
                break;
            std::this_thread::sleep_for(std::chrono::microseconds(500));
        }
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(30));

    // A normal client refused right after it.
    auto t0 = std::chrono::steady_clock::now();
    r_socket refused;
    _send_get(refused, port, "/count");
    r_client_response busy;
    busy.read_response(refused);
    auto took = std::chrono::steady_clock::now() - t0;
    trickling = false;
    slow.join();

    RTF_ASSERT(busy.get_status() == 503);
    RTF_ASSERT(took < std::chrono::milliseconds(500));
}


// ---------------------------------------------------------------------------
// HTTPS: r_web_server over r_ssl_server_socket (what r_ws's TLS listener is)
// ---------------------------------------------------------------------------

static std::shared_ptr<r_utils::r_ssl_server_config> _test_tls_config()
{
    auto pems = r_utils::r_ssl_server_config::generate_self_signed("r_http_ut");
    return std::make_shared<r_utils::r_ssl_server_config>(pems.first, pems.second);
}

static bool _tls_until(std::function<bool()> pred, int millis = 3000)
{
    auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(millis);
    while(!pred())
    {
        if(std::chrono::steady_clock::now() > until)
            return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return true;
}

// peer_closed() on a TLS connection: open while the client is quiet or has
// sent data (which stays for recv()), closed once the client closes. A TLS
// client's close sends a close_notify alert before its FIN, which a check of
// the raw socket alone reads as data still to come.
void test_r_http::test_tls_peer_closed()
{
    int port = RTF_NEXT_PORT();
    auto cfg = _test_tls_config();

    r_utils::r_ssl_server_socket server(cfg);
    server.bind(port, "127.0.0.1");
    server.listen();

    std::mutex lock;
    std::condition_variable cv;
    int step = 0;
    auto wait_step = [&](int s){
        std::unique_lock<std::mutex> g(lock);
        cv.wait_for(g, std::chrono::seconds(10), [&](){ return step >= s; });
    };
    auto set_step = [&](int s){
        { std::lock_guard<std::mutex> g(lock); step = s; }
        cv.notify_all();
    };

    std::exception_ptr clientException;
    std::thread client([&](){
        try
        {
            r_utils::r_ssl_socket sok(false);
            sok.connect("127.0.0.1", port);
            sok.send("ping", 4);
            wait_step(1);
            sok.send("more", 4);
            wait_step(2);
            sok.close();
        }
        catch(...) { clientException = std::current_exception(); }
    });

    // Whatever happens below, the client is let go and joined.
    struct joiner
    {
        std::thread& t;
        std::function<void()> release;
        ~joiner() { release(); if(t.joinable()) t.join(); }
    } join_client{client, [&](){ set_step(2); }};

    auto conn = server.accept();
    char buf[8] = {};
    RTF_ASSERT(conn.recv(buf, 4) == 4);   // completes the handshake
    RTF_ASSERT(std::string(buf, 4) == "ping");

    // Connected and quiet: open.
    RTF_ASSERT(!conn.peer_closed());

    // Data waiting: open, and the data is still there for recv().
    set_step(1);
    RTF_ASSERT(_tls_until([&](){ uint64_t ms = 0; return conn.wait_till_recv_wont_block(ms); }));
    RTF_ASSERT(!conn.peer_closed());
    RTF_ASSERT(!conn.peer_closed());
    RTF_ASSERT(conn.recv(buf, 4) == 4);
    RTF_ASSERT(std::string(buf, 4) == "more");

    // The client closes (close_notify, then FIN): closed. Joined before the
    // check, so a failure is reported rather than ending the run.
    set_step(2);
    const bool closed = _tls_until([&](){ return conn.peer_closed(); });
    client.join();
    if(clientException)
        std::rethrow_exception(clientException);
    RTF_ASSERT(closed);
}

// How long one peer_closed() call takes, in milliseconds; it's called per
// frame in long handlers and before every request, so it must never wait on
// the client.
static long long _peer_closed_ms(const r_utils::r_ssl_server_socket& conn, bool& closed)
{
    auto t0 = std::chrono::steady_clock::now();
    closed = conn.peer_closed();
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
}

// Bytes straight onto a TCP socket, beneath any TLS on it.
static long _raw_send(sock_t s, const void* buf, size_t len)
{
#ifdef IS_WINDOWS
    return ::send((SOCKET)s, (const char*)buf, (int)len, 0);
#else
    return (long)::send((int)s, buf, len, 0);
#endif
}

// A client that has sent only part of a TLS record (here, a record's 5-byte
// header): peer_closed() says open at once, without waiting for the rest; the
// rest arriving as garbage (it can't be decrypted) then reads as closed.
void test_r_http::test_tls_peer_closed_partial_record()
{
    int port = RTF_NEXT_PORT();
    auto cfg = _test_tls_config();

    r_utils::r_ssl_server_socket server(cfg);
    server.bind(port, "127.0.0.1");
    server.listen();

    r_utils::r_ssl_socket client(false);
    std::thread connector([&](){ client.connect("127.0.0.1", port); client.send("ping", 4); });
    auto conn = server.accept();
    char buf[8] = {};
    RTF_ASSERT(conn.recv(buf, 4) == 4);   // completes the handshake
    connector.join();

    // An application-data record's header, saying 32 bytes follow, straight
    // onto the TCP connection beneath the client's TLS.
    const unsigned char header[5] = {0x17, 0x03, 0x03, 0x00, 0x20};
    RTF_ASSERT(_raw_send(client.get_sok_id(), header, sizeof(header)) == (long)sizeof(header));
    RTF_ASSERT(_tls_until([&](){ uint64_t ms = 0; return conn.wait_till_recv_wont_block(ms); }));
    bool closed = true;
    RTF_ASSERT(_peer_closed_ms(conn, closed) < 500);
    RTF_ASSERT(!closed);
    RTF_ASSERT(_peer_closed_ms(conn, closed) < 500);
    RTF_ASSERT(!closed);

    // The rest of the record, which can't be decrypted: a broken connection.
    unsigned char junk[32];
    memset(junk, 0xab, sizeof(junk));
    RTF_ASSERT(_raw_send(client.get_sok_id(), junk, sizeof(junk)) == (long)sizeof(junk));
    RTF_ASSERT(_tls_until([&](){ return conn.peer_closed(); }));
}

// Before the handshake, peer_closed() is the raw socket's check, as it always
// was: a client that has sent something other than TLS (a plaintext probe) is
// still there, and nothing tries to read it as a handshake; a quiet client
// that hangs up reads closed.
void test_r_http::test_tls_peer_closed_before_handshake()
{
    int port = RTF_NEXT_PORT();
    auto cfg = _test_tls_config();

    r_utils::r_ssl_server_socket server(cfg);
    server.bind(port, "127.0.0.1");
    server.listen();

    r_utils::r_socket client;
    client.connect("127.0.0.1", port);
    auto conn = server.accept();
    RTF_ASSERT(!conn.handshake_done());

    bool closed = true;
    RTF_ASSERT(_peer_closed_ms(conn, closed) < 500);
    RTF_ASSERT(!closed);

    const char probe[] = "GET / HTTP/1.1\r\n\r\n";
    client.send(probe, sizeof(probe) - 1);
    // (Not wait_till_recv_wont_block(): before the handshake, it runs it.)
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    RTF_ASSERT(_peer_closed_ms(conn, closed) < 500);
    RTF_ASSERT(!closed);
    RTF_ASSERT(!conn.handshake_done());

    r_utils::r_socket quiet;
    quiet.connect("127.0.0.1", port);
    auto conn2 = server.accept();
    RTF_ASSERT(_peer_closed_ms(conn2, closed) < 500);
    RTF_ASSERT(!closed);
    quiet.close();
    RTF_ASSERT(_tls_until([&](){ return conn2.peer_closed(); }));
    RTF_ASSERT(!conn2.handshake_done());
}

// A file sent over HTTPS with write_file(), and `client` at the other end of the connection.
struct file_sent
{
    bool whole {false};
    long long millis {0};
};
static file_sent _send_a_file(const std::filesystem::path& path, uint64_t stalled_millis, const std::function<void(r_utils::r_ssl_socket&)>& client)
{
    const int port = RTF_NEXT_PORT();
    r_utils::r_ssl_server_socket server(_test_tls_config());
    server.bind(port, "127.0.0.1");
    server.listen();

    file_sent result;
    std::exception_ptr failure;
    std::thread th([&](){
        try
        {
            auto conn = server.accept();
            r_server_response response;
            response.set_content_type("video/mp4");
            const auto began = std::chrono::steady_clock::now();
            result.whole = response.write_file(conn, path.string(), stalled_millis);
            result.millis = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count();
            RTF_ASSERT(response.written());
            conn.close();
        }
        catch(...) { failure = std::current_exception(); }
    });
    try
    {
        r_utils::r_ssl_socket sok(false);
        sok.connect("127.0.0.1", port);
        client(sok);
        sok.close();
    }
    catch(...) { failure = std::current_exception(); }
    th.join();
    if(failure)
        std::rethrow_exception(failure);
    return result;
}

static std::filesystem::path _file_to_send(const char* name)
{
    return std::filesystem::temp_directory_path() / (std::string("r_http_ut_") + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "_" + name);
}

// What the client takes until the connection ends, a record at a time.
static std::string _take_all(r_utils::r_ssl_socket& sok, std::chrono::milliseconds between)
{
    std::string got;
    std::vector<char> buf(16384);
    while(true)
    {
        const int n = sok.recv(buf.data(), buf.size());
        if(n <= 0)
            return got;
        got.append(buf.data(), (size_t)n);
        std::this_thread::sleep_for(between);
    }
}

// A slow network. The time limit is for as long as nothing gets through, not for the whole file: this one takes longer
// than the limit, and still arrives complete.
void test_r_http::test_a_file_is_sent_however_long_it_takes()
{
    std::string body(32 * 1024 * 1024, 0);
    for(size_t i = 0; i < body.size(); ++i)
        body[i] = (char)((i * 7 + (i >> 14)) & 0xff);
    const auto path = _file_to_send("slow.mp4");
    std::ofstream(path, std::ios::binary) << body;

    std::string got;
    const auto sent = _send_a_file(path, 500, [&](r_utils::r_ssl_socket& sok){ got = _take_all(sok, std::chrono::milliseconds(1)); });
    std::filesystem::remove(path);

    RTF_ASSERT(sent.whole);
    RTF_ASSERT(sent.millis > 1000);
    const auto body_at = got.find("\r\n\r\n");
    RTF_ASSERT(body_at != std::string::npos);
    RTF_ASSERT(got.substr(0, body_at).find("Content-Length: " + std::to_string(body.size())) != std::string::npos);
    RTF_ASSERT(got.compare(body_at + 4, std::string::npos, body) == 0);
}

// A client that takes nothing more, and one that goes away: not all of it was sent, and that's found out in time.
void test_r_http::test_a_file_nobody_takes()
{
    const auto path = _file_to_send("stalled.mp4");
    std::ofstream(path, std::ios::binary) << std::string(32 * 1024 * 1024, 'x');

    char some[1024];
    const auto stalled = _send_a_file(path, 500, [&](r_utils::r_ssl_socket& sok){
        sok.recv(some, sizeof(some));
        std::this_thread::sleep_for(std::chrono::milliseconds(2000));
    });
    const auto gone = _send_a_file(path, 20000, [&](r_utils::r_ssl_socket& sok){ sok.recv(some, sizeof(some)); });
    std::filesystem::remove(path);

    RTF_ASSERT(!stalled.whole);
    RTF_ASSERT(stalled.millis >= 500 && stalled.millis < 2000);
    RTF_ASSERT(!gone.whole);
    RTF_ASSERT(gone.millis < 5000);
}

// Longer than a 32-bit number can say.
void test_r_http::test_a_file_over_2_gb()
{
    const auto path = _file_to_send("long.mp4");
    std::ofstream(path, std::ios::binary) << "x";
    std::filesystem::resize_file(path, 2200000000ull);

    std::string got;
    const auto sent = _send_a_file(path, 5000, [&](r_utils::r_ssl_socket& sok){
        char some[4096];
        while(got.find("\r\n\r\n") == std::string::npos)
        {
            const int n = sok.recv(some, sizeof(some));
            if(n <= 0)
                break;
            got.append(some, (size_t)n);
        }
    });
    std::filesystem::remove(path);
    RTF_ASSERT(got.find("Content-Length: 2200000000\r\n") != std::string::npos);
    RTF_ASSERT(!sent.whole);
}

// The same route table served over TLS: the request is read through
// r_socket_base (handshake completes on the first read), the handler runs on a
// worker, and the response goes back encrypted. Client is the existing
// r_ssl_socket in its no-verify mode, as vision will use.
void test_r_http::test_web_server_https()
{
    int port = RTF_NEXT_PORT();
    auto cfg = _test_tls_config();

    r_web_server<r_utils::r_ssl_server_socket> ws(port, "127.0.0.1", 2);
    ws.get_socket().set_config(cfg);
    std::atomic<int> hits {0};
    ws.add_route(METHOD_GET, "/hello", [&](const r_web_server<r_utils::r_ssl_server_socket>&, r_utils::r_ssl_server_socket& conn, const r_server_request& req){
        ++hits;
        RTF_ASSERT(conn.handshake_done());
        RTF_ASSERT(conn.get_peer_ip() == "127.0.0.1");
        r_server_response response;
        response.set_content_type("text/plain");
        auto who = req.get_header("x-who");
        response.set_body("hello " + (who.is_null() ? std::string("?") : who.value()));
        return response;
    });
    ws.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    // Sequential requests, then a burst of concurrent ones.
    for(int i = 0; i < 3; ++i)
    {
        r_utils::r_ssl_socket sok(false);
        sok.connect("127.0.0.1", port);
        r_client_request request("127.0.0.1", port);
        request.set_uri("/hello");
        request.add_header("x-who", "seq" + std::to_string(i));
        request.write_request(sok);
        r_client_response response;
        response.read_response(sok);
        RTF_ASSERT(response.is_success());
        RTF_ASSERT(response.get_body_as_string().value() == "hello seq" + std::to_string(i));
    }

    const int N = 5;
    std::atomic<int> ok {0};
    std::vector<std::thread> clients;
    for(int i = 0; i < N; ++i)
    {
        clients.emplace_back([&, i](){
            try
            {
                r_utils::r_ssl_socket sok(false);
                sok.connect("127.0.0.1", port);
                r_client_request request("127.0.0.1", port);
                request.set_uri("/hello");
                request.add_header("x-who", "par" + std::to_string(i));
                request.write_request(sok);
                r_client_response response;
                response.read_response(sok);
                if(response.is_success() && response.get_body_as_string().value() == "hello par" + std::to_string(i))
                    ++ok;
            }
            catch(...) {}
        });
    }
    for(auto& c : clients)
        c.join();

    ws.stop();
    RTF_ASSERT(ok == N);
    RTF_ASSERT(hits == 3 + N);
}

// A client that speaks plaintext HTTP to the TLS port is dropped without
// taking a worker down or wedging the server: a TLS client right after it is
// still served.
void test_r_http::test_web_server_https_survives_plaintext_probe()
{
    int port = RTF_NEXT_PORT();
    auto cfg = _test_tls_config();

    r_web_server<r_utils::r_ssl_server_socket> ws(port, "127.0.0.1", 1);   // one worker: a wedge would show
    ws.get_socket().set_config(cfg);
    ws.add_route(METHOD_GET, "/ping", [&](const r_web_server<r_utils::r_ssl_server_socket>&, r_utils::r_ssl_server_socket&, const r_server_request&){
        r_server_response response;
        response.set_body("pong");
        return response;
    });
    ws.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    {
        r_socket plain;
        plain.connect("127.0.0.1", port);
        std::string junk = "GET /ping HTTP/1.1\r\nHost: x\r\n\r\n";
        plain.send(junk.c_str(), junk.size());
        // The server fails the handshake and closes; we should see EOF (or a
        // reset), never a plaintext reply.
        uint64_t ms = 3000;
        char buf[64];
        int got = plain.wait_till_recv_wont_block(ms) ? plain.recv(buf, sizeof(buf)) : 0;
        RTF_ASSERT(got <= 0);
    }

    r_utils::r_ssl_socket sok(false);
    sok.connect("127.0.0.1", port);
    r_client_request request("127.0.0.1", port);
    request.set_uri("/ping");
    request.write_request(sok);
    r_client_response response;
    response.read_response(sok);
    RTF_ASSERT(response.is_success());
    RTF_ASSERT(response.get_body_as_string().value() == "pong");

    ws.stop();
}

// Busy over HTTPS: a refused connection is handled on the accept thread, so a
// client that never starts its TLS handshake must not hold that thread for the
// connection's 10 s I/O timeout. It's closed within the 50 ms budget (plus the
// 503's own), and the accept thread goes on to refuse the next client properly.
static void _busy_https_server_refuses(bool part_of_a_hello)
{
    int port = RTF_NEXT_PORT();
    auto cfg = _test_tls_config();

    std::mutex m;
    std::condition_variable cv;
    bool release = false;
    std::atomic<int> blocked {0};
    r_web_server<r_utils::r_ssl_server_socket> ws(port, "127.0.0.1", 1, 1);
    ws.get_socket().set_config(cfg);
    ws.add_route(METHOD_GET, "/block", [&](const r_web_server<r_utils::r_ssl_server_socket>&, r_utils::r_ssl_server_socket&, const r_server_request&){
        ++blocked;
        std::unique_lock<std::mutex> g(m);
        cv.wait(g, [&](){ return release; });
        return r_server_response();
    });
    // Released on the way out, pass or fail, so the server can stop.
    struct releaser {
        std::mutex& m; std::condition_variable& cv; bool& release;
        ~releaser() { { std::lock_guard<std::mutex> g(m); release = true; } cv.notify_all(); }
    } releaser_on_exit {m, cv, release};
    ws.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    // The one worker busy...
    r_utils::r_ssl_socket a(false);
    a.connect("127.0.0.1", port);
    r_client_request block("127.0.0.1", port);
    block.set_uri("/block");
    block.write_request(a);
    RTF_ASSERT(_wait_for([&](){ return blocked == 1; }));

    // ...and the one queue place taken.
    r_socket queued;
    queued.connect("127.0.0.1", port);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    if(part_of_a_hello)
    {
        // Refused, with part of a ClientHello: the budget covers the whole handshake.
        std::atomic<bool> done {false};
        std::thread sender([&]() {
            try
            {
                r_socket partial;
                partial.connect("127.0.0.1", port);
                const unsigned char header[5] = {22, 3, 1, 0x40, 0x00};
                partial.send(header, sizeof(header));
                const unsigned char one = 1;
                for(int n = 0; n < 300 && !done; ++n)
                {
                    if(partial.send(&one, 1) <= 0)
                        break;
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                }
            }
            catch(...) {}
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        const auto start = std::chrono::steady_clock::now();
        std::string outcome;
        try
        {
            r_utils::r_ssl_socket next(false);
            next.set_io_timeout(10000);
            next.connect("127.0.0.1", port);
            r_client_request request("127.0.0.1", port);
            request.set_uri("/block");
            request.write_request(next);
            r_client_response busy;
            busy.read_response(next);
            outcome = std::to_string(busy.get_status());
        }
        catch(const std::exception& e) { outcome = e.what(); }
        const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        done = true;
        sender.join();
        queued.close();
        RTF_ASSERT_EQUAL(outcome, std::string("503"));
        RTF_ASSERT(took < 2000);
        return;
    }

    // Refused, and silent: no ClientHello, ever.
    auto start = std::chrono::steady_clock::now();
    r_socket silent;
    silent.connect("127.0.0.1", port);
    char c;
    uint64_t wait_ms = 5000;
    bool closed = silent.wait_till_recv_wont_block(wait_ms) && silent.recv(&c, 1) <= 0;
    auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    RTF_ASSERT(closed);
    RTF_ASSERT(took < 2000);

    // The accept thread is free: a real HTTPS client right after gets its 503.
    r_utils::r_ssl_socket next(false);
    next.connect("127.0.0.1", port);
    r_client_request request("127.0.0.1", port);
    request.set_uri("/block");
    request.write_request(next);
    r_client_response busy;
    busy.read_response(next);
    RTF_ASSERT(busy.get_status() == 503);
    RTF_ASSERT(busy.get_header("Retry-After") == "1");

    queued.close();
}

void test_r_http::test_web_server_https_busy_silent_client()
{
    _busy_https_server_refuses(false);
}

void test_r_http::test_web_server_https_busy_part_of_a_hello()
{
    _busy_https_server_refuses(true);
}

namespace
{

// What r_server_request made of one request, sent as raw bytes, read with a body limit.
struct raw_read
{
    std::string outcome;  // "ok", "413", "400" or "other"
    std::string body;
    size_t body_capacity {0};
    size_t chunks {0};
    int method {-1};
    std::string uri;
};

raw_read _read_raw(const std::string& raw, size_t max_body, bool with_chunk_callback = false, bool close_after_send = false)
{
    int port = RTF_NEXT_PORT();
    raw_read result;
    std::atomic<bool> listening {false};
    auto th = std::thread([&]() {
        try
        {
            r_socket listener;
            listener.bind(port, "127.0.0.1");
            listener.listen();
            listening = true;
            auto conn = listener.accept();
            r_server_request request;
            request.set_max_body_size(max_body);
            if(with_chunk_callback)
                request.register_chunk_callback([&](const std::vector<uint8_t>&, const r_server_request&) { ++result.chunks; });
            try
            {
                request.read_request(conn, 5000);
                result.outcome = "ok";
                result.body = request.get_body_as_string();
                result.method = request.get_method();
                result.uri = request.get_uri().get_full_raw_uri();
            }
            catch(r_http_413_exception&) { result.outcome = "413"; }
            catch(r_http_400_exception&) { result.outcome = "400"; }
            catch(...) { result.outcome = "other"; }
            result.body_capacity = request.get_body_size();
        }
        catch(...)
        {
            result.outcome = "server";
        }
    });
    RTF_ASSERT(_wait_for([&]() { return listening.load(); }));
    r_socket client;
    client.connect("127.0.0.1", port);
    r_networking::r_send(client, raw.data(), raw.size());
    if(close_after_send)
        client.close();
    th.join();
    return result;
}

std::string _post(const std::string& content_length, const std::string& body)
{
    return "POST /in HTTP/1.1\r\nHost: x\r\nContent-Type: text/plain\r\nContent-Length: " + content_length + "\r\n\r\n" + body;
}

std::string _chunked(const std::vector<std::string>& sizes_and_data)
{
    std::string raw = "POST /in HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\n";
    for(const auto& part : sizes_and_data)
        raw += part;
    return raw;
}

}

// A body over the server's limit is refused before it's read or any room made for it: by its declared
// Content-Length, whatever is actually sent. At the limit it's read whole, across many reads for a large one. A
// Content-Length that isn't a number is a bad request.
void test_r_http::test_server_request_max_body()
{
    auto over = _read_raw(_post("17", std::string(17, 'x')), 16);
    RTF_ASSERT(over.outcome == "413");
    RTF_ASSERT(over.body_capacity == 0);

    auto at = _read_raw(_post("16", "0123456789abcdef"), 16);
    RTF_ASSERT(at.outcome == "ok");
    RTF_ASSERT(at.body == "0123456789abcdef");

    // Declared far past the limit, with nothing sent after it: refused at once, not waited for.
    auto t0 = std::chrono::steady_clock::now();
    auto huge = _read_raw(_post("18446744073709551615", ""), r_server_request::DEFAULT_MAX_BODY_SIZE);
    RTF_ASSERT(huge.outcome == "413");
    RTF_ASSERT(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(3));
    auto just_over = _read_raw(_post(std::to_string(r_server_request::DEFAULT_MAX_BODY_SIZE + 1), "x"), r_server_request::DEFAULT_MAX_BODY_SIZE);
    RTF_ASSERT(just_over.outcome == "413");

    for(const char* bad : {"18446744073709551616", "12abc", "-1", "0x10", "", " "})
    {
        auto r = _read_raw(_post(bad, "x"), 16);
        RTF_ASSERT(r.outcome == "400");
    }

    // A client that sends less than it declared and goes: what came is the body, and the read ends at once.
    auto t1 = std::chrono::steady_clock::now();
    auto short_body = _read_raw(_post("16", "hello"), 16, false, true);
    RTF_ASSERT(short_body.outcome == "ok");
    RTF_ASSERT(short_body.body == "hello");
    RTF_ASSERT(std::chrono::steady_clock::now() - t1 < std::chrono::seconds(3));

    // A large body under the limit comes through whole.
    std::string big(300000, ' ');
    for(size_t i = 0; i < big.size(); ++i)
        big[i] = (char)('a' + (i % 26));
    auto large = _read_raw(_post(std::to_string(big.size()), big), r_server_request::DEFAULT_MAX_BODY_SIZE);
    RTF_ASSERT(large.outcome == "ok");
    RTF_ASSERT(large.body == big);

    // The default, and a copy keeps a request's limit.
    r_server_request request;
    RTF_ASSERT(request.get_max_body_size() == r_server_request::DEFAULT_MAX_BODY_SIZE);
    request.set_max_body_size(4096);
    r_server_request copy(request);
    RTF_ASSERT(copy.get_max_body_size() == 4096);
    r_server_request assigned;
    assigned = request;
    RTF_ASSERT(assigned.get_max_body_size() == 4096);
}

// A request's method and address come from its request line and nowhere else: a header named after one of them is
// refused, in any letter case, rather than taken in the request line's place.
void test_r_http::test_server_request_line_is_not_a_header()
{
    auto plain = _read_raw("GET /thing?a=1 HTTP/1.1\r\nHost: x\r\nX-Method: DELETE\r\nUri-Hint: /other\r\n\r\n", 16);
    RTF_ASSERT(plain.outcome == "ok");
    RTF_ASSERT(plain.method == METHOD_GET);
    RTF_ASSERT(plain.uri == "/thing?a=1");

    for(const char* header : {"method: DELETE", "Method: DELETE", "METHOD:POST", "uri: /other", "Uri: /other", "URI:/other",
                              "http_version: HTTP/0.9", "Http_Version: HTTP/1.0"})
    {
        auto r = _read_raw(std::string("GET /thing HTTP/1.1\r\nHost: x\r\n") + header + "\r\n\r\n", 16);
        RTF_ASSERT(r.outcome == "400");
    }

    // Before the other headers, after them, and on a request with a body.
    RTF_ASSERT(_read_raw("GET /thing HTTP/1.1\r\nuri: /other\r\nHost: x\r\n\r\n", 16).outcome == "400");
    RTF_ASSERT(_read_raw("POST /in HTTP/1.1\r\nHost: x\r\nContent-Length: 1\r\nmethod: GET\r\n\r\nx", 16).outcome == "400");
}

// Chunks are held to the same limit, together: the chunk that would take the body past it is refused before it's
// read, with or without a chunk callback. A chunk size that isn't a hex number is a bad request.
void test_r_http::test_server_request_chunked_max_body()
{
    auto parts = std::vector<std::string>{"a\r\n0123456789\r\n", "7\r\n0123456\r\n", "0\r\n\r\n"};
    RTF_ASSERT(_read_raw(_chunked(parts), 16).outcome == "413");
    auto fits = _read_raw(_chunked(parts), 17);
    RTF_ASSERT(fits.outcome == "ok");
    RTF_ASSERT(fits.body == "01234567890123456");

    auto streamed = _read_raw(_chunked(parts), 16, true);
    RTF_ASSERT(streamed.outcome == "413");
    RTF_ASSERT(streamed.chunks == 1);
    auto streamed_fits = _read_raw(_chunked(parts), 17, true);
    RTF_ASSERT(streamed_fits.outcome == "ok");
    RTF_ASSERT(streamed_fits.chunks == 2);

    // One chunk declared past the limit, nothing after it: refused at once.
    RTF_ASSERT(_read_raw(_chunked({"FFFFFFFFFFFFFFFF\r\n"}), r_server_request::DEFAULT_MAX_BODY_SIZE).outcome == "413");
    // A chunk extension is still allowed.
    RTF_ASSERT(_read_raw(_chunked({"3;name=v\r\nabc\r\n", "0\r\n\r\n"}), 16).body == "abc");
    for(const char* bad : {"10000000000000000\r\n", "1g\r\nx\r\n", "-1\r\n", "\r\n"})
        RTF_ASSERT(_read_raw(_chunked({bad, "0\r\n\r\n"}), 16).outcome == "400");
}

// A web server's own limit: a request over it is answered 413 and its connection closed, before any route runs; one
// at it reaches its route. A Content-Length that isn't a number is answered 400.
void test_r_http::test_web_server_max_request_body()
{
    int port = RTF_NEXT_PORT();
    std::atomic<int> ran {0};
    r_web_server<r_socket> ws(port, "127.0.0.1");
    RTF_ASSERT(ws.max_request_body() == r_server_request::DEFAULT_MAX_BODY_SIZE);
    ws.set_max_request_body(4096);
    RTF_ASSERT(ws.max_request_body() == 4096);
    ws.add_route(METHOD_POST, "/in", [&](const r_web_server<r_socket>&, r_socket&, const r_server_request& req) {
        ++ran;
        r_server_response response;
        response.set_body(std::to_string(req.get_body_size()));
        return response;
    });
    ws.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    auto send_raw = [&](const std::string& raw) {
        r_socket sok;
        sok.connect("127.0.0.1", port);
        r_networking::r_send(sok, raw.data(), raw.size());
        r_client_response response;
        response.read_response(sok);
        return response;
    };

    // Over: declared 4097, only part of it sent.
    auto over = send_raw(_post("4097", std::string(100, 'x')));
    RTF_ASSERT(over.get_status() == 413);
    RTF_ASSERT(r_string_utils::to_lower(over.get_header("Connection")) == "close");
    RTF_ASSERT(ran == 0);

    auto chunked_over = send_raw(_chunked({"1000\r\n" + std::string(4096, 'y') + "\r\n", "1\r\nz\r\n", "0\r\n\r\n"}));
    RTF_ASSERT(chunked_over.get_status() == 413);
    RTF_ASSERT(ran == 0);

    auto bad = send_raw(_post("lots", "x"));
    RTF_ASSERT(bad.get_status() == 400);
    RTF_ASSERT(ran == 0);

    auto at = send_raw(_post("4096", std::string(4096, 'x')));
    RTF_ASSERT(at.get_status() == 200);
    RTF_ASSERT(at.get_body_as_string().value() == "4096");
    RTF_ASSERT(ran == 1);

    ws.stop();
}

namespace
{

// What r_server_request made of a request whose first part is sent at once and the rest a byte at a time.
struct trickled_read
{
    std::string outcome;  // "ok", "408" or "other"
    std::string body;
    std::chrono::milliseconds took {0};
};

trickled_read _read_trickled(const std::string& at_once, const std::string& trickled, int every_ms, uint64_t deadline_ms, uint64_t header_deadline_ms = 0)
{
    int port = RTF_NEXT_PORT();
    trickled_read result;
    std::atomic<bool> listening {false}, done {false};
    auto th = std::thread([&]() {
        try
        {
            r_socket listener;
            listener.bind(port, "127.0.0.1");
            listener.listen();
            listening = true;
            auto conn = listener.accept();
            r_server_request request;
            request.set_read_deadline(deadline_ms);
            request.set_header_deadline(header_deadline_ms);
            auto t0 = std::chrono::steady_clock::now();
            try
            {
                request.read_request(conn, 5000);
                result.outcome = "ok";
                result.body = request.get_body_as_string();
            }
            catch(r_http_408_exception&) { result.outcome = "408"; }
            catch(...) { result.outcome = "other"; }
            result.took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0);
        }
        catch(...)
        {
            result.outcome = "server";
        }
        done = true;
    });
    RTF_ASSERT(_wait_for([&]() { return listening.load(); }));
    r_socket client;
    client.connect("127.0.0.1", port);
    if(!at_once.empty())
        r_networking::r_send(client, at_once.data(), at_once.size());
    for(size_t i = 0; i < trickled.size() && !done; ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(every_ms));
        try { r_networking::r_send(client, &trickled[i], 1); } catch(...) { break; }
    }
    th.join();
    return result;
}

}

// A request must arrive whole within the read deadline, however steadily its bytes come: a byte every 100 ms keeps
// each wait short, and still the read ends at the deadline. One that arrives in time is read; with no deadline (the
// request's default) a slow one is still read.
void test_r_http::test_server_request_read_deadline()
{
    r_server_request request;
    RTF_ASSERT(request.get_read_deadline() == 0);
    request.set_read_deadline(1234);
    r_server_request copy(request);
    RTF_ASSERT(copy.get_read_deadline() == 1234);
    r_server_request assigned;
    assigned = request;
    RTF_ASSERT(assigned.get_read_deadline() == 1234);

    std::string head = "POST /in HTTP/1.1\r\nHost: x\r\nContent-Length: 40\r\n\r\n";
    auto slow_body = _read_trickled(head, std::string(40, 'b'), 100, 500);
    RTF_ASSERT(slow_body.outcome == "408");
    RTF_ASSERT(slow_body.took >= std::chrono::milliseconds(450) && slow_body.took < std::chrono::milliseconds(2000));

    // A sender that goes quiet: the read ends at the deadline, not after the longer wait between bytes.
    auto quiet = _read_trickled("POST /in HTTP/1.1\r\n", "", 100, 500);
    RTF_ASSERT(quiet.outcome == "408");
    RTF_ASSERT(quiet.took >= std::chrono::milliseconds(450) && quiet.took < std::chrono::milliseconds(2000));

    // Headers that never end.
    auto slow_headers = _read_trickled("POST /in HTTP/1.1\r\n", std::string(200, 'h'), 50, 500);
    RTF_ASSERT(slow_headers.outcome == "408");
    RTF_ASSERT(slow_headers.took < std::chrono::milliseconds(2000));

    // A chunked body, too.
    auto slow_chunks = _read_trickled("POST /in HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n28\r\n", std::string(40, 'c'), 100, 500);
    RTF_ASSERT(slow_chunks.outcome == "408");

    auto in_time = _read_trickled(head + std::string(38, 'b'), "bb", 10, 2000);
    RTF_ASSERT(in_time.outcome == "ok");
    RTF_ASSERT(in_time.body == std::string(40, 'b'));

    auto no_deadline_whole = _read_trickled("POST /in HTTP/1.1\r\nHost: x\r\nContent-Length: 12\r\n\r\n", std::string(12, 'b'), 100, 0);
    RTF_ASSERT(no_deadline_whole.outcome == "ok");
    RTF_ASSERT(no_deadline_whole.took >= std::chrono::milliseconds(1000));
}

// A web server answers a request still arriving at its deadline 408, before any route runs, and its worker goes on to
// the next request.
void test_r_http::test_web_server_read_deadline()
{
    int port = RTF_NEXT_PORT();
    std::atomic<int> ran {0};
    r_web_server<r_socket> ws(port, "127.0.0.1", 1);
    RTF_ASSERT(r_web_server<r_socket>::DEFAULT_REQUEST_READ_DEADLINE_MS == 30000);
    RTF_ASSERT(ws.request_read_deadline() == r_web_server<r_socket>::DEFAULT_REQUEST_READ_DEADLINE_MS);
    ws.set_request_read_deadline(400);
    RTF_ASSERT(ws.request_read_deadline() == 400);
    ws.add_route(METHOD_POST, "/in", [&](const r_web_server<r_socket>&, r_socket&, const r_server_request&) {
        ++ran;
        return r_server_response();
    });
    ws.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    // Headers, then the body a byte every 100 ms.
    r_socket slow;
    slow.connect("127.0.0.1", port);
    std::string head = "POST /in HTTP/1.1\r\nHost: x\r\nContent-Length: 40\r\n\r\n";
    r_networking::r_send(slow, head.data(), head.size());
    std::atomic<bool> stop_trickle {false};
    auto trickle = std::thread([&]() {
        for(int i = 0; i < 40 && !stop_trickle; ++i)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            try { r_networking::r_send(slow, "b", 1); } catch(...) { break; }
        }
    });
    auto t0 = std::chrono::steady_clock::now();
    r_client_response refused;
    refused.read_response(slow);
    stop_trickle = true;
    trickle.join();
    RTF_ASSERT(refused.get_status() == 408);
    RTF_ASSERT(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(3));
    RTF_ASSERT(ran == 0);

    // The one worker is free again.
    r_socket next;
    next.connect("127.0.0.1", port);
    std::string whole = "POST /in HTTP/1.1\r\nHost: x\r\nContent-Length: 2\r\n\r\nok";
    r_networking::r_send(next, whole.data(), whole.size());
    r_client_response answered;
    answered.read_response(next);
    RTF_ASSERT(answered.get_status() == 200);
    RTF_ASSERT(ran == 1);

    ws.stop();
}

// A request's line and headers have a deadline of their own, shorter than the whole request's: a client that connects
// and sends little is cut off at it, while a body may still take up to the longer read deadline.
void test_r_http::test_server_request_header_deadline()
{
    r_server_request request;
    RTF_ASSERT(request.get_header_deadline() == 0);
    request.set_header_deadline(321);
    r_server_request copy(request);
    RTF_ASSERT(copy.get_header_deadline() == 321);
    r_server_request assigned;
    assigned = request;
    RTF_ASSERT(assigned.get_header_deadline() == 321);

    // Headers that never end: cut off at the header deadline, long before the read deadline.
    auto slow_headers = _read_trickled("POST /in HTTP/1.1\r\n", std::string(200, 'h'), 50, 5000, 400);
    RTF_ASSERT(slow_headers.outcome == "408");
    RTF_ASSERT(slow_headers.took >= std::chrono::milliseconds(350) && slow_headers.took < std::chrono::milliseconds(2000));

    // Nothing sent at all.
    auto silent = _read_trickled("", "", 100, 5000, 400);
    RTF_ASSERT(silent.outcome == "408");
    RTF_ASSERT(silent.took < std::chrono::milliseconds(2000));

    // Headers at once, then a body slower than the header deadline but inside the read deadline: read whole.
    std::string head = "POST /in HTTP/1.1\r\nHost: x\r\nContent-Length: 10\r\n\r\n";
    auto slow_body = _read_trickled(head, std::string(10, 'b'), 100, 5000, 400);
    RTF_ASSERT(slow_body.outcome == "ok");
    RTF_ASSERT(slow_body.body == std::string(10, 'b'));
    RTF_ASSERT(slow_body.took >= std::chrono::milliseconds(900));

    // Headers a byte at a time, all in time.
    auto in_time = _read_trickled("", "GET /x HTTP/1.1\r\nHost: x\r\n\r\n", 5, 5000, 3000);
    RTF_ASSERT(in_time.outcome == "ok");
}

// A web server answers a client that connects and sends little 408 at the header deadline, long before the whole
// request's, and its worker goes on to the next request.
void test_r_http::test_web_server_header_deadline()
{
    int port = RTF_NEXT_PORT();
    std::atomic<int> ran {0};
    r_web_server<r_socket> ws(port, "127.0.0.1", 1);
    RTF_ASSERT(r_web_server<r_socket>::DEFAULT_REQUEST_HEADER_DEADLINE_MS == 10000);
    RTF_ASSERT(ws.request_header_deadline() == r_web_server<r_socket>::DEFAULT_REQUEST_HEADER_DEADLINE_MS);
    ws.set_request_header_deadline(300);
    RTF_ASSERT(ws.request_header_deadline() == 300);
    ws.add_route(METHOD_GET, "/x", [&](const r_web_server<r_socket>&, r_socket&, const r_server_request&) {
        ++ran;
        return r_server_response();
    });
    ws.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    r_socket idle;
    idle.connect("127.0.0.1", port);
    std::string line = "GET /x HTTP/1.1\r\n";
    r_networking::r_send(idle, line.data(), line.size());
    auto t0 = std::chrono::steady_clock::now();
    r_client_response refused;
    refused.read_response(idle);
    RTF_ASSERT(refused.get_status() == 408);
    RTF_ASSERT(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(3));
    RTF_ASSERT(ran == 0);

    // The one worker is free again.
    r_socket next;
    _send_get(next, port, "/x");
    r_client_response answered;
    answered.read_response(next);
    RTF_ASSERT(answered.get_status() == 200);
    RTF_ASSERT(ran == 1);

    ws.stop();
}

// Waits until the server has closed the connection (it does once it's done with it).
static bool _closed_by_server(r_socket& sok)
{
    char c;
    uint64_t wait_ms = 3000;
    return sok.wait_till_recv_wont_block(wait_ms) && sok.recv(&c, 1) == 0;
}

// One address has at most so many requests worked on at once (more wait their turn, while others' go ahead of them)
// and so many connections open (past that, 503). Its counts drop as its requests end.
void test_r_http::test_web_server_peer_limits()
{
    RTF_ASSERT(r_web_server<r_socket>::DEFAULT_MAX_WORKERS_PER_PEER == 8);
    RTF_ASSERT(r_web_server<r_socket>::DEFAULT_MAX_OPEN_PER_PEER == 32);

    int port = RTF_NEXT_PORT();
    std::atomic<bool> exempt_now {false};
    // Every test client is 127.0.0.1, so which connections count is the test's choice instead.
    blocking_server server(port, 16, 4, [&](r_web_server<r_socket>& ws) {
        ws.set_peer_limits(1, 2, [&](const std::string&) { return exempt_now.load(); });
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    r_socket first;
    _send_get(first, port, "/block");
    RTF_ASSERT(_wait_for([&](){ return server.blocked == 1; }));

    // A second from the address waits for the first, though three workers are free.
    r_socket second;
    _send_get(second, port, "/block");
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    RTF_ASSERT(server.blocked == 1);

    // A third would be its third open: refused.
    r_socket third;
    _send_get(third, port, "/count");
    r_client_response busy;
    busy.read_response(third);
    RTF_ASSERT(busy.get_status() == 503);
    RTF_ASSERT(busy.get_header("Retry-After") == "1");
    RTF_ASSERT(server.counted == 0);

    // One that isn't counted goes ahead of the waiting one.
    exempt_now = true;
    r_socket other;
    _send_get(other, port, "/count");
    r_client_response went_ahead;
    went_ahead.read_response(other);
    RTF_ASSERT(went_ahead.get_status() == 200);
    RTF_ASSERT(server.counted == 1);
    RTF_ASSERT(server.blocked == 1);
    exempt_now = false;

    // The first ends, and the second gets its turn.
    server.unblock();
    r_client_response r1, r2;
    r1.read_response(first);
    r2.read_response(second);
    RTF_ASSERT(r1.get_status() == 200);
    RTF_ASSERT(r2.get_status() == 200);
    RTF_ASSERT(server.blocked == 2);

    // Both done with: the address has nothing open or in a worker, so the next is served at once (a count left over
    // would refuse it or keep it waiting).
    RTF_ASSERT(_closed_by_server(first));
    RTF_ASSERT(_closed_by_server(second));
    r_socket after;
    _send_get(after, port, "/count");
    r_client_response served;
    served.read_response(after);
    RTF_ASSERT(served.get_status() == 200);
    RTF_ASSERT(server.counted == 2);
}

// By default loopback (this machine's web UI, the cloud plugin, vision and the MCP bridge here) isn't limited: ten of
// its requests are worked on at once, past the eight one address may have.
void test_r_http::test_web_server_loopback_not_limited()
{
    int port = RTF_NEXT_PORT();
    blocking_server server(port, 16, 10);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    std::vector<r_socket> conns(10);
    for(auto& c : conns)
        _send_get(c, port, "/block");
    RTF_ASSERT(_wait_for([&](){ return server.blocked == 10; }));

    server.unblock();
    for(auto& c : conns)
    {
        r_client_response r;
        r.read_response(c);
        RTF_ASSERT(r.get_status() == 200);
    }
}

// An answer with nothing in it (no pictures in a span, an empty list) is an empty body, by any of the three ways to set
// one. Setting it by size and pointer used to take the address of an empty vector's first byte, which a standard library
// built with its checks on ends the recorder for.
namespace
{

// Keeps what is sent, for a response's bytes without a network.
class captured_socket : public r_socket_base
{
public:
    void connect(const string&, int) override {}
    void close() override {}
    bool valid() const override { return true; }
    int send(const void* buf, size_t len) override { sent.append((const char*)buf, len); return (int)len; }
    int recv(void*, size_t) override { return 0; }
    bool wait_till_recv_wont_block(uint64_t&) const override { return true; }
    bool wait_till_send_wont_block(uint64_t&) const override { return true; }
    bool peer_closed() const override { return false; }
    string get_peer_ip() const override { return "127.0.0.1"; }
    string sent;
};

}

void test_r_http::test_server_response_every_status_code()
{
    // Each status r_status_codes.h defines is written with its reason phrase. One without threw "Unknown status
    // code.", and the connection closed with no answer: a 410 for a used pairing code, a 502 for a camera that
    // didn't carry out a PTZ command.
    const status_code codes[] = {
        response_continue, response_switching_protocols, response_ok, response_created, response_accepted,
        response_no_content, response_reset_content, response_multiple_choices, response_moved, response_found,
        response_not_modified, response_bad_request, response_unauthorized, response_forbidden, response_not_found,
        response_method_not_allowed, response_request_timeout, response_conflict, response_gone,
        response_length_required, response_payload_too_large, response_too_many_requests,
        response_internal_server_error, response_not_implemented, response_bad_gateway, response_service_unavailable,
        response_http_version_not_supported, response_insufficient_storage};
    for(auto code : codes)
    {
        captured_socket socket;
        r_server_response response;
        response.set_status_code(code);
        response.write_response(socket);
        const auto status_line = socket.sent.substr(0, socket.sent.find("\r\n"));
        const auto prefix = "HTTP/1.1 " + to_string((int)code) + " ";
        RTF_ASSERT(status_line.rfind(prefix, 0) == 0);
        RTF_ASSERT(status_line.size() > prefix.size());
    }
}

void test_r_http::test_server_response_empty_body()
{
    r_server_response by_bytes;
    RTF_ASSERT_NO_THROW(by_bytes.set_body((size_t)0, nullptr));
    RTF_ASSERT_EQUAL(by_bytes.get_body_size(), (size_t)0);
    RTF_ASSERT(by_bytes.get_body_as_string().empty());
    // The pointer to an empty body is asked for without harm too (nobody reads through it).
    RTF_ASSERT_NO_THROW((void)by_bytes.get_body());

    r_server_response by_string;
    RTF_ASSERT_NO_THROW(by_string.set_body(string()));
    RTF_ASSERT_EQUAL(by_string.get_body_size(), (size_t)0);

    r_server_response by_vector;
    RTF_ASSERT_NO_THROW(by_vector.set_body(vector<uint8_t>()));
    RTF_ASSERT_EQUAL(by_vector.get_body_size(), (size_t)0);
    RTF_ASSERT(by_vector.get_body_as_string().empty());

    // A request's body, the same: empty by bytes or by string.
    r_client_request request("127.0.0.1", 1);
    request.set_method(METHOD_POST);
    RTF_ASSERT_NO_THROW(request.set_body((const uint8_t*)nullptr, 0));
    RTF_ASSERT_NO_THROW(request.set_body(string()));
    const string hello = "hello";
    RTF_ASSERT_NO_THROW(request.set_body((const uint8_t*)hello.data(), hello.size()));

    // And one with something in it is still all there.
    r_server_response full;
    const string text = "abc";
    full.set_body(text.size(), text.data());
    RTF_ASSERT(full.get_body_as_string() == "abc");
}

namespace
{

// A server that accepts one connection and writes parts to it, waiting pause_ms before each, until they're all out,
// the client goes away or stop is set. It never reads.
struct scripted_server
{
    r_socket listener;
    std::thread th;
    std::atomic<bool> stop{false};

    scripted_server(int port, std::vector<std::string> parts, int pause_ms)
    {
        listener.bind(port, "127.0.0.1");
        listener.listen();
        th = std::thread([this, parts, pause_ms]() {
            try
            {
                uint64_t wait = 5000;
                if(!listener.wait_till_recv_wont_block(wait))
                    return;
                auto conn = listener.accept();
                for(auto& part : parts)
                {
                    for(int waited = 0; waited < pause_ms && !stop; waited += 10)
                        std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    if(stop)
                        break;
                    conn.send(part.c_str(), part.size());
                }
                // Holds the connection open, as a sender that has more to say would.
                for(int waited = 0; waited < 3000 && !stop; waited += 10)
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                conn.close();
            }
            catch(...) {}
        });
    }
    ~scripted_server()
    {
        stop = true;
        th.join();
        listener.close();
    }
};

// Reads the scripted reply with these limits. Says whether read_response threw, and how long it took.
struct limited_read
{
    bool threw {false};
    int64_t ms {0};
    std::string body;
};

limited_read read_limited(int port, size_t max_body, uint64_t total_ms, uint64_t timeout_ms = 2000)
{
    limited_read out;
    r_socket socket;
    socket.connect("127.0.0.1", port);
    r_client_response response;
    response.set_limits(max_body, total_ms);
    auto started = std::chrono::steady_clock::now();
    try
    {
        response.read_response(socket, timeout_ms);
        auto b = response.get_body_as_string();
        if(!b.is_null())
            out.body = b.value();
    }
    catch(const std::exception&)
    {
        out.threw = true;
    }
    out.ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    socket.close();
    return out;
}

std::string chunk_of(const std::string& data)
{
    char size[16];
    snprintf(size, sizeof(size), "%zx", data.size());
    return std::string(size) + "\r\n" + data + "\r\n";
}

const std::string CHUNKED_HEADERS = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n";

}

// A reply that says it is larger than the limit is refused when its headers are read: nothing is allocated for it and
// nothing is waited for. Chunks are counted together.
void test_r_http::test_client_response_body_limit()
{
    {
        int port = RTF_NEXT_PORT();
        scripted_server server(port, {"HTTP/1.1 200 OK\r\nContent-Length: 2147483647\r\n\r\nx"}, 0);
        auto r = read_limited(port, 1000, 0);
        RTF_ASSERT(r.threw);
        RTF_ASSERT(r.ms < 1500);
    }
    {
        // 1001 bytes against 1000.
        int port = RTF_NEXT_PORT();
        scripted_server server(port, {"HTTP/1.1 200 OK\r\nContent-Length: 1001\r\n\r\n" + std::string(1001, 'x')}, 0);
        RTF_ASSERT(read_limited(port, 1000, 0).threw);
    }
    {
        // Exactly the limit is fine.
        int port = RTF_NEXT_PORT();
        scripted_server server(port, {"HTTP/1.1 200 OK\r\nContent-Length: 1000\r\n\r\n" + std::string(1000, 'x')}, 0);
        auto r = read_limited(port, 1000, 0);
        RTF_ASSERT(!r.threw);
        RTF_ASSERT(r.body.size() == 1000);
    }
    {
        // Three chunks of 400: none is over 1000, together they are.
        int port = RTF_NEXT_PORT();
        std::string c = chunk_of(std::string(400, 'x'));
        scripted_server server(port, {CHUNKED_HEADERS + c + c + c + "0\r\n\r\n"}, 0);
        RTF_ASSERT(read_limited(port, 1000, 0).threw);
    }
    {
        // Two of them fit.
        int port = RTF_NEXT_PORT();
        std::string c = chunk_of(std::string(400, 'x'));
        scripted_server server(port, {CHUNKED_HEADERS + c + c + "0\r\n\r\n"}, 0);
        auto r = read_limited(port, 1000, 0);
        RTF_ASSERT(!r.threw);
        RTF_ASSERT(r.body.size() == 800);
    }
    {
        // No limit set: as before.
        int port = RTF_NEXT_PORT();
        scripted_server server(port, {"HTTP/1.1 200 OK\r\nContent-Length: 5000\r\n\r\n" + std::string(5000, 'x')}, 0);
        auto r = read_limited(port, 0, 0);
        RTF_ASSERT(!r.threw);
        RTF_ASSERT(r.body.size() == 5000);
    }
}

// A sender that writes a little every 200 ms never trips the per-read timeout (2 s here). The total does: the read
// ends about a second in, not when the sender is done three seconds later.
void test_r_http::test_client_response_total_time_limit()
{
    std::vector<std::string> parts{CHUNKED_HEADERS};
    for(int i = 0; i < 15; ++i)
        parts.push_back(chunk_of("drip"));
    parts.push_back("0\r\n\r\n");
    {
        int port = RTF_NEXT_PORT();
        scripted_server server(port, parts, 200);
        auto r = read_limited(port, 0, 1000);
        RTF_ASSERT(r.threw);
        RTF_ASSERT(r.ms >= 900 && r.ms < 2000);
    }
    {
        // A sender that goes quiet part way: the wait ends with the total, not with the longer per-read timeout.
        int port = RTF_NEXT_PORT();
        scripted_server server(port, {CHUNKED_HEADERS + chunk_of("drip")}, 0);
        auto r = read_limited(port, 0, 500);
        RTF_ASSERT(r.threw);
        RTF_ASSERT(r.ms >= 450 && r.ms < 1500);
    }
    {
        // With time enough, the same reply is read whole.
        int port = RTF_NEXT_PORT();
        scripted_server server(port, parts, 20);
        auto r = read_limited(port, 0, 5000);
        RTF_ASSERT(!r.threw);
        RTF_ASSERT(r.body.size() == 60);
    }
}

// "100 Continue" may come before the real reply, but not without end.
void test_r_http::test_client_response_continue_limit()
{
    const std::string cont = "HTTP/1.1 100 Continue\r\n\r\n";
    const std::string ok = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok";
    {
        int port = RTF_NEXT_PORT();
        scripted_server server(port, {cont + cont + cont + ok}, 0);
        auto r = read_limited(port, 0, 0);
        RTF_ASSERT(!r.threw);
        RTF_ASSERT(r.body == "ok");
    }
    {
        int port = RTF_NEXT_PORT();
        std::string many;
        for(int i = 0; i < 9; ++i)
            many += cont;
        scripted_server server(port, {many + ok}, 0);
        RTF_ASSERT(read_limited(port, 0, 0).threw);
    }
    {
        int port = RTF_NEXT_PORT();
        std::string many;
        for(int i = 0; i < 8; ++i)
            many += cont;
        scripted_server server(port, {many + ok}, 0);
        auto r = read_limited(port, 0, 0);
        RTF_ASSERT(!r.threw);
        RTF_ASSERT(r.body == "ok");
    }
}
