#include "close_socket_on_stop.hpp"

#include "server/log_channels.hpp"

#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/system/error_code.hpp>
#include <spdlog/logger.h>
#include <stdexec/stop_token.hpp>

#include <memory>
#include <mutex>
#include <string>
#include <string_view>

namespace redis::detail {
namespace {
spdlog::logger &log() { return logging::logger_for(logging::channel::net); }
} // namespace

CloseSocketOnStop::~CloseSocketOnStop() {
	// No new close is queued after this, and one already queued finds no
	// socket.
	callback_.reset();
	if (!target_) return;
	const std::scoped_lock lock(target_->mutex);
	target_->socket = nullptr;
}

void CloseSocketOnStop::arm(boost::asio::ip::tcp::socket &socket,
							stdexec::inplace_stop_token stop,
							std::string_view label) {
	target_         = std::make_shared<Target>();
	target_->socket = &socket;
	target_->label  = std::string(label);
	// Calls the request at once if the stop was already requested.
	callback_ = std::make_unique<stdexec::inplace_stop_callback<Request>>(
		stop, Request{.target = target_, .executor = socket.get_executor()});
}

void CloseSocketOnStop::close(Target &target) {
	const std::scoped_lock lock(target.mutex);
	if (target.socket == nullptr) {
		log().trace("{} stop: nothing to close, the session is over",
					target.label);
		return;
	}
	boost::system::error_code ignored;
	target.socket->close(ignored);
	log().trace("{} stop: socket closed", target.label);
}

// NOLINTNEXTLINE(bugprone-exception-escape): posting fails only out of memory.
void CloseSocketOnStop::Request::operator()() const noexcept {
	// Not closed here: the stop may be requested on any thread, and the
	// socket is the session's executor's alone. The label is not read under
	// the lock: it is written once, in arm(), before this can run.
	log().trace("{} stop requested: close posted", target->label);
	boost::asio::post(executor, [target = target] { close(*target); });
}
} // namespace redis::detail
