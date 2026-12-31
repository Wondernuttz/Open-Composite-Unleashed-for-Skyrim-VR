#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

/**
 * Speaking instead of typing on the VR keyboard, through the speech-to-text SkyrimNet offers other plugins.
 *
 * SkyrimNet is optional: without it, with an older version, or with its speech-to-text off, the state stays Hidden and
 * the keyboard looks as it always did. SkyrimNet is only called on a worker thread, so no frame waits for it.
 */
class KeyboardDictation {
public:
	enum class State { Hidden, Ready, Starting, Listening, Writing };
	enum class Notice { None, NoSpeech, Busy, Failed };

	struct View {
		State state = State::Hidden;
		Notice notice = Notice::None; // only while Ready, for a moment
		bool operator==(const View& other) const { return state == other.state && notice == other.notice; }
		bool operator!=(const View& other) const { return !(*this == other); }
	};

	// SkyrimNet's exports; see "speech-to-text" in its PublicAPI.h.
	struct Api {
		int (*canListen)() = nullptr;
		int64_t (*start)(const char* pluginName, int maxSeconds, const char* hint,
		    std::function<void(const char* text, int status)> callback) = nullptr;
		bool (*stop)(int64_t request) = nullptr;
		bool (*cancel)(int64_t request) = nullptr;
		bool Complete() const { return canListen && start && stop && cancel; }
	};

	struct Timing {
		int checkMs = 1000; // how often availability is asked while the keyboard is open
		int noticeMs = 2500;
		int answerMs = 60000; // a transcript that takes longer is given up
	};

	static constexpr int MAX_SECONDS = 60;

	explicit KeyboardDictation(std::function<Api()> findApi, Timing timing);
	~KeyboardDictation();
	KeyboardDictation(const KeyboardDictation&) = delete;
	KeyboardDictation& operator=(const KeyboardDictation&) = delete;

	// The one of this process. Never destroyed: the game exits without unloading us.
	static KeyboardDictation& Shared();

	void Open(); // the keyboard is on screen
	void Close(); // it is gone: whatever was running is dropped
	void Press(); // the button: start, stop and write, or give up while writing
	View Look() const;
	std::wstring TakeText(); // what was said since the last call

	/**
	 * What to type for `spoken`: one line, no control characters, at most `room` characters. A space goes in front when
	 * the character before the caret needs one. A phrase of up to four words loses its full stop: it is a name or a
	 * search, not a sentence. `droppedStop` says so, for when more is said after it.
	 */
	static std::wstring ForTyping(const std::wstring& spoken, wchar_t before, size_t room, bool* droppedStop = nullptr);

private:
	struct Core;
	std::shared_ptr<Core> core;
};

struct KeyboardRect {
	int x = 0, y = 0, w = 0, h = 0;
	bool Empty() const { return w <= 0 || h <= 0; }
	bool Contains(int px, int py) const { return px >= x && px < x + w && py >= y && py < y + h; }
	bool Overlaps(const KeyboardRect& other, int gap) const
	{
		return x < other.x + other.w + gap && other.x < x + w + gap
		    && y < other.y + other.h + gap && other.y < y + h + gap;
	}
};

/**
 * A free place for the microphone button. Keyboard Studio layouts may put anything anywhere, so it is searched: in
 * `row` (where LOCK is) from the right, then in every other row; with its label first, then as an icon only. Empty when
 * there is none.
 */
KeyboardRect PlaceDictationButton(const KeyboardRect& area, const std::vector<KeyboardRect>& taken,
    int row, int labelledWidth, int height);
