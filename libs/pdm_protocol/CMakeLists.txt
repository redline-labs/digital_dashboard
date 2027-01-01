# The protocol PDM Manager speaks to a MoTeC PDM over CAN: a session that can
# only read, and the one class that can change a unit. What is read and written
# is pdm_config's business. See docs/libs/pdm_protocol.md.
add_library(pdm_protocol STATIC
    src/link.cpp
    src/programmer.cpp
    src/read_session.cpp
)
target_include_directories(pdm_protocol PUBLIC include)
target_link_libraries(pdm_protocol
    PUBLIC
        can
        crc
        helpers
        pdm_config
    PRIVATE
        spdlog::spdlog
)

# Against a fake unit that holds the real one's rules (its flash only clears
# bits, its statuses, its flow control) and can misbehave. The real firmware is
# the other end in sims/boards/pdm32/tests/test_flash.cpp.
add_executable(pdm_protocol_test_session tests/test_session.cpp)
target_link_libraries(pdm_protocol_test_session PRIVATE pdm_protocol mctest)
add_project_test(TARGET pdm_protocol_test_session LABELS pdm_protocol unit)

add_executable(pdm_protocol_test_programmer tests/test_programmer.cpp)
target_link_libraries(pdm_protocol_test_programmer PRIVATE pdm_protocol mctest)
add_project_test(TARGET pdm_protocol_test_programmer LABELS pdm_protocol unit)
