#pragma once

#include "evision/core/Frame.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace evision::input {

/// Decoded still image in the canonical frame representation.
/// Pixels are top-down, tightly packed RGB24.
struct DecodedImage {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    core::PixelFormat format = core::PixelFormat::Unknown;
    std::shared_ptr<const std::vector<std::byte>> bytes;
};

/// Decodes JPEG, PNG, BMP and PNM files into `DecodedImage`.
///
/// This is the only translation unit that includes the vendored stb_image
/// decoder (third_party/stb). Keeping it behind this function lets a platform
/// decoder replace it without touching ImageSource or InputManager.
[[nodiscard]] bool decodeImageFile(const std::string& path,
                                   DecodedImage& out,
                                   std::string& error);

} // namespace evision::input
