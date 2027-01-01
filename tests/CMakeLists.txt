add_executable(test_phase0_smoke
    test_phase0_smoke.cpp
)
target_link_libraries(test_phase0_smoke PRIVATE
    irminsul_core
)

add_test(NAME phase0_smoke COMMAND test_phase0_smoke)
