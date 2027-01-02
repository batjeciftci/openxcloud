# Build native OpenXCloud for Windows (x86_64) as a self-contained portable folder & zip:
#   dist/OpenXCloud_<version>_windows_x86_64.zip
# Usage: pwsh -File release/scripts/build-desktop-windows.ps1 [-Version <ver>] [-Preview]
[CmdletBinding()]
param(
    [string]$Version = "",
    [switch]$Preview,
    [string]$BuildDir = "build/desktop-windows-release",
    [string]$ToolchainRoot = ""
)

$ErrorActionPreference = "Stop"

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
Set-Location $RepoRoot

if ([string]::IsNullOrWhiteSpace($Version)) {
    if (Test-Path (Join-Path $RepoRoot "VERSION")) {
        $Version = (Get-Content (Join-Path $RepoRoot "VERSION") -TotalCount 1).Trim()
    } else {
        $Version = "0.0.0-dev"
    }
}

if ([string]::IsNullOrWhiteSpace($ToolchainRoot)) {
    if (-not [string]::IsNullOrWhiteSpace($env:MSYS2_UCRT64) -and (Test-Path $env:MSYS2_UCRT64)) {
        $ToolchainRoot = $env:MSYS2_UCRT64
    } elseif (Test-Path "C:\msys64\ucrt64") {
        $ToolchainRoot = "C:\msys64\ucrt64"
    }
}

if (-not [string]::IsNullOrWhiteSpace($ToolchainRoot)) {
    $BinDir = Join-Path $ToolchainRoot "bin"
    if (Test-Path $BinDir) {
        $env:PATH = "$BinDir;$env:PATH"
    }
    $PkgDir = Join-Path $ToolchainRoot "lib\pkgconfig"
    if (Test-Path $PkgDir) {
        $env:PKG_CONFIG_PATH = "$PkgDir;$env:PKG_CONFIG_PATH"
    }
}

function Invoke-Checked {
    param([string]$Exe, [string[]]$ArgsList)
    Write-Host "+ $Exe $($ArgsList -join ' ')"
    & $Exe @ArgsList
    if ($LASTEXITCODE -ne 0) {
        throw "Command failed ($LASTEXITCODE): $Exe $($ArgsList -join ' ')"
    }
}

$TpDir = Join-Path $RepoRoot "third_party"
$LdcInstall = Join-Path $TpDir "install-host"
$LdcStaticLib = Join-Path $LdcInstall "lib\libdatachannel.a"
$LdcMsvcLib = Join-Path $LdcInstall "lib\datachannel.lib"

if (-not (Test-Path (Join-Path $TpDir "libdatachannel")) -or
    -not (Test-Path (Join-Path $TpDir "qrcodegen")) -or
    -not (Test-Path (Join-Path $TpDir "stb"))) {
    Write-Host "== Fetching third-party dependencies"
    $BashExe = Get-Command bash -ErrorAction SilentlyContinue
    if ($null -eq $BashExe) {
        throw "bash is required to run ci/scripts/fetch-deps.sh (install MSYS2 or Git for Windows)"
    }
    Invoke-Checked $BashExe.Source @("ci/scripts/fetch-deps.sh")
}

if (-not (Test-Path $LdcStaticLib) -and -not (Test-Path $LdcMsvcLib)) {
    Write-Host "== Applying OpenXCloud libdatachannel/libjuice patches and building install-host"
    $LdcSrc = Join-Path $TpDir "libdatachannel"
    $JuiceSrc = Join-Path $LdcSrc "deps\libjuice"
    $PatchLdc = Join-Path $RepoRoot "ci\patches\libdatachannel-openxcloud-transport.patch"
    $PatchJuice = Join-Path $RepoRoot "ci\patches\libjuice-openxcloud-stun-rtt-buffers.patch"

    $ApplyIfClean = {
        param([string]$RepoDir, [string]$PatchPath)
        & git -C $RepoDir apply --check --unidiff-zero $PatchPath 2>$null
        if ($LASTEXITCODE -eq 0) {
            Invoke-Checked git @("-C", $RepoDir, "apply", "--unidiff-zero", $PatchPath)
        }
    }
    & $ApplyIfClean $LdcSrc $PatchLdc
    & $ApplyIfClean $JuiceSrc $PatchJuice

    $LdcBuild = Join-Path $LdcSrc "build-host"
    if (Test-Path $LdcBuild) { Remove-Item -Recurse -Force $LdcBuild }
    $LdcCmakeArgs = @(
        "-S", $LdcSrc,
        "-B", $LdcBuild,
        "-G", "Ninja",
        "-DCMAKE_BUILD_TYPE=Release",
        "-DBUILD_SHARED_LIBS=OFF",
        "-DNO_WEBSOCKET=ON",
        "-DNO_EXAMPLES=ON",
        "-DNO_TESTS=ON",
        "-DCMAKE_INSTALL_PREFIX=$LdcInstall"
    )
    if (Get-Command clang++ -ErrorAction SilentlyContinue) {
        $LdcCmakeArgs += @("-DCMAKE_C_COMPILER=clang", "-DCMAKE_CXX_COMPILER=clang++")
    }
    if (-not [string]::IsNullOrWhiteSpace($ToolchainRoot)) {
        $LdcCmakeArgs += "-DCMAKE_PREFIX_PATH=$ToolchainRoot"
    }
    Invoke-Checked cmake $LdcCmakeArgs
    Invoke-Checked cmake @("--build", $LdcBuild, "-j", "$env:NUMBER_OF_PROCESSORS")
    Invoke-Checked cmake @("--install", $LdcBuild)
    Remove-Item -Recurse -Force $LdcBuild
}

