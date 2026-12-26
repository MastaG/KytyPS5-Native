// Real web requests of a title (KYTY_NET_CONNECTED=1 KYTY_NET_INTERNET=1) against a server of this test's own on 127.0.0.1, through sceHttp and
// sceHttp2. The settings are read once per process: the program starts itself again
// for the two cases where nothing may go out.
#include "common/abi.h"
#include "kernel/eventQueue.h"
#include "libs/errno.h"
#include "libs/network.h"
#include "libs/webClient.h"
#include "loader/symbolDatabase.h"

#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <netinet/in.h>
#include <string>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace Libs::LibHttp2 {
void InitNet_1_Http2(Loader::SymbolDatabase* symbols);
}

namespace {

using namespace Libs::Network;

int failures = 0;

#define CHECK(condition)                                                                   \
	do {                                                                                   \
		if (!(condition)) {                                                                \
			std::fprintf(stderr, "WebClientTests:%d: %s\n", __LINE__, #condition);         \
			failures++;                                                                    \
		}                                                                                  \
	} while (false)

// One thread per connection, one answer per connection.
class Server {
public:
	Server() {
		m_socket = socket(AF_INET, SOCK_STREAM, 0);
		sockaddr_in address {};
		address.sin_family      = AF_INET;
		address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		socklen_t length        = sizeof(address);
		if (bind(m_socket, reinterpret_cast<sockaddr*>(&address), length) != 0 || listen(m_socket, 16) != 0 ||
		    getsockname(m_socket, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
			std::abort();
		}
		port = ntohs(address.sin_port);
		std::thread([this] {
			for (int client; (client = accept(m_socket, nullptr, nullptr)) >= 0;) {
				requests++;
				std::thread(Answer, client).detach();
			}
		}).detach();
	}

	[[nodiscard]] std::string Url(const char* path) const {
		return "http://127.0.0.1:" + std::to_string(port) + path;
	}

	std::atomic_int requests {0};
	int             port = 0;

private:
	static void Answer(int client) {
		std::string text;
		char        buffer[4096];
		size_t      want = std::string::npos;
		while (text.size() < want) {
			const auto n = recv(client, buffer, sizeof(buffer), 0);
			if (n <= 0) {
				break;
			}
			text.append(buffer, static_cast<size_t>(n));
			if (const auto end = text.find("\r\n\r\n"); end != std::string::npos && want == std::string::npos) {
				const auto length = text.find("Content-Length: ");
				want = end + 4 + (length < end ? std::strtoul(text.c_str() + length + 16, nullptr, 10) : 0);
			}
		}
		const auto path = text.substr(text.find(' ') + 1, text.find(' ', text.find(' ') + 1) - text.find(' ') - 1);
		std::string status = "200 OK", extra, body = "hello web";
		if (path == "/echo") {
			body = text;
		} else if (path == "/gone") {
			status = "404 Not Found";
		} else if (path == "/move") {
			status = "302 Found";
			extra  = "Location: /hello\r\n";
		} else if (path == "/file") {
			status = "302 Found";
			extra  = "Location: file:///etc/hostname\r\n";
		} else if (path == "/slow") {
			std::this_thread::sleep_for(std::chrono::milliseconds(700));
		} else if (path == "/hang") {
			std::this_thread::sleep_for(std::chrono::seconds(20));
		}
		const auto answer = "HTTP/1.1 " + status + "\r\nDate: now\r\nConnection: close\r\n" + extra +
		                    "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" +
		                    (text.starts_with("HEAD ") ? "" : body);
		send(client, answer.data(), answer.size(), MSG_NOSIGNAL);
		close(client);
	}

	int m_socket = -1;
};

struct Title {
	int tmpl = 0;
	int http = 0;

	Title() {
		http = Http::HttpInit(Net::NetPoolCreate("http", 0x10000, 0), Ssl::SslInit(0x10000), 0x10000);
		tmpl = Http::HttpCreateTemplate(http, "TitleAgent/1.0", 2, 1);
	}
	[[nodiscard]] int Ask(const std::string& url, int method = 0) const {
		return Http::HttpCreateRequest(Http::HttpCreateConnectionWithURL(tmpl, url.c_str(), 1), method, url.c_str(), 0);
	}
};

int Status(int request) {
	int       status = -1;
	const int result = Http::HttpGetStatusCode(request, &status);
	return result == 0 ? status : result;
}

std::string Read(int request, int* result) {
	std::string body;
	char        part[7]; // smaller than any answer
	while ((*result = Http::HttpReadData(request, part, sizeof(part))) > 0) {
		body.append(part, static_cast<size_t>(*result));
	}
	return body;
}

void Blocking(const Server& server, const Title& title) {
	int       result = 0;
	const int hello  = title.Ask(server.Url("/hello?token=1"));
	CHECK(Status(hello) == HTTP_ERROR_BEFORE_SEND);
	CHECK(Http::HttpSendRequest(hello, nullptr, 0) == 0 && Status(hello) == 200);
	int      known  = -1;
	uint64_t length = 0;
	char*    text   = nullptr;
	size_t   size   = 0;
	CHECK(Http::HttpGetResponseContentLength(hello, &known, &length) == 0 && known == 0 && length == 9);
	CHECK(Http::HttpGetAllResponseHeaders(hello, &text, &size) == 0);
	const std::string headers(text, size);
	CHECK(headers.starts_with("HTTP/1.1 200 OK\r\nDate: now\r\n") && headers.ends_with("\r\n"));
	CHECK(Read(hello, &result) == "hello web" && result == 0);
	CHECK(Http::HttpDeleteRequest(hello) == 0);

	const int echo = title.Ask(server.Url("/echo"), 1);
	Http::HttpAddRequestHeader(echo, "X-Game", "yes", 1);
	Http::HttpAddRequestHeader(echo, "X-Bad", "a\r\nX-Smuggled: b", 1);
	CHECK(Http::HttpSendRequest(echo, "a\0body", 6) == 0);
	const auto sent = Read(echo, &result);
	CHECK(sent.starts_with("POST /echo HTTP/1.1\r\n") && sent.find("User-Agent: TitleAgent/1.0\r\n") != std::string::npos);
	CHECK(sent.find("X-Game: yes\r\n") != std::string::npos && sent.find("Smuggled") == std::string::npos);
	CHECK(sent.find("Content-Type") == std::string::npos && sent.find("Expect") == std::string::npos);
	CHECK(sent.ends_with(std::string("\r\n\r\na\0body", 10)));

	const int gone = title.Ask(server.Url("/gone"));
	CHECK(Http::HttpSendRequest(gone, nullptr, 0) == 0 && Status(gone) == 404);

	const int moved = title.Ask(server.Url("/move"));
	CHECK(Http::HttpSendRequest(moved, nullptr, 0) == 0 && Status(moved) == 200);
	CHECK(Http::HttpGetAllResponseHeaders(moved, &text, &size) == 0);
	CHECK(std::string(text, size).find("Location") == std::string::npos);
	const int stays = title.Ask(server.Url("/move"));
	Http::HttpSetAutoRedirect(stays, 0);
	CHECK(Http::HttpSendRequest(stays, nullptr, 0) == 0 && Status(stays) == 302);

	const int head = title.Ask(server.Url("/hello"), 2);
	char      one  = 0;
	CHECK(Http::HttpSendRequest(head, nullptr, 0) == 0 && Status(head) == 200);
	CHECK(Http::HttpReadData(head, &one, 1) == HTTP_ERROR_READ_BY_HEAD_METHOD);

	// Only the web: no file of this PC, not even through a server's redirect.
	for (const auto& url: {std::string("file:///etc/hostname"), server.Url("/file")}) {
		const int file = title.Ask(url);
		CHECK(Http::HttpSendRequest(file, nullptr, 0) != 0 && Status(file) < 0 && Http::HttpReadData(file, &one, 1) < 0);
	}
	const int closed = title.Ask("http://127.0.0.1:1/");
	CHECK(Http::HttpSendRequest(closed, nullptr, 0) == HTTP_ERROR_NETWORK);
	const int nowhere = title.Ask("http://no-such-host.invalid/");
	CHECK(Http::HttpSendRequest(nowhere, nullptr, 0) == HTTP_ERROR_RESOLVER_ENOHOST);
	const int slow = title.Ask(server.Url("/hang"));
	Http::HttpSetConnectTimeOut(slow, 100'000);
	Http::HttpSetSendTimeOut(slow, 100'000);
	Http::HttpSetRecvTimeOut(slow, 100'000);
	CHECK(Http::HttpSendRequest(slow, nullptr, 0) == HTTP_ERROR_TIMEOUT);
}

void NotBlocking(const Server& server, const Title& title) {
	Http::HttpEpollHandle epoll = nullptr;
	CHECK(Http::HttpCreateEpoll(title.http, &epoll) == 0);
	struct Event {
		uint32_t events, detail;
		int      id;
		void*    arg;
	} events[4] {};
	const auto wait = [&](int timeout) {
		return Http::HttpWaitRequest(epoll, reinterpret_cast<Http::HttpNBEvent*>(events), 4, timeout);
	};
	int       marks[2] = {};
	const int slow     = title.Ask(server.Url("/slow"));
	const int closed   = title.Ask("http://127.0.0.1:1/");
	Http::HttpSetNonblock(slow, 1);
	Http::HttpSetNonblock(closed, 1);
	Http::HttpSetEpoll(slow, epoll, &marks[0]);
	CHECK(wait(1000) == 0); // nothing sent: no wait
	const auto start = std::chrono::steady_clock::now();
	CHECK(Http::HttpSendRequest(slow, nullptr, 0) == 0);
	CHECK(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(300));
	char one = 0;
	CHECK(Status(slow) == HTTP_ERROR_EAGAIN && Http::HttpReadData(slow, &one, 1) == HTTP_ERROR_EAGAIN);
	CHECK(Http::HttpSendRequest(slow, nullptr, 0) == HTTP_ERROR_EAGAIN);
	CHECK(wait(1000) == 0);
	CHECK(wait(5'000'000) == 1 && events[0].events == 1 && events[0].id == slow && events[0].arg == &marks[0]);
	int result = 0;
	CHECK(Status(slow) == 200 && Read(slow, &result) == "hello web" && result == 0);
	CHECK(wait(1000) == 0); // read to its end

	Http::HttpSetEpoll(closed, epoll, &marks[1]);
	CHECK(Http::HttpSendRequest(closed, nullptr, 0) == 0);
	CHECK(wait(5'000'000) == 1 && events[0].events == 8 && events[0].id == closed && events[0].arg == &marks[1]);
	CHECK(Status(closed) == HTTP_ERROR_NETWORK);
	CHECK(Http::HttpUnsetEpoll(closed) == 0 && wait(1000) == 0);

	const int hang = title.Ask(server.Url("/hang"));
	Http::HttpSetNonblock(hang, 1);
	Http::HttpSetEpoll(hang, epoll, nullptr);
	CHECK(Http::HttpSendRequest(hang, nullptr, 0) == 0 && Http::HttpAbortRequest(hang) == 0);
	CHECK(wait(5'000'000) == 1 && Status(hang) == HTTP_ERROR_ABORTED);
	CHECK(Http::HttpDeleteRequest(hang) == 0 && wait(1000) == 0);
	CHECK(Http::HttpDestroyEpoll(title.http, epoll) == 0);
}

void Http2(const Server& server) {
	namespace EventQueue = Libs::LibKernel::EventQueue;
	Loader::SymbolDatabase symbols;
	Libs::LibHttp2::InitNet_1_Http2(&symbols);
	const auto find = [&](const char* nid) {
		const auto* record = symbols.FindByNid(nid, Loader::SymbolType::Func);
		if (record == nullptr) {
			std::fprintf(stderr, "no %s\n", nid);
			std::abort();
		}
		return record->vaddr;
	};
	struct Trigger {
		EventQueue::KernelEqueue eq;
		int                      id;
		uint8_t                  padding[4];
		void*                    udata;
		void*                    reserved;
	};
	struct Result {
		int     event, request, result;
		uint8_t padding[4];
		void*   reserved;
	};
	const auto init     = reinterpret_cast<int(KYTY_SYSV_ABI*)(int, int, size_t, int)>(find("3JCe3lCbQ8A"));
	const auto tmpl     = reinterpret_cast<int(KYTY_SYSV_ABI*)(int, const char*, int, int)>(find("+wCt7fCijgk"));
	const auto create   = reinterpret_cast<int(KYTY_SYSV_ABI*)(int, const char*, const char*, uint64_t)>(find("mmyOCxQMVYQ"));
	const auto post     = reinterpret_cast<int(KYTY_SYSV_ABI*)(int, const void*, size_t)>(find("rbqZig38AT8"));
	const auto later    = reinterpret_cast<int(KYTY_SYSV_ABI*)(int, const void*, size_t, const Trigger*, void*)>(find("A+NVAFu4eCg"));
	const auto wait     = reinterpret_cast<int(KYTY_SYSV_ABI*)(int, Result*, uint32_t*, void*)>(find("MOp-AUhdfi8"));
	const auto status   = reinterpret_cast<int(KYTY_SYSV_ABI*)(int, int*)>(find("9XYJwCf3lEA"));
	const auto read     = reinterpret_cast<int(KYTY_SYSV_ABI*)(int, void*, size_t)>(find("QygCNNmbGss"));
	const int  t        = tmpl(init(0, 0, 0x10000, 4), "TitleAgent/2.0", 3, 1);
	int        code     = 0;
	char       body[32] = {};
	const int  hello    = create(t, "GET", server.Url("/hello").c_str(), 0);
	CHECK(post(hello, nullptr, 0) == 0 && status(hello, &code) == 0 && code == 200);
	CHECK(read(hello, body, sizeof(body)) == 9 && std::string(body, 9) == "hello web" && read(hello, body, 1) == 0);

	const int slow = create(t, "GET", server.Url("/slow").c_str(), 0);
	CHECK(later(slow, nullptr, 0, nullptr, nullptr) == 0);
	uint32_t soon = 1000;
	Result   done {};
	CHECK(wait(slow, &done, &soon, nullptr) < 0);
	CHECK(wait(slow, &done, nullptr, nullptr) == 0 && done.request == slow && done.result == 0);
	CHECK(status(slow, &code) == 0 && code == 200);
	const int closed = create(t, "GET", "http://127.0.0.1:1/", 0);
	CHECK(post(closed, nullptr, 0) < 0 && status(closed, &code) < 0);
}

// variable: the one of the two settings that is on.
int Offline(const char* variable, int port) {
	unsetenv("KYTY_NET_CONNECTED");
	unsetenv("KYTY_NET_INTERNET");
	setenv(variable, "1", 1);
	Libs::Network::Initialize();
	const Title title;
	const int   request = title.Ask("http://127.0.0.1:" + std::to_string(port) + "/hello");
	CHECK(Http::HttpSendRequest(request, nullptr, 0) == HTTP_ERROR_TIMEOUT && Status(request) == HTTP_ERROR_TIMEOUT);
	char one = 0;
	CHECK(Http::HttpReadData(request, &one, 1) == HTTP_ERROR_TIMEOUT);
	return failures == 0 ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
	if (argc == 3) {
		return Offline(argv[1], std::atoi(argv[2]));
	}
	setenv("KYTY_NET_CONNECTED", "1", 1);
	setenv("KYTY_NET_INTERNET", "1", 1);
	unsetenv("http_proxy");
	const Server server;
	for (const char* variable: {"KYTY_NET_CONNECTED", "KYTY_NET_INTERNET"}) {
		const pid_t child = fork();
		if (child == 0) {
			execl("/proc/self/exe", argv[0], variable, std::to_string(server.port).c_str(), nullptr);
			_exit(99);
		}
		int status = -1;
		CHECK(waitpid(child, &status, 0) == child && status == 0 && server.requests == 0);
	}

	CHECK(Web::ForLog("https://user:pass@host/a/b?token=1#x") == "https://host/a/b");
	CHECK(Web::ForLog("https://host/a@b") == "https://host/a@b" && Web::ForLog("https://host") == "https://host");
	Libs::Network::Initialize();
	const Title title;
	Blocking(server, title);
	NotBlocking(server, title);
	Http2(server);
	std::puts(failures == 0 ? "WebClientTests: passed" : "WebClientTests: FAILED");
	std::fflush(stdout);
	_exit(failures == 0 ? 0 : 1); // a request that hangs is still on a thread
}
