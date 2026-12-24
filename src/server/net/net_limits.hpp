#pragma once
#include "core/size_units.hpp"

#include <chrono>
#include <cstddef>

namespace redis {

/// Redis' maxclients.
inline constexpr size_t DEFAULT_MAX_CLIENTS = 10000;
/// The output-buffer limit for a client that does not read its replies.
inline constexpr size_t DEFAULT_MAX_OUTPUT_BUFFER = 256 * MiB;

/// Per-server resource limits. The defaults are Redis's (maxclients,
/// client-query-buffer-limit, timeout), except for an output-buffer limit,
/// which Redis leaves unlimited for ordinary clients.
struct NetLimits {
	/// Most clients connected at once (maxclients).
	size_t max_clients = DEFAULT_MAX_CLIENTS;
	/// Most bytes a client may have sent without a complete command.
	size_t max_query_buffer = 1 * GiB; // as Redis
	/// Most bytes of replies queued for a client that is not reading them.
	size_t max_output_buffer = DEFAULT_MAX_OUTPUT_BUFFER;
	/// Close a client that sends nothing for this long; zero never does.
	std::chrono::seconds idle_timeout{0};
	/**
	 * Close a client whose request is not answered within this long: from a
	 * complete batch read to its last reply written, waiting for the keyspace
	 * thread included. Zero never does. Not a Redis setting; it mostly frees
	 * the server from a client that stops reading its replies.
	 */
	std::chrono::seconds request_timeout{0};
};

} // namespace redis
