#ifndef KYTY_GRAPHICS_PRESENTATION_SDR_SCREEN_H_
#define KYTY_GRAPHICS_PRESENTATION_SDR_SCREEN_H_

// A title in SDR on a screen that is in HDR: a console puts the screen in SDR for it ("HDR: on when supported"). gamescope has the same as a setting
// (hdr_content_driven: the screen is in HDR only while a window shows HDR, and HDR stays on offer), which is off until somebody asks.
//
// Kyty finds out that the title shows SDR, and says so once by making a file; kytyps5-run.sh, which has named that file, asks gamescope and takes it back
// when the game has ended. From then on gamescope follows the pictures itself: a title that goes to HDR later gets it.
namespace Libs::Graphics::SdrScreen {

// Whether a title that shows pictures is one in SDR. Not at once: a title in HDR may start with a logo or a film in SDR, and each change of the screen's mode is
// seen. One HDR picture, and there is nothing to ask for: the screen is as it should be.
class Watch {
public:
	static constexpr double kSeconds  = 5.0;
	static constexpr int    kPictures = 60; // (not a single picture that stands while the title loads)

	// A picture of the title's at `at` (seconds). True once: the screen may go to SDR.
	bool Shown(double at, bool hdr) noexcept {
		if (over_) return false;
		if (hdr) {
			over_ = true;
			return false;
		}
		if (pictures_++ == 0) since_ = at;
		if (pictures_ < kPictures || at - since_ < kSeconds) return false;
		return over_ = true;
	}
	[[nodiscard]] bool Over() const noexcept { return over_; }

private:
	double since_    = 0.0;
	int    pictures_ = 0;
	bool   over_     = false;
};

// Every picture of the title's that goes to the screen (not black ones, not Kyty's own), and whether it is shown in HDR. Any thread.
// KYTY_SDR_OUTPUT (read once; on unless 0), and nothing without KYTY_SDR_OUTPUT_FILE, the file to make.
void TitleShown(double at, bool hdr) noexcept;

} // namespace Libs::Graphics::SdrScreen

#endif // KYTY_GRAPHICS_PRESENTATION_SDR_SCREEN_H_
