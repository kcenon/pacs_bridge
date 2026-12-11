# =============================================================================
# PACS Bridge Fuzzing Targets (libFuzzer / Standalone Corpus Runner)
# =============================================================================
#
# Usage (libFuzzer + ASan + UBSan with Clang on Linux):
#   cmake -B build-fuzz -G Ninja \
#     -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
#     -DCMAKE_BUILD_TYPE=RelWithDebInfo \
#     -DBRIDGE_BUILD_FUZZ=ON \
#     -DBRIDGE_BUILD_TESTS=OFF \
#     -DBRIDGE_BUILD_EXAMPLES=OFF
#   cmake --build build-fuzz --parallel
#
# Usage (Standalone corpus runner with ASan + UBSan on any platform):
#   cmake -B build-fuzz-standalone -G Ninja \
#     -DBRIDGE_BUILD_FUZZ=ON \
#     -DBRIDGE_FUZZ_STANDALONE=ON \
#     -DBRIDGE_BUILD_TESTS=OFF \
#     -DBRIDGE_BUILD_EXAMPLES=OFF
#   cmake --build build-fuzz-standalone --parallel
# =============================================================================

set(PACS_BRIDGE_FUZZ_TARGETS
    fuzz_hl7_parser
    fuzz_hl7_streaming_parser
    fuzz_hl7_zero_copy_parser
    fuzz_hl7_input_validator
    fuzz_fhir_bundle_parser
)

if(BRIDGE_FUZZ_STANDALONE)
    message(STATUS "Building fuzz targets in standalone corpus-runner mode")
    set(FUZZ_COMPILE_FLAGS -fno-omit-frame-pointer)
    set(FUZZ_LINK_FLAGS "")
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        list(APPEND FUZZ_COMPILE_FLAGS -fsanitize=address,undefined)
        list(APPEND FUZZ_LINK_FLAGS -fsanitize=address,undefined)
    endif()
else()
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        message(FATAL_ERROR
            "libFuzzer requires Clang. Pass -DCMAKE_CXX_COMPILER=clang++ "
            "or enable -DBRIDGE_FUZZ_STANDALONE=ON for a standalone corpus runner.")
    endif()
    message(STATUS "Building fuzz targets with libFuzzer + ASan + UBSan")
    set(FUZZ_COMPILE_FLAGS -fsanitize=fuzzer-no-link,address,undefined -fno-omit-frame-pointer)
    set(FUZZ_LINK_FLAGS -fsanitize=fuzzer,address,undefined)
    if(UNIX AND NOT APPLE)
        # Use lld if available so symbol resolution between libc++ (std::__1::)
        # and Ubuntu's libclang_rt.fuzzer.a (std::__cxx11::) is order-independent.
        list(APPEND FUZZ_LINK_FLAGS -fuse-ld=lld)
    endif()

    # Instrument the main library with fuzzer coverage and sanitizers
    target_compile_options(pacs_bridge PRIVATE ${FUZZ_COMPILE_FLAGS})
    target_link_options(pacs_bridge PUBLIC -fsanitize=address,undefined)
endif()

foreach(target_name ${PACS_BRIDGE_FUZZ_TARGETS})
    if(BRIDGE_FUZZ_STANDALONE)
        add_executable(${target_name}
            ${target_name}.cpp
            fuzz_standalone_main.cpp
        )
    else()
        add_executable(${target_name}
            ${target_name}.cpp
        )
    endif()

    target_link_libraries(${target_name} PRIVATE pacs::bridge)
    if(NOT BRIDGE_FUZZ_STANDALONE AND UNIX AND NOT APPLE)
        # Clang driver strips -lstdc++ when -stdlib=libc++ is active; pass
        # directly to lld via -Wl, so libclang_rt.fuzzer.a resolves std::__cxx11.
        target_link_options(${target_name} PRIVATE
            -Wl,--no-as-needed
            -Wl,-lstdc++
            -Wl,-lc++abi
            -Wl,--as-needed
        )
    endif()
    target_compile_features(${target_name} PRIVATE cxx_std_23)

    if(BRIDGE_FUZZ_STANDALONE)
        target_compile_options(${target_name} PRIVATE ${FUZZ_COMPILE_FLAGS})
        target_link_options(${target_name} PRIVATE ${FUZZ_LINK_FLAGS})
    else()
        target_compile_options(${target_name} PRIVATE -fsanitize=fuzzer,address,undefined -fno-omit-frame-pointer)
        target_link_options(${target_name} PRIVATE ${FUZZ_LINK_FLAGS})
    endif()

    set_target_properties(${target_name} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/fuzz"
    )
endforeach()
