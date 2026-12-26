#include "libs/webClient.h"

#include "common/logging/log.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <fmt/format.h>
#include <thread>

#if defined(__linux__)
#include <dlfcn.h>
#endif
#if __has_include(<curl/curl.h>)
#include <curl/curl.h>
#endif

namespace Libs::Network::Web {

namespace {

constexpr size_t kMaxBody    = 64u << 20u;
constexpr size_t kMaxHeaders = 256u << 10u;
constexpr int    kThreads    = 4;
constexpr long   kRedirects  = 8;

// The part of libcurl's interface used here; its numbers never change (it promises that for libcurl.so.4).
namespace Curl {
constexpr int OPT_WRITEDATA           = 10001;
constexpr int OPT_URL                 = 10002;
constexpr int OPT_POSTFIELDS          = 10015;
constexpr int OPT_USERAGENT           = 10018;
constexpr int OPT_HTTPHEADER          = 10023;
constexpr int OPT_HEADERDATA          = 10029;
constexpr int OPT_CUSTOMREQUEST       = 10036;
constexpr int OPT_XFERINFODATA        = 10057;
constexpr int OPT_ACCEPT_ENCODING     = 10102;
constexpr int OPT_PROTOCOLS_STR       = 10318;
constexpr int OPT_REDIR_PROTOCOLS_STR = 10319;
constexpr int OPT_NOPROGRESS          = 43;
constexpr int OPT_NOBODY              = 44;
constexpr int OPT_FOLLOWLOCATION      = 52;
constexpr int OPT_MAXREDIRS           = 68;
constexpr int OPT_NOSIGNAL            = 99;
constexpr int OPT_TIMEOUT_MS          = 155;
constexpr int OPT_CONNECTTIMEOUT_MS   = 156;
constexpr int OPT_WRITEFUNCTION       = 20011;
constexpr int OPT_HEADERFUNCTION      = 20079;
constexpr int OPT_XFERINFOFUNCTION    = 20219;
constexpr int OPT_POSTFIELDSIZE_LARGE = 30120;
constexpr int INFO_RESPONSE_CODE      = 0x200002;
constexpr int E_OK                    = 0;
constexpr int E_RESOLVE               = 6;
constexpr int E_WRITE                 = 23;
constexpr int E_TIMEOUT               = 28;
constexpr int E_SSL_CONNECT           = 35;
constexpr int E_ABORTED               = 42;
constexpr int E_PEER_CERTIFICATE      = 60;
constexpr long GLOBAL_DEFAULT         = 3;
#if __has_include(<curl/curl.h>)
static_assert(OPT_WRITEDATA == CURLOPT_WRITEDATA && OPT_URL == CURLOPT_URL && OPT_POSTFIELDS == CURLOPT_POSTFIELDS &&
              OPT_USERAGENT == CURLOPT_USERAGENT && OPT_HTTPHEADER == CURLOPT_HTTPHEADER &&
              OPT_HEADERDATA == CURLOPT_HEADERDATA && OPT_CUSTOMREQUEST == CURLOPT_CUSTOMREQUEST &&
              OPT_XFERINFODATA == CURLOPT_XFERINFODATA && OPT_ACCEPT_ENCODING == CURLOPT_ACCEPT_ENCODING &&
              OPT_PROTOCOLS_STR == CURLOPT_PROTOCOLS_STR && OPT_REDIR_PROTOCOLS_STR == CURLOPT_REDIR_PROTOCOLS_STR);
static_assert(OPT_NOPROGRESS == CURLOPT_NOPROGRESS && OPT_NOBODY == CURLOPT_NOBODY &&
              OPT_FOLLOWLOCATION == CURLOPT_FOLLOWLOCATION && OPT_MAXREDIRS == CURLOPT_MAXREDIRS &&
              OPT_NOSIGNAL == CURLOPT_NOSIGNAL && OPT_TIMEOUT_MS == CURLOPT_TIMEOUT_MS &&
              OPT_CONNECTTIMEOUT_MS == CURLOPT_CONNECTTIMEOUT_MS && OPT_WRITEFUNCTION == CURLOPT_WRITEFUNCTION &&
              OPT_HEADERFUNCTION == CURLOPT_HEADERFUNCTION && OPT_XFERINFOFUNCTION == CURLOPT_XFERINFOFUNCTION &&
              OPT_POSTFIELDSIZE_LARGE == CURLOPT_POSTFIELDSIZE_LARGE);
static_assert(INFO_RESPONSE_CODE == CURLINFO_RESPONSE_CODE && E_RESOLVE == CURLE_COULDNT_RESOLVE_HOST &&
              E_WRITE == CURLE_WRITE_ERROR && E_TIMEOUT == CURLE_OPERATION_TIMEDOUT &&
              E_SSL_CONNECT == CURLE_SSL_CONNECT_ERROR && E_ABORTED == CURLE_ABORTED_BY_CALLBACK &&
              E_PEER_CERTIFICATE == CURLE_PEER_FAILED_VERIFICATION && GLOBAL_DEFAULT == CURL_GLOBAL_DEFAULT);
#endif

struct Library {
	int (*global_init)(long)                   = nullptr;
	void* (*easy_init)()                       = nullptr;
	int (*easy_setopt)(void*, int, ...)        = nullptr;
	int (*easy_perform)(void*)                 = nullptr;
	int (*easy_getinfo)(void*, int, ...)       = nullptr;
	void (*easy_cleanup)(void*)                = nullptr;
	const char* (*easy_strerror)(int)          = nullptr;
	void* (*slist_append)(void*, const char*)  = nullptr;
	void (*slist_free_all)(void*)              = nullptr;
};

// nullptr when the host has none. Loaded once and kept.
const Library* Load() {
	static const Library* const library = []() -> const Library* {
#if defined(__linux__)
		void* so = dlopen("libcurl.so.4", RTLD_NOW | RTLD_LOCAL);
		if (so != nullptr) {
			static Library l;
			const auto     find = [&](auto& f, const char* name) {
				f = reinterpret_cast<std::remove_reference_t<decltype(f)>>(dlsym(so, name));
				return f != nullptr;
			};
			if (find(l.global_init, "curl_global_init") && find(l.easy_init, "curl_easy_init") &&
			    find(l.easy_setopt, "curl_easy_setopt") && find(l.easy_perform, "curl_easy_perform") &&
			    find(l.easy_getinfo, "curl_easy_getinfo") && find(l.easy_cleanup, "curl_easy_cleanup") &&
			    find(l.easy_strerror, "curl_easy_strerror") && find(l.slist_append, "curl_slist_append") &&
			    find(l.slist_free_all, "curl_slist_free_all") && l.global_init(GLOBAL_DEFAULT) == E_OK) {
				return &l;
			}
		}
#endif
		Log::WriteToConsoleAndLog("web: the system's libcurl (libcurl.so.4) cannot be used, so no web request is sent\n");
		return nullptr;
	}();
	return library;
}
} // namespace Curl

struct Transfer {
	const Call*           call = nullptr;
	Answer                answer;
	bool                  too_large = false;
	std::function<bool()> cancelled;
};

size_t OnBody(char* data, size_t size, size_t count, void* user) {
	auto&      t = *static_cast<Transfer*>(user);
	const auto n = size * count;
	if (n > kMaxBody - t.answer.body.size()) {
		t.too_large = true;
		return 0;
	}
	t.answer.body.append(data, n);
	return n;
}

size_t OnHeader(char* data, size_t size, size_t count, void* user) {
	auto&                  t = *static_cast<Transfer*>(user);
	const std::string_view line(data, size * count);
	if (line.starts_with("HTTP/")) {
		t.answer.headers.clear(); // after a redirect or an interim answer
	}
	if (line.size() > kMaxHeaders - std::min(kMaxHeaders, t.answer.headers.size())) {
		t.too_large = true;
		return 0;
	}
	if (line != "\r\n") {
		t.answer.headers.append(line);
	}
	return line.size();
}

int OnProgress(void* user, int64_t, int64_t, int64_t, int64_t) {
	return static_cast<Transfer*>(user)->cancelled() ? 1 : 0;
}

bool IsLine(std::string_view s) {
	return s.find_first_of(std::string_view("\r\n\0", 3)) == std::string_view::npos;
}

Failure FailureOf(int error, bool too_large) {
	switch (error) {
		case Curl::E_OK: return Failure::None;
		case Curl::E_RESOLVE: return Failure::Resolve;
		case Curl::E_TIMEOUT: return Failure::Timeout;
		case Curl::E_SSL_CONNECT:
		case Curl::E_PEER_CERTIFICATE: return Failure::Secure;
		case Curl::E_ABORTED: return Failure::Cancelled;
		case Curl::E_WRITE: return too_large ? Failure::TooLarge : Failure::Connect;
		default: return Failure::Connect;
	}
}

Answer Perform(const Request& request, std::function<bool()> cancelled) {
	Transfer transfer;
	transfer.cancelled = std::move(cancelled);
	const auto* curl   = Curl::Load();
	void*       easy   = curl != nullptr ? curl->easy_init() : nullptr;
	if (easy == nullptr || !IsLine(request.url) || !IsLine(request.method)) {
		if (easy != nullptr) {
			curl->easy_cleanup(easy);
		}
		transfer.answer.failure = Failure::Unavailable;
		return std::move(transfer.answer);
	}
	const auto set = [&](int option, auto value) { return curl->easy_setopt(easy, option, value) == Curl::E_OK; };

	void* headers = nullptr;
	for (const auto& [name, value]: request.headers) {
		if (IsLine(name) && IsLine(value) && !name.empty()) {
			// "Name;" is curl's way to send a header without a value.
			headers = curl->slist_append(headers, (value.empty() ? name + ";" : name + ": " + value).c_str());
		}
	}
	// A body is sent as the title made it: no Expect, no type of curl's own.
	headers = curl->slist_append(headers, "Expect:");
	if (std::none_of(request.headers.begin(), request.headers.end(), [](const auto& h) {
		    return h.first.size() == 12 && (h.first[0] == 'C' || h.first[0] == 'c') && h.first.substr(1) == "ontent-Type";
	    })) {
		headers = curl->slist_append(headers, "Content-Type:");
	}

	bool ok = set(Curl::OPT_PROTOCOLS_STR, "http,https") && set(Curl::OPT_REDIR_PROTOCOLS_STR, "http,https") &&
	          set(Curl::OPT_URL, request.url.c_str()) && set(Curl::OPT_NOSIGNAL, 1L) &&
	          set(Curl::OPT_HTTPHEADER, headers) && set(Curl::OPT_WRITEFUNCTION, &OnBody) &&
	          set(Curl::OPT_WRITEDATA, static_cast<void*>(&transfer)) && set(Curl::OPT_HEADERFUNCTION, &OnHeader) &&
	          set(Curl::OPT_HEADERDATA, static_cast<void*>(&transfer)) &&
	          set(Curl::OPT_XFERINFOFUNCTION, &OnProgress) &&
	          set(Curl::OPT_XFERINFODATA, static_cast<void*>(&transfer)) && set(Curl::OPT_NOPROGRESS, 0L) &&
	          set(Curl::OPT_CONNECTTIMEOUT_MS, static_cast<long>(std::max(request.connect_timeout_ms, 1u))) &&
	          set(Curl::OPT_TIMEOUT_MS, static_cast<long>(std::max(request.timeout_ms, 1u))) &&
	          set(Curl::OPT_FOLLOWLOCATION, request.follow_redirects ? 1L : 0L) && set(Curl::OPT_MAXREDIRS, kRedirects);
	if (!request.user_agent.empty() && IsLine(request.user_agent)) {
		ok = ok && set(Curl::OPT_USERAGENT, request.user_agent.c_str());
	}
	if (request.inflate) {
		ok = ok && set(Curl::OPT_ACCEPT_ENCODING, "gzip, deflate");
	}
	if (request.method == "HEAD") {
		ok = ok && set(Curl::OPT_NOBODY, 1L);
	} else {
		if (!request.body.empty() || request.method == "POST" || request.method == "PUT") {
			ok = ok && set(Curl::OPT_POSTFIELDSIZE_LARGE, static_cast<int64_t>(request.body.size())) &&
			     set(Curl::OPT_POSTFIELDS, request.body.data());
		}
		ok = ok && set(Curl::OPT_CUSTOMREQUEST, request.method.c_str());
	}

	if (ok) {
		const int error         = curl->easy_perform(easy);
		transfer.answer.failure = FailureOf(error, transfer.too_large);
		long status             = 0;
		curl->easy_getinfo(easy, Curl::INFO_RESPONSE_CODE, &status);
		transfer.answer.status = static_cast<int>(status);
		if (error != Curl::E_OK) {
			LOGF("web: %s %s: %s\n", request.method.c_str(), ForLog(request.url).c_str(), curl->easy_strerror(error));
		}
	} else {
		transfer.answer.failure = Failure::Unavailable;
	}
	curl->easy_cleanup(easy);
	curl->slist_free_all(headers);
	return std::move(transfer.answer);
}

const char* Name(Failure failure) {
	switch (failure) {
		case Failure::None: return "answered";
		case Failure::Timeout: return "timed out";
		case Failure::Resolve: return "no such host";
		case Failure::Connect: return "no connection";
		case Failure::Secure: return "no trusted secure connection";
		case Failure::TooLarge: return "answer too large";
		case Failure::Cancelled: return "given up by the title";
		case Failure::Unavailable: return "not sent";
	}
	return "";
}

} // namespace

std::string ForLog(std::string_view url) {
	auto       shown  = std::string(url.substr(0, url.find_first_of("?#")));
	const auto scheme = shown.find("://");
	// user:password@host
	if (scheme != std::string::npos) {
		const auto end = std::min(shown.find('/', scheme + 3), shown.size());
		const auto at  = shown.rfind('@', end);
		if (at != std::string::npos && at > scheme + 2 && at < end) {
			shown.erase(scheme + 3, at - scheme - 2);
		}
	}
	return shown;
}

// Threads for as long as the process runs: they are never joined, and nothing of theirs is destroyed at exit.
class Workers {
public:
	static Workers& Instance() {
		static auto* const workers = new Workers;
		return *workers;
	}

