# Test registration, docs/design/02-RepoAndBuild.md section 2.2.8.
# doctest's own CMake helpers are vendored at ThirdParty/doctest/; see that
# directory's VERSION.txt for the one local change and why it is there.

include("${CMAKE_SOURCE_DIR}/ThirdParty/doctest/doctest.cmake")

# Every test executable calls bs_add_test_executable() instead of
# bs_set_compiler_options() directly. ADD_LABELS turns doctest test-suite
# names (Unit, Gpu, Editor, Slow) into CTest labels; JUNIT_OUTPUT_DIR makes
# CTest write one JUnit XML per test into <build>/test-results/.
#
# Tools/run_all_tests.sh and the CI jobs select by those labels and by nothing
# else, so a test in no suite is a test CI never runs, and a suite named for a
# subsystem rather than for a pass is one too: a case carries exactly one suite
# name, so there is no nesting to fall back on. Tools/ci/check_test_labels.py,
# run by Tools/run_all_tests.sh, fails on either. Docs/design/13-Testing.md
# section 13.3 records the rule and the one exception to it.
function(bs_add_test_executable target)
	bs_set_compiler_options(${target})
	# The JUnit reporter does not create its output directory itself.
	file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/test-results")
	doctest_discover_tests(${target}
		ADD_LABELS 1
		JUNIT_OUTPUT_DIR "${CMAKE_BINARY_DIR}/test-results")
endfunction()