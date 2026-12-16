param([Parameter(Mandatory=$true)][string]$VisualStudioRoot)
$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent $PSScriptRoot
$vsDevCmd = Join-Path $VisualStudioRoot 'Common7\Tools\VsDevCmd.bat'
if (-not (Test-Path -LiteralPath $vsDevCmd)) {
    throw "VsDevCmd.bat not found: $vsDevCmd"
}

$includeDirectory = Join-Path $repoRoot 'src'
$tempDirectory = Join-Path $env:TEMP ("FocusGlassRegressionTests-" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $tempDirectory -Force | Out-Null

$tests = @(
    @{
        Name = 'Window geometry'
        Source = Join-Path $repoRoot 'tests\WindowGeometryTests.cpp'
        Executable = Join-Path $tempDirectory 'WindowGeometryTests.exe'
    },
    @{
        Name = 'WacOS appearance parsing'
        Source = Join-Path $repoRoot 'tests\WacOSAppearanceTests.cpp'
        Executable = Join-Path $tempDirectory 'WacOSAppearanceTests.exe'
    }
)

try {
    foreach ($test in $tests) {
        if (-not (Test-Path -LiteralPath $test.Source)) {
            throw "$($test.Name) test source was not found: $($test.Source)"
        }

        Write-Host "Running $($test.Name) regression tests." -ForegroundColor Cyan
        $command = '"' + $vsDevCmd + '" -no_logo -arch=x64 && cl.exe /nologo /std:c++20 /EHsc /W4 /WX /I"' +
            $includeDirectory + '" "' + $test.Source + '" /Fe:"' + $test.Executable +
            '" && "' + $test.Executable + '"'
        & $env:ComSpec /d /s /c $command
        if ($LASTEXITCODE -ne 0) {
            throw "$($test.Name) regression tests failed with exit code $LASTEXITCODE."
        }
    }
}
finally {
    Remove-Item -LiteralPath $tempDirectory -Recurse -Force -ErrorAction SilentlyContinue
}
