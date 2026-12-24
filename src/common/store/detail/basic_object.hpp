#pragma once

#include "basic_value_types.hpp"
#include "core/config.hpp"
#include "core/error/verify.hpp"
#include "object_type.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string_view>
#include <type_traits>
#include <utility>

namespace redis::detail {

/**
 * \brief A key's value, laid out like Redis's robj: a type tag and one pointer
 * to the value, which lives in memory from the allocator.
 *
 * Strings of up to EMBEDDED_CAPACITY bytes are instead stored in the object
 * itself, where the pointer would be, as Redis's embstr encoding stores short
 * strings next to the robj header. So the common short value costs no
 * allocation. Because such a string has no String object, strings are read
 * with string(), replaced with assign_string() and edited in place through
 * mutable_string(), which moves an embedded string to the heap first, as
 * Redis converts an embstr to raw on APPEND.
 *
 * Both layouts also carry a 24-bit access clock (lru_clock()), as robj's lru
 * field does, for sampled LRU eviction (ADR-0017). Copies and moves carry it;
 * replacing the value keeps it.
 *
 * With a stateless allocator (std::allocator) the object is 16 bytes, so a
 * keyspace slot (key + value) is 48 bytes. A stateful allocator is stored too
 * and adds its size.
 *
 * The object owns its value and is allocator-aware the way the standard
 * containers are: a value is built by uses-allocator construction, so the
 * containers inside it allocate from the same allocator; copies ask
 * select_on_container_copy_construction; copy and move assignment and swap
 * follow the propagate_on_container_* traits.
 *
 * A move leaves a heap value's source empty: as() on it returns nullptr and
 * string() an empty view, and it must not be visited.
 */
template <typename Allocator>
class [[nodiscard("a dropped object frees its value at once")]] BasicObject {
	// NOLINTBEGIN(cppcoreguidelines-pro-type-union-access): Repr is the robj
	// layout, a tagged union whose tag (the size byte) sits in the common
	// initial sequence; is_on_heap() picks the member every access reads.
	using Types  = BasicValueTypes<Allocator>;
	using traits = std::allocator_traits<Allocator>;

	template <typename T>
	using rebound = traits::template rebind_alloc<T>;

public:
	using allocator_type = Allocator;
	using String         = Types::String;
	using List           = Types::List;
	using Set            = Types::Set;
	using Hash           = Types::Hash;

	/// The longest string stored inside the object rather than on the heap:
	/// 16 bytes less the type, the size and the access clock.
	static constexpr std::size_t EMBEDDED_CAPACITY = 11;

	/// The access clock wraps at 2^24.
	static constexpr uint32_t LRU_CLOCK_MASK = (1U << 24) - 1;

	/// The object's size with a stateless allocator: a type tag and a pointer,
	/// as in robj.
	static constexpr std::size_t STATELESS_SIZE = 16;

	/// The tag of value type \p T.
	template <typename T>
	[[nodiscard]]
	static constexpr ObjectType type_of() noexcept {
		if constexpr (std::is_same_v<T, String>) {
			{ return ObjectType::String; }
		} else if constexpr (std::is_same_v<T, List>) {
			{ return ObjectType::List; }
		} else if constexpr (std::is_same_v<T, Set>) {
			{ return ObjectType::Set; }
		} else {
			static_assert(std::is_same_v<T, Hash>, "not a value type");
			return ObjectType::Hash;
		}
	}

	/// An object holding a collection \p T built from \p args with storage
	/// from \p alloc.
	template <typename T, typename... Args>
	static BasicObject make(const Allocator &alloc, Args &&...args) {
		static_assert(!std::is_same_v<T, String>, "use make_string()");
		BasicObject object(alloc);
		object.set_heap(type_of<T>(),
						object.template create<T>(std::forward<Args>(args)...));
		return object;
	}

	/// An object holding a copy of \p text, embedded when it is short enough.
	static BasicObject make_string(const Allocator &alloc,
								   std::string_view text) {
		BasicObject object(alloc);
		object.assign_string(text);
		return object;
	}

	/// Implicit, so a string can be passed wherever an object is expected. The
	/// object uses the string's allocator.
	BasicObject(
		String
			value) // NOLINT(google-explicit-constructor,performance-unnecessary-value-param)
		: alloc_(value.get_allocator()) {
		if (value.size() <= EMBEDDED_CAPACITY) set_embedded(value);
		else set_heap(ObjectType::String, create<String>(std::move(value)));
	}

