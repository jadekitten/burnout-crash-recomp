# Builds the installer release zip: dist\BurnoutCRASH-Installer-<version>.zip
#
# One folder, BurnoutCRASH-Installer, with:
#   - the project at the committed HEAD (git archive: runtime, tools, installer, docs)
#   - XenonRecomp at the tested commit with its submodules and tools\recomp_patches\xenonrecomp.patch
#     already applied. The installer uses a XenonRecomp folder that is not a git checkout as it is.
#   - the FFmpeg LGPL shared build the project links against
#   - THIRD-PARTY-NOTICES.txt and READ-ME-FIRST.txt
# Nothing from the game is included: no game files, no generated ppc/ code, no build output.
# The build tools (Visual Studio Build Tools, Git, Python) are not redistributable or too
# large; the installer installs them through winget instead.
#
#   tools\make_release.ps1 [-Version v0.1.0] [-XenonRecompRepo <git checkout or URL>]
param(
    [string]$Version = "v0.1.0",
    [string]$Out = "",
    # A XenonRecomp git checkout (with submodules) or its URL. The default is the Trials HD
    # project's checkout next to this one, or GitHub.
    [string]$XenonRecompRepo = "",
    [switch]$AllowDirty     # build from HEAD even if the working tree has uncommitted changes
)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
if (-not $Out) { $Out = Join-Path $root "dist\BurnoutCRASH-Installer-$Version.zip" }
$xrCommit = "ddd128b"
$xrLocal = Join-Path $root "XenonRecomp"        # the patched copy this project builds with
$ffName = "ffmpeg-n8.1-latest-win64-lgpl-shared-8.1"
$ffSrc = Join-Path $root "thirdparty\ffmpeg\$ffName"
if (-not (Test-Path (Join-Path $ffSrc "lib\avcodec.lib"))) { $ffSrc = Join-Path $root "..\..\Trials\recomp\thirdparty\ffmpeg\$ffName" }
$patch = Join-Path $root "tools\recomp_patches\xenonrecomp.patch"
if (-not $XenonRecompRepo) {
    $t = Join-Path $root "..\..\Trials\recomp\XenonRecomp"
    $XenonRecompRepo = $(if (Test-Path (Join-Path $t ".git")) { (Resolve-Path $t).Path } else { "https://github.com/hedge-dev/XenonRecomp.git" })
}

function Invoke-Git { & git @args; if ($LASTEXITCODE) { throw "git $args failed ($LASTEXITCODE)" } }

