#pragma once

#include <fmt/base.h>

#include <iterator>
#include <string_view>

namespace redis {

/**
 * \brief Read the presentation character of a format specification, as the `e`
 * of `{:e}` or the `?` of `{:?}`, for a formatter that accepts nothing else.
 *
 * \p allowed lists the characters that may appear. The specification must be
 * that one character or empty: anything after it is an error, and so is a
 * character that is not allowed. Never reads past the end of the specification,
 * which an unfinished `{:e` can reach: the caller's fmt reports the missing
 * `}`.
 *
 * Leaves \p ctx at the closing `}` (or at the end), so a formatter's parse() is
 *
 * @code
 *   presentation = redis::parse_presentation(ctx, "?e");
 *   return ctx.begin();
 * @endcode
 *
 * \return The character, or 0 for an empty specification.
 */
constexpr char parse_presentation(fmt::format_parse_context &ctx,
								  std::string_view allowed) {
	const std::string_view spec(ctx.begin(), ctx.end());
	const char first = spec.empty() ? '}' : spec.front();
	// NOLINTNEXTLINE(abseil-string-find-str-contains,readability-container-contains): constexpr
	const bool is_listed    = allowed.find(first) != std::string_view::npos;
	const char presentation = first != '}' && is_listed ? first : 0;

	const std::string_view rest = presentation != 0 ? spec.substr(1) : spec;
	if (!rest.empty() && rest.front() != '}')
		fmt::report_error("invalid format specifier");

	if (presentation != 0) ctx.advance_to(std::next(ctx.begin()));
	return presentation;
}

} // namespace redis
