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
	uint64_t mark = Mixed(Mixed(MarkOfFile(m_settings.list), m_steam.Mark()), m_steam_art.Mark());
	for (const auto& folder: m_folders) {
		mark = Mixed(mark, MarkOfFile(folder));
	}
	return mark;
}

bool MachineTitles::Titles(std::vector<KytyLink::TitleFacts>& titles) {
	const auto steam = m_steam.Facts();
	if (!Look() && m_list.empty() && !steam) {
		return false;
	}
	titles.clear();
	if (steam) {
		titles.push_back(*steam);
		titles.back().art = m_steam_art.Stamps();
	}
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
	if (const auto index = static_cast<size_t>(kind) - 1; SteamHere::Is(title)) {
		if (!m_steam.Facts() || index >= KytyLink::ART_KINDS) {
			return ArtLack::NoArt;
		}
		std::string why;
		const auto  make = [&](PictureSize within, SmallPicture& made, std::string& lacks) { return m_steam_art.Make(kind, within, jpeg, made, lacks); };
		const auto  lack = m_art.Copy(title, kind, size, jpeg, title_runs, m_steam_art.Stamps()[index], make, copy, why);
		SayOnce(why);
		return lack;
	}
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
	if (SteamHere::Is(title)) {
		return m_steam.Start(text);
	}
	(void)Look();
	const auto* one = Find(title);
	return one != nullptr ? m_run.Start(*one, on, before, text) : RunAnswer::NotListed;
}

std::optional<KytyLink::TitlesHere::Ended> MachineTitles::HasEnded(const KytyLink::TitleId& title) {
	return SteamHere::Is(title) ? m_steam.HasEnded() : m_run.HasEnded(title, KytyLink::NowUs());
}

std::optional<KytyLink::TitlesHere::Begun> MachineTitles::Begins() {
	const auto now = m_run.Runs();
	return now && !now->ended ? std::optional(Named(now->title)) : std::nullopt;
}

// KYTY_KYTYLINK=0 for this one, or for all: its script says so.
std::optional<KytyLink::TitlesHere::Begun> MachineTitles::Alone() {
	const auto now = m_run.Runs();
	return now && !now->ended && now->alone ? std::optional(Named(now->title)) : std::nullopt;
}

KytyLink::TitlesHere::Begun MachineTitles::Named(const std::string& title) const {
	Begun begun;
	title.copy(begun.title.data(), begun.title.size() - 1);
	if (const auto* one = Find(begun.title); one != nullptr) {
		one->name.copy(begun.name.data(), begun.name.size() - 1);
	}
	return begun;
}

void MachineTitles::EndFromOutside(const KytyLink::TitleId& title, int process) {
	if (SteamHere::Is(title)) {
		m_steam.EndFromOutside();
	} else {
		m_run.EndFromOutside(title, process, KytyLink::NowUs());
	}
}

void MachineTitles::Log(const char* line) {
	::Log::WriteToConsoleAndLog(fmt::format("KytyLink: {}\n", line));
}

} // namespace Libs::LinkService
