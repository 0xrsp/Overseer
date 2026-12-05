# Bundled Agent Skills (DESIGN.md §10): mirrors <root>\skills into <build>\skills so removed or renamed skills
# don't linger next to Overseer.exe, and writes <build>\.skills.stamp.
param(
    [Parameter(Mandatory = $true)][string]$Root,
    [Parameter(Mandatory = $true)][string]$Build
)

$ErrorActionPreference = 'Stop'

$Root  = [IO.Path]::GetFullPath($Root)
$Build = [IO.Path]::GetFullPath($Build)
$Src   = Join-Path $Root 'skills'
$Dst   = Join-Path $Build 'skills'
$Utf8NoBom = New-Object Text.UTF8Encoding $false

[void][IO.Directory]::CreateDirectory($Build)
if (Test-Path -LiteralPath $Dst) {
    Remove-Item -LiteralPath $Dst -Recurse -Force
}
if (Test-Path -LiteralPath $Src -PathType Container) {
    [void][IO.Directory]::CreateDirectory($Dst)
    foreach ($item in (Get-ChildItem -LiteralPath $Src -Recurse -File)) {
        $rel = $item.FullName.Substring($Src.Length).TrimStart('\', '/')
        $target = Join-Path $Dst $rel
        $parent = Split-Path -Parent $target
        if ($parent -and -not (Test-Path -LiteralPath $parent -PathType Container)) {
            [void][IO.Directory]::CreateDirectory($parent)
        }
        [IO.File]::Copy($item.FullName, $target, $true)
    }
}

[IO.File]::WriteAllText((Join-Path $Build '.skills.stamp'), "ok`n", $Utf8NoBom)
