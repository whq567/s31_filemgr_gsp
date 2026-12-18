param(
    [Parameter(Position = 0, ValueFromRemainingArguments = $true)][string[]]$Files,
    [ValidateSet("avi", "mp4", "both")][string]$Mode = "",
    [int]$AvHeight = 340,
    [ValidateRange(1, 120)][int]$AvFps = 30,
    [ValidateRange(1, 4095)][int]$AvMaxMiB = 3800,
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

function Invoke-AviConversion {
    param([string]$Source, [string]$Destination)
    $limit = [long]$AvMaxMiB * 1MB
    $work = Join-Path ([IO.Path]::GetTempPath()) ("s31-" + [guid]::NewGuid().ToString("N"))
    [void][IO.Directory]::CreateDirectory($work)
    $master = Join-Path $work "master.avi"
    $progress = Join-Path $work "progress.txt"
    $audioFilter = @()
    if (44100 % $AvFps -eq 0) {
        $samples = 44100 / $AvFps
        $audioFilter = @("-af", "aresample=44100,asetnsamples=n=${samples}:p=0")
    }
    try {
        Write-Host "MJPEG ${AvFps}fps，每段上限 $AvMaxMiB MiB"
        & $ff -nostdin -hide_banner -loglevel error -stats -progress $progress -i $Source `
            -map 0:v:0 -map "0:a:0?" `
            -vf "scale=460:${AvHeight}:force_original_aspect_ratio=decrease:force_divisible_by=2:flags=neighbor,fps=$AvFps" `
            -c:v mjpeg -q:v 4 -pix_fmt yuvj420p @audioFilter `
            -c:a pcm_s16le -ar 44100 -ac 2 -f avi $master
        if ($LASTEXITCODE -ne 0) { throw "FFmpeg 编码失败" }
        $parts = @(Get-Item -LiteralPath $master)
        if ($parts[0].Length -gt $limit) {
            $last = Get-Content -LiteralPath $progress -Tail 40 |
                Where-Object { $_ -match '^out_time_us=[0-9]+$' } | Select-Object -Last 1
            if (!$last) { throw "未能获取编码时长" }
            $duration = [long]($last.Split('=')[1]) / 1000000.0
            $seconds = [Math]::Max(1.0, [Math]::Floor($duration / [Math]::Ceiling($parts[0].Length / $limit)))
            # Remux the original encode on each retry. Check actual bytes including AVI indexes.
            do {
                Write-Host "正在无损分段，每段约 $seconds 秒..."
                $pattern = Join-Path ($work.Replace('%', '%%')) "part%06d.avi"
                & $ff -nostdin -hide_banner -loglevel error -i $master -map 0 -c copy `
                    -f segment -segment_format avi -segment_time $seconds -reset_timestamps 1 $pattern
                if ($LASTEXITCODE -ne 0) { throw "FFmpeg 分段失败" }
                $parts = @(Get-ChildItem -LiteralPath $work -File -Filter "part*.avi" | Sort-Object Name)
                if (!$parts.Count) { throw "未生成分段文件" }
                $largest = ($parts | Measure-Object Length -Maximum).Maximum
                if ($largest -le $limit) { break }
                if ($seconds -le 1) { throw "单秒数据超过分段上限，请增大 -AvMaxMiB" }
                foreach ($part in $parts) { Remove-Item -LiteralPath $part.FullName }
                $seconds = [Math]::Max(1.0, [Math]::Floor($seconds * $limit / $largest * 0.95))
            } while ($true)
        }
        $stem = $Destination.Substring(0, $Destination.Length - 4)
        $targets = @(for ($i = 0; $i -lt $parts.Count; $i++) {
            if ($parts.Count -eq 1) { $Destination }
            else { $stem + ('_part{0:D3}.avi' -f ($i+1)) }
        })
        if ($parts.Count -gt 1) {
            $next = $stem + ('_part{0:D3}.avi' -f ($parts.Count+1))
            if (Test-Path -LiteralPath $next) { throw "存在旧分段 $next，请先移走旧分段后重试" }
        }
        for ($i = 0; $i -lt $parts.Count; $i++) {
            Move-Item -LiteralPath $parts[$i].FullName -Destination $targets[$i] -Force
            Write-Host "  -> $($targets[$i])" -ForegroundColor Green
        }
        return $targets
    } finally {
        Get-ChildItem -LiteralPath $work -File | ForEach-Object { Remove-Item -LiteralPath $_.FullName }
        [IO.Directory]::Delete($work)
    }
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
    Write-Host "  1) MJPEG AVI（硬件解码，${AvFps}fps）  <- 默认"
    Write-Host "  2) H.264 Baseline MP4（软解，460 宽 / ${Mp4Fps}fps）"
    Write-Host "  3) 两个都生成"
    $sel = Read-Host "直接回车 = 1（AVI ${AvFps}fps）"
    switch ($sel.Trim()) {
        "2" { $Mode = "mp4" }
        "3" { $Mode = "both" }
        default { $Mode = "avi" }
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
        $out = Join-Path $dir ($base + "_mjpeg_${AvFps}fps.avi")
        try {
            $done += @(Invoke-AviConversion -Source $in -Destination $out)
        } catch {
            Write-Host "  AVI 转换失败：$($_.Exception.Message)" -ForegroundColor Red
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
