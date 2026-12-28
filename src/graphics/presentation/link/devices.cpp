#include "graphics/presentation/link/devices.h"

#include "transport/ownFile.h"

#include <algorithm>
#include <memory>
#include <sstream>

namespace Libs::Link {

using namespace KytyLink;

namespace {

constexpr size_t MOST_KIND  = 16;
constexpr size_t SEEN_BYTES = KnownDevices::MAX * (KEY_BYTES * 2 + 1 + 20 + 1 + MOST_KIND + 1);

} // namespace

// A line for each: its key, when, and what it is. What cannot be read is as if it was not there: it is only for looking at.
std::map<std::string, Devices::Seen> Devices::ReadSeen() const {
	std::map<std::string, Seen> out;
	std::vector<uint8_t>        bytes(SEEN_BYTES);
	size_t                      size = 0;
	Error                       error;
	if (ReadOwnFile(m_seen, bytes, size, error) == FileIs::Read) {
		std::istringstream in(std::string(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(size)));
		std::string        key;
		for (Seen seen; in >> key >> seen.at_s >> seen.kind;) {
			out[key] = seen;
		}
	}
	return out;
}

void Devices::WriteSeen(const std::map<std::string, Seen>& seen) const {
	std::string text;
	for (const auto& [key, s]: seen) {
		text += key + " " + std::to_string(s.at_s) + " " + (s.kind.empty() ? "-" : s.kind.substr(0, MOST_KIND)) + "\n";
	}
	Error error;
	(void)WriteOwnFile(m_seen, {reinterpret_cast<const uint8_t*>(text.data()), text.size()}, true, error);
}

// Only of those that are paired: so there are never more of them than the library's list has room for.
void Devices::Note(int64_t now_s) {
	if (!m_here || m_here->id.empty()) {
		return;
	}
	auto  known = std::make_unique<KnownDevices>();
	Error error;
	if (known->Load(m_known, error) != FileIs::Read) {
		return;
	}
	auto seen        = ReadSeen();
	seen[m_here->id] = {now_s, m_here->kind};
	std::erase_if(seen, [&known](const auto& s) {
		PublicKey key;
		return !ReadKey(s.first, key) || known->Find(key) == nullptr;
	});
	WriteSeen(seen);
}

void Devices::Came(const std::optional<PublicKey>& key, const std::string& name, const std::string& kind, int64_t now_s) {
	std::lock_guard lock(m_mutex);
	m_here = LinkedDevice {.id = key ? std::string(TextOf(*key).data()) : "", .name = name, .kind = kind, .connected = true, .seen_s = now_s};
	Note(now_s);
}

void Devices::Gone(int64_t now_s) {
	std::lock_guard lock(m_mutex);
	Note(now_s);
	m_here.reset();
}

std::vector<LinkedDevice> Devices::List() {
	std::lock_guard           lock(m_mutex);
	std::vector<LinkedDevice> out;
	auto                      known = std::make_unique<KnownDevices>();
	Error                     error;
	if (known->Load(m_known, error) == FileIs::Read) {
		auto seen = ReadSeen();
		for (const auto& device: known->All()) {
			LinkedDevice d {.id = TextOf(device.key).data(), .name = device.name.data(), .kind = {}, .seen_s = static_cast<int64_t>(device.paired_s)};
			if (const auto s = seen.find(d.id); s != seen.end()) {
				d.kind   = s->second.kind != "-" ? s->second.kind : "";
				d.seen_s = std::max(d.seen_s, s->second.at_s);
			}
			d.connected = m_here && m_here->id == d.id;
			out.push_back(std::move(d));
		}
	}
	if (m_here && std::none_of(out.begin(), out.end(), [](const auto& d) { return d.connected; })) {
		out.push_back(*m_here);
	}
	std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.connected != b.connected ? a.connected : a.name < b.name; });
	return out;
}

Devices::Removed Devices::Remove(const std::string& id, std::string& why) {
	std::lock_guard lock(m_mutex);
	auto            known = std::make_unique<KnownDevices>();
	PublicKey       key;
	Error           error;
	if (!ReadKey(id, key) || known->Load(m_known, error) != FileIs::Read || !known->Remove(key)) {
		why = error.Any() ? error.Text() : "it is not on the list";
		return Removed::No;
	}
	if (!known->Store(m_known, error)) {
		why = error.Text();
		return Removed::No;
	}
	auto seen = ReadSeen();
	if (seen.erase(id) != 0) {
		WriteSeen(seen);
	}
	const bool here = m_here && m_here->id == id;
	return here ? Removed::Connected : Removed::Yes;
}

} // namespace Libs::Link
