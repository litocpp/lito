#pragma once

namespace safety_plugin
{
enum class Mode { Check, DeferFlow, Extract, Merge, IndexedCheck };

struct Options {
    Mode mode { Mode::Check };
    std::string input;
    std::string output;
};

auto make_consumer(clang::CompilerInstance&, Options) -> std::unique_ptr<clang::ASTConsumer>;
}
