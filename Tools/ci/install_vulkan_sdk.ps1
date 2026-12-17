# Installs the pinned LunarG Vulkan SDK on Windows runners and exports
# VULKAN_SDK for later steps (Docs/design/13-Testing.md section 13.8.2).
# Used by .github/workflows/ci.yml.
$ErrorActionPreference = 'Stop'

$RepoRoot = Resolve-Path (Join-Path $PSScriptRoot '..\..')

# 1. Read the pinned version.
$Versions = @{}
Get-Content (Join-Path $RepoRoot 'Tools\ci\versions.env') | ForEach-Object {
    if ($_ -match '^\s*([A-Za-z_][A-Za-z0-9_]*)=(.*)$') { $Versions[$Matches[1]] = $Matches[2].Trim() }
}
$SdkVersion = $Versions['VULKAN_SDK_VERSION']

$File = "vulkansdk-windows-X64-$SdkVersion.exe"
$Url = "https://sdk.lunarg.com/sdk/download/$SdkVersion/windows/$File"

$Workdir = Join-Path $env:RUNNER_TEMP "vulkansdk"
New-Item -ItemType Directory -Force -Path $Workdir | Out-Null

# 2. Download.
Write-Host "Downloading $Url ..."
curl.exe -sSL --retry 3 -o (Join-Path $Workdir $File) $Url

# 3. Verify the SHA-256 against Tools/ci/vulkan-sdk.sha256.
$Expected = (Get-Content (Join-Path $RepoRoot 'Tools\ci\vulkan-sdk.sha256') |
    Where-Object { $_ -match '\swindows\s' } | ForEach-Object { ($_ -split '\s+')[0] })
$Actual = (Get-FileHash -Algorithm SHA256 (Join-Path $Workdir $File)).Hash.ToLower()
if ($Expected -ne $Actual) {
    Write-Error "SHA-256 mismatch for ${File}: expected $Expected, actual $Actual"
}
Write-Host 'SHA-256 OK.'

# 4. Install silently through the installer's command-line mode.
# The installer is a Qt Installer Framework package whose own configuration
# names the target directory (C:/VulkanSDK/<version> on Windows,
# @HomeDir@/VulkanSDK/<version> on macOS); it is not Program Files.
$Installer = Join-Path $Workdir $File
Start-Process -FilePath $Installer -ArgumentList '--accept-licenses', '--default-answer', '--confirm-command', 'install' -Wait -NoNewWindow

$SdkRoot = Join-Path 'C:\' "VulkanSDK\$SdkVersion"
if (-not (Test-Path (Join-Path $SdkRoot 'Include'))) {
    Write-Error "Vulkan SDK not found at $SdkRoot after the installer ran"
}

# 5. Export for later steps.
# VULKAN_SDK alone is not enough: since SDK 1.3.28x the Vulkan SDK no longer
# keeps the loader directly in $VULKAN_SDK\Lib, and CMake's FindVulkan searches
# $VULKAN_SDK, CMAKE_PREFIX_PATH and the file names it knows, so a configure
# with only VULKAN_SDK set fails with "Could NOT find Vulkan (missing:
# Vulkan_LIBRARY)". The directory that holds the import library goes on
# CMAKE_PREFIX_PATH; it is searched for rather than hard-coded, because that is
# the layout that moved. (Exporting Vulkan_LIBRARY would do nothing: find_library
# reads the CMake cache, not the environment.)
$ImportLib = Get-ChildItem -Path $SdkRoot -Recurse -Filter 'vulkan-1.lib' -ErrorAction SilentlyContinue |
    Select-Object -First 1
if (-not $ImportLib) {
    Write-Error "No vulkan-1.lib found under $SdkRoot"
}

Add-Content -Path $env:GITHUB_ENV -Value "VULKAN_SDK=$SdkRoot"
Add-Content -Path $env:GITHUB_ENV -Value "CMAKE_PREFIX_PATH=$SdkRoot;$($ImportLib.DirectoryName)"
Add-Content -Path $env:GITHUB_PATH -Value (Join-Path $SdkRoot 'bin')
Write-Host "Vulkan SDK $SdkVersion installed at $SdkRoot; loader at $($ImportLib.FullName)."
