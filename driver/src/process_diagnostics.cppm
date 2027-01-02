module lito.driver:process_diagnostics;

import rstd;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace lito
{

auto write_process_diagnostics(rstd::fmt::Formatter& formatter,
                               ref<str>              standard_error,
                               ref<str>              standard_output) -> bool {
    auto write_output = [&](ref<str> stream, ref<str> output) {
        output = output.trim_ascii();
        if (output.is_empty()) return true;
        if (output.contains("\0"_str))
            return formatter.write_fmt(
                rstd::fmt::Arguments::make("\n{}:\n[binary output omitted]", stream));
        auto length = rstd::cmp::min(output.len(), usize(16 * 1024));
        while (! output.is_char_boundary(length)) --length;
        if (! formatter.write_fmt(rstd::fmt::Arguments::make(
                "\n{}:\n{}", stream, output.get(usize {}, length).unwrap())))
            return false;
        return length == output.len() || formatter.write_str("\n[output truncated]"_str);
    };
    return write_output("stderr"_str, standard_error) &&
           write_output("stdout"_str, standard_output);
}

} // namespace lito