	BasicObject(const BasicObject &other)
		: BasicObject(other, traits::select_on_container_copy_construction(
								 other.alloc_)) {}

	BasicObject(const BasicObject &other, const Allocator &alloc)
		: alloc_(alloc) {
		if (!other.is_on_heap()) repr_ = other.repr_;
		else set_heap(other.type(), clone(other));
	}

	/// Takes the value over, so it never allocates. The allocator moves with
	/// it.
	BasicObject(BasicObject &&other) noexcept
		: alloc_(std::move(other.alloc_)), repr_(other.repr_) {
		if (other.is_on_heap()) other.repr_.heap.ptr = nullptr;
	}

	/// Takes the value over when \p alloc can free it; otherwise moves it into
	/// storage from \p alloc.
	// The value is taken over by copying the trivially copyable repr and
	// clearing the source's pointer, or moved across in move_across(): there is
	// no whole-object std::move to make.
	// NOLINTNEXTLINE(cppcoreguidelines-rvalue-reference-param-not-moved)
	BasicObject(BasicObject &&other, const Allocator &alloc)
		: alloc_(alloc), repr_(other.repr_) {
		if (!other.is_on_heap()) return;
		if (traits::is_always_equal::value || alloc_ == other.alloc_) {
			other.repr_.heap.ptr = nullptr;
			return;
		}
		repr_.heap.ptr = nullptr;
		if (other.repr_.heap.ptr == nullptr) return;
		repr_.heap.ptr = move_across(other);
		other.destroy();
	}

	BasicObject &operator=(const BasicObject &other) {
		if (this == &other) return *this;
		// Build the copy with the allocator this object will end up with, then
		// take it over: strongly exception-safe.
		const Allocator &next =
			traits::propagate_on_container_copy_assignment::value ? other.alloc_
																  : alloc_;
		BasicObject copy(other, next);
		destroy();
		if constexpr (traits::propagate_on_container_copy_assignment::value)
			alloc_ = copy.alloc_;
		steal(copy);
		return *this;
	}

	// noexcept(false) on purpose for an allocator that neither propagates nor
	// always compares equal: moving across unequal ones allocates, as it does
	// for the standard containers. The check expects every move to be noexcept.
	// NOLINTNEXTLINE(bugprone-exception-escape)
	BasicObject &operator=(BasicObject &&other) noexcept(
		traits::propagate_on_container_move_assignment::value ||
		traits::is_always_equal::value) {
		if (this == &other) return *this;
		if constexpr (traits::propagate_on_container_move_assignment::value) {
			destroy();
			alloc_ = std::move(other.alloc_);
			steal(other);
		} else {
			if constexpr (!traits::is_always_equal::value) {
				if (alloc_ != other.alloc_) {
					// Our allocator cannot free other's value: move it across.
					BasicObject moved(std::move(other), alloc_);
					destroy();
					steal(moved);
					return *this;
				}
			}
			destroy();
			steal(other);
		}
		return *this;
	}

	~BasicObject() { destroy(); }

	/// \pre The allocators propagate on swap or compare equal, as for the
	///      standard containers.
	void swap(BasicObject &other) noexcept {
		if constexpr (traits::propagate_on_container_swap::value) {
			using std::swap;
			swap(alloc_, other.alloc_);
		} else {
			REDIS_VERIFY(traits::is_always_equal::value ||
						 alloc_ == other.alloc_);
		}
		std::swap(repr_, other.repr_);
	}

	friend void swap(BasicObject &a, BasicObject &b) noexcept { a.swap(b); }

	[[nodiscard]]
	allocator_type get_allocator() const noexcept {
		return alloc_;
	}

	[[nodiscard]]
	ObjectType type() const noexcept {
		return repr_.heap.type;
	}

	/// Whether the value is a string stored inside the object.
	[[nodiscard]]
	bool is_embedded() const noexcept {
		return !is_on_heap();
	}

	/// \return The collection as a \p T, or nullptr if the object holds another
	///         type or was moved from.
	template <typename T>
	[[nodiscard]]
	T *as() noexcept {
		static_assert(!std::is_same_v<T, String>,
					  "a string may be embedded: use string()");
		if (type() != type_of<T>()) return nullptr;
		return static_cast<T *>(repr_.heap.ptr);
	}

	template <typename T>
	[[nodiscard]]
	const T *as() const noexcept {
		static_assert(!std::is_same_v<T, String>,
					  "a string may be embedded: use string()");
		if (type() != type_of<T>()) return nullptr;
		return static_cast<const T *>(repr_.heap.ptr);
	}

