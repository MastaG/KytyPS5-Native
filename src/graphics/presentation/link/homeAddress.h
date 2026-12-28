#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_HOMEADDRESS_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_HOMEADDRESS_H_

#include "transport/address.h"

#include <array>
#include <span>
#include <string>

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
[[nodiscard]] std::array<KytyLink::Address, 2> HomeAddresses(uint16_t port);

} // namespace Libs::Link

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_HOMEADDRESS_H_
