#include "link_steam/pipewireLibrary.h"

#include <dlfcn.h>

namespace Libs::LinkSteam {

const PipeWire* PipeWire::Get(std::string& why) {
	static const struct Loaded {
		PipeWire functions;
		bool     all = false;

		Loaded() {
			void* library = dlopen("libpipewire-0.3.so.0", RTLD_NOW | RTLD_LOCAL);
			all           = library != nullptr;
#define X(name)                                                                                                        \
	functions.name = library != nullptr ? reinterpret_cast<decltype(functions.name)>(dlsym(library, "pw_" #name)) : nullptr; \
	all            = all && functions.name != nullptr;
			KYTY_PIPEWIRE(X)
#undef X
			if (all) {
				functions.init(nullptr, nullptr);
			}
		}
	} loaded;
	if (!loaded.all) {
		why = "No PipeWire";
		return nullptr;
	}
	return &loaded.functions;
}

} // namespace Libs::LinkSteam
