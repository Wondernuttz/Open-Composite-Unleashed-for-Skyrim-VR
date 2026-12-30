// The microphone button against a stand-in for SkyrimNet: every order of presses, answers and refusals.
#include "OpenOVR/Misc/Keyboard/KeyboardDictation.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>

using State = KeyboardDictation::State;
using Notice = KeyboardDictation::Notice;

static int checks;
static void Check(bool value, const char* why)
{
	++checks;
	if (!value)
		throw std::runtime_error(why);
}

namespace fake {
std::mutex mutex;
bool installed = true, answerInsideStart = false;
int can = 0, startDelayMs = 0;
int64_t refuse = 0, next = 1, listening = 0;
int starts = 0, stops = 0, cancels = 0, mostAtOnce = 0, seconds = 0;
std::string name;
std::map<int64_t, std::function<void(const char*, int)>> waiting;

int CanListen()
{
	std::lock_guard lock(mutex);
	return can;
}
int64_t Start(const char* plugin, int maxSeconds, const char*, std::function<void(const char*, int)> callback)
{
	int delay;
	{
		std::lock_guard lock(mutex);
		delay = startDelayMs;
	}
	std::this_thread::sleep_for(std::chrono::milliseconds(delay));
	std::unique_lock lock(mutex);
	++starts;
	name = plugin;
	seconds = maxSeconds;
	if (refuse)
		return refuse;
	if (listening)
		return -5;
	const int64_t id = next++;
	if (answerInsideStart) {
		lock.unlock();
		callback("at once", 0);
		return id;
	}
	listening = id;
	waiting[id] = std::move(callback);
	mostAtOnce = (std::max)(mostAtOnce, int(waiting.size()));
	return id;
}
bool Stop(int64_t id)
{
	std::lock_guard lock(mutex);
	++stops;
	if (listening != id)
		return false;
	listening = 0;
	return true;
}
void Answer(int64_t id, const char* text, int status)
{
	std::function<void(const char*, int)> callback;
	{
		std::lock_guard lock(mutex);
		const auto it = waiting.find(id);
		if (it == waiting.end())
			return;
		callback = std::move(it->second);
		waiting.erase(it);
		if (listening == id)
			listening = 0;
	}
	callback(text, status);
}
bool Cancel(int64_t id)
{
	{
		std::lock_guard lock(mutex);
		++cancels;
	}
	Answer(id, "", 2);
	return true;
}
int64_t Last()
{
	std::lock_guard lock(mutex);
	return next - 1;
}
void Reset()
{
	std::lock_guard lock(mutex);
	installed = true;
	answerInsideStart = false;
	can = startDelayMs = 0;
	refuse = listening = 0;
	starts = stops = cancels = mostAtOnce = 0;
	waiting.clear();
}
template <class T>
T Read(T& value)
{
	std::lock_guard lock(mutex);
	return value;
}
template <class T, class V>
void Set(T& value, V to)
{
	std::lock_guard lock(mutex);
	value = to;
}
KeyboardDictation::Api Find()
{
	std::lock_guard lock(mutex);
	return installed ? KeyboardDictation::Api{ CanListen, Start, Stop, Cancel } : KeyboardDictation::Api{};
}
} // namespace fake

template <class Condition>
static void Until(Condition condition, const char* why)
{
	const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (!condition() && std::chrono::steady_clock::now() < end)
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	Check(condition(), why);
}
static void Settle() { std::this_thread::sleep_for(std::chrono::milliseconds(60)); }

struct Fixture {
	KeyboardDictation dictation;
	explicit Fixture(KeyboardDictation::Timing timing = { 10, 150, 5000 })
	    : dictation(fake::Find, timing) {}
	void WaitFor(State state, const char* why)
	{
		Until([&] { return dictation.Look().state == state; }, why);
	}
	void Listen()
	{
		dictation.Open();
		WaitFor(State::Ready, "the button appears");
		dictation.Press();
		WaitFor(State::Listening, "listening begins");
	}
};

static void Visibility()
{
	fake::Reset();
	fake::Set(fake::installed, false);
	{
		Fixture f;
		f.dictation.Open();
		Settle();
		Check(f.dictation.Look().state == State::Hidden, "no button without SkyrimNet");
		f.dictation.Press();
		Settle();
		Check(fake::Read(fake::starts) == 0 && f.dictation.Look().state == State::Hidden, "a hidden button does nothing");
	}
	fake::Reset();
	for (const int error : { -1, -2, -3 }) {
		fake::Set(fake::can, error);
		Fixture f;
		f.dictation.Open();
		Settle();
		Check(f.dictation.Look().state == State::Hidden, "no button while speech-to-text is off or not ready");
		fake::Set(fake::can, 0);
		f.WaitFor(State::Ready, "it appears once speech-to-text is there");
		fake::Set(fake::can, error);
		f.WaitFor(State::Hidden, "and goes away with it");
	}
	for (const int error : { -4, -5, -6 }) {
		fake::Set(fake::can, error);
		Fixture f;
		f.dictation.Open();
		f.WaitFor(State::Ready, "a microphone in use does not hide the button");
	}
	fake::Reset();
	Fixture f;
	Settle();
	Check(f.dictation.Look().state == State::Hidden, "nothing happens before the keyboard opens");
}

