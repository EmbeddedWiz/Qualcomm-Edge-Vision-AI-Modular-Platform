#include "backends/image/ImageDecoder.h"

#include <cstring>
#include <limits>
#include <string>
#include <vector>

// stb_image is vendored in third_party/stb (public domain / MIT). Only the
// formats named in the project image requirements are compiled in.
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wsign-conversion"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wold-style-cast"
#endif

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_BMP
#define STBI_ONLY_PNM
#include "stb_image.h"

#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace evision::input {
namespace {

std::string failureReason()
{
    const char* reason = stbi_failure_reason();
    return reason != nullptr ? std::string(reason) : std::string("unknown decoder error");
}

} // namespace

bool decodeImageFile(const std::string& path, DecodedImage& out, std::string& error)
{
    out = DecodedImage{};
    error.clear();

    if (path.empty()) {
        error = "image path is empty";
        return false;
    }

    int width = 0;
    int height = 0;
    int channels = 0;
    // Force RGB24: the pipeline has one canonical CPU layout and does not
    // need an alpha channel for still images.
    stbi_uc* pixels = stbi_load(path.c_str(), &width, &height, &channels, 3);
    if (pixels == nullptr) {
        error = "cannot decode '" + path + "': " + failureReason();
        return false;
    }

    if (width <= 0 || height <= 0) {
        stbi_image_free(pixels);
        error = "decoded image has invalid dimensions";
        return false;
    }

    const auto w = static_cast<std::uint32_t>(width);
    const auto h = static_cast<std::uint32_t>(height);
    constexpr std::size_t kChannels = 3;
    const std::size_t maxBytes = std::numeric_limits<std::size_t>::max();
    if (w > maxBytes / h || static_cast<std::size_t>(w) * h > maxBytes / kChannels) {
        stbi_image_free(pixels);
        error = "decoded image is too large";
        return false;
    }

    const std::size_t byteCount = static_cast<std::size_t>(w) * h * kChannels;
    auto bytes = std::make_shared<std::vector<std::byte>>(byteCount);
    std::memcpy(bytes->data(), pixels, byteCount);
    stbi_image_free(pixels);

    out.width = w;
    out.height = h;
    out.format = core::PixelFormat::RGB24;
    out.bytes = std::move(bytes);
    return true;
}

} // namespace evision::input
