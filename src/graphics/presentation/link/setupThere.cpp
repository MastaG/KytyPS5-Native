#include "graphics/presentation/link/setupThere.h"

#include "graphics/presentation/link/settings.h"
#include "session/titleAtService.h"

#include <cstdio>
#include <string_view>

namespace Libs::Link {

struct SetupThere::Inside {
	KytyLink::TitleAtService library;
	bool                     ends = false;
};

SetupThere::SetupThere(const char* title) {
	const Settings&  settings = Libs::Link::Asked();
	KytyLink::Attach attach;
	std::string_view(title != nullptr ? title : "").copy(attach.title.data(), attach.title.size() - 1);
	if (!settings.on || !settings.service || !KytyLink::IsTitleId(attach.title)) {
		return;
	}
	auto            inside = std::make_unique<Inside>();
	KytyLink::Error error;
	if (!inside->library.Begin({.socket = settings.folder + "/title", .attach = attach}, error)) {
		std::fprintf(stderr, "progress screen: KytyLink's service is not told of the set-up: %s\n", error.Text());
		return;
	}
	inside->library.Say({}); // (it loads, and no app can see it yet)
	m_inside = std::move(inside);
}

SetupThere::~SetupThere() {
	if (m_inside) {
		m_inside->library.End({.why = m_inside->ends ? KytyLink::RunEnd::Quit : KytyLink::RunEnd::Unknown, .goes_on = !m_inside->ends});
	}
}

bool SetupThere::Asked() {
	KytyLink::LibraryText who {};
	if (!m_inside || !m_inside->library.Asked(who)) {
		return false;
	}
	std::fprintf(stderr, "progress screen: '%s' closes the title\n", who.data());
	return m_inside->ends = true;
}

} // namespace Libs::Link
