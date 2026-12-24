#!/usr/bin/env bash
# Runs every test step and prints the summary table (Docs/design/13-Testing.md
# section 13.7.1). Exits 0 only if every executed step passed; skipped steps
# are printed as SKIPPED so a partial run can't be mistaken for a full one.
set -u

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "${REPO_ROOT}"

PRESET="debug"
SKIP_GPU=0
SKIP_SLOW=0
KEEP_GOING=0

while [[ $# -gt 0 ]]; do
	case "$1" in
	--preset)
		PRESET="${2:?--preset requires a value}"
		shift 2
		;;
	--skip-gpu)
		SKIP_GPU=1
		shift
		;;
	--skip-slow)
		SKIP_SLOW=1
		shift
		;;
	--keep-going)
		KEEP_GOING=1
		shift
		;;
	*)
		echo "error: unknown argument '$1'" >&2
		exit 2
		;;
	esac
done

STEPS=() # "name|status|seconds" entries for the summary.
FAILED=0
STOPPED=0

record()
{
	STEPS+=("$1|$2|$3")
}

run_step()
{
	# run_step <name> <command...>
	local name="$1"
	shift
	if [[ "${STOPPED}" == 1 ]]; then
		record "${name}" "SKIPPED" "0"
		return 0
	fi
	local start end duration rc
	start="$(date +%s)"
	"$@"
	rc=$?
	end="$(date +%s)"
	duration=$((end - start))
	if [[ ${rc} -eq 0 ]]; then
		record "${name}" "PASS" "${duration}"
	else
		record "${name}" "FAIL" "${duration}"
		FAILED=1
		if [[ "${KEEP_GOING}" == 0 ]]; then
			STOPPED=1
		fi
	fi
	return ${rc}
}

skip_step()
{
	record "$1" "SKIPPED" "0"
}

# 1. Build.
run_step "Build" cmake --preset "${PRESET}"
run_step "Build" cmake --build --preset "${PRESET}" -j

# 2. Static checks.
run_step "clang-format" bash -c "
	git ls-files -z 'Basalt/*.h' 'Basalt/*.cpp' 'Editor/*.h' 'Editor/*.cpp' \
	    'Runtime/*.h' 'Runtime/*.cpp' 'Tools/basaltctl/*.h' 'Tools/basaltctl/*.cpp' \
	    'Tests/*.h' 'Tests/*.cpp' |
	xargs -0 --no-run-if-empty clang-format --dry-run --Werror"
run_step "check_includes" python3 Tools/check_includes.py
run_step "check labels" python3 Tools/ci/check_test_labels.py --preset "${PRESET}"

# 3. Unit tests.
run_step "ctest Unit" ctest --preset "${PRESET}" -L Unit --output-on-failure

# 4. GPU and editor tests.
if [[ ${SKIP_GPU} == 1 ]]; then
	skip_step "ctest Gpu"
	skip_step "ctest Editor"
else
	run_step "ctest Gpu" ctest --preset "${PRESET}" -L Gpu --output-on-failure
	run_step "ctest Editor" ctest --preset "${PRESET}" -L Editor --output-on-failure
fi

# 5. Project tests.
FEATURE_TEST="build/${PRESET}/bin/BasaltEditor"
FEATURE_TEST_PROJECT="Tests/Projects/FeatureTest/FeatureTest.bsproj"
# These steps need the --run-tests batch mode of 10-Editor.md section 10.1.4, which
# arrived with M11.8, and they need the every-feature project of
# 13-Testing.md section 13.2.1, which is M11.10's. The step asks the editor whether
# it has the mode and the tree whether the project is there instead of failing for
# either reason the step cannot fix; each half starts running by itself the moment
# the thing it needs exists.
EDITOR_HAS_BATCH_MODE=0
if [[ -x "${FEATURE_TEST}" ]] && "${FEATURE_TEST}" --help 2>/dev/null | grep -q -- '--run-tests'; then
	EDITOR_HAS_BATCH_MODE=1
fi
if [[ ${SKIP_GPU} == 1 || ! -x "${FEATURE_TEST}" || ${EDITOR_HAS_BATCH_MODE} == 0 ]]; then
	[[ ${EDITOR_HAS_BATCH_MODE} == 0 ]] && echo "note: BasaltEditor has no --run-tests yet; project tests are skipped"
	skip_step "FeatureTest"
	skip_step "Sample projects"
elif [[ ! -e "${FEATURE_TEST_PROJECT}" ]]; then
	echo "note: ${FEATURE_TEST_PROJECT} does not exist yet (M11.10); project tests are skipped"
	skip_step "FeatureTest"
	skip_step "Sample projects"
else
	run_step "FeatureTest" \
		"${FEATURE_TEST}" --headless \
		--project "${FEATURE_TEST_PROJECT}" --run-tests --coverage \
		--test-report "build/${PRESET}/test-results/junit-featuretest.xml" \
		--coverage-report "build/${PRESET}/test-results/script-coverage.json"
	SAMPLES=(Tests/Projects/Samples/*/*.bsproj)
	if [[ -e "${SAMPLES[0]}" ]]; then
		for project in "${SAMPLES[@]}"; do
			run_step "Sample: ${project}" \
				"${FEATURE_TEST}" --headless --project "${project}" --run-tests
		done
	else
		skip_step "Sample projects"
	fi
fi

# 6. Slow tests.
if [[ ${SKIP_SLOW} == 1 || ${SKIP_GPU} == 1 ]]; then
	skip_step "ctest Slow"
else
	run_step "ctest Slow" ctest --preset "${PRESET}" -L Slow --output-on-failure
fi

# 7. Summary.
echo ""
printf '%-40s %-9s %s\n' "Step" "Result" "Duration"
printf '%-40s %-9s %s\n' "----" "------" "--------"
for entry in "${STEPS[@]}"; do
	IFS='|' read -r name status seconds <<< "${entry}"
	printf '%-40s %-9s %ss\n' "${name}" "${status}" "${seconds}"
done

if [[ ${FAILED} == 1 ]]; then
	echo ""
	echo "RESULT: FAIL"
	exit 1
fi
echo ""
echo "RESULT: PASS"
exit 0