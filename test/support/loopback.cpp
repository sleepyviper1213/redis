#include "loopback.hpp"

#include "core/size_units.hpp"

#include <boost/asio/buffer.hpp>
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/basic_endpoint.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/write.hpp>        // IWYU pragma: keep
#include <boost/system/error_code.hpp> // IWYU pragma: keep
#include <fmt/base.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <string>
#include <string_view>
#include <utility>

namespace redis::test {
namespace {
std::chrono::milliseconds
remaining(std::chrono::steady_clock::time_point deadline) {
	return std::chrono::duration_cast<std::chrono::milliseconds>(
		deadline - std::chrono::steady_clock::now());
}
} // namespace

RunningContext::RunningContext(unsigned threads)
	: work_(boost::asio::make_work_guard(io_)) {
	threads_.reserve(threads);
	for (unsigned i = 0; i < threads; ++i)
		threads_.emplace_back([this] { io_.run(); });
}

RunningContext::~RunningContext() { work_.reset(); }

void RunningContext::join() {
	work_.reset();
	threads_.clear(); // a jthread joins when destroyed
}

Client::Client(boost::asio::io_context &io, boost::asio::ip::port_type port)
	: socket_(io) {
	socket_.connect({boost::asio::ip::make_address("127.0.0.1"), port});
}

void Client::send(std::string_view bytes) {
	boost::asio::write(socket_,
					   boost::asio::buffer(bytes.data(), bytes.size()));
}

Heard Client::listen(std::chrono::milliseconds limit, std::string &data) {
	std::array<char, 64 * KiB> chunk{};
	std::promise<std::pair<boost::system::error_code, size_t>> done;
	auto result = done.get_future();
	socket_.async_read_some(boost::asio::buffer(chunk),
							[&](boost::system::error_code ec, size_t n) {
								done.set_value({ec, n});
							});
	if (result.wait_for(limit) != std::future_status::ready) {
		// Cancelling completes the read handler, which touches `done`.
		boost::asio::post(socket_.get_executor(), [this] { socket_.cancel(); });
		result.wait();
		return Heard::Silence;
	}
	const auto [ec, n] = result.get();
	if (ec) return Heard::Closed;
	data.assign(chunk.data(), n);
	return Heard::Data;
}

std::string Client::read_exactly(size_t total,
								 std::chrono::milliseconds limit) {
	std::string received;
	const auto deadline = std::chrono::steady_clock::now() + limit;
	while (received.size() < total) {
		const auto left = remaining(deadline);
		if (left <= std::chrono::milliseconds::zero()) break;
		std::string part;
		if (listen(left, part) != Heard::Data) break;
		received += part;
	}
	return received;
}

bool Client::is_ping_answered() {
	send(PING);
	std::string data;
	return listen(std::chrono::seconds{2}, data) == Heard::Data && data == PONG;
}

bool Client::hangs_up_within(std::chrono::milliseconds limit) {
	const auto deadline = std::chrono::steady_clock::now() + limit;
	for (;;) {
		const auto left = remaining(deadline);
		if (left <= std::chrono::milliseconds::zero()) return false;
		std::string skipped;
		switch (listen(left, skipped)) {
		case Heard::Closed: return true;
		case Heard::Silence: return false;
		case Heard::Data: break;
		}
	}
}

void Client::close() {
	boost::system::error_code ignored;
	socket_.close(ignored);
}

void end_run_unfinished(std::string_view what,
						std::chrono::milliseconds limit) {
	fmt::println(stderr,
				 "{} did not finish within {} ms: ending the run rather than "
				 "hang",
				 what,
				 limit.count());
	std::fflush(stderr);
	std::abort();
}

} // namespace redis::test