$PreviewFlag = if ($Preview) { "ON" } else { "OFF" }
$CmakeArgs = @(
    "-S", ".",
    "-B", $BuildDir,
    "-G", "Ninja",
    "-DCMAKE_BUILD_TYPE=Release",
    "-DXC_TARGET_PLATFORM=desktop",
    "-DXC_APP_VERSION=$Version",
    "-DXC_PREVIEW_BUILD=$PreviewFlag",
    "-DXC_WERROR=ON"
)
if (Get-Command clang++ -ErrorAction SilentlyContinue) {
    $CmakeArgs += @("-DCMAKE_C_COMPILER=clang", "-DCMAKE_CXX_COMPILER=clang++")
}
if (-not [string]::IsNullOrWhiteSpace($ToolchainRoot)) {
    $CmakeArgs += "-DCMAKE_PREFIX_PATH=$ToolchainRoot"
}
if ($env:XC_USE_CCACHE -eq "1" -and (Get-Command ccache -ErrorAction SilentlyContinue)) {
    $CmakeArgs += @("-DCMAKE_C_COMPILER_LAUNCHER=ccache", "-DCMAKE_CXX_COMPILER_LAUNCHER=ccache")
} elseif ($env:XC_USE_CCACHE -eq "0") {
    $CmakeArgs += "-DXC_USE_CCACHE=OFF"
}

Write-Host "== Configuring Windows desktop build ($BuildDir, version=$Version)"
Invoke-Checked cmake $CmakeArgs
Write-Host "== Building openxcloud-desktop.exe"
Invoke-Checked cmake @("--build", $BuildDir, "--target", "openxcloud-desktop", "-j", "$env:NUMBER_OF_PROCESSORS")

$ExePath = Join-Path $BuildDir "platforms\desktop\openxcloud-desktop.exe"
if (-not (Test-Path $ExePath)) {
    throw "Expected built executable at $ExePath"
}

function Find-FirstFile {
    param([string[]]$Candidates)
    foreach ($c in $Candidates) {
        if (-not [string]::IsNullOrWhiteSpace($c) -and (Test-Path $c -PathType Leaf)) {
            return $c
        }
    }
    return $null
}

$FontRegular = Find-FirstFile @(
    $(if ($ToolchainRoot) { Join-Path $ToolchainRoot "share\fonts\TTF\DejaVuSans.ttf" }),
    $(if ($ToolchainRoot) { Join-Path $ToolchainRoot "share\fonts\dejavu\DejaVuSans.ttf" }),
    "C:\msys64\ucrt64\share\fonts\TTF\DejaVuSans.ttf",
    "C:\msys64\usr\share\fonts\TTF\DejaVuSans.ttf"
)
$FontBold = Find-FirstFile @(
    $(if ($ToolchainRoot) { Join-Path $ToolchainRoot "share\fonts\TTF\DejaVuSans-Bold.ttf" }),
    $(if ($ToolchainRoot) { Join-Path $ToolchainRoot "share\fonts\dejavu\DejaVuSans-Bold.ttf" }),
    "C:\msys64\ucrt64\share\fonts\TTF\DejaVuSans-Bold.ttf",
    "C:\msys64\usr\share\fonts\TTF\DejaVuSans-Bold.ttf"
)
$CaBundle = Find-FirstFile @(
    $(if ($ToolchainRoot) { Join-Path $ToolchainRoot "etc\ssl\certs\ca-bundle.crt" }),
    $(if ($ToolchainRoot) { Join-Path $ToolchainRoot "ssl\certs\ca-bundle.crt" }),
    "C:\msys64\ucrt64\etc\ssl\certs\ca-bundle.crt",
    "C:\msys64\usr\ssl\certs\ca-bundle.crt"
)

