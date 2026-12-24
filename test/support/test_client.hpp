#pragma once
/**
 * \file
 * Support for the integration tests: a hiredis client of the running server.
 */
#include "wait.hpp"

#include <hiredis/hiredis.h>

#include <cstdint>
#include <memory>
#include <string>

struct TestResult {
	bool ok = false;
	std::string value;
	std::string error;
};

class RedisContext {
public:
	RedisContext() = default;

	bool connect(const std::string &host, int port);

	[[nodiscard]]
	bool valid() const;

	[[nodiscard]]
	const char *error() const;

	friend class ReplyPtr;

private:
	struct Deleter {
		void operator()(redisContext *p) const;
	};

	std::unique_ptr<redisContext, Deleter> ctx_;
};

class ReplyPtr {
public:
	ReplyPtr() = default;

	template <typename... Args>
	void command(const RedisContext &context, const char *format,
				 Args... args) {
		rep_.reset(static_cast<redisReply *>(
			// NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): hiredis' redisCommand is a printf-style C API
			redisCommand(context.ctx_.get(), format, args...)));
	}

	[[nodiscard]]
	bool valid() const {
		return rep_ != nullptr;
	}

	[[nodiscard]]
	redisReply *get() const {
		return rep_.get();
	}

private:
	struct Deleter {
		void operator()(redisReply *p) const;
	};

	std::unique_ptr<redisReply, Deleter> rep_;
};

/// The server's port: REDIS_TEST_PORT (set by scripts/test/test_server.sh),
/// else 6380.
int test_port();

class TestClient {
public:
	TestClient(const std::string &host = "127.0.0.1", int port = test_port());

	[[nodiscard]]
	bool is_connected() const;

	[[nodiscard]]
	const std::string &last_error() const;

	// raw command
	template <typename... Args>
	TestResult send(const char *format, Args... args) {
		if (!is_connected()) return not_connected();

		ReplyPtr reply;
		reply.command(context_, format, args...);
		if (!reply.valid())
			return {.ok = false, .value = "", .error = "NULL reply"};

		return formatReply(reply.get());
	}

private:
	[[nodiscard]]
	TestResult not_connected() const;

	static TestResult formatReply(redisReply *reply);

	RedisContext context_;
	std::string error_;
};

/// The integer reply to \p command; -1 if it failed or is not an integer.
int64_t integer(TestClient &client, const std::string &command);

using redis::test::wait_for;
