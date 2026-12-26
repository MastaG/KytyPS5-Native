#ifndef EMULATOR_INCLUDE_EMULATOR_LIBS_WEBCLIENT_H_
#define EMULATOR_INCLUDE_EMULATOR_LIBS_WEBCLIENT_H_

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Web requests of a title (sceHttp, sceHttp2) sent for real, over the host's libcurl. Only with internet access
// (Config::WebRequestsAllowed: KYTY_NET_CONNECTED=1 and KYTY_NET_INTERNET=1); else Start is not called and a title's
// request ends as a timeout. libcurl is loaded at the first request, so Kyty neither needs nor ships it; without it requests fail.
// Certificates are checked against the host's store, whatever the title asks for. Only http and https, also after a
// redirect. The console's sign-in is simulated at most (KYTY_PSN): no real account or token is ever sent.

namespace Libs::Network::Web {

enum class Failure { None, Timeout, Resolve, Connect, Secure, TooLarge, Cancelled, Unavailable };

struct Request {
	std::string                                      method = "GET";
	std::string                                      url;
	std::string                                      user_agent;
	std::vector<std::pair<std::string, std::string>> headers;
	std::string                                      body;
	uint32_t                                         connect_timeout_ms = 30'000;
	uint32_t                                         timeout_ms         = 120'000;
	bool                                             follow_redirects   = true;
	bool                                             inflate            = false;
};

struct Answer {
	Failure     failure = Failure::None;
	int         status  = 0;
	std::string headers; // status line and header lines of the last answer, as received
	std::string body;
};

class Call {
public:
	// The answer once it is there. Wait: at most that long, forever when negative.
	[[nodiscard]] bool Done() const;
	bool               Wait(int64_t microseconds) const;
	// Only after Done or Wait said so; it does not change any more then.
	[[nodiscard]] const Answer& Get() const { return m_answer; }
	void                        Cancel();

private:
	friend std::shared_ptr<Call> Start(Request request, std::function<void()> done);
	friend class Workers;

	void               Finish(Answer answer);
	[[nodiscard]] bool Cancelled() const;

	mutable std::mutex              m_mutex;
	mutable std::condition_variable m_changed;
	Request                         m_request;
	Answer                          m_answer;
	std::function<void()>           m_done_callback;
	bool                            m_done      = false;
	bool                            m_cancelled = false;
};

// Sends the request on one of a few threads; more requests than those wait for their turn. done, when given, is called on
// that thread once the answer is there, also after Cancel.
[[nodiscard]] std::shared_ptr<Call> Start(Request request, std::function<void()> done = {});

// The URL without its query, which can hold a session or an account: for the log.
[[nodiscard]] std::string ForLog(std::string_view url);

} // namespace Libs::Network::Web

#endif /* EMULATOR_INCLUDE_EMULATOR_LIBS_WEBCLIENT_H_ */
