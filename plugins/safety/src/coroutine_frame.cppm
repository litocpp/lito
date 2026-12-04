module safety:coroutine_frame;

import std;
import safety.ffi.clang;
import :borrow;
import :place;

namespace safety_plugin
{

auto has_coroutine_frame_operations(const clang::FunctionDecl&) -> bool;
auto coroutine_promise_origin(const clang::Expr*) -> Place;

class CoroutineFramePath {
    enum Phase : unsigned
    {
        Unspecified = 1,
        Suspended   = 2,
        Final       = 4,
        Ended       = 8,
        Empty       = 16,
        Noop        = 32,
    };

    enum class ValueKind
    {
        Handle,
        Address,
        Promise
    };

    struct FrameRef {
        Place              source;
        const clang::Expr* origin {};
        bool               retired {};
        Phase              initial { Unspecified };

        auto operator==(const FrameRef&) const -> bool = default;
    };

    using Frames = std::vector<FrameRef>;

    struct Binding {
        Place     place;
        ValueKind kind;
        Frames    frames;

        auto operator==(const Binding&) const -> bool = default;
    };

    struct Frame {
        FrameRef              identity;
        unsigned              phases;
        clang::SourceLocation transition;

        auto operator==(const Frame&) const -> bool = default;
    };

    std::vector<Binding> bindings_;
    std::vector<Frame>   states_;

    auto binding(const Place&) const -> const Binding*;
    auto phase(const FrameRef&) const -> unsigned;
    auto transition(const FrameRef&) const -> clang::SourceLocation;
    auto set_phase(const FrameRef&, unsigned, clang::SourceLocation = {}) -> void;
    auto fresh(const FrameRef&, unsigned, clang::SourceLocation) -> void;
    auto bind(Place, ValueKind, Frames) -> void;
    auto forget(const Place&) -> void;
    auto resolve(const clang::FunctionDecl&, const clang::Expr*, ValueKind) const -> Frames;
    auto check_promise(const clang::FunctionDecl&,
                       const clang::Expr*,
                       clang::SourceLocation,
                       SafetyDiagnostic) const -> void;

public:
    auto operator==(const CoroutineFramePath&) const -> bool = default;
    auto merge(const CoroutineFramePath&) -> bool;
    auto transfer(const clang::FunctionDecl&,
                  const clang::CFGElement&,
                  InvalidatePlace,
                  SafetyDiagnostic) -> void;
    auto refine(const clang::FunctionDecl&, const clang::Expr*, bool true_edge) -> bool;
};

class CoroutineFrames {
    std::vector<CoroutineFramePath> paths_;
    bool                            widened_ {};

public:
    auto merge(const CoroutineFrames&) -> bool;
    auto transfer(const clang::FunctionDecl&,
                  const clang::CFGElement&,
                  InvalidatePlace,
                  SafetyDiagnostic) -> void;
    auto refine(const clang::FunctionDecl&, const clang::Expr*, bool true_edge) -> bool;
};

} // namespace safety_plugin
