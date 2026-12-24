#include "io_config.hpp"

#include <boost/asio/config.hpp>
#include <fmt/format.h>

#include <algorithm>
#include <string>
#include <utility>

namespace redis::detail {

boost::asio::config_from_string io_config(unsigned io_threads) {
	std::string settings = fmt::format("scheduler.concurrency_hint={}\n",
									   std::max(1U, io_threads));
#ifdef BOOST_ASIO_HAS_EPOLL
	settings += "reactor.reset_edge_on_partial_read=1\n";
#endif
	return boost::asio::config_from_string(std::move(settings));
}

} // namespace redis::detail
