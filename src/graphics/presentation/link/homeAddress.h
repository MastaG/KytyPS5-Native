#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_HOMEADDRESS_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_HOMEADDRESS_H_

#include "transport/address.h"

#include <array>
#include <span>
#include <string>
#include <vector>

// Where KytyLink listens: at this machine's addresses in the home network, and at no other. So a machine that has an address the internet can reach, too, does not
// open a door there.
namespace Libs::Link {

// One address of one of this machine's network cards.
struct Card {
	std::string       name;
	KytyLink::Address address;         // without a port
	bool              up      = false; // connected
	bool              leads   = false; // the way to all other networks goes through it: that is the home network's, and not that of a container or a VPN
	bool              tunnel  = false; // point to point
};

// Addresses that are only valid at home: 10/8, 172.16/12, 192.168/16, 169.254/16, fc00::/7, fe80::/10.
[[nodiscard]] bool IsHome(const KytyLink::Address& address);
// The best of each family (HostSettings::doors), none where there is none.
[[nodiscard]] std::array<KytyLink::Address, 2> ChooseHome(std::span<const Card> cards, uint16_t port);
// The one of KYTY_KYTYLINK_AT, in its family's place. None when that is no address.
[[nodiscard]] std::array<KytyLink::Address, 2> OnlyAt(const std::string& address, uint16_t port);
// This machine's, as they are now.
[[nodiscard]] std::vector<Card>                HomeCards();
[[nodiscard]] std::array<KytyLink::Address, 2> HomeAddresses(uint16_t port);

// Whether these doors are still where they should be: each at a card that is connected, and none missing that there could be now. One that is right stays when a
// better address comes, for apps know it.
[[nodiscard]] bool StillRight(const std::array<KytyLink::Address, 2>& doors, std::span<const Card> cards);
// A descriptor that can be read when a card or an address of this machine has come, gone or changed; -1: the system has none for us. The kernel says it by itself
// (rtnetlink), so nobody has to look again and again.
[[nodiscard]] int WatchHome();
// Reads all of it. What it says is left out: who wants to know looks at HomeCards.
void              TakeHomeNews(int watch);

} // namespace Libs::Link

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_HOMEADDRESS_H_
