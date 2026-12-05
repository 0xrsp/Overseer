# CEF setup & runtime staging (minimal binary distribution, C API only; DESIGN.md §8).
# Downloads CEF once into third_party/cef/ (SHA-256 + SHA-1 verified), grants the LPAC read ACL on the build
# directory once (.lpac-acl), copies CEF runtime files if different, and writes <build>/.cef-runtime.stamp.
# Honors ADE_CEF_ROOT to use an already extracted distribution elsewhere.
param(
    [Parameter(Mandatory = $true)][string]$Root,
    [Parameter(Mandatory = $true)][string]$Build
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

$CefVersion = '158.0.7+g8900448+chromium-158.0.8127.108'
$CefDist    = "cef_binary_${CefVersion}_windows64_minimal"
$CefSha1    = '2b5634cb982bdac9463a161e009240fcb2601726'
$CefSha256  = '023833365c59078555fc083642083dfdd047213bc91f2fbf54074089bfc3e9af'

$Root  = [IO.Path]::GetFullPath($Root)
$Build = [IO.Path]::GetFullPath($Build)
$Utf8NoBom = New-Object Text.UTF8Encoding $false

$CefRoot = if ($env:ADE_CEF_ROOT) { [IO.Path]::GetFullPath($env:ADE_CEF_ROOT) } else { Join-Path $Root "third_party\cef\$CefDist" }

function Get-FileSha([string]$Path, [string]$Algo) {
    return (Get-FileHash -LiteralPath $Path -Algorithm $Algo).Hash.ToLowerInvariant()
}

function Copy-IfDifferent([string]$Src, [string]$Dst) {
    $srcInfo = Get-Item -LiteralPath $Src
    if (Test-Path -LiteralPath $Dst -PathType Leaf) {
        $dstInfo = Get-Item -LiteralPath $Dst
        if ($dstInfo.Length -eq $srcInfo.Length -and $dstInfo.LastWriteTimeUtc -eq $srcInfo.LastWriteTimeUtc) {
            return
        }
    }
    $parent = Split-Path -Parent $Dst
    if ($parent -and -not (Test-Path -LiteralPath $parent -PathType Container)) {
        [void][IO.Directory]::CreateDirectory($parent)
    }
    [IO.File]::Copy($Src, $Dst, $true)
}

if (-not (Test-Path -LiteralPath (Join-Path $CefRoot 'include\capi\cef_app_capi.h') -PathType Leaf)) {
    if ($env:ADE_CEF_ROOT) {
        Write-Error "CEF: ADE_CEF_ROOT=$CefRoot is missing include/capi/cef_app_capi.h"
        exit 1
    }
    $cefDir = Join-Path $Root 'third_party\cef'
    [void][IO.Directory]::CreateDirectory($cefDir)
    $cefTar = Join-Path $cefDir "$CefDist.tar.bz2"

    $tarOk = $false
    if (Test-Path -LiteralPath $cefTar -PathType Leaf) {
        if ((Get-FileSha $cefTar 'SHA256') -eq $CefSha256) {
            $tarOk = $true
        } else {
            Remove-Item -LiteralPath $cefTar -Force
        }
    }

    if (-not $tarOk) {
        $url = "https://cef-builds.spotifycdn.com/$($CefDist.Replace('+', '%2B')).tar.bz2"
        $part = "$cefTar.part"
        Write-Host "CEF: downloading $url (~180 MB)"
        try {
            $wc = New-Object Net.WebClient
            $wc.DownloadFile($url, $part)
        } catch {
            Remove-Item -LiteralPath $part -Force -ErrorAction SilentlyContinue
            Write-Error "CEF download failed ($($_.Exception.Message)). Retry online, or set ADE_CEF_ROOT to an extracted $CefDist."
            exit 1
        }
        $have256 = Get-FileSha $part 'SHA256'
        if ($have256 -ne $CefSha256) {
            Remove-Item -LiteralPath $part -Force -ErrorAction SilentlyContinue
            Write-Error "CEF archive SHA-256 mismatch ($have256, expected $CefSha256)"
            exit 1
        }
        Move-Item -LiteralPath $part -Destination $cefTar -Force
    }

    # The published checksum is SHA-1: check it too.
    $have1 = Get-FileSha $cefTar 'SHA1'
    if ($have1 -ne $CefSha1) {
        Remove-Item -LiteralPath $cefTar -Force -ErrorAction SilentlyContinue
        Write-Error "CEF archive SHA-1 mismatch ($have1, expected $CefSha1)"
        exit 1
    }

    Write-Host "CEF: extracting into $cefDir"
    & tar.exe -xf $cefTar -C $cefDir
    if ($LASTEXITCODE -ne 0) {
        Write-Error "CEF: tar extraction failed ($LASTEXITCODE)"
        exit 1
    }
    if (-not (Test-Path -LiteralPath (Join-Path $CefRoot 'include\capi\cef_app_capi.h') -PathType Leaf)) {
        Write-Error "CEF archive didn't contain $CefDist"
        exit 1
    }
    Remove-Item -LiteralPath $cefTar -Force -ErrorAction SilentlyContinue
}

$cefRel = Join-Path $CefRoot 'Release'
$cefRes = Join-Path $CefRoot 'Resources'
foreach ($f in @('bootstrap.exe', 'chrome_elf.dll', 'libcef.dll', 'libcef.lib')) {
    $p = Join-Path $cefRel $f
    if (-not (Test-Path -LiteralPath $p -PathType Leaf)) {
        Write-Error "CEF: $p is missing. Overseer.exe is CEF's bootstrap.exe and needs the complete ${CefDist}: delete third_party/cef/ and build again (downloads it), or fix ADE_CEF_ROOT."
        exit 1
    }
}

[void][IO.Directory]::CreateDirectory($Build)

# LPAC sandboxes (network service, some utilities) run as "ALL RESTRICTED APPLICATION PACKAGES" and must be able to
# read the program folder; without this ACE Chromium leaves those processes unsandboxed. Granted once per build tree.
$lpacStamp = Join-Path $Build '.lpac-acl'
if (-not (Test-Path -LiteralPath $lpacStamp -PathType Leaf)) {
    $prevPref = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    $aclOut = & icacls.exe $Build /grant '*S-1-15-2-2:(OI)(CI)(RX)' /Q 2>&1
    $aclRc = $LASTEXITCODE
    $ErrorActionPreference = $prevPref
    if ($aclRc -eq 0) {
        [IO.File]::WriteAllText($lpacStamp, "ok`n", $Utf8NoBom)
    } else {
        Write-Warning "CEF: couldn't grant the LPAC read ACL on $Build ($aclOut); the network service will run unsandboxed"
    }
}

# Copy CEF runtime files next to Overseer.exe (only when different).
foreach ($ext in @('*.dll', '*.bin', '*.json')) {
    foreach ($f in (Get-ChildItem -LiteralPath $cefRel -Filter $ext -File)) {
        Copy-IfDifferent $f.FullName (Join-Path $Build $f.Name)
    }
}
foreach ($ext in @('*.pak', '*.dat')) {
    foreach ($f in (Get-ChildItem -LiteralPath $cefRes -Filter $ext -File)) {
        Copy-IfDifferent $f.FullName (Join-Path $Build $f.Name)
    }
}
$cefLocales = Join-Path $cefRes 'locales'
$dstLocales = Join-Path $Build 'locales'
if (Test-Path -LiteralPath $cefLocales -PathType Container) {
    [void][IO.Directory]::CreateDirectory($dstLocales)
    foreach ($f in (Get-ChildItem -LiteralPath $cefLocales -Filter '*.pak' -File)) {
        Copy-IfDifferent $f.FullName (Join-Path $dstLocales $f.Name)
    }
}

[IO.File]::WriteAllText((Join-Path $Build '.cef-runtime.stamp'), "$CefRoot`n", $Utf8NoBom)
