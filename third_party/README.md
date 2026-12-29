# Vendored third-party code

Keep this directory small. Every entry is a build-time dependency copied into the
repository, not a system package.

| Library | Version | Files | License | Used by |
|---|---|---|---|---|
| stb_image | master snapshot 2026-11-22 | `stb/stb_image.h`, `stb/LICENSE` | public domain / MIT (see `stb/LICENSE`) | `input/backends/image/ImageDecoder.cpp` (JPEG/PNG/BMP/PNM) |

Rules:

- include a library only from the translation unit that needs it where possible;
- keep the upstream license next to the source;
- record the reason in the project documentation / commit message, not here.
