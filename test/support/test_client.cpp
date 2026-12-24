#include "test_client.hpp"

#include "core/utils/parse_number.hpp"

#include <fmt/format.h>
#include <hiredis/hiredis.h>
#include <hiredis/read.h>

#include <cstdint>
#include <cstdlib>
#include <string>

bool RedisContext::connect(const std::string &host, int port) {
	ctx_.reset(redisConnect(host.c_str(), port));
	return valid();
}

bool RedisContext::valid() const { return ctx_ && ctx_->err == 0; }

const char *RedisContext::error() const {
	return ctx_ ? static_cast<const char *>(ctx_->errstr) : "No context";
}

void RedisContext::Deleter::operator()(redisContext *p) const { redisFree(p); }

void ReplyPtr::Deleter::operator()(redisReply *p) const { freeReplyObject(p); }

int test_port() {
	// NOLINTNEXTLINE(concurrency-mt-unsafe): read before any thread starts
	const char *env = std::getenv("REDIS_TEST_PORT");
	if (env == nullptr) return 6380;
	return static_cast<int>(redis::parse_integer(env).value_or(6380));
}

TestClient::TestClient(const std::string &host, int port) {
	if (!context_.connect(host, port)) error_ = context_.error();
}

bool TestClient::is_connected() const {
	return context_.valid() && error_.empty();
}

const std::string &TestClient::last_error() const { return error_; }

TestResult TestClient::not_connected() const {
	return {.ok    = false,
			.value = "",
			.error = fmt::format("Not connected: {}", error_)};
}

TestResult TestClient::formatReply(redisReply *reply) {
	TestResult res;
	switch (reply->type) {
	case REDIS_REPLY_STRING:
		res.ok = true;
		res.value.assign(reply->str, reply->len);
		break;
	case REDIS_REPLY_STATUS:
		res.ok    = true;
		res.value = (reply->str != nullptr) ? reply->str : "";
		break;
	case REDIS_REPLY_INTEGER:
		res.ok    = true;
		res.value = fmt::to_string(reply->integer);
		break;
	case REDIS_REPLY_NIL:
		res.ok    = true;
		res.value = "(nil)";
		break;
	case REDIS_REPLY_ERROR:
		res.ok    = false;
		res.error = (reply->str != nullptr) ? reply->str : "ERR";
		break;
	default:
		res.ok    = false;
		res.error = "Unknown reply type";
		break;
	}
	return res;
}

int64_t integer(TestClient &client, const std::string &command) {
	const auto reply = client.send(command.c_str());
	return reply.ok ? redis::parse_integer(reply.value).value_or(-1) : -1;
}
