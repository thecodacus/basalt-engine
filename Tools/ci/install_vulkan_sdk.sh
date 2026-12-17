#!/usr/bin/env bash
# Installs the pinned LunarG Vulkan SDK on Linux and macOS runners and
# exports VULKAN_SDK for later steps (Docs/design/13-Testing.md section 13.8.2).
# Used by .github/workflows/ci.yml; run with bash from the repository root.
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"

# 1. Read the pinned version.
# shellcheck source=/dev/null
. "${REPO_ROOT}/Tools/ci/versions.env"

case "$(uname -s)" in
	Linux)
		PLATFORM=linux
		FILE="vulkansdk-linux-x86_64-${VULKAN_SDK_VERSION}.tar.xz"
		URL="https://sdk.lunarg.com/sdk/download/${VULKAN_SDK_VERSION}/linux/${FILE}"
		;;
	Darwin)
		PLATFORM=macos
		FILE="vulkansdk-macos-${VULKAN_SDK_VERSION}.zip"
		URL="https://sdk.lunarg.com/sdk/download/${VULKAN_SDK_VERSION}/mac/${FILE}"
		;;
	*)
		echo "error: unsupported platform $(uname -s)" >&2
		exit 1
		;;
esac

WORKDIR="$(mktemp -d)"
trap 'rm -rf "${WORKDIR}"' EXIT

# 2. Download.
echo "Downloading ${URL} ..."
curl -sSL --retry 3 -o "${WORKDIR}/${FILE}" "${URL}"

# 3. Verify the SHA-256 against Tools/ci/vulkan-sdk.sha256.
EXPECTED="$(awk -v p="${PLATFORM}" '$2 == p {print $1}' "${REPO_ROOT}/Tools/ci/vulkan-sdk.sha256")"
if [[ -z "${EXPECTED}" ]]; then
	echo "error: no checksum for ${PLATFORM} in Tools/ci/vulkan-sdk.sha256" >&2
	exit 1
fi
if command -v sha256sum > /dev/null 2>&1; then
	ACTUAL="$(sha256sum "${WORKDIR}/${FILE}" | awk '{print $1}')"
else
	ACTUAL="$(shasum -a 256 "${WORKDIR}/${FILE}" | awk '{print $1}')"
fi
if [[ "${EXPECTED}" != "${ACTUAL}" ]]; then
	echo "error: SHA-256 mismatch for ${FILE}" >&2
	echo "  expected ${EXPECTED}" >&2
	echo "  actual   ${ACTUAL}" >&2
	exit 1
fi
echo "SHA-256 OK."

# 4. Install. macOS runs the installer's command-line mode; Linux unpacks.
if [[ "${PLATFORM}" == macos ]]; then
	ditto -x -k "${WORKDIR}/${FILE}" "${WORKDIR}/unpacked"
	APP="$(find "${WORKDIR}/unpacked" -name '*.app' -maxdepth 3 | head -n 1)"
	if [[ -z "${APP}" ]]; then
		echo "error: no .app bundle in ${FILE}" >&2
		exit 1
	fi
	# The executable inside the bundle is named after the SDK, not "VulkanSDK",
	# so its name comes from the bundle's own Info.plist.
	EXECUTABLE="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleExecutable' "${APP}/Contents/Info.plist")"
	# The Qt Installer Framework has no option that overrides the install
	# directory: its command-line arguments are the ones in its string table
	# (accept-licenses, default-answer, confirm-command, script, ...) and the
	# target directory comes from the repository metadata, which says
	# @HomeDir@/VulkanSDK/<version>. So the install runs first and the SDK is
	# then looked for rather than assumed, and a miss prints what the installer
	# left behind instead of only naming the path that was expected.
	INSTALLER_LOG="${WORKDIR}/installer.log"
	set +e
	"${APP}/Contents/MacOS/${EXECUTABLE}" --accept-licenses --default-answer --confirm-command install 2>&1 |
		tee "${INSTALLER_LOG}"
	INSTALLER_STATUS="${PIPESTATUS[0]}"
	set -e
	if [[ "${INSTALLER_STATUS}" != 0 ]]; then
		echo "error: the macOS installer exited with ${INSTALLER_STATUS}" >&2
		exit 1
	fi

	# The header every SDK ships, so a hit is the SDK root's own marker.
	HEADER="include/vulkan/vulkan.hpp"
	SDK_ROOT="${HOME}/VulkanSDK/${VULKAN_SDK_VERSION}"
	if [[ ! -f "${SDK_ROOT}/${HEADER}" ]]; then
		SEARCH_ROOTS=("${HOME}" /opt /Applications /Library /usr/local /tmp)
		SDK_ROOT=""
		for ROOT in "${SEARCH_ROOTS[@]}"; do
			[[ -d "${ROOT}" ]] || continue
			FOUND="$(find "${ROOT}" -maxdepth 6 -path "*/${HEADER}" -type f 2>/dev/null | head -n 1)"
			if [[ -n "${FOUND}" ]]; then
				SDK_ROOT="$(dirname "$(dirname "$(dirname "${FOUND}")")")"
				break
			fi
		done
		if [[ -z "${SDK_ROOT}" ]]; then
			echo "error: no SDK found; the installer reported exit ${INSTALLER_STATUS} and none of" >&2
			echo "       ${SEARCH_ROOTS[*]} holds ${HEADER}" >&2
			for ROOT in "${SEARCH_ROOTS[@]}"; do
				if [[ -d "${ROOT}" ]]; then
					ls -la "${ROOT}" 2>/dev/null | head -n 20
				fi
			done
			exit 1
		fi
		echo "The installer did not use \${HOME}/VulkanSDK/${VULKAN_SDK_VERSION}; found the SDK at ${SDK_ROOT}."
	fi
