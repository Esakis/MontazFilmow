#include "media/FrameIndex.h"
#include "media/SeekIndex.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <limits>
#include <mutex>
#include <thread>
#include <utility>

namespace montaz::media {
namespace {

constexpr std::uint64_t neighborhood = 4;
constexpr std::size_t scanBatch = 8;
constexpr auto noDataDelay = std::chrono::milliseconds(10);

} // namespace

struct FrameIndex::State {
    struct Request {
        Query query;
        std::uint64_t index;
        std::int64_t timeUs;
        std::uint64_t id;
        FrameIndexTag tag;

        FrameIndexResult result(VideoReadStatus status) const
        {
            return {id, tag, status, {}, {}, {}, {}};
        }
    };

    State(std::filesystem::path sourcePath, std::optional<int> streamIndex, FrameIndexMode mode)
        : path(std::move(sourcePath)), streamIndex(streamIndex), mode(mode) {}

    const std::filesystem::path path;
    const std::optional<int> streamIndex;
    const FrameIndexMode mode;
    std::mutex mutex;
    std::condition_variable changed;
    FrameIndexProgress progress;
    std::optional<Request> latest;
    std::optional<Request> pending;
    std::optional<FrameIndexResult> ready;
    std::optional<std::stop_source> active;
    std::uint64_t lastId = 0;
    bool stopped = false;
    std::jthread thread;
};

FrameIndex::FrameIndex(std::filesystem::path path, std::optional<int> streamIndex, FrameIndexMode mode)
    : state_(std::make_unique<State>(std::move(path), streamIndex, mode))
{
    state_->thread = std::jthread([state = state_.get()](std::stop_token stop) {
        run(*state, stop);
    });
}

FrameIndex::~FrameIndex()
{
    shutdown();
}

std::uint64_t FrameIndex::submit(Query query, std::uint64_t index, std::int64_t timeUs,
                                FrameIndexTag tag)
{
    auto& state = *state_;
    const std::lock_guard lock(state.mutex);
    const State::Request request{query, index, timeUs, ++state.lastId, tag};
    state.latest = request;
    state.ready.reset();
    if (state.stopped) {
        state.ready = request.result(VideoReadStatus::Cancelled);
    } else {
        if (state.active) {
            state.active->request_stop();
        }
        state.pending = request;
        state.changed.notify_one();
    }
    return request.id;
}

std::uint64_t FrameIndex::at(std::uint64_t index, FrameIndexTag tag)
{
    return submit(Query::At, index, 0, tag);
}

std::uint64_t FrameIndex::previous(std::uint64_t index, FrameIndexTag tag)
{
    return submit(Query::Previous, index, 0, tag);
}

std::uint64_t FrameIndex::next(std::uint64_t index, FrameIndexTag tag)
{
    return submit(Query::Next, index, 0, tag);
}

std::uint64_t FrameIndex::frameAt(std::int64_t timeUs, FrameIndexTag tag)
{
    return submit(Query::Time, 0, timeUs, tag);
}

std::uint64_t FrameIndex::boundaryAfter(std::uint64_t index, FrameIndexTag tag)
{
    return submit(Query::Boundary, index, 0, tag);
}

std::uint64_t FrameIndex::readFrame(std::uint64_t index, FrameIndexTag tag)
{
    return submit(Query::Image, index, 0, tag);
}

FrameIndexProgress FrameIndex::progress() const
{
    const std::lock_guard lock(state_->mutex);
    return state_->progress;
}

std::optional<FrameIndexResult> FrameIndex::takeResult()
{
    const std::lock_guard lock(state_->mutex);
    if (state_->ready) {
        state_->latest.reset();
    }
    return std::exchange(state_->ready, std::nullopt);
}

void FrameIndex::cancel()
{
    auto& state = *state_;
    {
        const std::lock_guard lock(state.mutex);
        if (state.stopped) {
            return;
        }
        state.stopped = true;
        state.progress.status = VideoReadStatus::Cancelled;
        state.progress.error.clear();
        state.pending.reset();
        if (state.latest) {
            state.ready = state.latest->result(VideoReadStatus::Cancelled);
        }
        if (state.active) {
            state.active->request_stop();
        }
    }
    state.thread.request_stop();
    state.changed.notify_one();
}

void FrameIndex::shutdown()
{
    cancel();
    if (state_->thread.joinable()) {
        state_->thread.join();
    }
}

void FrameIndex::run(State& state, std::stop_token stop)
{
    VideoReader reader;
    std::string fatal;
    try {
        fatal = reader.openInterruptibly(state.path, state.streamIndex, stop).error;
    } catch (const std::exception& error) {
        fatal = error.what();
    }

    const auto publishProgress = [&](VideoReadStatus status) {
        const auto& index = reader.indexData();
        state.progress = {status, index.size(),
            index.complete ? std::optional<std::uint64_t>{index.size()} : std::nullopt,
            fatal.empty() ? index.error : fatal};
    };

    const auto scanOne = [&](std::stop_token token, VideoFrame* decoded = nullptr) {
        const auto status = reader.scanIndex(1, token, true, decoded);
        if (status == VideoReadStatus::Frame && reader.indexData().size() % 128 == 0) {
            const std::lock_guard lock(state.mutex);
            if (!state.stopped) {
                publishProgress(status);
            }
        }
        return status;
    };

    const auto handle = [&](const State::Request& request, std::stop_token token) {
        if (!fatal.empty()) {
            auto result = request.result(VideoReadStatus::Error);
            result.error = fatal;
            return result;
        }

        const auto& index = reader.indexData();
        auto result = request.result(VideoReadStatus::NoData);
        auto target = request.index;
        if (request.query == Query::Time) {
            auto found = index.lookupTime(request.timeUs);
            while (found.status == VideoReadStatus::NoData) {
                const auto status = scanOne(token);
                if (status == VideoReadStatus::Cancelled || status == VideoReadStatus::NoData) {
                    result.status = status;
                    return result;
                }
                found = index.lookupTime(request.timeUs);
            }
            if (!found.index) {
                result.status = found.status;
                result.error = std::move(found.error);
                return result;
            }
            target = *found.index;
        }

        // Najpierw potwierdź klatkę wejściową dla previous/next. Dalsza pozycja
        // jest wiarygodna dopiero, gdy zostanie zdekodowana lub skan dojdzie do EOF.
        VideoFrame decoded;
        const auto ensure = [&](std::uint64_t wanted) {
            while (wanted >= index.size()) {
                auto* image = request.query == Query::Image && wanted == index.size()
                    ? &decoded : nullptr;
                const auto status = scanOne(token, image);
                if (status != VideoReadStatus::Frame) {
                    result.status = status;
                    result.error = index.error;
                    return false;
                }
            }
            return true;
        };
        if (!ensure(target)) {
            return result;
        }
        if (request.query == Query::Previous) {
            if (target == 0) {
                result.status = VideoReadStatus::BeforeFirstFrame;
                return result;
            }
            --target;
        } else if (request.query == Query::Next) {
            if (!ensure(++target)) {
                return result;
            }
        }

        result.status = VideoReadStatus::Frame;
        result.entry = index.entry(static_cast<std::size_t>(target));
        if (request.query == Query::Boundary) {
            if (target + 1 == index.size() && !index.complete) {
                static_cast<void>(scanOne(token));
            }
            index.boundaryAfter(static_cast<std::size_t>(target), result);
        } else if (request.query == Query::Image) {
            auto read = decoded.image
                ? VideoReadResult{VideoReadStatus::Frame, std::move(decoded), {}}
                : reader.seekByIndex(target, token);
            result.status = read.status;
            result.error = std::move(read.error);
            if (read.frame
                && !detail::frameFitsBudget(*read.frame->image, detail::previewFrameBudgetBytes)) {
                result.status = VideoReadStatus::Error;
                result.error = "Rozmiar klatki źródłowej przekracza budżet pamięci podglądu.";
            } else {
                result.frame = std::move(read.frame);
            }
        }
        return result;
    };

    std::uint64_t warmThrough = 0; // Wyłączna granica leniwego uzupełniania prefiksu.
    auto status = fatal.empty() ? VideoReadStatus::NoData : VideoReadStatus::Error;
    std::unique_lock lock(state.mutex);
    while (!state.stopped) {
        publishProgress(status);
        const auto& index = reader.indexData();
        const bool canScan = fatal.empty() && index.error.empty() && !index.complete
            && (state.mode == FrameIndexMode::Background || index.size() < warmThrough);
        if (!state.pending && !canScan) {
            state.changed.wait(lock, [&] { return state.stopped || state.pending; });
            continue;
        }
        const auto request = std::exchange(state.pending, std::nullopt);
        if (request) {
            warmThrough = 0;
        }
        const auto token = state.active.emplace().get_token();
        lock.unlock();
        std::optional<FrameIndexResult> result;
        bool retryLater = false;
        try {
            if (request) {
                result = handle(*request, token);
            } else {
                const auto count = state.mode == FrameIndexMode::Background ? scanBatch
                    : static_cast<std::size_t>(
                        std::min<std::uint64_t>(scanBatch, warmThrough - index.size()));
                retryLater = reader.scanIndex(count, token, true) == VideoReadStatus::NoData;
            }
        } catch (const std::exception& error) {
            fatal = error.what();
            if (request) {
                result = request->result(VideoReadStatus::Error);
                result->error = fatal;
            }
        }
        lock.lock();
        state.active.reset();
        if (state.stopped) {
            break;
        }
        const auto& updated = reader.indexData();
        status = !fatal.empty() || !updated.error.empty() ? VideoReadStatus::Error
            : updated.complete ? VideoReadStatus::EndOfStream
            : updated.size() != 0 ? VideoReadStatus::Frame : VideoReadStatus::NoData;
        if (result && !token.stop_requested()) {
            if (result->status == VideoReadStatus::Frame && result->entry) {
                constexpr auto maxIndex = std::numeric_limits<std::uint64_t>::max();
                warmThrough = std::min(maxIndex - neighborhood - 1, result->entry->presentationIndex)
                    + neighborhood + 1;
            }
            state.ready = std::move(result);
        }
        if (retryLater) {
            publishProgress(status);
            state.changed.wait_for(lock, noDataDelay, [&] { return state.stopped || state.pending; });
        }
    }
}

} // namespace montaz::media
