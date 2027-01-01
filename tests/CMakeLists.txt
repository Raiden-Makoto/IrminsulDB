add_executable(test_phase0_smoke
    test_phase0_smoke.cpp
)
target_link_libraries(test_phase0_smoke PRIVATE
    irminsul_core
)

add_test(NAME phase0_smoke COMMAND test_phase0_smoke)

add_executable(test_schema
    test_schema.cpp
)
target_link_libraries(test_schema PRIVATE
    irminsul_core
)

add_test(NAME schema COMMAND test_schema)
