# Builds the portable release zip + update manifest (run by `simpbuild build -c release package`):
#   dist/Overseer-<version>-win-x64.zip  ->  Overseer-<version>-win-x64/
#       Overseer.exe (CEF bootstrap), Overseer.dll, sane-term-broker.exe, the CEF runtime, bin/, skills/,
#       LICENSE, THIRD_PARTY_NOTICES.md, licenses/ (Dear ImGui, Inter, CEF)
#   dist/SHA256SUMS.txt (libextupdate manifest of every file under the staged folder; upload alongside the zip)
# Version: ADE_VERSION env var, else `git describe --tags --always --dirty`, else `dev`.
# Only listed files are taken from Build (never tests, test fakes, .pdb, or .sb_log).
param(
    [Parameter(Mandatory = $true)][string]$Root,
    [Parameter(Mandatory = $true)][string]$Build,
    [string]$OutDir = ''
)

$ErrorActionPreference = 'Stop'
$Utf8NoBom = New-Object Text.UTF8Encoding $false

$Root   = [IO.Path]::GetFullPath($Root)
$Build  = [IO.Path]::GetFullPath($Build)
$OutDir = if ($OutDir) { [IO.Path]::GetFullPath($OutDir) } else { Join-Path $Root 'dist' }

foreach ($f in @('Overseer.exe', 'Overseer.dll', 'sane-term-broker.exe', 'chrome_elf.dll', 'libcef.dll',
                 'icudtl.dat', 'resources.pak', 'v8_context_snapshot.bin')) {
    $p = Join-Path $Build $f
    if (-not (Test-Path -LiteralPath $p -PathType Leaf)) {
        Write-Error "package: $p not found (build first)"
        exit 1
    }
}

$version = $env:ADE_VERSION
if (-not $version) {
    $prevPref = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    $gitVer = (& git.exe -C $Root describe --tags --always --dirty 2>$null)
    $gitRc = $LASTEXITCODE
    $ErrorActionPreference = $prevPref
    if ($gitRc -eq 0 -and $gitVer) {
        $version = ($gitVer | Out-String).Trim()
    } else {
        $version = 'dev'
    }
}
$version = $version -replace '^v', ''
$version = $version -replace '[^A-Za-z0-9._+-]', '_'

$name         = "Overseer-${version}-win-x64"
$stage        = Join-Path $OutDir $name
$zipPath      = Join-Path $OutDir "$name.zip"
$manifestPath = Join-Path $OutDir 'SHA256SUMS.txt'

[void][IO.Directory]::CreateDirectory($OutDir)
if (Test-Path -LiteralPath $stage)        { Remove-Item -LiteralPath $stage -Recurse -Force }
if (Test-Path -LiteralPath $zipPath)      { Remove-Item -LiteralPath $zipPath -Force }
if (Test-Path -LiteralPath $manifestPath) { Remove-Item -LiteralPath $manifestPath -Force }
[void][IO.Directory]::CreateDirectory((Join-Path $stage 'licenses'))

