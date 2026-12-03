# An Ethernet PHY's management registers (clause 22): what a board puts on a MAC's MDIO bus.
add_library(sim_eth_phy STATIC src/eth_phy.cpp)
target_include_directories(sim_eth_phy PUBLIC include)
target_link_libraries(sim_eth_phy PUBLIC sim_common)

add_executable(eth_phy_test_registers tests/test_eth_phy.cpp)
target_link_libraries(eth_phy_test_registers PRIVATE sim_eth_phy mctest)
add_project_test(TARGET eth_phy_test_registers LABELS eth_phy unit)