static void Speaking()
{
	fake::Reset();
	Fixture f;
	f.Listen();
	Check(fake::Read(fake::name) == "VR keyboard" && fake::Read(fake::seconds) == KeyboardDictation::MAX_SECONDS, "who listens, and how long");
	f.dictation.Press();
	Check(f.dictation.Look().state == State::Writing, "the second press writes at once");
	Until([] { return fake::Read(fake::stops) == 1; }, "and stops the recording");
	fake::Answer(fake::Last(), "Gr\xC3\xBC\xC3\x9F dich", 0);
	Check(f.dictation.TakeText() == L"Gr\u00FC\u00DF dich", "the words arrive, from UTF-8");
	Check(f.dictation.TakeText().empty(), "once");
	Check(f.dictation.Look() == KeyboardDictation::View{ State::Ready, Notice::None }, "ready again");

	f.dictation.Press();
	f.WaitFor(State::Listening, "a second time");
	fake::Answer(fake::Last(), "time is up", 0);
	Check(f.dictation.TakeText() == L"time is up", "the time limit answers without a stop");

	fake::Set(fake::answerInsideStart, true);
	f.dictation.Press();
	Until([&] { return f.dictation.Look().state == State::Ready; }, "an answer before the start returns");
	Settle();
	Check(f.dictation.TakeText() == L"at once" && f.dictation.Look().state == State::Ready, "is taken, and nothing hangs");
	fake::Set(fake::answerInsideStart, false);
	f.dictation.Press();
	f.WaitFor(State::Listening, "and the next one works");
}

static void Notices()
{
	const std::pair<int, Notice> answers[] = { { 1, Notice::NoSpeech }, { 3, Notice::Busy }, { 4, Notice::Failed }, { 99, Notice::Failed } };
	for (const auto& [status, notice] : answers) {
		fake::Reset();
		Fixture f;
		f.Listen();
		fake::Answer(fake::Last(), "ignored", status);
		Check(f.dictation.Look() == KeyboardDictation::View{ State::Ready, notice }, "why there is no text");
		Check(f.dictation.TakeText().empty(), "nothing is typed");
		Until([&] { return f.dictation.Look().notice == Notice::None; }, "the notice goes away");
	}
	for (const int refusal : { -4, -5, -6 }) {
		fake::Reset();
		fake::Set(fake::refuse, refusal);
		Fixture f;
		f.dictation.Open();
		f.WaitFor(State::Ready, "ready");
		f.dictation.Press();
		Until([&] { return f.dictation.Look().notice == Notice::Busy; }, "the microphone is in use");
		fake::Set(fake::refuse, 0);
		f.dictation.Press();
		f.WaitFor(State::Listening, "and the next press works");
	}
	fake::Reset();
	Fixture f({ 10, 150, 50 });
	f.Listen();
	f.dictation.Press();
	Until([&] { return f.dictation.Look().notice == Notice::Failed; }, "no answer is given up");
	Until([] { return fake::Read(fake::cancels) == 1; }, "and cancelled");
}

static void Leaving()
{
	fake::Reset();
	{
		Fixture f;
		f.Listen();
		f.dictation.Close();
		Check(f.dictation.Look().state == State::Hidden, "closed");
		Until([] { return fake::Read(fake::cancels) == 1; }, "closing gives the microphone back");
		Check(f.dictation.TakeText().empty(), "without text");
		f.dictation.Open();
		f.WaitFor(State::Ready, "the next keyboard starts fresh");
		Check(f.dictation.TakeText().empty() && f.dictation.Look().notice == Notice::None, "with nothing left over");
	}
	fake::Reset();
	{
		Fixture f;
		f.Listen();
		f.dictation.Press();
		f.dictation.Press();
		Check(f.dictation.Look().state == State::Ready, "a press while writing gives up");
		Until([] { return fake::Read(fake::cancels) == 1; }, "and cancels");
	}
	fake::Reset();
	fake::Set(fake::startDelayMs, 50);
	{
		Fixture f;
		f.dictation.Open();
		f.WaitFor(State::Ready, "ready");
		f.dictation.Press();
		std::this_thread::sleep_for(std::chrono::milliseconds(15));
		const auto before = std::chrono::steady_clock::now();
		f.dictation.Look();
		f.dictation.TakeText();
		f.dictation.Close();
		Check(std::chrono::steady_clock::now() - before < std::chrono::milliseconds(20), "a slow start never holds a frame");
		Until([] { return fake::Read(fake::cancels) == 1; }, "closed during the start: cancelled as soon as it has begun");
	}
	fake::Reset();
	std::function<void(const char*, int)> late;
	{
		Fixture f;
		f.Listen();
		std::lock_guard lock(fake::mutex);
		late = fake::waiting.begin()->second;
	}
	late("too late", 0); // must not touch freed memory
}

