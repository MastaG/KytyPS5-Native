#include "graphics/presentation/link/secret.h"

#include "session/secretFile.h"
#include "transport/ownFile.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <span>
#include <sys/random.h>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>

namespace Libs::Link {

namespace {

bool Make(const std::filesystem::path& file, KytyLink::Error& error) {
	KytyLink::Key                                    key;
	KytyLink::SecretBytes<KytyLink::KEY_BYTES * 2 + 1> text;
	if (getrandom(key.bytes.data(), key.bytes.size(), 0) != static_cast<ssize_t>(key.bytes.size())) {
		error.Set("the system gives no random numbers");
		return false;
	}
	for (size_t i = 0; i < key.bytes.size(); i++) {
		constexpr char DIGITS[] = "0123456789abcdef";
		text.bytes[i * 2]       = static_cast<uint8_t>(DIGITS[key.bytes[i] >> 4u]);
		text.bytes[i * 2 + 1]   = static_cast<uint8_t>(DIGITS[key.bytes[i] & 15u]);
	}
	text.bytes.back() = '\n';
	return KytyLink::WriteOwnFile(file, text.bytes, false, error);
}

} // namespace

bool ReadOrMakeSecret(const std::string& folder, KytyLink::SessionSecret& secret, std::string& why) {
	std::error_code       code;
	const auto            file = std::filesystem::path(folder) / "secret";
	KytyLink::Error       error;
	std::filesystem::create_directories(std::filesystem::path(folder).parent_path(), code);
	(void)mkdir(folder.c_str(), 0700);
	struct stat about {};
	if (lstat(folder.c_str(), &about) != 0 || !S_ISDIR(about.st_mode) || about.st_uid != geteuid() || (about.st_mode & 077) != 0) {
		why = folder + " has to be a folder that only you can read (chmod 700)";
		return false;
	}
	if (!std::filesystem::exists(file, code) && !Make(file, error)) {
		why = file.string() + ": " + error.Text();
		return false;
	}
	if (!KytyLink::ReadSecretFile(file, secret, error)) {
		why = file.string() + ": " + error.Text();
		return false;
	}
	return true;
}

} // namespace Libs::Link
