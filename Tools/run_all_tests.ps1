# Runs every test step and prints the summary table (Docs/design/13-Testing.md
# section 13.7.1). Exits 0 only if every executed step passed; skipped steps
# are printed as SKIPPED so a partial run can't be mistaken for a full one.
param(
    [string]$Preset = "debug",
    [switch]$SkipGpu,
    [switch]$SkipSlow,
    [switch]$KeepGoing
)

$ErrorActionPreference = "Continue"
$RepoRoot = Resolve-Path (Join-Path $PSScriptRoot "..")
Set-Location $RepoRoot

$script:Steps = @()
$script:Failed = 0
$script:Stopped = $false

function Record($Name, $Status, $Seconds) {
    $script:Steps += [pscustomobject]@{ Name = $Name; Status = $Status; Seconds = $Seconds }
}

function Invoke-Step {
    param([string]$Name, [scriptblock]$Command)
    if ($script:Stopped) {
        Record $Name "SKIPPED" 0
        return
    }
    $watch = [System.Diagnostics.Stopwatch]::StartNew()
    & $Command
    $rc = $LASTEXITCODE
    $watch.Stop()
    if ($rc -eq 0) {
        Record $Name "PASS" ([int]$watch.Elapsed.TotalSeconds)
    } else {
        Record $Name "FAIL" ([int]$watch.Elapsed.TotalSeconds)
        $script:Failed = 1
        if (-not $KeepGoing) { $script:Stopped = $true }
    }
}

function Skip-Step([string]$Name) {
    Record $Name "SKIPPED" 0
}

# 1. Build.
Invoke-Step "Build" { cmake --preset $Preset }
Invoke-Step "Build" { cmake --build --preset $Preset -j }

# 2. Static checks.
Invoke-Step "clang-format" {
    $files = git ls-files "Basalt/*.h" "Basalt/*.cpp" "Editor/*.h" "Editor/*.cpp" `
        "Runtime/*.h" "Runtime/*.cpp" "Tools/basaltctl/*.h" "Tools/basaltctl/*.cpp" `
        "Tests/*.h" "Tests/*.cpp"
    if ($files) {
        $files | ForEach-Object { clang-format --dry-run --Werror $_ }
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    }
}
Invoke-Step "check_includes" { python Tools/check_includes.py }

# 3. Unit tests.
Invoke-Step "ctest Unit" { ctest --preset $Preset -L Unit --output-on-failure }

# 4. GPU and editor tests.
if ($SkipGpu) {
    Skip-Step "ctest Gpu"
    Skip-Step "ctest Editor"
} else {
    Invoke-Step "ctest Gpu" { ctest --preset $Preset -L Gpu --output-on-failure }
    Invoke-Step "ctest Editor" { ctest --preset $Preset -L Editor --output-on-failure }
}

# 5. Project tests.
# These steps need the --run-tests batch mode of 10-Editor.md section 10.1.4,
# which arrives with M9.8. Until then BasaltEditor rejects the option as a usage
# error, so the script asks the editor whether it has the mode instead of failing
# for a reason the step cannot fix; the steps run again by themselves the moment
# the option exists.
$FeatureTest = "build/$Preset/bin/BasaltEditor.exe"
$EditorHasBatchMode = $false
if (Test-Path $FeatureTest) {
    $EditorHelp = & $FeatureTest --help 2>$null | Out-String
    $EditorHasBatchMode = $EditorHelp.Contains('--run-tests')
}
if ($SkipGpu -or -not (Test-Path $FeatureTest) -or -not $EditorHasBatchMode) {
    if (-not $EditorHasBatchMode) {
        Write-Host "note: BasaltEditor has no --run-tests yet (M9.8); project tests are skipped"
    }
    Skip-Step "FeatureTest"
    Skip-Step "Sample projects"
} else {
    Invoke-Step "FeatureTest" {
        & $FeatureTest --headless --project Tests/Projects/FeatureTest/FeatureTest.bsproj `
            --run-tests --coverage `
            --test-report "build/$Preset/test-results/junit-featuretest.xml" `
            --coverage-report "build/$Preset/test-results/script-coverage.json"
    }
    $Samples = Get-Item "Tests/Projects/Samples/*/*.bsproj" -ErrorAction SilentlyContinue
    if ($Samples) {
        foreach ($project in $Samples) {
            $path = $project.FullName
            Invoke-Step "Sample: $path" { & $FeatureTest --headless --project $path --run-tests }
        }
    } else {
        Skip-Step "Sample projects"
    }
}

# 6. Slow tests.
if ($SkipSlow -or $SkipGpu) {
    Skip-Step "ctest Slow"
} else {
    Invoke-Step "ctest Slow" { ctest --preset $Preset -L Slow --output-on-failure }
}

# 7. Summary.
Write-Host ""
$script:Steps | Format-Table -AutoSize Name, Status, Seconds
if ($script:Failed -eq 1) {
    Write-Host ""
    Write-Host "RESULT: FAIL"
    exit 1
}
Write-Host ""
Write-Host "RESULT: PASS"
exit 0