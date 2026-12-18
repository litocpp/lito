add_library(lito.cpp STATIC)
target_compile_features(lito.cpp PUBLIC cxx_std_20)
target_sources(
  lito.cpp
  PRIVATE src/bmi/plan.cpp
          src/modules/graph.cpp
          src/package/adapter.cpp
          src/package/plan.cpp)
target_sources(
  lito.cpp
  PUBLIC FILE_SET
         modules
         TYPE
         CXX_MODULES
         FILES
         src/c/compiler.cppm
         src/c/lexical.cppm
         src/build/mod.cppm
         src/build/plan.cppm
         src/build/scan.cppm
         src/build/unit.cppm
         src/compiler/binding.cppm
         src/compiler/common.cppm
         src/bmi/artifact.cppm
         src/bmi/compatibility.cppm
         src/bmi/mod.cppm
         src/bmi/plan.cppm
         src/compiler/argument.cppm
         src/compiler/driver.cppm
         src/compiler/error.cppm
         src/build/configuration.cppm
         src/compiler/option.cppm
         src/compiler/identity.cppm
         src/compiler/mod.cppm
         src/lib.cppm
         src/compiler/parser.cppm
         src/compiler/policy.cppm
         src/build/profile.cppm
         src/lexical/mod.cppm
         src/lexical/scanner.cppm
         src/source/mod.cppm
         src/lexical/token.cppm
         src/link.cppm
         src/header.cppm
         src/usage.cppm
         src/modules/convention.cppm
         src/modules/error.cppm
         src/modules/frontend.cppm
         src/modules/graph.cppm
         src/modules/mod.cppm
         src/package/adapter.cppm
         src/package/metadata.cppm
         src/package/mod.cppm
         src/package/plan.cppm
         src/package/spec.cppm
         src/package/target.cppm
         src/source/discovery.cppm
         src/standard_library/error.cppm
         src/standard_library/mod.cppm
         src/standard_library/model.cppm)
target_link_libraries(lito.cpp PUBLIC lito.core lito.frontend rstd.std)
target_link_libraries(lito.cpp PRIVATE ligraph::ligraph)
