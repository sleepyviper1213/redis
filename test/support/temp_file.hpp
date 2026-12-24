#pragma once
#include <filesystem>
#include <string>

namespace redis::test {

/// A unique path in the system temp directory, removed on destruction.
class TempFile {
public:
	TempFile();
	TempFile(const TempFile &)            = delete;
	TempFile &operator=(const TempFile &) = delete;
	~TempFile();

	[[nodiscard]]
	const std::filesystem::path &path() const {
		return path_;
	}

private:
	std::filesystem::path path_;
};

/// A unique path for a directory in the system temp directory, removed with
/// what is in it on destruction. Not created: who makes it, and with which
/// permissions, can be what a test checks.
class TempDir {
public:
	TempDir();
	TempDir(const TempDir &)            = delete;
	TempDir &operator=(const TempDir &) = delete;
	~TempDir();

	[[nodiscard]]
	const std::filesystem::path &path() const {
		return path_;
	}

private:
	std::filesystem::path path_;
};

/// Every byte of \p file; empty if it cannot be read.
[[nodiscard]]
std::string contents_of(const std::filesystem::path &file);

} // namespace redis::test
