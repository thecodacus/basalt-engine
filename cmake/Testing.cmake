# Test registration, docs/design/02-RepoAndBuild.md section 2.2.8.
# doctest's own CMake helpers are vendored unchanged at ThirdParty/doctest/.

include("${CMAKE_SOURCE_DIR}/ThirdParty/doctest/doctest.cmake")

# Every test executable calls bs_add_test_executable() instead of
# bs_set_compiler_options() directly. ADD_LABELS turns doctest test-suite
# names (Unit, Gpu, Editor, Slow) into CTest labels; JUNIT_OUTPUT_DIR makes
# CTest write one JUnit XML per test into <build>/test-results/.
function(bs_add_test_executable target)
	bs_set_compiler_options(${target})
	# The JUnit reporter does not create its output directory itself.
	file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/test-results")
	doctest_discover_tests(${target}
		ADD_LABELS 1
		JUNIT_OUTPUT_DIR "${CMAKE_BINARY_DIR}/test-results")
endfunction()