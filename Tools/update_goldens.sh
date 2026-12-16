#!/usr/bin/env bash
# Regenerates the golden images (Docs/design/13-Testing.md section 13.5.4).
#
# The goldens are bound to the CI image (Tools/ci/IMAGE_VERSION and the
# manifest's CiImage field), so by default this script runs everything inside
# the engine-ci container with the repository mounted. Capturing on a developer
# machine produces images made by that machine's driver, which is exactly what
# that binding exists to prevent.
#
# Usage:
#   Tools/update_goldens.sh                 # in the engine-ci container
#   Tools/update_goldens.sh --local         # on this machine, no container
#   Tools/update_goldens.sh --in-container  # the body, run by the container
#
# Afterwards Tests/Goldens/CHANGES.md lists what changed. A PR that changes
# goldens pastes that table into its description with before and after images
# (13-Testing.md section 13.5.4).

set -euo pipefail

RepositoryRoot="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$RepositoryRoot"

GoldenDirectory="Tests/Goldens"
Manifest="$GoldenDirectory/manifest.json"
ImageVersion="$(tr -d '[:space:]' < Tools/ci/IMAGE_VERSION)"
ImageTag="engine-ci:$ImageVersion"

if [[ ! -f "$Manifest" ]]; then
    echo "error: $Manifest is missing" >&2
    exit 1
fi

hash_goldens() {
    # One "hash  name" line per golden, sorted by name, so a rename shows up as
    # two rows instead of a diff and CHANGES.md is stable between runs.
    local output="$1"
    : >"$output"
    find "$GoldenDirectory" -maxdepth 1 -type f -name '*.png' -print0 2>/dev/null |
        sort -z |
        while IFS= read -r -d '' file; do
            printf '%s  %s\n' "$(sha256sum "$file" | cut -d' ' -f1)" "${file#"$GoldenDirectory"/}" >>"$output"
        done
}

capture() {
    # Step 2: the release preset, which is what CI builds.
    cmake --preset release
    cmake --build --preset release --target BasaltTests BasaltEditorTests -- -j "$(nproc)"

    # Step 3: the two capture runs. Both pass --update-goldens, so the tests
    # write the image and pass instead of comparing (13-Testing.md 13.1.2).
    build/release/bin/BasaltTests -ts=Gpu --update-goldens "$GoldenDirectory"
    build/release/bin/BasaltEditorTests -tc="FeatureTest: goldens" --update-goldens "$GoldenDirectory"
}

write_manifest() {
    # What produced the images: the CI image when the container ran, otherwise
    # whatever this machine is. Recorded because the goldens must be regenerated
    # in the CI image before CI can trust them.
    local capturedOn="${CAPTURED_ON:-$ImageTag}"
    local deviceName
    # The device name of the machine that captured, which is the container.
    deviceName="$(build/release/bin/BasaltTests --list-gpus 2>/dev/null | head -1 | sed 's/^[0-9]*: //' || true)"
    if [[ -z "${deviceName:-}" ]]; then
        deviceName="unknown"
    fi

    python3 - "$Manifest" "$ImageTag" "$deviceName" "$capturedOn" <<'PY'
import json
import os
import sys

manifestPath, imageTag, deviceName, capturedOn = sys.argv[1:5]
with open(manifestPath, encoding="utf-8") as handle:
    manifest = json.load(handle)

goldenDirectory = os.path.dirname(manifestPath)
# 13-Testing.md section 13.5.1: every golden is 640x360 and captured on frame
# 60, so the manifest needs no per-image measurement.
goldens = [
    {"Name": name[:-4], "Width": 640, "Height": 360, "Frame": 60}
    for name in sorted(os.listdir(goldenDirectory))
    if name.endswith(".png")
]

manifest["Version"] = 1
manifest["Format"] = "GoldenManifest"
manifest["CiImage"] = imageTag
manifest["CapturedOn"] = capturedOn
manifest["Renderer"] = deviceName
manifest["Goldens"] = goldens

with open(manifestPath, "w", encoding="utf-8") as handle:
    json.dump(manifest, handle, indent="\t")
    handle.write("\n")
PY
}

write_changes() {
    local hashBefore="$1" hashAfter="$2" changed=0
    {
        echo "# Golden changes"
        echo
        echo "Regenerated with \`Tools/update_goldens.sh\`."
        echo
        echo "| Golden | Change |"
        echo "| --- | --- |"
        while IFS= read -r line; do
            local hash="${line%% *}"
            local name="${line#*  }"
            if ! grep -qxF "$line" "$hashBefore"; then
                echo "| \`$name\` | new or changed |"
                changed=$((changed + 1))
            fi
        done <"$hashAfter"
        if [[ "$changed" -eq 0 ]]; then
            echo "| (none) | every golden is byte-identical |"
        fi
    } >"$GoldenDirectory/CHANGES.md"
    echo "$changed golden(s) changed"
}

case "${1:---container}" in
    --in-container)
        HashBefore="$(mktemp)"
        HashAfter="$(mktemp)"
        trap 'rm -f "$HashBefore" "$HashAfter"' EXIT
        hash_goldens "$HashBefore"
        capture
        write_manifest
        hash_goldens "$HashAfter"
        write_changes "$HashBefore" "$HashAfter"
        ;;
    --local)
        echo "note: capturing on this machine instead of in $ImageTag"
        # The manifest records what really produced the images (13-Testing.md
        # section 13.5.1, CapturedOn), so a local run does not claim the CI image.
        CAPTURED_ON="$(uname -sr) $(. /etc/os-release 2>/dev/null && echo "$PRETTY_NAME")" \
            "$0" --in-container
        ;;
    --container)
        if ! command -v docker >/dev/null 2>&1; then
            echo "error: docker is not installed; use --local to capture on this machine" >&2
            exit 1
        fi
        docker run --rm \
            --user "$(id -u):$(id -g)" \
            -e HOME=/tmp \
            -v "$RepositoryRoot":/work \
            -w /work \
            "$ImageTag" \
            ./Tools/update_goldens.sh --in-container
        ;;
    *)
        echo "usage: $0 [--container | --local | --in-container]" >&2
        exit 1
        ;;
esac