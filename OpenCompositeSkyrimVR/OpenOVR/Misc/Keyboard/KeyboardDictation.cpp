#include "KeyboardDictation.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cwctype>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

namespace {
using Clock = std::chrono::steady_clock;

// SkyrimNet's PublicSttError and PublicSttStatus.
constexpr int PLAYER_RECORDING = -4;
constexpr int TRANSCRIBED = 0;
constexpr int NO_SPEECH = 1;
constexpr int INTERRUPTED = 3;

// Not available until the player changes something. The errors from PLAYER_RECORDING on pass by themselves.
bool IsLasting(int64_t error) { return error < 0 && error > PLAYER_RECORDING; }

KeyboardDictation::Api FindSkyrimNet()
{
	KeyboardDictation::Api api;
	if (HMODULE module = GetModuleHandleW(L"SkyrimNet.dll")) {
		api.canListen = reinterpret_cast<decltype(api.canListen)>(GetProcAddress(module, "PublicCanListen"));
		api.start = reinterpret_cast<decltype(api.start)>(GetProcAddress(module, "PublicStartListening"));
		api.stop = reinterpret_cast<decltype(api.stop)>(GetProcAddress(module, "PublicStopListening"));
		api.cancel = reinterpret_cast<decltype(api.cancel)>(GetProcAddress(module, "PublicCancelSpeechToText"));
	}
	return api;
}

std::wstring FromUtf8(const char* text)
{
	const int length = text ? MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0) : 0;
	if (length <= 1)
		return {};
	std::wstring wide(size_t(length), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, text, -1, wide.data(), length);
	wide.resize(size_t(length) - 1);
	return wide;
}
} // namespace

// Shared with the worker and with SkyrimNet's callback, either of which may outlive a keyboard.
struct KeyboardDictation::Core {
	std::function<Api()> findApi;
	Timing timing;

	std::mutex mutex;
	std::condition_variable wake;
	std::thread worker;
	bool quit = false;

	bool open = false;
	State state = State::Hidden;
	Notice notice = Notice::None;
	Clock::time_point noticeUntil{};
	Clock::time_point nextCheck{};
	Clock::time_point deadline{};
	std::wstring text;

	// Every press of a ready button is a new session. An answer to an older one is ignored.
	uint64_t session = 0;
	uint64_t startedSession = 0;
	uint64_t answeredSession = 0;
	int64_t request = 0; // accepted and not answered yet; belongs to startedSession
	bool stopWanted = false;

	bool Running() const { return state == State::Starting || state == State::Listening || state == State::Writing; }

	void EndSession(Notice why)
	{
		++session;
		stopWanted = false;
		state = open ? State::Ready : State::Hidden;
		notice = why;
		noticeUntil = Clock::now() + std::chrono::milliseconds(timing.noticeMs);
	}

	void OnAnswer(uint64_t answered, const char* spoken, int status)
	{
		std::lock_guard lock(mutex);
		answeredSession = answered;
		if (startedSession == answered)
			request = 0;
		if (session != answered || !Running())
			return;
		std::wstring words = status == TRANSCRIBED ? FromUtf8(spoken) : std::wstring();
		const bool heard = !words.empty();
		if (heard)
			text = text.empty() ? std::move(words) : text + L" " + words;
		EndSession(heard                             ? Notice::None
		        : status == NO_SPEECH
		            || status == TRANSCRIBED ? Notice::NoSpeech
		        : status == INTERRUPTED      ? Notice::Busy
		                                            : Notice::Failed);
		wake.notify_all();
	}

	static void Work(const std::shared_ptr<Core>& core)
	{
		std::unique_lock lock(core->mutex);
		while (!core->quit)
			core->Step(core, lock);
		if (core->request > 0) {
			const Api api = core->findApi();
			const int64_t id = core->request;
			lock.unlock();
			if (api.Complete())
				api.cancel(id);
		}
	}

	// One call into SkyrimNet, without the lock, or a wait.
	void Step(const std::shared_ptr<Core>& self, std::unique_lock<std::mutex>& lock)
	{
		const auto now = Clock::now();
		if (Running() && now >= deadline)
			EndSession(Notice::Failed);

		if (request > 0 && startedSession != session) {
			const int64_t id = request;
			request = 0;
			lock.unlock();
			if (const Api api = findApi(); api.Complete())
				api.cancel(id);
			lock.lock();
			return;
		}
		if (request > 0 && stopWanted) {
			const int64_t id = request;
			stopWanted = false;
			lock.unlock();
			// False when the time limit was faster; the answer comes either way.
			if (const Api api = findApi(); api.Complete())
				api.stop(id);
			lock.lock();
			return;
		}
		if (state == State::Starting && startedSession != session) {
			const uint64_t mine = startedSession = session;
			lock.unlock();
			const Api api = findApi();
			int64_t result = -2;
			if (api.Complete()) {
				result = api.start("VR keyboard", MAX_SECONDS, nullptr,
				    [self, mine](const char* spoken, int status) { self->OnAnswer(mine, spoken, status); });
			}
			lock.lock();
			if (result > 0) {
				if (answeredSession != mine)
					request = result;
				if (session == mine && state == State::Starting)
					state = State::Listening;
			} else if (session == mine) {
				EndSession(IsLasting(result) ? Notice::Failed : Notice::Busy);
				nextCheck = {}; // hides the button at once if it is of no use any more
			}
			return;
		}
		if (open && !Running() && now >= nextCheck) {
			nextCheck = now + std::chrono::milliseconds(timing.checkMs);
			lock.unlock();
			const Api api = findApi();
			const bool usable = api.Complete() && !IsLasting(api.canListen());
			lock.lock();
			if (open && !Running())
				state = usable ? State::Ready : State::Hidden;
			return;
		}

		if (Running())
			wake.wait_until(lock, deadline);
		else if (open)
			wake.wait_until(lock, nextCheck);
		else
			wake.wait(lock);
	}
};

