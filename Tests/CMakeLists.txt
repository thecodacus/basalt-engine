# Test executables, docs/design/02-RepoAndBuild.md sections 2.2.6 and 2.2.8.
# cmake/Testing.cmake (M0.6) defines bs_add_test_executable(); until then the
# targets are plain executables so the skeleton builds.

add_executable(BasaltTests
	Engine/TestMain.cpp)

bs_set_compiler_options(BasaltTests)

target_link_libraries(BasaltTests PRIVATE Basalt)

add_executable(BasaltEditorTests
	Editor/TestMain.cpp)

bs_set_compiler_options(BasaltEditorTests)

target_link_libraries(BasaltEditorTests PRIVATE BasaltEditorLib)