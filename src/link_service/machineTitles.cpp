#include "link_service/machineTitles.h"

#include "common/logging/log.h"
#include "transport/sleeper.h"

#include <algorithm>
#include <cstring>
#include <malloc.h>
#include <system_error>
#include <utility>

namespace Libs::LinkService {

using KytyLink::ArtLack;
using KytyLink::RunAnswer;

MachineTitles::MachineTitles(Settings settings): m_settings(std::move(settings)), m_art(m_settings.art), m_run(m_settings.places) {}

void MachineTitles::SayOnce(const std::string& what) {
	if (what != std::exchange(m_said, what) && !what.empty()) {
		::Log::WriteToConsoleAndLog(fmt::format("KytyLink: {}\n", what));
	}
}

bool MachineTitles::Look() {
	const uint64_t mark = MarkOfFile(m_settings.list);
	if (mark == m_mark) {
		return true;
	}
	std::string why;
	auto        list = ReadTitles(m_settings.list, why);
	SayOnce(why);
	if (!list) { // (it is looked at again when it is another file. What was read before stays)
		m_mark = mark;
		return false;
	}
	m_mark = mark;
	m_list = std::move(*list);
	m_folders.clear();
	for (const auto& title: m_list) {
		m_folders.push_back(title.path.parent_path());
	}
	std::sort(m_folders.begin(), m_folders.end());
	m_folders.erase(std::unique(m_folders.begin(), m_folders.end()), m_folders.end());
	(void)malloc_trim(0); // (a long list takes ten times its size while it is read)
	return true;
}

uint64_t MachineTitles::Revision() {
	uint64_t mark = MarkOfFile(m_settings.list);
	for (const auto& folder: m_folders) {
		mark = Mixed(mark, MarkOfFile(folder));
	}
	return mark;
}

bool MachineTitles::Titles(std::vector<KytyLink::TitleFacts>& titles) {
	if (!Look() && m_list.empty()) {
		return false;
	}
	titles.clear();
	for (const auto& title: m_list) {
		KytyLink::TitleFacts facts {.id = title.id, .last_played_s = title.last_played_s, .vr = title.vr};
		std::error_code      error;
		title.name.copy(facts.name.data(), facts.name.size() - 1);
		if (std::filesystem::exists(title.path, error)) {
			facts.art = m_art.Stamps(title);
		} else {
			facts.files = KytyLink::TitleFiles::Away;
		}
		titles.push_back(facts);
	}
	(void)malloc_trim(0); // (archives were open)
	return true;
}

const ListedTitle* MachineTitles::Find(const KytyLink::TitleId& title) const {
	const auto it = std::find_if(m_list.begin(), m_list.end(), [&](const auto& t) { return t.id == title; });
	return it != m_list.end() ? &*it : nullptr;
}

ArtLack MachineTitles::Art(const KytyLink::TitleId& title, KytyLink::ArtKind kind, KytyLink::ArtSize size, bool jpeg, bool title_runs, ArtCopy& copy) {
	const auto* one = Find(title);
	if (one == nullptr) {
		return ArtLack::NoArt;
	}
	std::string why;
	const auto  lack = m_art.Get(*one, kind, size, jpeg, title_runs, copy, why);
	SayOnce(why);
	return lack;
}

RunAnswer MachineTitles::Start(const KytyLink::TitleId& title, KytyLink::PlayOn on, const KytyLink::TitleId& before, KytyLink::LibraryText& text) {
	(void)Look();
	const auto* one = Find(title);
	return one != nullptr ? m_run.Start(*one, on, before, text) : RunAnswer::NotListed;
}

std::optional<KytyLink::TitlesHere::Ended> MachineTitles::HasEnded(const KytyLink::TitleId& title) {
	return m_run.HasEnded(title, KytyLink::NowUs());
}

void MachineTitles::EndFromOutside(const KytyLink::TitleId& title, int process) {
	m_run.EndFromOutside(title, process, KytyLink::NowUs());
}

void MachineTitles::Log(const char* line) {
	::Log::WriteToConsoleAndLog(fmt::format("KytyLink: {}\n", line));
}

} // namespace Libs::LinkService
