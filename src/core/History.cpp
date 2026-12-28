#include "core/History.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace montaz::core {
namespace {

// Edycja pojedynczego elementu lub dopisanie na końcu kopiuje tylko zmienione
// bloki. Reszta danych dokumentu może być współdzielona przez wiele stanów.
template <typename T>
class DocumentRows {
public:
    DocumentRows(const std::vector<T>& rows, const DocumentRows* previous)
    {
        constexpr std::size_t blockSize = 64;
        blocks_.reserve((rows.size() + blockSize - 1) / blockSize);
        for (auto first = rows.begin(); first != rows.end();) {
            const auto count = std::min<std::size_t>(rows.end() - first, blockSize);
            const auto last = first + count;
            const auto index = blocks_.size();
            if (previous && index < previous->blocks_.size()
                && std::ranges::equal(first, last, previous->blocks_[index]->begin(),
                                      previous->blocks_[index]->end())) {
                blocks_.push_back(previous->blocks_[index]);
            } else {
                blocks_.push_back(std::make_shared<const std::vector<T>>(first, last));
            }
            first = last;
        }
    }

    [[nodiscard]] std::vector<T> rows() const
    {
        std::size_t count = 0;
        for (const auto& block : blocks_) {
            count += block->size();
        }
        std::vector<T> result;
        result.reserve(count);
        for (const auto& block : blocks_) {
            result.insert(result.end(), block->begin(), block->end());
        }
        return result;
    }

    bool operator==(const DocumentRows&) const = default;

private:
    std::vector<std::shared_ptr<const std::vector<T>>> blocks_;
};

struct DocumentState {
    int schemaVersion;
    Id id;
    Profile profile;
    DocumentRows<Source> sources;
    DocumentRows<Clip> clips;
    DocumentRows<Cue> cues;
    DocumentRows<Track> tracks;
    std::array<DocumentRows<Clip>, 2> videoLayers;

    DocumentRows<VideoTransition> videoTransitions;

    explicit DocumentState(const Project& project, const DocumentState* previous = nullptr)
        : schemaVersion(project.schemaVersion), id(project.id), profile(project.profile),
          sources(project.sources, previous ? &previous->sources : nullptr),
          clips(project.clips, previous ? &previous->clips : nullptr),
          cues(project.cues, previous ? &previous->cues : nullptr),
          tracks(project.tracks, previous ? &previous->tracks : nullptr),
          videoLayers{DocumentRows(project.videoLayers[0], previous ? &previous->videoLayers[0] : nullptr),
                      DocumentRows(project.videoLayers[1], previous ? &previous->videoLayers[1] : nullptr)},
          videoTransitions(project.videoTransitions, previous ? &previous->videoTransitions : nullptr)
    {
    }

    [[nodiscard]] Project project() const
    {
        return {schemaVersion, id, profile, sources.rows(), clips.rows(), cues.rows(), tracks.rows(),
                {videoLayers[0].rows(), videoLayers[1].rows()}, videoTransitions.rows()};
    }

    bool operator==(const DocumentState&) const = default;
};

} // namespace

struct History::Storage {
    std::vector<DocumentState> states;
    std::size_t position = 0;
};

History::History(const Project& initial) : storage_(std::make_unique<Storage>())
{
    storage_->states.reserve(maxStates + 1);
    storage_->states.emplace_back(initial);
}

History::~History() = default;

void History::reset(const Project& initial)
{
    History next(initial);
    storage_.swap(next.storage_);
}

History::ApplyResult History::apply(const Project& candidate)
{
    if (auto validation = validateProject(candidate); !validation) {
        return {false, std::move(validation)};
    }

    auto& [states, position] = *storage_;
    DocumentState next(candidate, &states[position]);
    if (next == states[position]) {
        return {};
    }
    try {
        const Rate fps(candidate.profile.fpsNum, candidate.profile.fpsDen);
        (void)frameIndexAtOrAfter(projectEndTime(candidate), fps);
    } catch (const std::overflow_error&) {
        return {false, {"Koniec projektu przekracza zakres osi klatek."}};
    }

    states.erase(states.begin() + position + 1, states.end());
    states.push_back(std::move(next));
    if (states.size() > maxStates) {
        states.erase(states.begin());
    }
    position = states.size() - 1;
    return {true, {}};
}

bool History::canUndo() const noexcept
{
    return storage_->position > 0;
}

bool History::canRedo() const noexcept
{
    return storage_->position + 1 < storage_->states.size();
}

std::optional<Project> History::undo()
{
    if (!canUndo()) {
        return {};
    }
    auto& [states, position] = *storage_;
    auto project = states[position - 1].project();
    --position;
    return project;
}

std::optional<Project> History::redo()
{
    if (!canRedo()) {
        return {};
    }
    auto& [states, position] = *storage_;
    auto project = states[position + 1].project();
    ++position;
    return project;
}

} // namespace montaz::core
