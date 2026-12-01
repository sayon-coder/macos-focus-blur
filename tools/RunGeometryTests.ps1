param([Parameter(Mandatory=$true)][string]$VisualStudioRoot)
$ErrorActionPreference='Stop'
$repoRoot=Split-Path -Parent $PSScriptRoot
$vsDevCmd=Join-Path $VisualStudioRoot 'Common7\Tools\VsDevCmd.bat'
if(-not(Test-Path -LiteralPath $vsDevCmd)){throw "VsDevCmd.bat not found: $vsDevCmd"}
$testSource=Join-Path $repoRoot 'tests\WindowGeometryTests.cpp'
$includeDirectory=Join-Path $repoRoot 'src'
$tempDirectory=Join-Path $env:TEMP ("FocusGlassGeometryTests-"+[guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $tempDirectory -Force|Out-Null
$testExecutable=Join-Path $tempDirectory 'WindowGeometryTests.exe'
try{
    $command='"'+$vsDevCmd+'" -no_logo -arch=x64 && cl.exe /nologo /std:c++20 /EHsc /W4 /WX /I"'+$includeDirectory+'" "'+$testSource+'" /Fe:"'+$testExecutable+'" && "'+$testExecutable+'"'
    & $env:ComSpec /d /s /c $command
    if($LASTEXITCODE -ne 0){throw "Geometry regression tests failed with exit code $LASTEXITCODE."}
}
finally{Remove-Item -LiteralPath $tempDirectory -Recurse -Force -ErrorAction SilentlyContinue}
