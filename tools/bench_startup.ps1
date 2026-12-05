# Cold start of programs (PLAN.md Q7): median wall time of N runs of `<exe> <args>`, measured around process
# creation + exit (what the agent shell pays per call). Usage:
#   tools\bench_startup.ps1 -Runs 10 build\sb-release\bin\python\python.exe "-c pass" C:\...\python.exe "-c pass"
# Pairs of (exe, args); prints "median / min / max ms" per pair. The first run of each pair is a warm-up (not counted).
param(
    [int]$Runs = 10,
    [Parameter(ValueFromRemainingArguments = $true)][string[]]$Pairs
)
if (-not $Pairs -or $Pairs.Count % 2) { Write-Error "pass exe/args pairs"; exit 1 }
for ($i = 0; $i -lt $Pairs.Count; $i += 2) {
    $exe = $Pairs[$i]; $args1 = $Pairs[$i + 1]
    if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) { "  (missing) $exe"; continue }
    $times = @()
    for ($r = 0; $r -le $Runs; $r++) {
        $psi = New-Object Diagnostics.ProcessStartInfo $exe, $args1
        $psi.UseShellExecute = $false
        $psi.CreateNoWindow = $true
        $psi.RedirectStandardOutput = $true
        $sw = [Diagnostics.Stopwatch]::StartNew()
        $p = [Diagnostics.Process]::Start($psi)
        $null = $p.StandardOutput.ReadToEnd()
        $p.WaitForExit()
        $sw.Stop()
        if ($r -gt 0) { $times += $sw.Elapsed.TotalMilliseconds }
    }
    $s = $times | Sort-Object
    $med = if ($s.Count % 2) { $s[[int][math]::Floor($s.Count / 2)] } else { ($s[$s.Count / 2 - 1] + $s[$s.Count / 2]) / 2 }
    "{0,8:N1} / {1,6:N1} / {2,6:N1} ms  {3} {4}" -f $med, $s[0], $s[-1], $exe, $args1
}
