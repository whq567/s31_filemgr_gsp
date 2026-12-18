param(
    [Parameter(Position = 0, ValueFromRemainingArguments = $true)][string[]]$Files,
    [ValidateSet("avi", "mp4", "both")][string]$Mode = "",
    [int]$AvHeight = 340,
    [int]$AvFps = 20,
    [int]$Mp4Height = 340,
    [int]$Mp4Fps = 12,
    [string]$Ffmpeg = "",
    [switch]$NoOpen
)

$ErrorActionPreference = "Stop"

function Find-Ffmpeg {
    param([string]$Given)
    $cands = @()
    if ($Given) { $cands += $Given }
    $cands += (Join-Path $PSScriptRoot "ffmpeg.exe")
    $cands += "E:\tools\ffmpeg\ffmpeg.exe"
    $cmd = Get-Command ffmpeg.exe -ErrorAction SilentlyContinue
    if ($cmd) { $cands += $cmd.Source }
    foreach ($c in $cands) {
        if ($c -and (Test-Path -LiteralPath $c)) { return $c }
    }
    return $null
}

function Select-VideoFiles {
    Add-Type -AssemblyName System.Windows.Forms | Out-Null
    $dlg = New-Object System.Windows.Forms.OpenFileDialog
    $dlg.Title = "选择要转换的视频"
    $dlg.Filter = "视频文件|*.mp4;*.mov;*.mkv;*.avi;*.flv;*.wmv;*.webm;*.m4v;*.ts;*.3gp|所有文件|*.*"
    $dlg.Multiselect = $true
    if ($dlg.ShowDialog() -ne [System.Windows.Forms.DialogResult]::OK) {
        return @()
    }
    return @($dlg.FileNames)
}

$ff = Find-Ffmpeg $Ffmpeg
if (-not $ff) {
    Write-Host "没有找到 ffmpeg。" -ForegroundColor Yellow
    Write-Host "任选一种方式安装："
    Write-Host "  1) 管理员 PowerShell 执行:  winget install --id Gyan.FFmpeg -e"
    Write-Host "  2) 把 ffmpeg.exe 放到本脚本同目录，或 E:\tools\ffmpeg\ffmpeg.exe"
    Write-Host "  3) 运行时加参数:  -Ffmpeg <ffmpeg.exe 完整路径>"
    exit 2
}

# ---- 输入文件：拖到 .cmd 上，或双击后弹窗选择 ----
$inFiles = @()
foreach ($f in $Files) {
    if (-not $f) { continue }
    if (Test-Path -LiteralPath $f -PathType Container) {
        $inFiles += Get-ChildItem -LiteralPath $f -File -ErrorAction SilentlyContinue |
            Where-Object { $_.Extension -match '^\.(mp4|mov|mkv|avi|flv|wmv|webm|m4v|ts|3gp)$' } |
            ForEach-Object { $_.FullName }
    } elseif (Test-Path -LiteralPath $f) {
        $inFiles += (Resolve-Path -LiteralPath $f).Path
    } else {
        Write-Host "找不到文件: $f" -ForegroundColor Red
    }
}
if ($inFiles.Count -eq 0) {
    $inFiles = @(Select-VideoFiles)
}
if ($inFiles.Count -eq 0) {
    Write-Host "没有选择文件，已退出。"
    exit 0
}

# ---- 输出格式：没指定就菜单选，默认 1（AVI） ----
if (-not $Mode) {
    Write-Host ""
    Write-Host "选择输出格式：" -ForegroundColor Cyan
    Write-Host "  1) MJPEG AVI（硬件解码，最流畅）"
    Write-Host "  2) H.264 Baseline MP4（软解，460 宽 / 12fps）  <- 默认"
    Write-Host "  3) 两个都生成"
    $sel = Read-Host "直接回车 = 2（MP4 12fps）"
    switch ($sel.Trim()) {
        "1" { $Mode = "avi" }
        "3" { $Mode = "both" }
        default { $Mode = "mp4" }
    }
}

Write-Host ""
Write-Host "使用 ffmpeg: $ff"
$done = @()
$failed = @()

foreach ($in in $inFiles) {
    $dir = Split-Path -Parent $in
    $base = [System.IO.Path]::GetFileNameWithoutExtension($in)
    Write-Host ""
    Write-Host "正在转换: $([System.IO.Path]::GetFileName($in))" -ForegroundColor Cyan

    if ($Mode -eq "avi" -or $Mode -eq "both") {
        $out = Join-Path $dir ($base + "_mjpeg.avi")
        $prev_eap = $ErrorActionPreference
        $ErrorActionPreference = "Continue"
        & $ff -y -hide_banner -loglevel error -stats -i $in `
            -vf "scale=460:${AvHeight}:force_original_aspect_ratio=decrease:force_divisible_by=2:flags=neighbor" -r $AvFps `
            -c:v mjpeg -q:v 4 -pix_fmt yuvj420p `
            -c:a pcm_s16le -ar 44100 -ac 2 -f avi $out 2>&1 | ForEach-Object { Write-Host $_ }
        $ffrc = $LASTEXITCODE
        $ErrorActionPreference = $prev_eap
        if ($ffrc -eq 0) {
            Write-Host "  -> $out" -ForegroundColor Green
            $done += $out
        } else {
            Write-Host "  AVI 转换失败" -ForegroundColor Red
            $failed += $out
        }
    }

    if ($Mode -eq "mp4" -or $Mode -eq "both") {
        $out = Join-Path $dir ($base + "_h264baseline.mp4")
        $prev_eap = $ErrorActionPreference
        $ErrorActionPreference = "Continue"
        & $ff -y -hide_banner -loglevel error -stats -i $in `
            -vf "scale=460:${Mp4Height}:force_original_aspect_ratio=decrease:force_divisible_by=2:flags=neighbor" -r $Mp4Fps `
            -c:v libx264 -profile:v baseline -level 3.0 -pix_fmt yuv420p `
            -preset veryfast -crf 26 -g $Mp4Fps `
            -c:a aac -b:a 64k -ac 2 -movflags +faststart $out 2>&1 | ForEach-Object { Write-Host $_ }
        $ffrc = $LASTEXITCODE
        $ErrorActionPreference = $prev_eap
        if ($ffrc -eq 0) {
            Write-Host "  -> $out" -ForegroundColor Green
            $done += $out
        } else {
            Write-Host "  MP4 转换失败" -ForegroundColor Red
            $failed += $out
        }
    }
}

Write-Host ""
if ($done.Count -gt 0) {
    Write-Host "完成，共生成 $($done.Count) 个文件：" -ForegroundColor Green
    $done | ForEach-Object { Write-Host "  $_" }
    Write-Host ""
    Write-Host "把生成的文件复制到 TF 卡根目录，在设备上打开「视频」播放。"
    Write-Host "已按屏幕视频区 460x340 等比适配（最近邻缩放）；设备「分辨率」上限设 360P 或 480P 即可。"
    if (-not $NoOpen) {
        Start-Process explorer.exe -ArgumentList "`"$(Split-Path -Parent $done[0])`""
    }
}
if ($failed.Count -gt 0) {
    Write-Host "有 $($failed.Count) 个文件转换失败：" -ForegroundColor Red
    $failed | ForEach-Object { Write-Host "  $_" }
}
if ($done.Count -eq 0 -and $failed.Count -gt 0) {
    exit 3
}