	void Add(std::shared_ptr<Call> call) {
		std::scoped_lock lock(m_mutex);
		m_calls.push_back(std::move(call));
		if (m_idle < m_calls.size() && m_threads < kThreads) {
			m_threads++;
			std::thread([this] { Run(); }).detach();
		}
		m_added.notify_one();
	}

private:
	void Run() {
		for (;;) {
			std::shared_ptr<Call> call;
			{
				std::unique_lock lock(m_mutex);
				m_idle++;
				m_added.wait(lock, [this] { return !m_calls.empty(); });
				m_idle--;
				call = std::move(m_calls.front());
				m_calls.pop_front();
			}
			Answer answer;
			if (call->Cancelled()) {
				answer.failure = Failure::Cancelled;
			} else {
				answer = Perform(call->m_request, [&call] { return call->Cancelled(); });
			}
			static std::atomic_uint32_t logged {0};
			if (logged.fetch_add(1) < 64) {
				Log::WriteToConsoleAndLog(fmt::format("web: {} {}: {}{}, {} bytes\n", call->m_request.method,
				                                      ForLog(call->m_request.url), Name(answer.failure),
				                                      answer.status != 0 ? fmt::format(" {}", answer.status) : "",
				                                      answer.body.size()));
			}
			call->Finish(std::move(answer));
		}
	}

