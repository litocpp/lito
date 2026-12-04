module safety:coroutine_task;

import safety.ffi.clang;
import :place;

namespace safety_plugin
{

enum class TaskCallKind
{
    None,
    IntoFuture,
    IntoCoro,
    BlockOn,
    Spawn,
    Poll
};

auto is_rstd_coroutine_task(clang::QualType type) -> bool;
auto task_result_type(clang::QualType type) -> clang::QualType;
auto task_call_kind(const Call& call) -> TaskCallKind;
auto task_poll_source(const Call& call) -> const clang::Expr*;

} // namespace safety_plugin