$dirty = Invoke-Git -C $root status --porcelain --untracked-files=no
if ($dirty -and -not $AllowDirty) { throw "Uncommitted changes in the project; commit them first (or pass -AllowDirty):`n$($dirty -join "`n")" }
if (-not (Test-Path (Join-Path $ffSrc "lib\avcodec.lib"))) { throw "FFmpeg not found at $ffSrc" }
if (-not (Test-Path (Join-Path $xrLocal "XenonUtils\xex.h"))) { throw "The local XenonRecomp copy is missing ($xrLocal)" }

$stage = Join-Path ([IO.Path]::GetTempPath()) ("burnout-release-" + [guid]::NewGuid())
$top = Join-Path $stage "BurnoutCRASH-Installer"
New-Item -ItemType Directory -Force $top | Out-Null
try {
    # Exports a commit of a repository into a folder.
    function Export-Git([string]$repo, [string]$rev, [string]$to) {
        New-Item -ItemType Directory -Force $to | Out-Null
        $tar = Join-Path $stage "export.tar"
        Invoke-Git -C $repo archive --format=tar -o $tar $rev
        & tar.exe -xf $tar -C $to
        if ($LASTEXITCODE) { throw "tar failed for $repo" }
        Remove-Item $tar -Force
    }

    # 1. The project at HEAD.
    $head = (Invoke-Git -C $root rev-parse --short HEAD).Trim()
    Export-Git $root HEAD $top
    "project $head"

    # 2. XenonRecomp and its submodules at their recorded commits, then the patch.
    $xrRepo = $XenonRecompRepo
    if (-not (Test-Path (Join-Path $xrRepo ".git"))) {
        $xrRepo = Join-Path $stage "xr-clone"
        Invoke-Git clone --quiet $XenonRecompRepo $xrRepo
        Invoke-Git -C $xrRepo -c advice.detachedHead=false checkout --quiet $xrCommit
        Invoke-Git -C $xrRepo submodule update --init --recursive --quiet
    }
    $xr = Join-Path $top "XenonRecomp"
    Export-Git $xrRepo $xrCommit $xr
    foreach ($line in (Invoke-Git -C $xrRepo submodule status --recursive)) {
        if ($line -notmatch '^[ +\-U]?([0-9a-f]{40}) (\S+)') { throw "unexpected submodule line: $line" }
        $sha = $Matches[1]; $path = $Matches[2]
        Export-Git (Join-Path $xrRepo $path) $sha (Join-Path $xr $path)
        "  submodule $path $($sha.Substring(0, 10))"
    }
    Push-Location $xr
    try { Invoke-Git apply --whitespace=nowarn $patch } finally { Pop-Location }
    # Git symlinks (libmspack's cabextract\mspack\*) come out of tar as Windows links; the tested
    # copy has them as the small text files a Windows checkout writes. Use those.
    foreach ($l in @(Get-ChildItem $xr -Recurse -Force | Where-Object { $_.Attributes -band [IO.FileAttributes]::ReparsePoint })) {
        $rel = $l.FullName.Substring($xr.Length + 1)
        Remove-Item -LiteralPath $l.FullName -Force -Recurse
        $src = Join-Path $xrLocal $rel
        if (Test-Path -LiteralPath $src -PathType Leaf) { Copy-Item -LiteralPath $src $l.FullName }
    }
    # The result must be the copy this project was built and tested with (line endings aside;
    # the repository's own dotfiles and CMakeSettings.json were not copied there).
    $extras = @(".editorconfig", ".gitignore", ".gitmodules", ".gitattributes", "CMakeSettings.json")
    $mismatch = @()
    $mine = @{}
    foreach ($f in Get-ChildItem $xrLocal -Recurse -File -Force) { $mine[$f.FullName.Substring($xrLocal.Length + 1)] = $f.FullName }
    foreach ($f in Get-ChildItem $xr -Recurse -File -Force) {
        $rel = $f.FullName.Substring($xr.Length + 1)
        if (-not $mine.ContainsKey($rel)) {
            if ($extras -notcontains $f.Name) { $mismatch += "only in the release: $rel" }
            continue
        }
        if ((Get-FileHash $f.FullName).Hash -ne (Get-FileHash $mine[$rel]).Hash) {
            $a = [IO.File]::ReadAllText($f.FullName).Replace("`r`n", "`n")
            $b = [IO.File]::ReadAllText($mine[$rel]).Replace("`r`n", "`n")
            if ($a -ne $b) { $mismatch += "differs: $rel" }
        }
        $mine.Remove($rel)
    }
    foreach ($rel in $mine.Keys) { if ($rel -notmatch '(^|\\)\.git') { $mismatch += "only in the local copy: $rel" } }
    if ($mismatch.Count) { throw "The patched XenonRecomp does not match $xrLocal`n$(($mismatch | Select-Object -First 20) -join "`n")" }
    Set-Content -LiteralPath (Join-Path $xr "BURNOUT_BUNDLED.txt") -Encoding ASCII -Value @(
        "XenonRecomp (https://github.com/hedge-dev/XenonRecomp) at commit $xrCommit with its submodules,",
        "with tools\recomp_patches\xenonrecomp.patch from the Burnout CRASH! project already applied.",
        "The Burnout CRASH! installer uses this folder instead of cloning XenonRecomp.")
    "XenonRecomp $xrCommit patched, matches the local copy"

    # 3. FFmpeg.
    $ffDst = Join-Path $top "thirdparty\ffmpeg\$ffName"
    New-Item -ItemType Directory -Force (Split-Path $ffDst) | Out-Null
    Copy-Item $ffSrc $ffDst -Recurse
    $ffVer = (& (Join-Path $ffSrc "bin\ffmpeg.exe") -version 2>&1 | Select-Object -First 1)
    "FFmpeg: $ffVer"

    # 4. Notices and a short read-me.
    Set-Content -LiteralPath (Join-Path $top "READ-ME-FIRST.txt") -Encoding ASCII -Value @(
        "Burnout CRASH! for Windows (static recompilation), installer release $Version",
        "",
        "1. Unzip this folder somewhere with a short path and no spaces, for example C:\Games\BurnoutCRASH-Installer.",
        "2. Double-click Install.bat.",
        "3. If tools are missing, press 'Install missing tools' (or use the Get it links), then 'Check again'.",
        "4. Choose your Burnout CRASH! package and the folder to install to, then press Install.",
        "",
        "You need your own copy of Burnout CRASH! for Xbox 360 (the XBLA package, title 58410B5D).",
        "No game files are included or downloaded: the game is translated and compiled on your PC.",
        "The first build takes 15 to 30 minutes.",
        "",
        "Unofficial fan project, not affiliated with Criterion Games, Electronic Arts or Microsoft.",
        "More: README.md and https://github.com/jadekitten/burnout-crash-recomp")
    Set-Content -LiteralPath (Join-Path $top "THIRD-PARTY-NOTICES.txt") -Encoding ASCII -Value @(
        "Third-party software included in this release",
        "==============================================",
        "",
        "The Burnout CRASH! for Windows project itself is MIT licensed (LICENSE). It does not include",
        "any part of the game. The folders below keep their own licenses.",
        "",
        "XenonRecomp\  (source code)",
        "  XenonRecomp, https://github.com/hedge-dev/XenonRecomp, commit $xrCommit, MIT License",
        "  (XenonRecomp\LICENSE.md). Modified by tools\recomp_patches\xenonrecomp.patch.",
        "  Included libraries, each with its license file in its folder:",
        "    thirdparty\fmt           {fmt}, MIT License",
        "    thirdparty\libmspack     libmspack, GNU LGPL 2.1 (COPYING.LIB)",
        "    thirdparty\simde         SIMD Everywhere, MIT License",
        "    thirdparty\tiny-AES-c    tiny-AES-c, The Unlicense (public domain)",
        "    thirdparty\tomlplusplus  toml++, MIT License",
        "    thirdparty\xxHash        xxHash, BSD 2-Clause License",
        "    thirdparty\TinySHA1      TinySHA1, ISC-style license (see the file header)",
        "    thirdparty\disasm        PowerPC disassembler from GNU binutils, GNU GPL (see the file headers)",
        "",
        "thirdparty\ffmpeg\$ffName\  (prebuilt libraries)",
        "  FFmpeg, https://ffmpeg.org, GNU LGPL 2.1 or later (LICENSE.txt in that folder).",
        "  Build: $ffVer",
        "  Built by the BtbN/FFmpeg-Builds project (https://github.com/BtbN/FFmpeg-Builds), 'lgpl-shared'",
        "  variant. Source code: https://github.com/FFmpeg/FFmpeg (release/8.1 branch, tag n8.1.4 and",
        "  the commit in the version above) and the build scripts at the BtbN link.",
        "  The game links to the FFmpeg DLLs dynamically; they can be replaced with any compatible build.")

    # 5. Zip with '/' separators (Compress-Archive in Windows PowerShell 5 writes '\').
    New-Item -ItemType Directory -Force (Split-Path $Out) | Out-Null
    if (Test-Path $Out) { Remove-Item $Out -Force }
    Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
    $zip = [IO.Compression.ZipFile]::Open($Out, [IO.Compression.ZipArchiveMode]::Create)
    $n = 0
    try {
        foreach ($f in Get-ChildItem $top -Recurse -File -Force) {
            $name = "BurnoutCRASH-Installer/" + $f.FullName.Substring($top.Length + 1).Replace('\', '/')
            [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, $f.FullName, $name, [IO.Compression.CompressionLevel]::Optimal)
            $n++
        }
    } finally { $zip.Dispose() }
    "Wrote $Out ($n files, $([Math]::Round((Get-Item $Out).Length / 1MB)) MB)"
} finally {
    Remove-Item -LiteralPath $stage -Recurse -Force -ErrorAction SilentlyContinue
}
