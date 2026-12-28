#pragma once

#include <filesystem>
#include <stop_token>

#include <QImage>

namespace montaz::media {

[[nodiscard]] bool isStillImagePath(const std::filesystem::path& path);
[[nodiscard]] QImage readStillImage(const std::filesystem::path& path, std::stop_token stop = {});

} // namespace montaz::media