else
	mkdir -p /opt/vulkansdk
	tar -xf "${WORKDIR}/${FILE}" -C /opt/vulkansdk --strip-components=1
	# The tarball unpacks a version directory holding the platform directory
	# x86_64; strip-components=1 removed the version directory, so VULKAN_SDK
	# is the platform-specific directory inside (the LunarG layout).
	SDK_ROOT=/opt/vulkansdk/x86_64
fi

# 5. Export for later steps.
# VULKAN_SDK alone is not enough. Since SDK 1.3.28x the loader is not in
# $VULKAN_SDK/lib but in a sub-directory, and CMake's FindVulkan searches
# $VULKAN_SDK, CMAKE_PREFIX_PATH and the file names it knows, so a configure
# with only VULKAN_SDK set fails with "Could NOT find Vulkan (missing:
# Vulkan_LIBRARY)" even though it reads the version from the headers. The
# loader's own directory goes on CMAKE_PREFIX_PATH; it is searched for rather
# than hard-coded, because that is the layout that moved. (Exporting
# Vulkan_LIBRARY would do nothing: find_library reads the CMake cache, not the
# environment.)
case "${PLATFORM}" in
	macos) LOADER_NAMES="libvulkan.1.dylib libvulkan.dylib" ;;
	*) LOADER_NAMES="libvulkan.so libvulkan.so.1" ;;
esac
LOADER=""
for NAME in ${LOADER_NAMES}; do
	# No -type filter: the macOS SDK ships the loader as a symlink to the
	# versioned file, and a symlink links as well as a regular file does.
	CANDIDATE="$(find "${SDK_ROOT}" -name "${NAME}" 2>/dev/null | head -n 1)"
	if [[ -n "${CANDIDATE}" ]]; then
		LOADER="${CANDIDATE}"
		break
	fi
done
if [[ -z "${LOADER}" ]]; then
	echo "error: no Vulkan loader (${LOADER_NAMES}) found under ${SDK_ROOT}" >&2
	# Name what is there instead: the loader's location is the thing that has
	# moved before, so the next failure should say where it went.
	for DIR in "${SDK_ROOT}/lib" "${SDK_ROOT}"; do
		if [[ -d "${DIR}" ]]; then
			echo "contents of ${DIR}:" >&2
			ls -la "${DIR}" 2>&1 | head -n 40 >&2
			break
		fi
	done
	exit 1
fi

echo "VULKAN_SDK=${SDK_ROOT}" >> "${GITHUB_ENV}"
echo "CMAKE_PREFIX_PATH=${SDK_ROOT}:$(dirname "${LOADER}")" >> "${GITHUB_ENV}"
echo "${SDK_ROOT}/bin" >> "${GITHUB_PATH}"
echo "Vulkan SDK ${VULKAN_SDK_VERSION} installed at ${SDK_ROOT}; loader at ${LOADER}."
