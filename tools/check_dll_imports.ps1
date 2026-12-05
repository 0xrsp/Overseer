# Post-link check of Overseer.dll: every import besides kernel32.dll must be delay-loaded.
# CEF's sandboxed subprocesses load Overseer.dll too; an eager import (user32, gdi32, ...) would be mapped into
# renderers before the sandbox locks them down. Fix: add the dll to ade's /DELAYLOAD list in simpbuild.sb.
param(
    [Parameter(Mandatory = $true)][string]$Dll,
    [Parameter(Mandatory = $true)][string]$Out
)

$ErrorActionPreference = 'Stop'
$Utf8NoBom = New-Object Text.UTF8Encoding $false

$readobj = $null
$cmd = Get-Command 'llvm-readobj' -ErrorAction SilentlyContinue
if ($cmd) {
    $readobj = $cmd.Source
} else {
    $cc = Get-Command 'clang-cl' -ErrorAction SilentlyContinue
    if ($cc) {
        $cand = Join-Path (Split-Path -Parent $cc.Source) 'llvm-readobj.exe'
        if (Test-Path -LiteralPath $cand -PathType Leaf) { $readobj = $cand }
    }
}
if (-not $readobj) {
    [Console]::Error.WriteLine("dll_imports: llvm-readobj not found on PATH or beside clang-cl")
    exit 1
}

$raw = & $readobj --coff-imports $Dll
if ($LASTEXITCODE -ne 0) {
    [Console]::Error.WriteLine("dll_imports: llvm-readobj failed on $Dll ($LASTEXITCODE)")
    exit 1
}

$text = ($raw -join "`n")
$bad = New-Object Collections.Generic.List[string]
foreach ($m in [regex]::Matches($text, '(?m)^Import \{\r?\n\s*Name:\s*([^\r\n]+)')) {
    $name = $m.Groups[1].Value.Trim()
    if ($name.ToLowerInvariant() -ne 'kernel32.dll') {
        $bad.Add($name)
    }
}

if ($bad.Count -gt 0) {
    Remove-Item -LiteralPath $Dll -Force -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath $Out -Force -ErrorAction SilentlyContinue
    [Console]::Error.WriteLine("dll_imports: $Dll imports $($bad -join ', ') eagerly; add them to ade's /DELAYLOAD list in simpbuild.sb")
    exit 1
}

$outParent = Split-Path -Parent $Out
if ($outParent -and -not (Test-Path -LiteralPath $outParent -PathType Container)) {
    [void][IO.Directory]::CreateDirectory($outParent)
}
[IO.File]::WriteAllText($Out, "ok`n", $Utf8NoBom)
