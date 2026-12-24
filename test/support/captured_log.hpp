#pragma once
#include "temp_file.hpp"

#include <catch2/matchers/catch_matchers_templated.hpp>

#include <string>
#include <string_view>
#include <vector>

namespace redis::test {

/**
 * \brief Replaces the suite's logging with a synchronous log file at \p level,
 * for one scenario, and reads back what was written.
 *
 * Declare it before what it should hear from, so that their destructors log
 * into it too, and call text() once they are gone.
 */
class CapturedLog {
public:
	explicit CapturedLog(std::string level = "trace");
	CapturedLog(const CapturedLog &)            = delete;
	CapturedLog &operator=(const CapturedLog &) = delete;
	~CapturedLog();

	/// Everything written so far. Ends the capture: call it once, at the end.
	[[nodiscard]]
	std::string text();

private:
	/// The suite's own logging, as logging.setup.cpp installs it.
	void restore();

	TempFile file_;
	bool is_restored_ = false;
};

/**
 * \brief Matches a text that contains each of its parts, each after the one
 * before it: the order of a log's lines. On a failure it names the first part
 * it did not find where it should be.
 */
class ContainsInOrderMatcher final
	: public Catch::Matchers::MatcherGenericBase {
public:
	/// Each of \p parts led by \p prefix and a space; no prefix if empty.
	ContainsInOrderMatcher(std::string prefix, std::vector<std::string> parts);

	[[nodiscard]]
	bool match(std::string_view text) const;

private:
	/// Private as in MatcherGenericBase: Catch2 calls it through toString().
	[[nodiscard]]
	std::string describe() const override;

	/// The part as it must occur in the text: with the prefix.
	[[nodiscard]]
	std::string wanted(const std::string &part) const;

	std::string prefix_;
	std::vector<std::string> parts_;
	/// The part match() did not find, for describe().
	mutable std::string missing_;
};

/// CHECK_THAT(log, ContainsInOrder({"created", "run", "destroyed"})).
[[nodiscard]]
ContainsInOrderMatcher ContainsInOrder(std::vector<std::string> parts);

/// The same, every part led by \p prefix and a space: one session's lines,
/// CHECK_THAT(log, ContainsInOrder(label, {"created at", "destroyed at"})).
[[nodiscard]]
ContainsInOrderMatcher ContainsInOrder(std::string prefix,
									   std::vector<std::string> parts);

} // namespace redis::test
