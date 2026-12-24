#include "temp_file.hpp"

#include <fmt/format.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <random>
#include <string>
#include <string_view>
#include <system_error>

namespace redis::test {
namespace {
/// A path no other test uses. CTest runs each test in a process of its own, in
/// parallel, so a counter alone would repeat; the random part tells the
/// processes apart.
std::filesystem::path unique_path(std::string_view suffix) {
	static std::atomic<int> counter{0};
	static const auto process = std::random_device{}();
	return std::filesystem::temp_directory_path() /
		   fmt::format(
			   "redis_test_{:08x}_{}_{}{}",
			   process,
			   counter++,
			   std::chrono::steady_clock::now().time_since_epoch().count(),
			   suffix);
}
} // namespace

TempFile::TempFile() : path_(unique_path(".snap")) {}

TempFile::~TempFile() {
	std::error_code ignored;
	std::filesystem::remove(path_, ignored);
}

TempDir::TempDir() : path_(unique_path("")) {}

TempDir::~TempDir() {
	std::error_code ignored;
	std::filesystem::remove_all(path_, ignored);
}

std::string contents_of(const std::filesystem::path &file) {
	std::ifstream in(file, std::ios::binary);
	return {std::istreambuf_iterator<char>(in),
			std::istreambuf_iterator<char>()};
}

} // namespace redis::test
