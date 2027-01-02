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

add_executable(test_data_chunk
    test_data_chunk.cpp
)
target_link_libraries(test_data_chunk PRIVATE
    irminsul_core
)

add_test(NAME data_chunk COMMAND test_data_chunk)

add_executable(test_zone_map
    test_zone_map.cpp
)
target_link_libraries(test_zone_map PRIVATE
    irminsul_core
)

add_test(NAME zone_map COMMAND test_zone_map)

add_executable(test_bplus_tree
    test_bplus_tree.cpp
)
target_link_libraries(test_bplus_tree PRIVATE
    irminsul_core
)

add_test(NAME bplus_tree COMMAND test_bplus_tree)