static void Mashing()
{
	fake::Reset();
	Fixture f;
	std::atomic<bool> done = false;
	std::thread answers([&] {
		while (!done) {
			if (fake::Read(fake::listening) == 0)
				fake::Answer(fake::Last(), "x", 0);
			std::this_thread::yield();
		}
	});
	for (int i = 0; i < 20000; ++i) {
		if (i % 97 == 0)
			f.dictation.Close();
		f.dictation.Open();
		f.dictation.Press();
		f.dictation.Look();
		f.dictation.TakeText();
		if (i % 50 == 0)
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	f.dictation.Close();
	Until([] { std::lock_guard lock(fake::mutex); return fake::listening == 0 && fake::waiting.empty(); }, "mashing the button never keeps the microphone");
	done = true;
	answers.join();
	Check(fake::Read(fake::mostAtOnce) <= 2, "nor piles requests up");
	f.Listen();
}

static void Typing()
{
	auto type = [](const std::wstring& spoken, wchar_t before, size_t room, bool* dropped = nullptr) {
		return KeyboardDictation::ForTyping(spoken, before, room, dropped);
	};
	Check(type(L"Iron sword.", 0, 99) == L"Iron sword", "a name has no full stop");
	Check(type(L"I will meet you at dawn.", 0, 99) == L"I will meet you at dawn.", "a sentence keeps it");
	bool dropped = false;
	type(L"Hello there.", 0, 99, &dropped);
	Check(dropped, "and it is said that it was dropped");
	type(L"Hello there", 0, 99, &dropped);
	Check(!dropped, "but only then");
	Check(type(L"Wait. What.", 0, 99) == L"Wait. What.", "so do several");
	Check(type(L"Really?", 0, 99) == L"Really?" && type(L"Wait...", 0, 99) == L"Wait...", "and other marks");
	Check(type(L"  one\r\n\ttwo\x01 three ", 0, 99) == L"one two three", "one line, no control characters");
	Check(type(L"dawn", L'n', 99) == L" dawn" && type(L"dawn", L' ', 99) == L"dawn", "a space where one is needed");
	Check(type(L", dawn", L'n', 99) == L", dawn", "none before a comma");
	Check(type(L"abcdef", 0, 3) == L"abc" && type(L"abc", L'x', 0).empty(), "never more than fits");
	Check(type(L"hi \xD83D\xDE00 there", 0, 99) == L"hi there", "no emoji");
	Check(type(L"", L'x', 99).empty() && type(L" \n ", L'x', 99).empty() && type(L".", 0, 99) == L".", "nothing stays nothing");
}

static void Placing()
{
	const KeyboardRect area{ 120, 12, 784, 536 }, mode{ 120, 76, 220, 32 }, lock{ 784, 76, 120, 32 };
	const std::vector<KeyboardRect> usual = { mode, lock, { 120, 116, 784, 400 } };
	KeyboardRect button = PlaceDictationButton(area, usual, 76, 190, 32);
	Check(button.x == 586 && button.y == 76 && button.w == 190, "left of LOCK, in its row");

	const std::vector<KeyboardRect> moved = { { 120, 76, 600, 32 }, lock, { 120, 116, 784, 400 } };
	button = PlaceDictationButton(area, moved, 76, 190, 32);
	Check(!button.Empty() && button.w == 190 && button.y != 76, "another row when its own is full");
	for (const KeyboardRect& other : moved)
		Check(!button.Overlaps(other, 0), "never over another control");

	const std::vector<KeyboardRect> crowded = { { 120, 12, 700, 536 } };
	button = PlaceDictationButton(area, crowded, 76, 190, 32);
	Check(!button.Empty() && button.w == 48, "the icon alone where the label does not fit");
	Check(PlaceDictationButton(area, { area }, 76, 190, 32).Empty(), "no button without a place");
}

int main()
{
	try {
		Visibility();
		Speaking();
		Notices();
		Leaving();
		Mashing();
		Typing();
		Placing();
		std::printf("PASS: %d keyboard dictation checks\n", checks);
		return 0;
	} catch (const std::exception& e) {
		std::printf("FAIL after %d checks: %s\n", checks, e.what());
		return 1;
	}
}