	/// The string. \pre type() is ObjectType::String.
	[[nodiscard]]
	std::string_view string() const noexcept {
		REDIS_VERIFY(type() == ObjectType::String);
		if (!is_on_heap())
			return {repr_.embedded.chars.data(), repr_.embedded.size};
		const auto *heap = static_cast<const String *>(repr_.heap.ptr);
		return heap ? std::string_view(*heap) : std::string_view{};
	}

	/// The access clock last stored by set_lru_clock(); 0 for a new object.
	[[nodiscard]]
	uint32_t lru_clock() const noexcept {
		const auto &lru = repr_.heap.lru;
		return uint32_t{lru[0]} | (uint32_t{lru[1]} << BYTE_BITS) |
			   (uint32_t{lru[2]} << (2 * BYTE_BITS));
	}

	/// Store the low 24 bits of \p clock.
	void set_lru_clock(uint32_t clock) noexcept {
		// Through the active member: the clock sits in the common initial
		// sequence, but only the active member may be written.
		auto &lru = is_on_heap() ? repr_.heap.lru : repr_.embedded.lru;
		lru[0]    = static_cast<uint8_t>(clock);
		lru[1]    = static_cast<uint8_t>(clock >> BYTE_BITS);
		lru[2]    = static_cast<uint8_t>(clock >> (2 * BYTE_BITS));
	}

	/// Make the value the string \p text, whatever it held before.
	void assign_string(std::string_view text) {
		if (text.size() <= EMBEDDED_CAPACITY) {
			destroy();
			set_embedded(text);
			return;
		}
		if (type() == ObjectType::String && is_on_heap() &&
			repr_.heap.ptr != nullptr) {
			// Reuse the heap string's buffer.
			static_cast<String *>(repr_.heap.ptr)->assign(text);
			return;
		}
		auto *fresh = create<String>(text);
		destroy();
		set_heap(ObjectType::String, fresh);
	}

	/// The string as a heap String, for editing in place. An embedded string
	/// is moved to the heap first. \pre type() is ObjectType::String.
	[[nodiscard("the reference is the only way to edit the string in place")]]
	String &mutable_string() {
		REDIS_VERIFY(type() == ObjectType::String);
		if (!is_on_heap() || repr_.heap.ptr == nullptr) {
			auto *heap = create<String>(string());
			set_heap(ObjectType::String, heap);
		}
		return *static_cast<String *>(repr_.heap.ptr);
	}

	/// Calls \p f with the value: a std::string_view for a string, the
	/// collection otherwise. \pre Not moved from.
	template <typename F>
	decltype(auto) visit(F &&f) const {
		switch (type()) {
		case ObjectType::String: return std::forward<F>(f)(string());
		case ObjectType::List:
			REDIS_VERIFY(repr_.heap.ptr != nullptr,
						 "visit() on moved-from Object");
			return std::forward<F>(f)(
				*static_cast<const List *>(repr_.heap.ptr));
		case ObjectType::Set:
			REDIS_VERIFY(repr_.heap.ptr != nullptr,
						 "visit() on moved-from Object");
			return std::forward<F>(f)(
				*static_cast<const Set *>(repr_.heap.ptr));
		case ObjectType::Hash:
			REDIS_VERIFY(repr_.heap.ptr != nullptr,
						 "visit() on moved-from Object");
			return std::forward<F>(f)(
				*static_cast<const Hash *>(repr_.heap.ptr));
		}
		REDIS_UNREACHABLE();
	}

private:
	/// Marks the heap layout in the size byte; any other value is the length
	/// of an embedded string.
	static constexpr uint8_t HEAP = 0xFF;

	/// The width of one byte of the access clock.
	static constexpr unsigned BYTE_BITS = 8;

	using LruBytes = std::array<uint8_t, 3>;

	// Two layouts of the same 16 bytes. Both start with the type, the size
	// byte and the access clock, so those can be read through either (a common
	// initial sequence).
	struct Embedded {
		ObjectType type;
		uint8_t size;
		LruBytes lru;
		std::array<char, EMBEDDED_CAPACITY> chars;
	};

	struct Heap {
		ObjectType type;
		uint8_t size; // always HEAP
		LruBytes lru;
		void *ptr;
	};

	union Repr {
		Embedded embedded;
		Heap heap;
	};

	static_assert(std::is_trivially_copyable_v<Repr>);
	static_assert(sizeof(Repr) == STATELESS_SIZE);

	/// An empty heap string: the state a constructor starts from.
	explicit BasicObject(const Allocator &alloc) noexcept : alloc_(alloc) {
		set_heap(ObjectType::String, nullptr);
	}

