#pragma once
#include "command.hpp"
#include "core/utils/transparent_hash.hpp"

#include <functional>
#include <span>
#include <string>
#include <unordered_map>

namespace redis {
/**
 * \brief Dispatches client requests to command implementations.
 *
 * Validates the request shape and arity once, here, so command
 * implementations can index their arguments without re-checking.
 */
class CommandHandler {
public:
	CommandHandler();

	/// The standard commands plus \p extra, which wins on a name clash. For
	/// tests that need a command the server does not have.
	explicit CommandHandler(std::span<const CommandInfo> extra);

	/**
	 * \brief Execute one request (an array of bulk strings) and return the
	 * RESP-encoded reply. Malformed requests yield an error reply, never a
	 * throw.
	 */
	[[nodiscard("dropping the reply leaves the client without one")]]
	std::string execute(CommandContext &ctx, const resp::Value &request) const;

	/**
	 * \brief Like the above, but appends the reply to \p out.
	 */
	void execute(CommandContext &ctx, const resp::Value &request,
				 std::string &out) const;

	/**
	 * \brief Execute one request given as its arguments, appending the reply
	 * to \p out. The hot path: arguments are views into the client's buffer
	 * and a whole batch of replies builds up in one string, so nothing is
	 * allocated per request. Empty \p args is a malformed request.
	 */
	void execute(CommandContext &ctx, Args args, std::string &out) const;

private:
	struct Dispatched {
		resp::Value reply;
		/// The command that ran; null if the request was refused (empty,
		/// unknown, wrong arity) before any command did.
		const CommandInfo *ran;
	};

	Dispatched dispatch(CommandContext &ctx, Args args) const;

	// Plain std::string keys: the command table is not keyspace, so it stays
	// out of used_memory (StringMap would take DefaultAllocator).
	std::unordered_map<std::string, CommandInfo, TransparentStringHash,
					   std::equal_to<>>
		commands_;
};
} // namespace redis
