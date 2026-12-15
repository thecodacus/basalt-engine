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
	INSTALLER="$(find "${WORKDIR}/unpacked" -name '*.app' -maxdepth 3 | head -n 1)"
	"${INSTALLER}/Contents/MacOS/VulkanSDK" --accept-licenses --default-answer --confirm-command install
	SDK_ROOT="${HOME}/VulkanSDK/${VULKAN_SDK_VERSION}"
else
	mkdir -p /opt/vulkansdk
	tar -xf "${WORKDIR}/${FILE}" -C /opt/vulkansdk --strip-components=1
	# The tarball unpacks a version directory holding the platform directory
	# x86_64; strip-components=1 removed the version directory, so VULKAN_SDK
	# is the platform-specific directory inside (the LunarG layout).
	SDK_ROOT=/opt/vulkansdk/x86_64
fi

# 5. Export for later steps.
echo "VULKAN_SDK=${SDK_ROOT}" >> "${GITHUB_ENV}"
echo "${SDK_ROOT}/bin" >> "${GITHUB_PATH}"
echo "Vulkan SDK ${VULKAN_SDK_VERSION} installed at ${SDK_ROOT}."