# Bundled programs (DESIGN.md §11): ripgrep, fd, jq, embeddable CPython and peregrine-cli, shipped in
# <exe dir>\bin and put on the agent shell's PATH. Pinned versions, SHA-256 checked; downloads are cached in
# third_party/bin-cache/ (git-ignored) so builds work offline once cached.
# Environment variables:
#   ADE_BUNDLE_TOOLS=0       skip downloading / staging bundled programs
#   ADE_PEREGRINE_EXE=<path> bundle a local peregrine-cli.exe instead of the pinned release
param(
    [Parameter(Mandatory = $true)][string]$Root,
    [Parameter(Mandatory = $true)][string]$Build
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

$Root  = [IO.Path]::GetFullPath($Root)
$Build = [IO.Path]::GetFullPath($Build)
$Utf8NoBom = New-Object Text.UTF8Encoding $false
$Stamp = Join-Path $Build '.bundle.stamp'

[void][IO.Directory]::CreateDirectory($Build)

if ($env:ADE_BUNDLE_TOOLS -eq '0') {
    [IO.File]::WriteAllText($Stamp, "skipped`n", $Utf8NoBom)
    exit 0
}

$RgVersion = '16.0.0'
$RgUrl     = "https://github.com/BurntSushi/ripgrep/releases/download/${RgVersion}/ripgrep-${RgVersion}-x86_64-pc-windows-msvc.zip"
$RgSha256  = 'f418ae83e63046a94a7b5f3a44bf3a169f66e689164856ecee02547131c73931'

$FdVersion = '10.5.2'
$FdUrl     = "https://github.com/sharkdp/fd/releases/download/v${FdVersion}/fd-v${FdVersion}-x86_64-pc-windows-msvc.zip"
$FdSha256  = '7edac75ef96b7e9a01ebb251a21ee86ea365a09adcfb865f1ec3346a906153b6'

$JqVersion = '1.8.2'
$JqUrl     = "https://github.com/jqlang/jq/releases/download/jq-${JqVersion}/jq-windows-amd64.exe"
$JqSha256  = 'a6fc67fedaf9128a3309a1e2ebb8b986aeccf70122ee46d2cb4849e423f0c627'

$PyVersion = '3.14.10'
$PyUrl     = "https://www.python.org/ftp/python/${PyVersion}/python-${PyVersion}-embed-amd64.zip"
$PySha256  = '90905e64a840557d8c1bc4f5b74db3d7ee85e3ffb217611cac1c7813acea4159'

$PgVersion = '0.3.0'
$PgUrl     = "https://github.com/0xrsp/peregrine-decomp/releases/download/v${PgVersion}/peregrine-cli.exe"
$PgSha256  = 'aa59c7c2e2a4138b2f47bbe5ee4f41b4e242cc1b5684b344b16d9a12c8920b14'
$PgRaw     = "https://raw.githubusercontent.com/0xrsp/peregrine-decomp/v${PgVersion}"
$PgLicenses = @(
    @('LICENSE',                        '3aefbd7af12126711b35a70d094df221114c08cadac692be64395f752cc6cc06', 'peregrine-LICENSE.txt'),
    @('third_party/zydis/LICENSE',      'e5e99718209e94baaf3e9cbf6f64aa3329c9e73c63b1ab47e10f29d81974e6f3', 'peregrine-zydis-LICENSE.txt'),
    @('third_party/zydis/LICENSE.zycore','7991ec4481a82c51d196f7440fda34c578aab51f8b9c7023935c6e03b57638bd', 'peregrine-zycore-LICENSE.txt'),
    @('third_party/vixl/LICENCE',       '11752b98d1c8e77c774fe092219e7faa0865bb77bdb741b71b123b26fc896ea5', 'peregrine-vixl-LICENCE.txt'),
    @('third_party/zstd/LICENSE',       '7055266497633c9025b777c78eb7235af13922117480ed5c674677adc381c9d8', 'peregrine-zstd-LICENSE.txt'),
    @('third_party/lzma/lzma.txt',      '763541aabe15a9ce043c5c8d7520ee799d0079ffb1c270838ac9ef08c0b26106', 'peregrine-lzma-sdk.txt'),
    @('third_party/tcc/COPYING',        '512d2d21b6b3384ba64781abb0208a1b87740bc31e2df48e2b206ddb7e4d5779', 'peregrine-tinycc-COPYING.txt')
)

$BinCache = Join-Path $Root 'third_party\bin-cache'
$BinDir   = Join-Path $Build 'bin'
$LicDir   = Join-Path $BinDir 'licenses'
[void][IO.Directory]::CreateDirectory($BinCache)
[void][IO.Directory]::CreateDirectory($LicDir)

function Get-FileSha256([string]$Path) {
    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}

# Downloads url into bin-cache/<name> once (SHA-256 checked). Returns path, or $null when offline (with a warning).
# A hash mismatch aborts the build.
function Fetch-Cached([string]$Url, [string]$Sha256, [string]$Name = '') {
    if (-not $Name) {
        $Name = [IO.Path]::GetFileName(([Uri]$Url).AbsolutePath)
    }
    $path = Join-Path $BinCache $Name
    if (Test-Path -LiteralPath $path -PathType Leaf) {
        $have = Get-FileSha256 $path
        if ($have -ne $Sha256) {
            Write-Warning "bundle: cached $Name has a different SHA-256; downloading it again"
            Remove-Item -LiteralPath $path -Force
        }
    }
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
        Write-Host "bundle: downloading $Url"
        $part = "$path.part"
        try {
            $wc = New-Object Net.WebClient
            $wc.DownloadFile($Url, $part)
        } catch {
            Remove-Item -LiteralPath $part -Force -ErrorAction SilentlyContinue
            Write-Warning "bundle: couldn't download $Name ($($_.Exception.Message)); it won't be bundled"
            return $null
        }
        $have = Get-FileSha256 $part
        if ($have -ne $Sha256) {
            Remove-Item -LiteralPath $part -Force -ErrorAction SilentlyContinue
            Write-Error "bundle: $Name has SHA-256 $have, expected $Sha256. Not using it."
            exit 1
        }
        Move-Item -LiteralPath $part -Destination $path -Force
    }
    return $path
}

