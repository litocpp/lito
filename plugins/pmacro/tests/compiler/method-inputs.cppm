export module method_inputs;

import std;
import available;

export namespace sample
{
struct Input;
struct [[pmacro::attr("compiler-test::method_inputs")]] Before {
    auto read(const Input& input) const -> int;
};

struct Input {
    std::optional<int> item;
    auto               schema() const -> std::span<foreign::Value>;
};
struct [[pmacro::attr("compiler-test::method_inputs")]] After {
    auto read(const Input& input) const -> int;
};

struct Options {
    int*   data;
    double scale;
};
struct [[pmacro::attr("compiler-test::method_inputs")]] NamedField {
    auto read(decltype(static_cast<Options*>(nullptr)->scale), Options options = { nullptr, 2.5 })
        -> int;
};

struct Index {
    Index(int);
    int operator()(int) const;
};
struct [[pmacro::attr("compiler-test::method_inputs")]] Expression {
    auto read(Index index = Index(1)) -> decltype(index(0));
};
} // namespace sample
