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
$Installer = Join-Path $Workdir $File
Start-Process -FilePath $Installer -ArgumentList '--accept-licenses', '--default-answer', '--confirm-command', 'install' -Wait -NoNewWindow

$SdkRoot = Join-Path ${env:ProgramFiles(x86)} "VulkanSDK\$SdkVersion"

# 5. Export for later steps.
Add-Content -Path $env:GITHUB_ENV -Value "VULKAN_SDK=$SdkRoot"
Add-Content -Path $env:GITHUB_PATH -Value (Join-Path $SdkRoot 'bin')
Write-Host "Vulkan SDK $SdkVersion installed at $SdkRoot."