KeyboardDictation::KeyboardDictation(std::function<Api()> findApi, Timing timing)
    : core(std::make_shared<Core>())
{
	core->findApi = std::move(findApi);
	core->timing = timing;
}

KeyboardDictation::~KeyboardDictation()
{
	{
		std::lock_guard lock(core->mutex);
		core->quit = true;
		++core->session;
	}
	core->wake.notify_all();
	if (core->worker.joinable())
		core->worker.join();
}

KeyboardDictation& KeyboardDictation::Shared()
{
	static KeyboardDictation* shared = new KeyboardDictation(FindSkyrimNet, Timing{});
	return *shared;
}

void KeyboardDictation::Open()
{
	{
		std::lock_guard lock(core->mutex);
		if (core->open)
			return;
		// No thread for players without SkyrimNet.
		if (!core->worker.joinable()) {
			if (!core->findApi().Complete())
				return;
			try {
				core->worker = std::thread([shared = core] { Core::Work(shared); });
			} catch (const std::system_error&) {
				return;
			}
		}
		core->open = true;
		core->nextCheck = {};
	}
	core->wake.notify_all();
}

void KeyboardDictation::Close()
{
	{
		std::lock_guard lock(core->mutex);
		if (!core->open)
			return;
		core->open = false;
		core->EndSession(Notice::None);
		core->text.clear();
	}
	core->wake.notify_all();
}

void KeyboardDictation::Press()
{
	{
		std::lock_guard lock(core->mutex);
		const auto answerTime = std::chrono::milliseconds(core->timing.answerMs);
		switch (core->state) {
		case State::Hidden:
			return;
		case State::Ready:
			++core->session;
			core->stopWanted = false;
			core->state = State::Starting;
			core->notice = Notice::None;
			core->deadline = Clock::now() + std::chrono::seconds(MAX_SECONDS) + answerTime;
			break;
		case State::Listening:
			core->stopWanted = true;
			core->state = State::Writing;
			core->deadline = Clock::now() + answerTime;
			break;
		case State::Starting:
		case State::Writing:
			core->EndSession(Notice::None);
			break;
		}
	}
	core->wake.notify_all();
}

KeyboardDictation::View KeyboardDictation::Look() const
{
	std::lock_guard lock(core->mutex);
	const bool noticing = core->state == State::Ready && Clock::now() < core->noticeUntil;
	return { core->state, noticing ? core->notice : Notice::None };
}

std::wstring KeyboardDictation::TakeText()
{
	std::lock_guard lock(core->mutex);
	return std::exchange(core->text, {});
}

std::wstring KeyboardDictation::ForTyping(const std::wstring& spoken, wchar_t before, size_t room, bool* droppedStop)
{
	std::wstring line;
	int words = 0;
	for (const wchar_t ch : spoken) {
		if (ch >= 0xD800 && ch <= 0xDFFF)
			continue; // outside the BMP: neither the game's text fields nor our fonts have it
		if (std::iswspace(ch) || std::iswcntrl(ch)) {
			if (!line.empty() && line.back() != L' ')
				line += L' ';
			continue;
		}
		if (line.empty() || line.back() == L' ')
			++words;
		line += ch;
	}
	if (!line.empty() && line.back() == L' ')
		line.pop_back();
	const bool drop = words <= 4 && line.size() > 1 && line.back() == L'.' && line.find(L'.') == line.size() - 1;
	if (drop)
		line.pop_back();
	if (droppedStop)
		*droppedStop = drop;
	if (!line.empty() && before != 0 && !std::iswspace(before) && !std::iswpunct(line.front()))
		line.insert(line.begin(), L' ');
	if (line.size() > room)
		line.resize(room);
	return line;
}

KeyboardRect PlaceDictationButton(const KeyboardRect& area, const std::vector<KeyboardRect>& taken,
    int row, int labelledWidth, int height)
{
	constexpr int GAP = 8;
	constexpr int STEP = 4;
	const int iconWidth = height + height / 2;
	for (const int width : { labelledWidth, iconWidth }) {
		auto inRow = [&](int y) -> KeyboardRect {
			if (y < area.y || y + height > area.y + area.h)
				return {};
			for (int x = area.x + area.w - width; x >= area.x; x -= STEP) {
				const KeyboardRect place{ x, y, width, height };
				if (std::none_of(taken.begin(), taken.end(),
				        [&](const KeyboardRect& other) { return place.Overlaps(other, GAP); }))
					return place;
			}
			return {};
		};
		if (const KeyboardRect place = inRow(row); !place.Empty())
			return place;
		for (int y = area.y; y + height <= area.y + area.h; y += STEP) {
			if (const KeyboardRect place = inRow(y); !place.Empty())
				return place;
		}
	}
	return {};
}
