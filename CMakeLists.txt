cmake_minimum_required(VERSION 3.21)
project(AstarDevDirectoryComparer VERSION 1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Qt6 6.4 REQUIRED COMPONENTS Widgets Concurrent)
find_package(KF6KIO REQUIRED)

qt_standard_project_setup()

qt_add_executable(directory-comparer
    src/main.cpp
    src/mainwindow.cpp
    src/mainwindow.h
    src/directorycomparison.cpp
    src/directorycomparison.h
    src/trash.cpp
    src/trash.h
)

target_link_libraries(directory-comparer
    PRIVATE
        Qt6::Widgets
        Qt6::Concurrent
        KF6::KIOCore
        KF6::KIOWidgets
)

enable_testing()
add_executable(directory-comparer-tests
    tests/directorycomparison_tests.cpp
    src/directorycomparison.cpp
    src/directorycomparison.h
    src/trash.cpp
    src/trash.h
)
target_include_directories(directory-comparer-tests PRIVATE src)
target_link_libraries(directory-comparer-tests PRIVATE Qt6::Core)
add_test(NAME directory-comparer-tests COMMAND directory-comparer-tests)

install(TARGETS directory-comparer
    RUNTIME DESTINATION bin
)
