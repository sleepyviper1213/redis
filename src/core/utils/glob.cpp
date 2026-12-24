#include "glob.hpp"

#include <cstddef>
#include <string_view>
#include <utility>

namespace redis {
namespace {
// Matches the bracket expression starting at pattern[p] == '[' against c.
// On return, p points just past the closing ']' (or at the end of an
// unterminated class, which then matches nothing more).
bool is_match_class(std::string_view pattern, size_t &p, char c) noexcept {
	++p; // skip '['
	const bool is_negated = p < pattern.size() && pattern[p] == '^';
	if (is_negated) ++p;

	bool is_matched = false;
	while (p < pattern.size() && pattern[p] != ']') {
		if (pattern[p] == '\\' && p + 1 < pattern.size()) {
			++p;
			if (pattern[p] == c) is_matched = true;
		} else if (p + 2 < pattern.size() && pattern[p + 1] == '-' &&
				   pattern[p + 2] != ']') {
			char lo = pattern[p];
			char hi = pattern[p + 2];
			if (lo > hi) std::swap(lo, hi);
			if (c >= lo && c <= hi) is_matched = true;
			p += 2;
		} else if (pattern[p] == c) {
			is_matched = true;
		}
		++p;
	}
	if (p < pattern.size()) ++p; // skip ']'
	return is_matched != is_negated;
}

/// Where a glob match has got to: the next pattern and text positions, and
/// where to resume after the most recent '*'.
struct GlobCursor {
	std::string_view pattern;
	std::string_view text;
	size_t p = 0;
	size_t t = 0;
	// Retry from here with the last '*' consuming one more character of text.
	size_t star_p = std::string_view::npos;
	size_t star_t = 0;

	[[nodiscard]]
	bool is_at_star() const noexcept {
		return p < pattern.size() && pattern[p] == '*';
	}

	void skip_stars() noexcept {
		while (is_at_star()) ++p;
	}

	/// Match the token at pattern[p], which is not '*', against text[t], and
	/// step past both if it matches.
	bool match_one() noexcept {
		const char c = text[t];
		size_t next  = p + 1;
		bool is_ok   = false;
		switch (pattern[p]) {
		case '?': is_ok = true; break;
		case '[':
			next  = p;
			is_ok = is_match_class(pattern, next, c);
			break;
		case '\\':
			is_ok = p + 1 < pattern.size() && pattern[p + 1] == c;
			next  = p + 2;
			break;
		default: is_ok = pattern[p] == c; break;
		}
		if (!is_ok) return false;
		p = next;
		++t;
		return true;
	}

	/// After a mismatch, let the last '*' absorb one more character.
	/// \return false when there is no '*' to fall back on.
	bool backtrack() noexcept {
		if (star_p == std::string_view::npos) return false;
		p = star_p;
		t = ++star_t;
		return true;
	}
};
} // namespace

bool is_glob_match(std::string_view pattern, std::string_view text) noexcept {
	GlobCursor cursor{.pattern = pattern, .text = text};
	while (cursor.t < text.size()) {
		if (cursor.is_at_star()) {
			cursor.skip_stars();
			if (cursor.p == pattern.size()) return true;
			cursor.star_p = cursor.p;
			cursor.star_t = cursor.t;
			continue;
		}
		if (cursor.p < pattern.size() && cursor.match_one()) continue;
		if (!cursor.backtrack()) return false;
	}
	cursor.skip_stars();
	return cursor.p == pattern.size();
}

} // namespace redis
