#include "graphics/presentation/link/secret.h"

#include "session/secretFile.h"

#include <filesystem>
#include <system_error>

namespace Libs::Link {

bool ReadSecret(const Settings& settings, KytyLink::SessionSecret& secret, std::string& why) {
	namespace fs = std::filesystem;
	std::error_code ignored;
	KytyLink::Error error;
	const auto      file = settings.secret.empty() ? fs::path(settings.folder) / "secret" : fs::path(settings.secret);
	secret               = {};
	if (settings.secret.empty() && fs::symlink_status(file, ignored).type() == fs::file_type::not_found) {
		return true;
	}
	if (!KytyLink::ReadSecretFile(file, secret, error)) {
		why = file.string() + ": " + error.Text();
		return false;
	}
	return true;
}

} // namespace Libs::Link