if ($null -eq $FontRegular) {
    throw "Missing DejaVuSans.ttf (install MSYS2 package mingw-w64-ucrt-x86_64-ttf-dejavu)"
}
if ($null -eq $CaBundle) {
    throw "Missing CA bundle (ca-bundle.crt; install mingw-w64-ucrt-x86_64-ca-certificates)"
}

$StageName = "OpenXCloud_${Version}_windows_x86_64"
$StageRoot = Join-Path $BuildDir "stage"
$StageDir = Join-Path $StageRoot $StageName
if (Test-Path $StageRoot) { Remove-Item -Recurse -Force $StageRoot }
New-Item -ItemType Directory -Force -Path (Join-Path $StageDir "fonts") | Out-Null

Copy-Item $ExePath (Join-Path $StageDir "openxcloud-desktop.exe")
Copy-Item (Join-Path $RepoRoot "platforms\desktop\app\openxcloud-desktop.manifest") `
          (Join-Path $StageDir "openxcloud-desktop.exe.manifest")
Copy-Item (Join-Path $RepoRoot "brand\openxcloud-logo.png") (Join-Path $StageDir "logo.png")
Copy-Item (Join-Path $RepoRoot "brand\openxcloud-app-icon-512.png") (Join-Path $StageDir "icon.png")
Copy-Item $CaBundle (Join-Path $StageDir "ca-certificates.crt")
Copy-Item $FontRegular (Join-Path $StageDir "fonts\DejaVuSans.ttf")
if ($null -ne $FontBold) {
    Copy-Item $FontBold (Join-Path $StageDir "fonts\DejaVuSans-Bold.ttf")
}

# Bundle non-system runtime DLLs transitively using objdump -p.
$Objdump = Get-Command objdump -ErrorAction SilentlyContinue
if ($null -ne $Objdump -and -not [string]::IsNullOrWhiteSpace($ToolchainRoot)) {
    Write-Host "== Bundling runtime DLLs from $ToolchainRoot\bin"
    $DllSearchDir = Join-Path $ToolchainRoot "bin"
    $SystemDir = [Environment]::GetFolderPath("System")
    $Visited = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)
    $Queue = New-Object 'System.Collections.Generic.Queue[string]'
    $Queue.Enqueue((Join-Path $StageDir "openxcloud-desktop.exe"))

    while ($Queue.Count -gt 0) {
        $Cur = $Queue.Dequeue()
        $Lines = & $Objdump.Source -p $Cur 2>$null
        foreach ($Line in $Lines) {
            if ($Line -match 'DLL Name:\s+(\S+)') {
                $DllName = $Matches[1]
                if ($DllName -match '^(api-ms-win-|ext-ms-)') { continue }
                if (-not $Visited.Add($DllName)) { continue }
                $Candidate = Join-Path $DllSearchDir $DllName
                if (Test-Path $Candidate -PathType Leaf) {
                    $Dst = Join-Path $StageDir $DllName
                    Copy-Item $Candidate $Dst
                    $Queue.Enqueue($Dst)
                } elseif (-not (Test-Path (Join-Path $SystemDir $DllName) -PathType Leaf)) {
                    Write-Warning "Unresolved non-system DLL referenced by ${Cur}: $DllName"
                }
            }
        }
    }
}

$DistDir = Join-Path $RepoRoot "dist"
New-Item -ItemType Directory -Force -Path $DistDir | Out-Null
$ZipPath = Join-Path $DistDir "${StageName}.zip"
if (Test-Path $ZipPath) { Remove-Item -Force $ZipPath }
Compress-Archive -Path $StageDir -DestinationPath $ZipPath -CompressionLevel Optimal -Force

$Hash = (Get-FileHash -Path $ZipPath -Algorithm SHA256).Hash.ToLowerInvariant()
Write-Host "== Built Windows portable archive: $ZipPath"
Write-Host "$Hash  $ZipPath"