	std::mutex                        m_mutex;
	std::condition_variable           m_added;
	std::deque<std::shared_ptr<Call>> m_calls;
	size_t                            m_idle    = 0;
	int                               m_threads = 0;
};

std::shared_ptr<Call> Start(Request request, std::function<void()> done) {
	auto call             = std::make_shared<Call>();
	call->m_request       = std::move(request);
	call->m_done_callback = std::move(done);
	Workers::Instance().Add(call);
	return call;
}

bool Call::Done() const {
	std::scoped_lock lock(m_mutex);
	return m_done;
}

bool Call::Cancelled() const {
	std::scoped_lock lock(m_mutex);
	return m_cancelled;
}

bool Call::Wait(int64_t microseconds) const {
	std::unique_lock lock(m_mutex);
	if (microseconds < 0) {
		m_changed.wait(lock, [this] { return m_done; });
		return true;
	}
	return m_changed.wait_for(lock, std::chrono::microseconds(microseconds), [this] { return m_done; });
}

void Call::Cancel() {
	std::scoped_lock lock(m_mutex);
	m_cancelled = true;
}

void Call::Finish(Answer answer) {
	std::function<void()> callback;
	{
		std::scoped_lock lock(m_mutex);
		m_answer = std::move(answer);
		m_done   = true;
		callback = std::move(m_done_callback);
	}
	m_changed.notify_all();
	if (callback) {
		callback();
	}
}

} // namespace Libs::Network::Web
