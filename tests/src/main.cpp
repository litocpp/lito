import rstd;
import rstd.test;

auto main(int argc, char** argv) -> int {
    rstd::env::args_init(argc, argv);
    return rstd::test::run_registered().to_primitive();
}
