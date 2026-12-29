#pragma once

#include <QString>

namespace evision::social {

// True for a public YouTube URL that can carry a live stream:
// youtube.com/watch, /live/, /shorts/, youtu.be and the embed forms.
// A bare 11-ish character video id is accepted too (stage-1 CLI habit).
bool handles(const QString& url);

// Stable tree key: https://www.youtube.com/watch?v=<ID>.
// Drops t/start/si/feature and every other query parameter. Empty when
// no video id can be extracted.
QString canonicalUrl(const QString& url);

// Human label for the source tree. Title refinement is a later step.
QString displayName(const QString& url);

// The video id alone, or an empty string.
QString videoId(const QString& url);

// Safe log form: scheme://host/... — never a signed manifest query.
QString maskedUrl(const QString& url);

} // namespace evision::social
