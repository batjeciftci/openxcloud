// Lightweight UI translation layer. English source strings are the keys; unknown strings fall
// back to English. Languages: nl, tr, fr, de, es, it, pt, pl, ru.
#pragma once

#include <string>

namespace xs::i18n {

// Sets active language from a BCP-47-ish tag ("nl-NL", "tr", "de-DE", ...). Unknown -> English.
void set_language(const std::string &language_tag);
std::string language();

// Returns the translated string, or `english` itself when no translation exists (zero-copy fallback).
const char *tr(const char *english);

// Translates `english` and replaces every "{version}" placeholder with `version`.
std::string tr_format(const char *english, const std::string &version);

}  // namespace xs::i18n
