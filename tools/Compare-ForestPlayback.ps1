# --presentation-live-profile で記録した通し再生のCSVを変更前、変更後の順で渡す。
param(
    [Parameter(Mandatory)][string]$Before,
    [Parameter(Mandatory)][string]$After
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

function Measure-ForestPlayback([string]$Path, [string]$Version) {
    $report = Get-Content -LiteralPath "$Path.json" -Raw | ConvertFrom-Json
    $run = $report.benchmark
    if ($report.build_configuration -ne 'Release' -or !$run.includes_title_loop -or
        !$run.live_full_film_playback -or $run.hidden_window -or $run.quality -ne 'high' -or
        $run.presentation_sync -ne 'vsync' -or $run.width -ne 1920 -or $run.height -ne 1080) {
        throw "計測条件が違います。Release / 1920x1080 / High / VSync の通し再生を指定してください $Path"
    }
    $forest = @(Import-Csv -LiteralPath $Path | Where-Object { $_.stage -eq 'FOREST' })
    foreach ($title in $true, $false) {
        # タイトルと本編では視点が異なる。最初の計測で間隔が空欄の行だけ除外する。
        $frames = @($forest | Where-Object { ($_.title_time_s -ne '') -eq $title -and $_.loop_interval_ms -ne '' })
        if (!$frames.Count -or ($frames | Where-Object { $_.width -ne 1920 -or $_.height -ne 1080 })) {
            throw "フルHDのタイトルと本編の両方が必要です $Path"
        }
        $intervals = $frames | ForEach-Object { [double]$_.loop_interval_ms } | Sort-Object
        $mean = ($intervals | Measure-Object -Average).Average
        # GPU計測の欠測は0msにせず、件数を別に出す。表示待ちはGPUの実行と重なるため加算しない。
        $gpu = @($frames | Where-Object { $_.gpu_frame_ms -ne '' })
        if (!$gpu.Count) { throw "GPU計測がありません $Path" }
        [pscustomobject]@{
            Version = $Version
            Scene = if ($title) { 'Title' } else { 'Film' }
            Frames = $frames.Count
            MeanMs = [math]::Round($mean, 2)
            FPS = [math]::Round(1000 / $mean, 2)
            P95Ms = $intervals[[math]::Ceiling($frames.Count * .95) - 1]
            MaxMs = $intervals[-1]
            MaxQueueMs = ($frames | Measure-Object present_queue_wait_ms -Maximum).Maximum
            GpuSamples = $gpu.Count
            GpuOverBudget = @($gpu | Where-Object { [double]$_.gpu_frame_ms -gt 1000 / 60 }).Count
            GpuMs = [math]::Round(($gpu | Measure-Object gpu_frame_ms -Average).Average, 2)
            ShadowMs = [math]::Round(($gpu | Measure-Object gpu_pass_Shadow_ms -Average).Average, 2)
            ReflectionGeometryMs = [math]::Round(($gpu | Measure-Object 'gpu_pass_Reflection geometry_ms' -Average).Average, 2)
        }
    }
}
Measure-ForestPlayback $Before 'Before'
Measure-ForestPlayback $After 'After'