function Extract-Cached([string]$Zip, [string]$DirName) {
    $dir = Join-Path $BinCache $DirName
    $marker = Join-Path $dir '.extracted'
    if (-not (Test-Path -LiteralPath $marker -PathType Leaf)) {
        if (Test-Path -LiteralPath $dir) {
            Remove-Item -LiteralPath $dir -Recurse -Force
        }
        [void][IO.Directory]::CreateDirectory($dir)
        & tar.exe -xf $Zip -C $dir
        if ($LASTEXITCODE -ne 0) {
            Write-Error "bundle: failed to extract $Zip ($LASTEXITCODE)"
            exit 1
        }
        [IO.File]::WriteAllText($marker, "ok`n", $Utf8NoBom)
    }
    return $dir
}

# Copies without deleting open files: identical files are left untouched.
function Copy-IfDifferent([string]$Src, [string]$Dst) {
    $srcInfo = Get-Item -LiteralPath $Src
    if (Test-Path -LiteralPath $Dst -PathType Leaf) {
        $dstInfo = Get-Item -LiteralPath $Dst
        if ($dstInfo.Length -eq $srcInfo.Length) {
            if ($dstInfo.LastWriteTimeUtc -eq $srcInfo.LastWriteTimeUtc -or
                (Get-FileSha256 $Dst) -eq (Get-FileSha256 $Src)) {
                return
            }
        }
    }
    $parent = Split-Path -Parent $Dst
    if ($parent -and -not (Test-Path -LiteralPath $parent -PathType Container)) {
        [void][IO.Directory]::CreateDirectory($parent)
    }
    [IO.File]::Copy($Src, $Dst, $true)
}

function Write-TextIfDifferent([string]$Path, [string]$Text) {
    if (Test-Path -LiteralPath $Path -PathType Leaf) {
        $existing = [IO.File]::ReadAllText($Path, $Utf8NoBom)
        if ($existing -ceq $Text) { return }
    }
    $parent = Split-Path -Parent $Path
    if ($parent -and -not (Test-Path -LiteralPath $parent -PathType Container)) {
        [void][IO.Directory]::CreateDirectory($parent)
    }
    [IO.File]::WriteAllText($Path, $Text, $Utf8NoBom)
}

$versions = New-Object Collections.Generic.List[string]

$rgZip = Fetch-Cached $RgUrl $RgSha256
if ($rgZip) {
    $rgDir = Extract-Cached $rgZip "ripgrep-$RgVersion"
    $d = Join-Path $rgDir "ripgrep-${RgVersion}-x86_64-pc-windows-msvc"
    Copy-IfDifferent (Join-Path $d 'rg.exe')      (Join-Path $BinDir 'rg.exe')
    Copy-IfDifferent (Join-Path $d 'LICENSE-MIT') (Join-Path $LicDir 'ripgrep-LICENSE-MIT.txt')
    Copy-IfDifferent (Join-Path $d 'UNLICENSE')   (Join-Path $LicDir 'ripgrep-UNLICENSE.txt')
    $versions.Add("rg $RgVersion")
}

