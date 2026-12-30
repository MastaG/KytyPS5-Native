// The full-screen notice (presentation/noticeScreen.h), its QR code, and the presses that stop a setup (presentation/setupPrompt.h).
//   notice_screen_tests [folder]   also writes the pictures it draws there (BMP)
#include "graphics/presentation/noticeScreen.h"
#include "graphics/presentation/qrCode.h"
#include "graphics/presentation/setupPrompt.h"

#include <SDL3/SDL.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>

using namespace Libs::Graphics;

namespace {

void Check(bool value, const std::string& what) {
	if (!value) {
		std::fprintf(stderr, "NoticeScreenTests: failed: %s\n", what.c_str());
		std::exit(1);
	}
}

// The modules' FNV-1a hash for each mask, taken from another encoder (qrcodejs 1.0.0) for the same text, level and mask.
void QrLikeAnotherEncoder() {
	std::string row;
	for (int i = 0; i < 9; i++) row += "line of a longer report, 0123456789";
	const struct {
		std::string text;
		int         size;
		uint64_t    hash[8];
	} cases[] = {
	    {"Kyty", 21, {0xc173ccbb68e7d58f, 0xeeff78e9fd285449, 0x2e93708ff2b5aba5, 0xb8a1e498341a4467, 0x221925293e5d36d9, 0xcb015e3cfa5aa4fb, 0x7010603faa17f44b, 0x374e4384a3599411}},
	    {"KytyPS5-Native report\nPPSA00000 01.000.000\nCrash SIGSEGV at eboot+0x52e709", 33,
	     {0x51f2153e3e367fe5, 0xd8dbae848fb543a3, 0x9fb1c995882c8346, 0x64fe14cfc000b522, 0x821c281a61193cb, 0x82a6d308f63d78a5, 0x53baff3909ba6652, 0x804cfcdd47791b24}},
	    {row, 61, {0x7acf292745e16f8d, 0xf02c5a50f94b26ca, 0x459f472c0fa39a5f, 0x3c53d5a5e372ad89, 0x5f577c51057b0b6b, 0xe5eaca988f4f5072, 0x82b57adc5236b3ed, 0x3f672fc57bd83257}},
	    {std::string(500, 'z'), 77, {0x9b5e5394e98d3bd5, 0xd7030cb5b289cfaa, 0xf92c967bb8a15ee7, 0xccf91784a2851f66, 0x50139c7ebbed6412, 0x9a18a135810c238e, 0xf75466fa064c9d9e, 0x43581e2299e69660}},
	};
	for (const auto& c: cases) {
		for (int mask = 0; mask < 8; mask++) {
			const QrCode code = MakeQrCode(c.text, mask);
			uint64_t     h    = 0xcbf29ce484222325;
			for (const uint8_t d: code.dark) h = (h ^ (d != 0 ? '1' : '0')) * 0x100000001b3;
			Check(code.size == c.size && h == c.hash[mask], "QR code of " + std::to_string(c.text.size()) + " bytes, mask " + std::to_string(mask));
		}
		bool one = false;
		for (int mask = 0; mask < 8; mask++) one = one || MakeQrCode(c.text, mask).dark == MakeQrCode(c.text).dark;
		Check(one, "the chosen mask is one of the eight");
	}
	Check(MakeQrCode(std::string(kQrMaxBytes, 'x')).size == 97 && MakeQrCode(std::string(kQrMaxBytes + 1, 'x')).size == 0, "the longest text");
	Check(MakeQrCode(std::string(kNoticeReportBytes, 'x')).size == 69, "the longest report");
}

NoticeStatus Crash() {
	NoticeStatus s;
	s.present      = true;
	s.state        = "ended";
	s.face         = "crash";
	s.title        = "Your game ran into a problem and had to close.";
	s.note         = "Anything you hadn't saved is lost.";
	s.again        = "Start again";
	s.text         = "It crashed at eboot+0x52e709 (SIGSEGV)";
	s.game         = "Test Game";
	s.game_id      = "PPSA00000";
	s.game_version = "01.000.000";
	s.log          = "Log: ~/.local/share/KytyPS5-Native/logs/PPSA00000.log";
	s.report       = {"Test Game, PPSA00000, 01.000.000", "Ended: SIGSEGV (65) after 1 h 12 min", "At: eboot+0x52e709", "BC-250, kernel 7.3.9", "2026-12-28 01:37"};
	for (int i = 0; i < 40; i++) s.flags.push_back("SOME_LONGER_SWITCH_" + std::to_string(i) + "=1");
	return s;
}

void Report() {
	auto       s = Crash();
	const auto r = NoticeReport(s, "0.3.0 abc1234", "radv Mesa 26.3.2");
	Check(r.size() <= kNoticeReportBytes, "the report fits its code");
	Check(r.rfind("KytyPS5-Native 0.3.0 abc1234\nTest Game, PPSA00000, 01.000.000\n", 0) == 0, "the report begins with the build and the game");
	Check(r.find("\nDriver: radv Mesa 26.3.2\nFlags (without KYTY_): SOME_LONGER_SWITCH_0=1 SOME_LONGER_SWITCH_1=1") != std::string::npos, "driver and flags");
	const auto more = r.rfind(" +");
	Check(more != std::string::npos && r.find(" more in the log") != std::string::npos, "the flags left out are counted");
	size_t in = 0;
	for (size_t at = r.find("SWITCH_"); at != std::string::npos; at = r.find("SWITCH_", at + 1)) in++;
	Check(in + static_cast<size_t>(std::atoi(r.c_str() + more + 2)) == s.flags.size(), "none is lost");
	s.flags.resize(2);
	Check(NoticeReport(s, "0.3.0 abc1234", "").find("more in the log") == std::string::npos, "few flags all fit");
	s.flags.clear();
	Check(NoticeReport(s, "0.3.0 abc1234", "").find("Flags") == std::string::npos, "no flags, no line");
}

void File() {
	const std::string path = "notice_screen_tests.txt";
	std::ofstream(path) << "title=A = B\nstate=ended\ntext=t\nnote=n\nagain=Try again\nface=gpu\ngame=Name\xc2\xae\xe2\x84\xa2\nreport=one\nreport=two\nflag=X=1\npercent=140\nnothing\n";
	const auto s = ReadNotice(path.c_str());
	std::remove(path.c_str());
	Check(s.present && s.title == "A = B" && s.state == "ended" && s.face == "gpu" && s.again == "Try again" && s.game == "Name" && s.percent == 100, "the file's lines");
	Check(s.report.size() == 2 && s.report[1] == "two" && s.flags.size() == 1 && s.flags[0] == "X=1", "report and flag lines");
	Check(!ReadNotice("/nonexistent").present, "no file");
	std::ofstream(path) << "state=running\npercent=-1\n";
	Check(ReadNotice(path.c_str()).percent == -1 && ReadNotice(path.c_str()).left.empty(), "a setup without a percentage yet");
	std::ofstream(path) << "state=running\npercent=30\nleft=about 4 minutes left\n";
	Check(ReadNotice(path.c_str()).left == "about 4 minutes left", "the time left");
	std::remove(path.c_str());
}

// Seconds on the prompt's clock.
constexpr uint64_t At(double s) { return static_cast<uint64_t>(s * 1e9); }

void StopTakesTwoPresses() {
	using P          = SetupPrompt::Press;
	const auto ready = [](bool steam = false) {
		SetupPrompt p(steam);
		p.Runs(true);
		p.Shown(At(10));
		p.PadCame(At(10), 1);
		return p;
	};
	{
		SetupPrompt p(false);
		Check(p.Shows() == NoticePrompt::None && !p.Pressed(At(5), 1, P::No) && p.Shows() == NoticePrompt::None, "nothing before a setup shows");
	}
	auto p = ready();
	Check(p.Shows() == NoticePrompt::Cancel, "the prompt");
	Check(!p.Pressed(At(10.5), 1, P::No) && p.Shows() == NoticePrompt::Cancel, "a press of the first second is not for it");
	Check(!p.Pressed(At(12), 1, P::Yes) && p.Shows() == NoticePrompt::Cancel, "Cross alone does nothing");
	Check(!p.Pressed(At(13), 1, P::No) && p.Shows() == NoticePrompt::Question, "Circle alone only asks");
	Check(!p.Pressed(At(13.2), 1, P::Yes) && p.Shows() == NoticePrompt::Question, "a Cross in the same moment is no answer");
	Check(!p.Pressed(At(14), 1, P::No) && p.Shows() == NoticePrompt::Cancel, "Circle goes on");
	Check(!p.Pressed(At(15), 1, P::Yes) && p.Shows() == NoticePrompt::Cancel, "and the question is gone");
	Check(!p.Pressed(At(16), SetupPrompt::kKeyboard, P::No) && p.Pressed(At(17), SetupPrompt::kKeyboard, P::Yes) && p.Shows() == NoticePrompt::Stopping, "the keyboard: asked, stopped");
	Check(!p.Pressed(At(18), 1, P::No) && !p.Pressed(At(19), 1, P::Yes) && p.Shows() == NoticePrompt::Stopping, "it is stopped once");
	p.Failed();
	Check(p.Shows() == NoticePrompt::Cancel, "a stop that could not be passed on can be tried again");

	p = ready();
	p.Pressed(At(12), 1, P::No);
	p.PadWent(1);
	Check(p.Shows() == NoticePrompt::Question, "a pad that goes away answers nothing");
	p.PadCame(At(20), 2);
	Check(!p.Pressed(At(20), 2, P::Yes) && p.Shows() == NoticePrompt::Question, "nor does a button held while a pad comes");
	Check(p.Pressed(At(21.5), 2, P::Yes), "the other pad answers");

	p = ready();
	p.Pressed(At(12), 1, P::No);
	p.Runs(false);
	Check(p.Shows() == NoticePrompt::None && !p.Pressed(At(13), 1, P::Yes), "it ended while the question was open: nothing to stop");

	p = ready(true);
	p.Pressed(At(12), 1, P::No);
	p.Pressed(At(13), 1, P::Steam);
	Check(p.Shows() == NoticePrompt::Cancel, "Steam's menu opens: the question goes");
	for (int i = 0; i < 4; i++) Check(!p.Pressed(At(15 + 3 * i), 1, i % 2 == 0 ? P::No : P::Yes) && p.Shows() == NoticePrompt::Cancel, "what is pressed in Steam's menu is not for it");
	Check(!p.Pressed(At(30), 1, P::No) && p.Shows() == NoticePrompt::Question, "later it asks again");
	p = ready();
	p.Pressed(At(12), 1, P::Steam);
	p.Pressed(At(13), 1, P::No);
	Check(p.Shows() == NoticePrompt::Question, "without Steam the PS button opens nothing");
}

struct Box {
	int x0 = 1 << 30, y0 = 1 << 30, x1 = -1, y1 = -1;
};
// What is not background within [x0, x1) x [y0, y1).
Box Drawn(SDL_Surface* s, int x0, int y0, int x1, int y1) {
	Box b;
	for (int y = y0; y < y1; y++) {
		for (int x = x0; x < x1; x++) {
			Uint8 r = 0, g = 0, bl = 0, a = 0;
			SDL_ReadSurfacePixel(s, x, y, &r, &g, &bl, &a);
			if (std::abs(r - 22) + std::abs(g - 25) + std::abs(bl - 33) > 60) {
				b.x0 = std::min(b.x0, x), b.y0 = std::min(b.y0, y), b.x1 = std::max(b.x1, x), b.y1 = std::max(b.y1, y);
			}
		}
	}
	return b;
}

void Picture(int w, int h, const char* folder) {
	SDL_Surface*  target   = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_RGBA32);
	SDL_Renderer* renderer = SDL_CreateSoftwareRenderer(target);
	Check(renderer != nullptr, "a software renderer");
	{
		NoticeScreen screen(renderer, KYTY_ASSETS, "0.3.0 abc1234", "radv Mesa 26.3.2");
		auto         s    = Crash();
		const auto   save = [&](const std::string& name) {
			SDL_RenderPresent(renderer);
			if (folder != nullptr) SDL_SaveBMP(target, (std::string(folder) + "/" + name + "-" + std::to_string(w) + "x" + std::to_string(h) + ".bmp").c_str());
		};
		screen.Draw(s, 0);
		save("crash");
		{ // the button prompts: as much room above as below
			const float  pu = static_cast<float>(std::min(w, h * 16 / 9)) / 100, pl = (static_cast<float>(w) - 100 * pu) / 2, pt = (static_cast<float>(h) - 56.25f * pu) / 2;
			const auto   row = [&](float from, float to) { return Drawn(target, static_cast<int>(pl + 8 * pu), static_cast<int>(pt + from * pu), static_cast<int>(pl + 9.5f * pu), static_cast<int>(pt + to * pu)); };
			const Box    ring = row(38.4f, 43.2f);
			const float  above = static_cast<float>(ring.y0) - pt - 37.9f * pu, below = pt + 43.5f * pu - static_cast<float>(ring.y1);
			Check(ring.y1 > ring.y0 && above > 0.9f * pu && std::abs(above - below) < 0.6f * pu, "even room around the button prompts");
		}
		const float u = static_cast<float>(std::min(w, h * 16 / 9)) / 100, left = (static_cast<float>(w) - 100 * u) / 2, top = (static_cast<float>(h) - 56.25f * u) / 2;
		const auto  px = [](float v) { return static_cast<int>(v); };
		const Box   all = Drawn(target, 0, 0, w, h);
		Check(all.x0 >= px(left + 7.9f * u) && all.x1 <= px(left + 92.1f * u) + 1 && all.y0 >= px(top + 4.5f * u) && all.y1 <= px(top + 51.4f * u) + 1, "margins all round");
		const Box cat = Drawn(target, 0, 0, w, px(top + 20.4f * u));
		Check(cat.x0 < px(left + 12 * u) && cat.x1 < px(left + 30 * u) && cat.x1 > px(left + 22 * u), "the cat stands at the left");
		const Box qr = Drawn(target, px(left + 74 * u), px(top + 33 * u), w, h);
		Check(std::abs(qr.x1 - qr.x0 - px(16.5f * u)) <= 2 && std::abs(qr.y1 - qr.y0 - px(16.5f * u)) <= 2, "the QR code's card, clear of the text");
		for (const char* face: {"memory", "gpu", "missing"}) {
			s.face = face;
			screen.Draw(s, 0);
			save(face);
		}
		s.face = "crash";
		s.game = "The Very Long Name of a Game That Goes On: Remastered Definitive Edition";
		s.text = "Its GPU work could not be submitted (a graphics command buffer Kyty cannot run), and more words than two lines can hold follow here to the end";
		screen.Draw(s, 0);
		save("long");
		Check(Drawn(target, px(left + 73.7f * u), px(top + 35.5f * u), px(left + 75.3f * u), h).x1 < 0, "long words end before the QR code");
		s.face = "../crash";
		s.game = "\xe3\x82\xb2\xe3\x83\xbc\xe3\x83\xa0";
		screen.Draw(s, 0);
		s         = {};
		s.present = true;
		s.title   = "Setting up HLX DLSS (one time)";
		s.text    = "shaders 160/389";
		s.note    = "This happens once. The game starts by itself when it is done.";
		s.percent = 30;
		// What is drawn between two heights, in hundredths of the picture's width from its top, left of the percentage.
		const auto rows = [&](float from, float to) { return Drawn(target, px(left), px(top + from * u), px(left + 68 * u), px(top + to * u)); };
		const auto inside = [&](const char* what) {
			const Box b = Drawn(target, 0, 0, w, h);
			Check(b.x0 >= px(left + 7.9f * u) && b.x1 <= px(left + 92.1f * u) + 1 && b.y0 >= px(top + 4.5f * u) && b.y1 <= px(top + 51.4f * u) + 1, std::string("margins: ") + what);
		};
		screen.Draw(s, 0, NoticePrompt::Cancel);
		save("setup-no-time");
		inside("without a time");
		const float bar = 34.8f; // (one line each of headline and step)
		Check(rows(bar + 1.2f, bar + 4.6f).x1 < 0, "no time, no words for it");
		s.left = "about 3 minutes left";
		screen.Draw(s, 0, NoticePrompt::Cancel);
		save("setup-running");
		inside("with a time");
		Check(rows(bar + 1.2f, bar + 4.6f).x1 > px(left + 20 * u), "the time below the bar");
		s.title = "Building HLX DLSS for Vulkan (one time)"; // (two lines)
		screen.Draw(s, 0, NoticePrompt::Cancel);
		save("setup-long");
		inside("a long headline");
		s.title = "Setting up HLX DLSS (one time)";
		screen.Draw(s, 0, NoticePrompt::Question);
		save("setup-question");
		inside("the question");
		const Box ask = rows(42, 48);
		Check(ask.x0 < px(left + 9 * u) && ask.x1 > px(left + 20 * u), "both answers");
		Check(rows(bar + 1.2f, bar + 4.6f).x1 > px(left + 20 * u), "the time stays while it asks");
		// Another pad's letters, and the keyboard's keys.
		for (const auto& [name, keys]: {std::pair<const char*, NoticeKeys> {"setup-question-letters", {"A", "B"}}, {"setup-question-keyboard", {"Enter", "Esc"}}}) {
			screen.Draw(s, 0, NoticePrompt::Question, keys);
			save(name);
			inside(name);
			const Box other = rows(42, 48);
			Check(other.x1 >= ask.x1 - px(u) && (keys.yes.size() == 1 || other.x1 > ask.x1 + px(2 * u)), std::string("the prompts: ") + name);
		}
		screen.Draw(s, 0, NoticePrompt::Stopping);
		save("setup-stopping");
		Check(rows(42, 48).x1 < 0, "nothing to press while it stops");
		s         = {};
		s.present = true;
		s.state   = "cancelled";
		s.title   = "HLX DLSS is not set up";
		s.text    = "Stopped. It is tried again at the next game start.";
		s.note    = "The game starts now without it.";
		screen.Draw(s, 0);
		save("setup-stopped");
		inside("stopped");
		Check(rows(bar + 1.5f, 52).x1 < 0, "no bar and no prompts after it");
	}
	SDL_DestroyRenderer(renderer);
	SDL_DestroySurface(target);
}

} // namespace

int main(int argc, char** argv) {
	QrLikeAnotherEncoder();
	Report();
	File();
	StopTakesTwoPresses();
	for (const auto& [w, h]: {std::pair {1920, 1080}, {1280, 800}, {3840, 2160}}) Picture(w, h, argc > 1 ? argv[1] : nullptr);
	std::printf("NoticeScreenTests: ok\n");
	return 0;
}
