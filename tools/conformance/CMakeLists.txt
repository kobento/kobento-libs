# rc_conformance: this engine behind the AndroidX conformance runner (kobento-ts/conformance).
add_executable(rc_conformance rc_conformance.cpp)
target_link_libraries(rc_conformance PRIVATE rcskia rccore skia_lib)