$fdZip = Fetch-Cached $FdUrl $FdSha256
if ($fdZip) {
    $fdDir = Extract-Cached $fdZip "fd-$FdVersion"
    $d = Join-Path $fdDir "fd-v${FdVersion}-x86_64-pc-windows-msvc"
    Copy-IfDifferent (Join-Path $d 'fd.exe')         (Join-Path $BinDir 'fd.exe')
    Copy-IfDifferent (Join-Path $d 'LICENSE-MIT')    (Join-Path $LicDir 'fd-LICENSE-MIT.txt')
    Copy-IfDifferent (Join-Path $d 'LICENSE-APACHE') (Join-Path $LicDir 'fd-LICENSE-APACHE.txt')
    $versions.Add("fd $FdVersion")
}

$jqExe = Fetch-Cached $JqUrl $JqSha256
if ($jqExe) {
    Copy-IfDifferent $jqExe (Join-Path $BinDir 'jq.exe')
    $versions.Add("jq $JqVersion")
}

# Embeddable CPython in bin\python: stdlib only, isolated, with python3.exe and extensionless python copies.
$pyZip = Fetch-Cached $PyUrl $PySha256
if ($pyZip) {
    $pyDir = Extract-Cached $pyZip "python-$PyVersion"
    $pyTag = ($PyVersion -replace '^(\d+)\.(\d+).*', '$1$2')
    $pyDst = Join-Path $BinDir 'python'
    [void][IO.Directory]::CreateDirectory($pyDst)
    $pthName = "python${pyTag}._pth"
    foreach ($item in (Get-ChildItem -LiteralPath $pyDir -Recurse -File)) {
        if ($item.Name -eq '.extracted' -or $item.Name -eq $pthName) { continue }
        $rel = $item.FullName.Substring($pyDir.Length).TrimStart('\', '/')
        Copy-IfDifferent $item.FullName (Join-Path $pyDst $rel)
    }
    $pthContent = "python${pyTag}.zip`n.`n# multi-acc-ade: site for exit() / quit() and sitecustomize.py; no site-packages folder ships`nimport site`n"
    Write-TextIfDifferent (Join-Path $pyDst $pthName) $pthContent
    Copy-IfDifferent (Join-Path $Root 'tools\python\sitecustomize.py') (Join-Path $pyDst 'sitecustomize.py')
    $pyExeSrc = Join-Path $pyDir 'python.exe'
    Copy-IfDifferent $pyExeSrc (Join-Path $pyDst 'python3.exe')
    Copy-IfDifferent $pyExeSrc (Join-Path $pyDst 'python')
    $versions.Add("python $PyVersion")
}

$pgExe = $null
$pgVerLabel = $PgVersion
if ($env:ADE_PEREGRINE_EXE) {
    if (-not (Test-Path -LiteralPath $env:ADE_PEREGRINE_EXE -PathType Leaf)) {
        Write-Error "bundle: ADE_PEREGRINE_EXE=$($env:ADE_PEREGRINE_EXE) doesn't exist"
        exit 1
    }
    $pgExe = [IO.Path]::GetFullPath($env:ADE_PEREGRINE_EXE)
    $pgVerLabel = 'local build'
} else {
    $pgExe = Fetch-Cached $PgUrl $PgSha256 "peregrine-cli-${PgVersion}.exe"
}
if ($pgExe) {
    Copy-IfDifferent $pgExe (Join-Path $BinDir 'peregrine-cli.exe')
    foreach ($row in $PgLicenses) {
        $licPath = $row[0]
        $licSha  = $row[1]
        $licDest = $row[2]
        $licFile = Fetch-Cached "$PgRaw/$licPath" $licSha "peregrine-${PgVersion}-${licDest}"
        if ($licFile) {
            Copy-IfDifferent $licFile (Join-Path $LicDir $licDest)
        }
    }
    $versions.Add("peregrine-cli $pgVerLabel")
}

$versionsText = if ($versions.Count -gt 0) { ($versions -join "`n") + "`n" } else { '' }
Write-TextIfDifferent (Join-Path $BinDir 'VERSIONS.txt') $versionsText
[IO.File]::WriteAllText($Stamp, $versionsText, $Utf8NoBom)
