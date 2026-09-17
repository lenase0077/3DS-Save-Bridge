add_executable(savebridge-server src/main.cpp)
target_compile_features(savebridge-server PRIVATE cxx_std_17)
target_link_libraries(savebridge-server PRIVATE ws2_32)

add_executable(savebridge-gui WIN32 src/gui.cpp)
target_compile_features(savebridge-gui PRIVATE cxx_std_17)
target_link_libraries(savebridge-gui PRIVATE comctl32 ole32 shell32 ws2_32)
