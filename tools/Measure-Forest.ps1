# Release x64をビルド後、各版のEXEを指定して実行する。実行順による温度差に注意。
param(
    [Parameter(Mandatory)][string]$Executable,
    [string]$ReferenceFolder
)
$ErrorActionPreference = 'Stop'
$exe = Get-Item -LiteralPath $Executable
$results = Join-Path $exe.DirectoryName ('forest-' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
New-Item -ItemType Directory -Path $results | Out-Null

function Invoke-ForestRun([string]$Options) {
    $process = Start-Process -FilePath $exe.FullName -WorkingDirectory $exe.DirectoryName -WindowStyle Hidden -PassThru -Wait -ArgumentList $Options
    if ($process.ExitCode -ne 0) { throw "描画の終了コード $($process.ExitCode)  $Options" }
}

foreach ($shot in @('title','film')) {
    # タイトルと本編は別のカメラを使うので、毎回それぞれ同じ位置で測る。
    $time = if ($shot -eq 'title') { 8 } else { 22 }
    $options = '--size 1920 1080 --quality high'
    if ($shot -eq 'title') { $options += ' --lichtung' }
    $png = Join-Path $results "$shot.png"
    $csv = Join-Path $results "$shot.csv"
    Invoke-ForestRun "$options --capture $time ""$png"""
    Invoke-ForestRun "$options --profile ""$csv"" --profile-time $time --profile-warmup 25 --profile-frames 120 --profile-sync uncapped"

    $frames = @(Import-Csv -LiteralPath $csv)
    if ($frames.Count -ne 120 -or ($frames | Where-Object { $_.stage -ne 'FOREST' -or $_.width -ne 1920 -or $_.height -ne 1080 })) {
        throw "計測条件が一致しません $csv"
    }
    $intervals = $frames | ForEach-Object { [double]$_.loop_interval_ms } | Sort-Object
    $mean = ($intervals | Measure-Object -Average).Average
    $matching = if ($ReferenceFolder) {
        $ref = Join-Path $ReferenceFolder "$shot.png"
        (Get-FileHash -LiteralPath $png).Hash -eq (Get-FileHash -LiteralPath $ref).Hash
    }
    [pscustomobject]@{
        Shot = $shot
        MeanMs = [math]::Round($mean,2)
        FPS = [math]::Round(1000 / $mean,1)
        P95Ms = $intervals[[math]::Ceiling($frames.Count * .95) - 1]
        OverBudget = @($intervals | Where-Object { $_ -gt 1000 / 60 }).Count
        SamePNG = $matching
        Results = $results
    }
}