function Copy-Tree([string]$SrcDir, [string]$DstDir, [switch]$ExcludePyCache) {
    [void][IO.Directory]::CreateDirectory($DstDir)
    foreach ($item in (Get-ChildItem -LiteralPath $SrcDir -Recurse -File)) {
        $rel = $item.FullName.Substring($SrcDir.Length).TrimStart('\', '/')
        if ($ExcludePyCache) {
            $relSlash = $rel.Replace('\', '/')
            if ($relSlash -imatch '(^|/)__pycache__/' -or $relSlash -imatch '\.pyc$') {
                continue
            }
        }
        $target = Join-Path $DstDir $rel
        $parent = Split-Path -Parent $target
        if ($parent -and -not (Test-Path -LiteralPath $parent -PathType Container)) {
            [void][IO.Directory]::CreateDirectory($parent)
        }
        [IO.File]::Copy($item.FullName, $target, $true)
    }
}

function Write-UpdateManifest([string]$Dir, [string]$OutPath) {
    $dirFull  = [IO.Path]::GetFullPath($Dir).TrimEnd('\', '/')
    $outFull  = [IO.Path]::GetFullPath($OutPath)
    $outLower = $outFull.ToLowerInvariant()
    $dirExcludes = @(
        '(^|/)__pycache__(/|$)',
        '(^|/)\.extupdate(/|$)',
        '(^|/)\.git(/|$)'
    )
    $fileExcludes = @(
        '(^|/)__pycache__/',
        '\.pyc$',
        '\.pdb$',
        '(^|/)\.extupdate(/|$)',
        '(^|/)\.git(/|$)'
    )

    $files = New-Object 'System.Collections.Generic.List[string]'
    $stack = New-Object 'System.Collections.Generic.Stack[string]'
    $stack.Push($dirFull)
    while ($stack.Count -gt 0) {
        $cur = $stack.Pop()
        foreach ($entry in (Get-ChildItem -LiteralPath $cur -Force)) {
            $full     = $entry.FullName
            $rel      = $full.Substring($dirFull.Length + 1).Replace('\', '/')
            $relLower = $rel.ToLowerInvariant()
            $isDir    = ($entry.Attributes -band [IO.FileAttributes]::Directory) -ne 0
            $isLink   = ($entry.Attributes -band [IO.FileAttributes]::ReparsePoint) -ne 0

            $skip = $false
            if ($isDir) {
                foreach ($re in $dirExcludes) {
                    if ($relLower -cmatch $re) { $skip = $true; break }
                }
            } else {
                if (($full.ToLowerInvariant() -eq $outLower) -or ($relLower -eq 'sha256sums.txt')) {
                    $skip = $true
                } else {
                    foreach ($re in $fileExcludes) {
                        if ($relLower -cmatch $re) { $skip = $true; break }
                    }
                }
            }
            if ($skip) { continue }
            if ($isLink) {
                throw "extupdate_manifest: symlinks are not allowed in release tree: '$rel'"
            }
            if ($isDir) {
                $stack.Push($full)
            } else {
                [void]$files.Add($rel)
            }
        }
    }

    $files.Sort([StringComparer]::Ordinal)
    if ($files.Count -eq 0) {
        throw "extupdate_manifest: no files under $dirFull"
    }

    $seenLower = New-Object 'System.Collections.Generic.HashSet[string]' ([StringComparer]::Ordinal)
    $sb  = New-Object Text.StringBuilder
    $sha = [Security.Cryptography.SHA256]::Create()
    try {
        foreach ($f in $files) {
            $fLower = $f.ToLowerInvariant()
            if ($f -cmatch '[\r\n:<>"|?*]' -or
                $f -cmatch '(^|/)\.\.?(/|$)' -or
                $f -cmatch '[. ](/|$)' -or
                $fLower -cmatch '(^|/)(con|prn|aux|nul|com[0-9]|lpt[0-9])(\.|/|$)' -or
                $fLower -cmatch '(^|/)extupd~[0-9]+(\.|/|$)') {
                throw "extupdate_manifest: unusable file name '$f'"
            }
            if (-not $seenLower.Add($fLower)) {
                throw "extupdate_manifest: case-insensitive duplicate path '$f'"
            }
            $fullPath = Join-Path $dirFull ($f.Replace('/', '\'))
            if (-not (Test-Path -LiteralPath $fullPath -PathType Leaf)) {
                throw "extupdate_manifest: unreadable file '$f'"
            }
            $fs = [IO.File]::OpenRead($fullPath)
            try {
                $hashBytes = $sha.ComputeHash($fs)
            } finally {
                $fs.Dispose()
            }
            $hash = [BitConverter]::ToString($hashBytes).Replace('-', '').ToLowerInvariant()
            [void]$sb.Append($hash).Append('  ').Append($f).Append("`n")
        }
    } finally {
        $sha.Dispose()
    }

    [IO.File]::WriteAllText($outFull, $sb.ToString(), $Utf8NoBom)
    return $files.Count
}

[IO.File]::Copy((Join-Path $Build 'Overseer.exe'),         (Join-Path $stage 'Overseer.exe'), $true)
[IO.File]::Copy((Join-Path $Build 'sane-term-broker.exe'), (Join-Path $stage 'sane-term-broker.exe'), $true)

# Overseer.dll + the CEF dlls and data files (skip any stale ade.dll from older builds).
foreach ($pat in @('*.dll', '*.pak', '*.dat', '*.bin')) {
    foreach ($f in (Get-ChildItem -LiteralPath $Build -Filter $pat -File)) {
        if ($f.Name.ToLowerInvariant() -eq 'ade.dll') { continue }
        [IO.File]::Copy($f.FullName, (Join-Path $stage $f.Name), $true)
    }
}
$vkJson = Join-Path $Build 'vk_swiftshader_icd.json'
if (Test-Path -LiteralPath $vkJson -PathType Leaf) {
    [IO.File]::Copy($vkJson, (Join-Path $stage 'vk_swiftshader_icd.json'), $true)
}

$localesSrc = Join-Path $Build 'locales'
if (Test-Path -LiteralPath $localesSrc -PathType Container) {
    Copy-Tree $localesSrc (Join-Path $stage 'locales')
}
foreach ($d in @('bin', 'skills')) {
    $srcD = Join-Path $Build $d
    if (Test-Path -LiteralPath $srcD -PathType Container) {
        Copy-Tree $srcD (Join-Path $stage $d) -ExcludePyCache
    }
}

# CEF license
$cefLic = $null
if ($env:ADE_CEF_ROOT) {
    $cand = Join-Path $env:ADE_CEF_ROOT 'LICENSE.txt'
    if (Test-Path -LiteralPath $cand -PathType Leaf) { $cefLic = $cand }
}
if (-not $cefLic) {
    $cands = @(Get-ChildItem -Path (Join-Path $Root 'third_party\cef\*\LICENSE.txt'),
                                   (Join-Path $Root 'third_party\cef\LICENSE.txt') -File -ErrorAction SilentlyContinue)
    if ($cands.Count -gt 0) { $cefLic = $cands[0].FullName }
}
if ($cefLic) {
    [IO.File]::Copy($cefLic, (Join-Path $stage 'licenses\CEF-LICENSE.txt'), $true)
}

foreach ($f in @('LICENSE', 'LICENSE.txt', 'LICENSE.md', 'THIRD_PARTY_NOTICES.md')) {
    $p = Join-Path $Root $f
    if (Test-Path -LiteralPath $p -PathType Leaf) {
        [IO.File]::Copy($p, (Join-Path $stage $f), $true)
    }
}
$imguiLic = Join-Path $Root 'third_party\imgui\LICENSE.txt'
if (Test-Path -LiteralPath $imguiLic -PathType Leaf) {
    [IO.File]::Copy($imguiLic, (Join-Path $stage 'licenses\imgui-LICENSE.txt'), $true)
}
$interLic = Join-Path $Root 'third_party\inter\LICENSE.txt'
if (Test-Path -LiteralPath $interLic -PathType Leaf) {
    [IO.File]::Copy($interLic, (Join-Path $stage 'licenses\Inter-OFL.txt'), $true)
}

$manifestCount = Write-UpdateManifest $stage $manifestPath

& tar.exe -a -cf $zipPath -C $OutDir $name
if ($LASTEXITCODE -ne 0) {
    Write-Error "package: zip failed ($LASTEXITCODE)"
    exit 1
}
Remove-Item -LiteralPath $stage -Recurse -Force

$mb = [math]::Floor((Get-Item -LiteralPath $zipPath).Length / 1048576)
Write-Host "package: $zipPath ($mb MB), $manifestPath ($manifestCount files)"
[IO.File]::WriteAllText((Join-Path $Build '.package.stamp'), "$zipPath`n$manifestPath`n", $Utf8NoBom)
