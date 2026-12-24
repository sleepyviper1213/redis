#pragma once

#include "core/stdexec_ext/task.hpp"
#include "detail/sessions.hpp"
#include "net_error.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <exec/asio/use_sender.hpp>
#include <stdexec/execution.hpp>

#include <concepts>
#include <expected>
#include <memory>
#include <string_view>

namespace redis {
struct Services;

/**
 * \brief Open \p acceptor on \p host:\p port (IPv4) and start listening.
 *
 * What the acceptor's own constructor does, but a port in use or a host that
 * is not an address comes back as a ListenError instead of an exception.
 */
[[nodiscard("the error is the only sign the acceptor could not listen")]]
std::expected<void, ListenError>
listen_on(boost::asio::ip::tcp::acceptor &acceptor, std::string_view host,
		  boost::asio::ip::port_type port);

/**
 * \brief What a BasicListener accepts on.
 *
 * A TCP acceptor (it is opened, bound and closed as one) whose async_accept,
 * given an executor for the new socket and use_sender, gives a sender of the
 * accepted socket. The server uses tcp::acceptor itself; a test derives one
 * whose async_accept fails on demand, to exercise the loop's error path.
 *
 * \tparam A The acceptor's type.
 */
template <class A>
concept Acceptor = std::derived_from<A, boost::asio::ip::tcp::acceptor> &&
				   std::move_constructible<A> &&
				   requires(A &acceptor, boost::asio::any_io_executor ex) {
					   {
						   acceptor.async_accept(ex, exec::asio::use_sender)
					   } -> stdexec::sender;
				   };

/**
 * \brief Accepts TCP connections and serves each with a Session.
 *
 * The accept loop is run(), a sender the caller starts and supervises: its
 * failure is the caller's to handle. Every session is a sender started into a
 * counting scope the listener owns: stop() closes the acceptor, which ends
 * run(), and cancels the sessions through the scope's stop token; drained()
 * completes once they have finished unwinding. The listener must be drained
 * before it is destroyed.
 *
 * Safe to run on several I/O threads: the acceptor lives on its own strand
 * and every session gets one of its own.
 *
 * The member functions are defined in detail/listener_impl.tpp. Listener (on
 * tcp::acceptor) is instantiated once, in listener.cpp; a test that injects
 * another acceptor includes that header to instantiate its own.
 *
 * \tparam A The acceptor's type (an Acceptor): tcp::acceptor in the server,
 *         so the accept path costs nothing for being injectable.
 */
template <Acceptor A>
class [[nodiscard("a dropped listener closes its socket at once")]]
BasicListener {
	/// Only create() can make one: what it constructs is a listener that
	/// listens (docs/design/patterns.md, fallible construction).
	struct Token {
		explicit Token() = default;
	};

public:
	/**
	 * \brief A listener bound to \p host:\p port (IPv4) and listening, or why
	 * not: the port is in use, or \p host is not an address.
	 *
	 * \p services is shared with every session. With \p is_concurrent false
	 * only one thread runs \p ex, so the per-client strands that serialize
	 * handlers are left out: a strand costs a lock and a queue hop on every
	 * completion. Not movable (it owns its sessions' scope), so it is handed
	 * out by pointer, never null.
	 */
	[[nodiscard("dropping the listener closes it at once")]]
	static std::expected<std::unique_ptr<BasicListener>, ListenError>
	create(const boost::asio::any_io_executor &ex, std::string_view host,
		   boost::asio::ip::port_type port, std::shared_ptr<Services> services,
		   bool is_concurrent = true)
		requires std::constructible_from<
			A, boost::asio::strand<boost::asio::any_io_executor>>
	{
		return create(A(boost::asio::make_strand(ex)),
					  ex,
					  host,
					  port,
					  std::move(services),
					  is_concurrent);
	}

	/**
	 * \brief As above, accepting on \p acceptor: the injection point for a
	 * test's acceptor. It must not be open yet (create() opens it) and must
	 * run on a strand of \p ex, where the accept loop runs.
	 */
	[[nodiscard("dropping the listener closes it at once")]]
	static std::expected<std::unique_ptr<BasicListener>, ListenError>
	create(A acceptor, boost::asio::any_io_executor ex, std::string_view host,
		   boost::asio::ip::port_type port, std::shared_ptr<Services> services,
		   bool is_concurrent = true);

	/// For create() only: \p acceptor is not open yet.
	BasicListener(Token /*token*/, A acceptor, boost::asio::any_io_executor ex,
				  std::shared_ptr<Services> services, bool is_concurrent);

	BasicListener(const BasicListener &)            = delete;
	BasicListener &operator=(const BasicListener &) = delete;
	BasicListener(BasicListener &&)                 = delete;
	BasicListener &operator=(BasicListener &&)      = delete;
	~BasicListener()                                = default;

	/// The port actually bound: what create() chose when given port 0.
	[[nodiscard]]
	boost::asio::ip::port_type port() const {
		boost::system::error_code ignored;
		return acceptor_.local_endpoint(ignored).port();
	}

	/**
	 * \brief The accept loop: accepts clients and starts a session for each,
	 * until the acceptor is closed (by stop()) or a stop request reaches it.
	 *
	 * A failed accept is logged and tried again after a pause that grows
	 * while the failures last (DX-89), so a transient failure (out of
	 * descriptors) does not end it. It completes
	 * with an error only when something unexpected escapes; that is the
	 * caller's to handle (the server treats it as fatal: FailPolicy::FailFast).
	 * Runs on the acceptor's strand once started.
	 */
	stdexec_ext::InlineTask<void> run();

	/// Stop accepting and cancel every session. May be called from any
	/// thread. Follow with drained().
	void stop() noexcept;

	/// Completes once every session has finished. Only meaningful after
	/// stop().
	[[nodiscard("nothing waits for the sessions until the sender is started")]]
	stdexec::sender auto drained() noexcept {
		return sessions_.drained();
	}

private:
	/// What the accept loop asks of this listener; see listener_impl.tpp.
	class Source;

	boost::asio::any_io_executor ex_;
	A acceptor_;
	std::shared_ptr<Services> services_;
	/// Whether several threads run ex_, and so each client needs a strand.
	bool is_concurrent_;
	/// Paces the accept loop after a failed accept, so it cannot spin. On the
	/// acceptor's strand, like the rest of the loop.
	boost::asio::steady_timer retry_timer_;
	/// Every accepted client's session.
	detail::Sessions sessions_;
};

/// The server's listener, on a plain tcp::acceptor.
using Listener = BasicListener<boost::asio::ip::tcp::acceptor>;

// Instantiated once, in listener.cpp.
extern template class BasicListener<boost::asio::ip::tcp::acceptor>;

} // namespace redis