	[[nodiscard]]
	bool is_on_heap() const noexcept {
		return repr_.heap.size == HEAP;
	}

	void set_heap(ObjectType type, void *ptr) noexcept {
		const LruBytes lru = repr_.heap.lru;
		repr_.heap = Heap{.type = type, .size = HEAP, .lru = lru, .ptr = ptr};
	}

	void set_embedded(std::string_view text) noexcept {
		REDIS_VERIFY(text.size() <= EMBEDDED_CAPACITY);
		const LruBytes lru = repr_.heap.lru;
		repr_.embedded     = Embedded{.type  = ObjectType::String,
									  .size  = static_cast<uint8_t>(text.size()),
									  .lru   = lru,
									  .chars = {}};
		if (!text.empty())
			std::memcpy(repr_.embedded.chars.data(), text.data(), text.size());
	}

	/// Allocate a T and build it by uses-allocator construction, so a
	/// container gets this object's allocator.
	template <typename T, typename... Args>
	[[nodiscard("dropping it leaks the new value")]]
	T *create(Args &&...args) {
		using value_traits = std::allocator_traits<rebound<T>>;
		rebound<T> alloc(alloc_);
		T *place = value_traits::allocate(alloc, 1);
		try {
			std::uninitialized_construct_using_allocator(
				place, alloc, std::forward<Args>(args)...);
		} catch (...) {
			value_traits::deallocate(alloc, place, 1);
			throw;
		}
		return place;
	}

	template <typename T>
	void release(T *place) noexcept {
		using value_traits = std::allocator_traits<rebound<T>>;
		rebound<T> alloc(alloc_);
		value_traits::destroy(alloc, place);
		value_traits::deallocate(alloc, place, 1);
	}

	/// A copy of \p source's heap value in storage from this allocator.
	[[nodiscard("dropping it leaks the copied value")]]
	void *clone(const BasicObject &source) {
		const void *ptr = source.repr_.heap.ptr;
		if (ptr == nullptr) return nullptr;
		switch (source.type()) {
		case ObjectType::String:
			return create<String>(*static_cast<const String *>(ptr));
		case ObjectType::List:
			return create<List>(*static_cast<const List *>(ptr));
		case ObjectType::Set:
			return create<Set>(*static_cast<const Set *>(ptr));
		case ObjectType::Hash:
			return create<Hash>(*static_cast<const Hash *>(ptr));
		}
		REDIS_UNREACHABLE();
	}

	/// \p source's heap value, moved into storage from this allocator.
	[[nodiscard("dropping it leaks the moved value")]]
	void *move_across(BasicObject &source) {
		void *ptr = source.repr_.heap.ptr;
		switch (source.type()) {
		case ObjectType::String:
			return create<String>(std::move(*static_cast<String *>(ptr)));
		case ObjectType::List:
			return create<List>(std::move(*static_cast<List *>(ptr)));
		case ObjectType::Set:
			return create<Set>(std::move(*static_cast<Set *>(ptr)));
		case ObjectType::Hash:
			return create<Hash>(std::move(*static_cast<Hash *>(ptr)));
		}
		REDIS_UNREACHABLE();
	}

	void destroy() noexcept {
		if (!is_on_heap() || repr_.heap.ptr == nullptr) return;
		void *ptr = repr_.heap.ptr;
		switch (type()) {
		case ObjectType::String: release(static_cast<String *>(ptr)); break;
		case ObjectType::List: release(static_cast<List *>(ptr)); break;
		case ObjectType::Set: release(static_cast<Set *>(ptr)); break;
		case ObjectType::Hash: release(static_cast<Hash *>(ptr)); break;
		}
		repr_.heap.ptr = nullptr;
	}

	/// Take \p other's value. \pre This object holds no heap value, and its
	///      allocator can free \p other's.
	void steal(BasicObject &other) noexcept {
		repr_ = other.repr_;
		if (other.is_on_heap()) other.repr_.heap.ptr = nullptr;
	}

	REDIS_NO_UNIQUE_ADDRESS Allocator alloc_;
	// Zeroed, so the clock of a new object reads 0 (set_heap() keeps it).
	Repr repr_{};
	// NOLINTEND(cppcoreguidelines-pro-type-union-access)
};

static_assert(sizeof(BasicObject<std::allocator<char>>) ==
				  BasicObject<std::allocator<char>>::STATELESS_SIZE,
			  "a type tag and a pointer, as in robj");

} // namespace redis::detail
