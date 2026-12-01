param(
    [Parameter(Mandatory = $true)][string]$SdkBinRoot,
    [Parameter(Mandatory = $true)][string]$SdkVersion
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot
$compositorPath = Join-Path $repoRoot 'src\GpuCompositor.h'

$fxcPath = Join-Path $SdkBinRoot (Join-Path $SdkVersion 'x64\fxc.exe')
if (-not (Test-Path -LiteralPath $fxcPath)) {
    $fxcPath = Get-ChildItem -Path $SdkBinRoot -Directory -ErrorAction Stop |
        Where-Object { $_.Name -match '^\d+\.\d+\.\d+\.\d+$' } |
        Sort-Object { [version]$_.Name } -Descending |
        ForEach-Object { Join-Path $_.FullName 'x64\fxc.exe' } |
        Where-Object { Test-Path -LiteralPath $_ } |
        Select-Object -First 1
}
if (-not $fxcPath) {
    throw "Windows SDK fxc.exe was not found under: $SdkBinRoot"
}

$source = [System.IO.File]::ReadAllText($compositorPath)
$startToken = 'return R"('
$endToken = ')";'
$start = $source.IndexOf($startToken, [System.StringComparison]::Ordinal)
if ($start -lt 0) { throw 'Could not locate the embedded FocusGlass HLSL source.' }
$start += $startToken.Length
$end = $source.IndexOf($endToken, $start, [System.StringComparison]::Ordinal)
if ($end -lt $start) { throw 'Could not find the end of the embedded FocusGlass HLSL source.' }

$shaderSource = $source.Substring($start, $end - $start)
$tempDirectory = Join-Path $env:TEMP ("FocusGlassShaderValidation-" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $tempDirectory -Force | Out-Null

try {
    $hlslPath = Join-Path $tempDirectory 'FocusGlassGpu.hlsl'
    [System.IO.File]::WriteAllText($hlslPath, $shaderSource, [System.Text.UTF8Encoding]::new($false))

    $entries = @(
        @{ Name = 'VSMain'; Profile = 'vs_4_0' },
        @{ Name = 'PSDownsample'; Profile = 'ps_4_0' },
        @{ Name = 'PSBlur'; Profile = 'ps_4_0' },
        @{ Name = 'PSComposite'; Profile = 'ps_4_0' }
    )

    foreach ($entry in $entries) {
        $bytecodePath = Join-Path $tempDirectory ($entry.Name + '.cso')
        & $fxcPath /nologo /Ges /T $entry.Profile /E $entry.Name /Fo $bytecodePath $hlslPath
        if ($LASTEXITCODE -ne 0) {
            throw "HLSL validation failed for $($entry.Name) ($($entry.Profile))."
        }
        if (-not (Test-Path -LiteralPath $bytecodePath)) {
            throw "fxc reported success but produced no bytecode for $($entry.Name)."
        }
        Write-Host "Validated HLSL entrypoint: $($entry.Name) [$($entry.Profile)]" -ForegroundColor Green
    }
}
finally {
    Remove-Item -LiteralPath $tempDirectory -Recurse -Force -ErrorAction SilentlyContinue
}
