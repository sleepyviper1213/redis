#pragma once
#include "test_client.hpp"

/// A client of the running server, connected, with the database flushed.
/// Fails the test if either step does not work.
struct RedisTestFixture {
	TestClient client;

	RedisTestFixture();
};
