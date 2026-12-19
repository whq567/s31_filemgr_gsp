[CmdletBinding()]
param(
    [string]$LvFontConv,
    [string]$NodeExe
)

$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$sourceFont = 'managed_components/lvgl__lvgl/scripts/built_in_font/DejaVuSans.ttf'
$output = 'main/symbol_font_24.c'
$ranges = @(
    '0x00A0-0x00FF',
    '0x0370-0x03FF',
    '0x2000-0x206F',
    '0x20A0-0x20CF',
    '0x2100-0x218F',
    '0x2190-0x21FF',
    '0x2200-0x22FF',
    '0x2460-0x24FF',
    '0x25A0-0x25FF',
    '0x2600-0x26FF',
    '0x2700-0x27BF'
) -join ','

function Find-Node {
    param([string]$ExplicitPath)

    if ($ExplicitPath) {
        if (-not (Test-Path -LiteralPath $ExplicitPath)) {
            throw "Node executable not found: $ExplicitPath"
        }
        return (Resolve-Path -LiteralPath $ExplicitPath).Path
    }

    $cmd = Get-Command node.exe -ErrorAction SilentlyContinue
    if ($cmd) {
        return $cmd.Source
    }

    $candidates = @()
    if ($env:ProgramFiles) {
        $candidates += (Join-Path $env:ProgramFiles 'nodejs\node.exe')
    }
    $programFilesX86 = [Environment]::GetEnvironmentVariable('ProgramFiles(x86)')
    if ($programFilesX86) {
        $candidates += (Join-Path $programFilesX86 'nodejs\node.exe')
    }
    if ($env:LOCALAPPDATA) {
        $candidates += (Join-Path $env:LOCALAPPDATA 'Programs\nodejs\node.exe')
    }

    foreach ($candidate in $candidates) {
        if (Test-Path -LiteralPath $candidate) {
            return (Resolve-Path -LiteralPath $candidate).Path
        }
    }

    throw 'Node.js was not found. Add node.exe to PATH or pass -NodeExe <path>.'
}

function Find-Converter {
    param([string]$ExplicitPath)

    if ($ExplicitPath) {
        if (-not (Test-Path -LiteralPath $ExplicitPath)) {
            throw "lv_font_conv.cmd not found: $ExplicitPath"
        }
        return (Resolve-Path -LiteralPath $ExplicitPath).Path
    }

    $cmd = Get-Command lv_font_conv.cmd -ErrorAction SilentlyContinue
    if ($cmd) {
        return $cmd.Source
    }

    if ($env:APPDATA) {
        $candidate = Join-Path $env:APPDATA 'npm\lv_font_conv.cmd'
        if (Test-Path -LiteralPath $candidate) {
            return (Resolve-Path -LiteralPath $candidate).Path
        }
    }

    throw 'lv_font_conv.cmd was not found. Install lv_font_conv or pass -LvFontConv <path>.'
}

$node = Find-Node $NodeExe
$converter = Find-Converter $LvFontConv
$fontPath = Join-Path $root $sourceFont
$outputPath = Join-Path $root $output

if (-not (Test-Path -LiteralPath $fontPath)) {
    throw "Source font not found: $fontPath"
}

# The lv_font_conv.cmd shim invokes "node" through PATH.
$env:Path = (Split-Path -Parent $node) + ';' + $env:Path

Push-Location $root
try {
    $version = (& $converter --version 2>&1 | Out-String).Trim()
    if ($LASTEXITCODE -ne 0) {
        throw "lv_font_conv --version failed: $version"
    }
    Write-Host "lv_font_conv: $version"
    if ($version -ne '1.5.3') {
        Write-Warning "This generated font was validated with lv_font_conv 1.5.3; found $version."
    }

    if (Test-Path -LiteralPath $outputPath) {
        Remove-Item -LiteralPath $outputPath -Force
    }

    $fontArgs = @(
        '--size', '24',
        '--bpp', '4',
        '--no-compress',
        '--no-prefilter',
        '--format', 'lvgl',
        '--font', $sourceFont,
        '-r', $ranges,
        '--force-fast-kern-format',
        '--lv-include', 'lvgl.h',
        '--lv-font-name', 'symbol_font_24',
        '--lv-fallback', 'lv_font_montserrat_16',
        '-o', $output
    )
    & $converter @fontArgs
    if ($LASTEXITCODE -ne 0) {
        throw "lv_font_conv failed with exit code $LASTEXITCODE"
    }

    $text = [System.IO.File]::ReadAllText($outputPath)
    $lineHeightMatches = [regex]::Matches($text, '(?m)^\s*\.line_height = \d+,')
    $baseLineMatches = [regex]::Matches($text, '(?m)^\s*\.base_line = \d+,')
    if ($lineHeightMatches.Count -ne 1 -or $baseLineMatches.Count -ne 1) {
        throw "Unexpected generated font layout: line_height matches=$($lineHeightMatches.Count), base_line matches=$($baseLineMatches.Count)"
    }
    if (-not $text.Contains('.fallback = &lv_font_montserrat_16,')) {
        throw 'The generated font does not contain the Montserrat 16 fallback reference.'
    }
    if (-not $text.Contains('const lv_font_t symbol_font_24 = {')) {
        throw 'The generated font does not define symbol_font_24.'
    }

    # lv_font_conv prints some Unicode format characters verbatim in glyph
    # comments. The ESP-IDF compiler rejects unpaired bidi controls in source,
    # so replace them with visible ASCII markers. Glyph data stays unchanged.
    $bidiPattern = '[\u061C\u200E\u200F\u202A-\u202E\u2066-\u2069]'
    $bidiControlCount = [regex]::Matches($text, $bidiPattern).Count
    if ($bidiControlCount -ne 0) {
        $bidiCodes = @(
            0x061C, 0x200E, 0x200F,
            0x202A, 0x202B, 0x202C, 0x202D, 0x202E,
            0x2066, 0x2067, 0x2068, 0x2069
        )
        foreach ($code in $bidiCodes) {
            $char = [string][char]$code
            $text = $text.Replace($char, ('<U+{0:X4}>' -f $code))
        }
        if ([regex]::IsMatch($text, $bidiPattern)) {
            throw 'Unicode bidi controls remain after sanitizing the generated font.'
        }
        Write-Host "Sanitized $bidiControlCount bidi control character(s) in glyph comments"
    }

    # lv_font_conv has no line-height/base-line option. Keep the fallback font's
    # vertical metrics identical to the primary cjk_font_24 (25 px / 4 px).
    $text = [regex]::Replace($text, '(?m)^(\s*\.line_height = )\d+(,)', '${1}25${2}')
    $text = [regex]::Replace($text, '(?m)^(\s*\.base_line = )\d+(,)', '${1}4${2}')

    [System.IO.File]::WriteAllText($outputPath, $text, (New-Object System.Text.UTF8Encoding($false)))
    Write-Host "Generated $output ($((Get-Item -LiteralPath $outputPath).Length) bytes): line_height=25, base_line=4, fallback=lv_font_montserrat_16"
}
finally {
    Pop-Location
}
