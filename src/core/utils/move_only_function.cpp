#include "move_only_function.hpp"

// The fallback move_only_function only exists where the standard library has
// none.
#ifndef __cpp_lib_move_only_function
namespace redis::detail {

void mof_empty_manager(mof_op /*unused*/, mof_storage * /*unused*/,
					   mof_storage * /*unused*/) noexcept {}

} // namespace redis::detail
#endif
