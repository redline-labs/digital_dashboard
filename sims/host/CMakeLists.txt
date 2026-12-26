# What every simulator's `serve` is made of, whatever the device: the serve loop
# (real time or stepped, agent calls on the simulation's thread), each CAN port
# as a can::Channel bridged onto zenoh as can_bridge would bridge a real one, the
# serve config, and the agent-method plumbing (control.h). A device plugs in as a
# ServedBoard (served_board.h).
add_library(sim_host STATIC
    candump.cpp
    control.cpp
    hosted_board.cpp
    ports.cpp
    serve_config.cpp
    server.cpp
    signals.cpp
    sim_channel.cpp
    debug/debugger.cpp
    debug/methods.cpp
    debug/names.cpp
    debug/session.cpp
    debug/source.cpp
    debug/symbols.cpp
)
# Included as "host/server.h".
target_include_directories(sim_host PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(sim_host
    PUBLIC
        can
        can_zenoh
        sim_common
        agent_control_core
        helpers
        nlohmann_json::nlohmann_json
        spdlog::spdlog
    PRIVATE
        cli
        node_config
        yaml-cpp::yaml-cpp
)

# `sim serve` and `sim run` of a BoardSpec. Apart, so that a test of a board links no node.
add_library(sim_host_verbs STATIC board_verbs.cpp)
target_link_libraries(sim_host_verbs PUBLIC sim_host cli PRIVATE core node_health zenoh_pub_sub)

# The CAN port as a can::Channel and the serve config, without a device.
add_executable(sim_host_test_channel_config tests/test_sim_channel.cpp)
target_link_libraries(sim_host_test_channel_config PRIVATE sim_host mctest)
add_project_test(TARGET sim_host_test_channel_config LABELS sim_host unit)

add_executable(sim_host_test_candump tests/test_candump.cpp)
target_link_libraries(sim_host_test_candump PRIVATE sim_host mctest)
add_project_test(TARGET sim_host_test_candump LABELS sim_host unit)

# Debugging by the lines and variables of a firmware's C, over a CPU made up for it.
add_executable(sim_host_test_source tests/test_source.cpp)
target_link_libraries(sim_host_test_source PRIVATE sim_host mctest)
add_project_test(TARGET sim_host_test_source LABELS sim_host unit)

# What every board gets from its BoardSpec, over a board made up for it.
add_executable(sim_host_test_hosted_board tests/test_hosted_board.cpp)
target_link_libraries(sim_host_test_hosted_board PRIVATE sim_host mctest)
add_project_test(TARGET sim_host_test_hosted_board LABELS sim_host unit)

# A simulated device's Ethernet reaching the host: a gateway on a private subnet (ARP, DHCP, echo, TCP to the
# device) and host ports forwarded through it. Workstation only, like everything under sims/.
add_library(sim_host_net STATIC net/gateway.cpp net/forwarder.cpp net/link.cpp)
target_include_directories(sim_host_net PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(sim_host_net PUBLIC sim_common PRIVATE spdlog::spdlog)

add_executable(sim_host_net_test_gateway net/tests/test_gateway.cpp)
target_link_libraries(sim_host_net_test_gateway PRIVATE sim_host_net mctest)
add_project_test(TARGET sim_host_net_test_gateway LABELS sim_host_net unit)

# Over loopback sockets.
add_executable(sim_host_net_test_forwarder net/tests/test_forwarder.cpp)
target_link_libraries(sim_host_net_test_forwarder PRIVATE sim_host_net mctest)
add_project_test(TARGET sim_host_net_test_forwarder LABELS sim_host_net net)
