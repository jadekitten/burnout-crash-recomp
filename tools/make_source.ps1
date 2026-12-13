# Packs the project's own files into dist\burnout-recomp-src.zip: the runtime, tools, config
# templates, the XenonRecomp patch, the installer and docs. Nothing derived from the game is
# included: no game/, ppc/ (generated code), build/, work/, userdata or generated config.
# XenonRecomp is not included either; the installer clones it and applies
# tools\recomp_patches\xenonrecomp.patch.
#
#   tools\make_source.ps1 [-Out <zip>]       the zip
#   tools\make_source.ps1 -Folder <dir>       the same files as a folder (for testing the installer)
param([string]$Out = "", [string]$Folder = "")
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
if (-not $Out) { $Out = Join-Path $root "dist\burnout-recomp-src.zip" }
$include = @(
    "CMakeLists.txt", "regen.sh", "PLAN.md", "Install.bat",
    "config\exe.toml.in", "config\dll.toml.in", "config\hints_exe.txt", "config\hints_dll.txt",
    "config\leaf_exe.txt", "config\leaf_dll.txt",
    "runtime", "tools"
)
$stage = Join-Path ([IO.Path]::GetTempPath()) ("burnout-src-" + [guid]::NewGuid())
$top = $(if ($Folder) { $Folder } else { Join-Path $stage "burnout-recomp" })
if ($Folder -and (Test-Path $Folder) -and (Get-ChildItem $Folder -Force | Select-Object -First 1)) { throw "$Folder is not empty" }
foreach ($rel in $include) {
    $src = Join-Path $root $rel
    if (-not (Test-Path $src)) { throw "missing $rel" }
    $dst = Join-Path $top $rel
    New-Item -ItemType Directory -Force (Split-Path $dst) | Out-Null
    if (Test-Path $src -PathType Container) {
        Copy-Item $src $dst -Recurse -Force
    } else { Copy-Item $src $dst -Force }
}
# Drop caches, local build output and anything that is not source.
Get-ChildItem $top -Recurse -Force -Include "__pycache__", "*.pyc", "*.obj", "*.exe", "*.pdb", "*.log", "build" |
    Remove-Item -Recurse -Force
if ($Folder) { "Wrote $Folder ($((Get-ChildItem $top -Recurse -File).Count) files)"; return }
New-Item -ItemType Directory -Force (Split-Path $Out) | Out-Null
if (Test-Path $Out) { Remove-Item $Out -Force }
# Entries are written one by one with '/' separators: Compress-Archive and ZipFile in
# Windows PowerShell 5 write '\', which other unzip tools mishandle.
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
$zip = [IO.Compression.ZipFile]::Open($Out, [IO.Compression.ZipArchiveMode]::Create)
try {
    foreach ($f in Get-ChildItem $top -Recurse -File) {
        $name = "burnout-recomp/" + $f.FullName.Substring($top.Length + 1).Replace('\', '/')
        [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, $f.FullName, $name, [IO.Compression.CompressionLevel]::Optimal)
    }
} finally { $zip.Dispose() }
$n = (Get-ChildItem $top -Recurse -File).Count
Remove-Item $stage -Recurse -Force
"Wrote $Out ($n files)"
