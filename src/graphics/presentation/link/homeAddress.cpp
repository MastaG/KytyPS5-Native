#include "graphics/presentation/link/homeAddress.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <ifaddrs.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <netinet/in.h>
#include <set>
#include <sstream>
#include <sys/socket.h>
#include <unistd.h>

namespace Libs::Link {

using KytyLink::Address;
using KytyLink::Family;

namespace {

bool IsLinkLocal(const Address& a) {
	return a.family == Family::V4 ? a.bytes[0] == 169 : a.bytes[0] == 0xfe && (a.bytes[1] & 0xc0u) == 0x80;
}

// The cards that lead out of this network, by the kernel's list of ways.
std::set<std::string> LeadingCards() {
	std::set<std::string> cards;
	std::ifstream         ways("/proc/net/route");
	std::string           line;
	std::getline(ways, line); // (its heading)
	while (std::getline(ways, line)) {
		std::istringstream words(line);
		std::string        card, to;
		if (words >> card >> to && to == "00000000") {
			cards.insert(card);
		}
	}
	return cards;
}

} // namespace

bool IsHome(const Address& a) {
	const auto& b = a.bytes;
	switch (a.family) {
		case Family::V4: return b[0] == 10 || (b[0] == 172 && (b[1] & 0xf0u) == 16) || (b[0] == 192 && b[1] == 168) || (b[0] == 169 && b[1] == 254);
		case Family::V6: return (b[0] & 0xfeu) == 0xfc || IsLinkLocal(a);
		default: return false;
	}
}

std::array<Address, 2> ChooseHome(std::span<const Card> cards, uint16_t port) {
	std::array<Address, 2> best;
	std::array<int, 2>     points {};
	for (const auto& card: cards) {
		if (!card.up || card.tunnel || !IsHome(card.address)) {
			continue;
		}
		const size_t i     = card.address.family == Family::V4 ? 0 : 1;
		const int    worth = 1 + (IsLinkLocal(card.address) ? 0 : 2) + (card.leads ? 4 : 0);
		if (worth > points[i]) {
			points[i]    = worth;
			best[i]      = card.address;
			best[i].port = port;
		}
	}
	return best;
}

std::array<Address, 2> OnlyAt(const std::string& address, uint16_t port) {
	std::array<Address, 2> doors;
	const bool             bare = address.find(':') != std::string::npos && address[0] != '['; // an IPv6 one as everybody writes it
	Address                at;
	if (KytyLink::ReadAddress(((bare ? "[" + address + "]" : address) + ":" + std::to_string(port)).c_str(), at)) {
		doors[at.family == Family::V6 ? 1 : 0] = at;
	}
	return doors;
}

std::array<Address, 2> HomeAddresses(uint16_t port) {
	return ChooseHome(HomeCards(), port);
}

bool StillRight(const std::array<Address, 2>& doors, std::span<const Card> cards) {
	const auto best = ChooseHome(cards, 0);
	for (size_t i = 0; i < doors.size(); i++) {
		const bool there = std::any_of(cards.begin(), cards.end(), [&](const Card& c) { return c.up && c.address.IsSameMachine(doors[i]); });
		if (doors[i].family != Family::None ? !there : best[i].family != Family::None) {
			return false;
		}
	}
	return true;
}

int WatchHome() {
	const int   fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK, NETLINK_ROUTE);
	sockaddr_nl of {};
	of.nl_family = AF_NETLINK;
	of.nl_groups = RTMGRP_LINK | RTMGRP_IPV4_IFADDR | RTMGRP_IPV6_IFADDR;
	if (fd >= 0 && bind(fd, reinterpret_cast<const sockaddr*>(&of), sizeof(of)) != 0) {
		close(fd);
		return -1;
	}
	return fd;
}

void TakeHomeNews(int watch) {
	std::array<char, 8192> news;
	ssize_t                got = 0;
	do {
		got = recv(watch, news.data(), news.size(), 0);
	} while (got > 0 || (got < 0 && (errno == ENOBUFS || errno == EINTR))); // (ENOBUFS: there was more than it could keep. That is news as well)
}

std::vector<Card> HomeCards() {
	std::vector<Card> cards;
	ifaddrs*          first = nullptr;
	if (getifaddrs(&first) != 0) {
		return {};
	}
	const auto leading = LeadingCards();
	for (const auto* one = first; one != nullptr; one = one->ifa_next) {
		if (one->ifa_addr == nullptr || (one->ifa_flags & IFF_LOOPBACK) != 0) {
			continue;
		}
		Card card {.name   = one->ifa_name,
		           .up     = (one->ifa_flags & IFF_UP) != 0 && (one->ifa_flags & IFF_RUNNING) != 0,
		           .leads  = leading.contains(one->ifa_name),
		           .tunnel = (one->ifa_flags & IFF_POINTOPOINT) != 0};
		if (one->ifa_addr->sa_family == AF_INET) {
			card.address.family = Family::V4;
			std::memcpy(card.address.bytes.data(), &reinterpret_cast<const sockaddr_in*>(one->ifa_addr)->sin_addr, 4);
		} else if (one->ifa_addr->sa_family == AF_INET6) {
			const auto* at      = reinterpret_cast<const sockaddr_in6*>(one->ifa_addr);
			card.address.family = Family::V6;
			std::memcpy(card.address.bytes.data(), &at->sin6_addr, 16);
			card.address.scope = IsLinkLocal(card.address) ? at->sin6_scope_id : 0;
		} else {
			continue;
		}
		cards.push_back(card);
	}
	freeifaddrs(first);
	return cards;
}

} // namespace Libs::Link
