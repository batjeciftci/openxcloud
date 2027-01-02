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
    } elseif (-not [string]::IsNullOrWhiteSpace($env:MSYS2_LOCATION) -and (Test-Path (Join-Path $env:MSYS2_LOCATION "ucrt64"))) {
        $ToolchainRoot = Join-Path $env:MSYS2_LOCATION "ucrt64"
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

function Get-CommonPatchesSha {
    param([string]$PatchesDir)
    $PatchFiles = Get-ChildItem -Path $PatchesDir -Filter "*.patch" -File | Sort-Object Name
    if ($PatchFiles.Count -eq 0) {
        throw "No patch files found in $PatchesDir"
    }
    $Lines = foreach ($pf in $PatchFiles) {
        $h = (Get-FileHash -Path $pf.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
        "$h  $($pf.Name)"
    }
    $Joined = ($Lines -join "`n") + "`n"
    $Sha = [System.Security.Cryptography.SHA256]::Create()
    try {
        $Bytes = [System.Text.Encoding]::UTF8.GetBytes($Joined)
        $Digest = $Sha.ComputeHash($Bytes)
        return ([System.BitConverter]::ToString($Digest).Replace("-", "").ToLowerInvariant())
    } finally {
        $Sha.Dispose()
    }
}

function Apply-PatchRequired {
    param([string]$RepoDir, [string]$PatchPath)
    & git -C $RepoDir apply --check --unidiff-zero $PatchPath 2>$null
    if ($LASTEXITCODE -eq 0) {
        Invoke-Checked git @("-C", $RepoDir, "apply", "--unidiff-zero", $PatchPath)
        return
    }
    & git -C $RepoDir apply --reverse --check --unidiff-zero $PatchPath 2>$null
    if ($LASTEXITCODE -eq 0) {
        Write-Host "  patch already applied: $(Split-Path $PatchPath -Leaf)"
        return
    }
    throw "Compatibility patch $PatchPath neither applies cleanly nor is already applied in $RepoDir"
}

$TpDir = Join-Path $RepoRoot "third_party"
$LdcInstall = Join-Path $TpDir "install-host"
$CommonPatchesSha = Get-CommonPatchesSha (Join-Path $RepoRoot "ci\patches")
$StampFile = Join-Path $LdcInstall ".xc-common-patches-sha"

$RequiredSources = @(
    (Join-Path $TpDir "libdatachannel\deps\json\include\nlohmann\json.hpp"),
    (Join-Path $TpDir "stb\stb_truetype.h"),
    (Join-Path $TpDir "qrcodegen\c\qrcodegen.c")
)
$NeedFetch = $false
foreach ($src in $RequiredSources) {
    if (-not (Test-Path $src -PathType Leaf)) {
        $NeedFetch = $true
        break
    }
}
if ($NeedFetch) {
    Write-Host "== Fetching Windows third-party sources (libdatachannel, stb, qrcodegen)"
    New-Item -ItemType Directory -Force -Path $TpDir | Out-Null
    $LdcRepo = Join-Path $TpDir "libdatachannel"
    if (-not (Test-Path (Join-Path $LdcRepo "deps\json\include\nlohmann\json.hpp") -PathType Leaf)) {
        if (Test-Path $LdcRepo) { Remove-Item -Recurse -Force $LdcRepo }
        Invoke-Checked git @("clone", "-q", "--depth", "1", "--branch", "v0.25.0", "--recurse-submodules", "--shallow-submodules", "https://github.com/paullouisageneau/libdatachannel.git", $LdcRepo)
    }
    $StbRepo = Join-Path $TpDir "stb"
    if (-not (Test-Path (Join-Path $StbRepo "stb_truetype.h") -PathType Leaf)) {
        if (Test-Path $StbRepo) { Remove-Item -Recurse -Force $StbRepo }
        Invoke-Checked git @("clone", "-q", "https://github.com/nothings/stb.git", $StbRepo)
        Invoke-Checked git @("-C", $StbRepo, "checkout", "-q", "21866938dc8288aec83f31bb02e655a0d3847cd7")
    }
    $QrRepo = Join-Path $TpDir "qrcodegen"
    if (-not (Test-Path (Join-Path $QrRepo "c\qrcodegen.c") -PathType Leaf)) {
        if (Test-Path $QrRepo) { Remove-Item -Recurse -Force $QrRepo }
        Invoke-Checked git @("clone", "-q", "--depth", "1", "--branch", "v1.8.0", "https://github.com/nayuki/QR-Code-generator.git", $QrRepo)
    }
}

$RequiredLibs = @(
    (Join-Path $LdcInstall "lib\libdatachannel.a"),
    (Join-Path $LdcInstall "lib\libjuice.a"),
    (Join-Path $LdcInstall "lib\libsrtp2.a"),
    (Join-Path $LdcInstall "lib\libusrsctp.a")
)
$HaveStamp = (Test-Path $StampFile -PathType Leaf) -and ((Get-Content $StampFile -TotalCount 1).Trim() -eq $CommonPatchesSha)
$NeedLdcBuild = -not $HaveStamp
if (-not $NeedLdcBuild) {
    foreach ($lib in $RequiredLibs) {
        if (-not (Test-Path $lib -PathType Leaf)) {
            $NeedLdcBuild = $true
            break
        }
    }
}

if ($NeedLdcBuild) {
    Write-Host "== Applying OpenXCloud libdatachannel/libjuice patches and building install-host"
    $LdcSrc = Join-Path $TpDir "libdatachannel"
    $JuiceSrc = Join-Path $LdcSrc "deps\libjuice"
    $PatchLdc = Join-Path $RepoRoot "ci\patches\libdatachannel-openxcloud-transport.patch"
    $PatchJuice = Join-Path $RepoRoot "ci\patches\libjuice-openxcloud-stun-rtt-buffers.patch"

    Apply-PatchRequired $LdcSrc $PatchLdc
    Apply-PatchRequired $JuiceSrc $PatchJuice

    $LdcBuild = Join-Path $LdcSrc "build-host"
    if (Test-Path $LdcBuild) { Remove-Item -Recurse -Force $LdcBuild }
    New-Item -ItemType Directory -Force -Path $LdcBuild | Out-Null

    # libdatachannel sets -DNOMINMAX globally, while usrsctp's user_environment.h skips
    # defining min/max under __MINGW32__. Force-include a tiny C-only shim so usrsctp
    # builds cleanly under MSYS2 UCRT64 Clang without touching CMAKE_CXX_FLAGS or ci/patches.
    $MinMaxHdr = Join-Path $LdcBuild "xc_usrsctp_minmax.h"
    Set-Content -Path $MinMaxHdr -Encoding ascii -Value @(
        "#ifndef min",
        "#define min(a, b) (((a) < (b)) ? (a) : (b))",
        "#endif",
        "#ifndef max",
        "#define max(a, b) (((a) > (b)) ? (a) : (b))",
        "#endif"
    )
    $MinMaxHdrFwd = $MinMaxHdr -replace '\\', '/'

    $LdcCmakeArgs = @(
        "-S", $LdcSrc,
        "-B", $LdcBuild,
        "-G", "Ninja",
        "-DCMAKE_BUILD_TYPE=Release",
        "-DBUILD_SHARED_LIBS=OFF",
        "-DNO_WEBSOCKET=ON",
        "-DNO_EXAMPLES=ON",
        "-DNO_TESTS=ON",
        "-DCMAKE_C_FLAGS=-include $MinMaxHdrFwd",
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

    New-Item -ItemType Directory -Force -Path $LdcInstall | Out-Null
    Set-Content -Path $StampFile -Value $CommonPatchesSha -NoNewline -Encoding ascii
} else {
    Write-Host "== Using cached Windows third_party/install-host (patches sha=$($CommonPatchesSha.Substring(0, 12)))"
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

$MsysRoot = if (-not [string]::IsNullOrWhiteSpace($ToolchainRoot)) { Split-Path $ToolchainRoot -Parent } else { "" }

$FontRegular = Find-FirstFile @(
    $(if ($ToolchainRoot) { Join-Path $ToolchainRoot "share\fonts\TTF\DejaVuSans.ttf" }),
    $(if ($ToolchainRoot) { Join-Path $ToolchainRoot "share\fonts\dejavu\DejaVuSans.ttf" }),
    $(if ($MsysRoot) { Join-Path $MsysRoot "usr\share\fonts\TTF\DejaVuSans.ttf" }),
    "C:\msys64\ucrt64\share\fonts\TTF\DejaVuSans.ttf",
    "C:\msys64\usr\share\fonts\TTF\DejaVuSans.ttf"
)
if ($null -eq $FontRegular -and $ToolchainRoot -and (Test-Path (Join-Path $ToolchainRoot "share\fonts"))) {
    $FoundFont = Get-ChildItem -Path (Join-Path $ToolchainRoot "share\fonts") -Recurse -Filter "DejaVuSans.ttf" -File -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($FoundFont) { $FontRegular = $FoundFont.FullName }
}
$FontBold = Find-FirstFile @(
    $(if ($ToolchainRoot) { Join-Path $ToolchainRoot "share\fonts\TTF\DejaVuSans-Bold.ttf" }),
    $(if ($ToolchainRoot) { Join-Path $ToolchainRoot "share\fonts\dejavu\DejaVuSans-Bold.ttf" }),
    $(if ($MsysRoot) { Join-Path $MsysRoot "usr\share\fonts\TTF\DejaVuSans-Bold.ttf" }),
    "C:\msys64\ucrt64\share\fonts\TTF\DejaVuSans-Bold.ttf",
    "C:\msys64\usr\share\fonts\TTF\DejaVuSans-Bold.ttf"
)
if ($null -eq $FontBold -and $ToolchainRoot -and (Test-Path (Join-Path $ToolchainRoot "share\fonts"))) {
    $FoundBold = Get-ChildItem -Path (Join-Path $ToolchainRoot "share\fonts") -Recurse -Filter "DejaVuSans-Bold.ttf" -File -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($FoundBold) { $FontBold = $FoundBold.FullName }
}
$CaBundle = Find-FirstFile @(
    $(if ($ToolchainRoot) { Join-Path $ToolchainRoot "etc\ssl\certs\ca-bundle.crt" }),
    $(if ($ToolchainRoot) { Join-Path $ToolchainRoot "ssl\certs\ca-bundle.crt" }),
    $(if ($ToolchainRoot) { Join-Path $ToolchainRoot "etc\ssl\cert.pem" }),
    $(if ($MsysRoot) { Join-Path $MsysRoot "usr\ssl\certs\ca-bundle.crt" }),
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

$StagedExe = Join-Path $StageDir "openxcloud-desktop.exe"
Copy-Item $ExePath $StagedExe
Copy-Item (Join-Path $RepoRoot "platforms\desktop\app\openxcloud-desktop.manifest") `
          (Join-Path $StageDir "openxcloud-desktop.exe.manifest")
Copy-Item (Join-Path $RepoRoot "brand\openxcloud-logo.png") (Join-Path $StageDir "logo.png")
Copy-Item (Join-Path $RepoRoot "brand\openxcloud-app-icon-512.png") (Join-Path $StageDir "icon.png")
Copy-Item $CaBundle (Join-Path $StageDir "ca-certificates.crt")
Copy-Item $FontRegular (Join-Path $StageDir "fonts\DejaVuSans.ttf")
if ($null -ne $FontBold) {
    Copy-Item $FontBold (Join-Path $StageDir "fonts\DejaVuSans-Bold.ttf")
}

# Fail-closed recursive bundling of all non-system runtime DLLs via objdump / llvm-objdump.
$Objdump = Get-Command objdump -ErrorAction SilentlyContinue
if ($null -eq $Objdump) {
    $Objdump = Get-Command llvm-objdump -ErrorAction SilentlyContinue
}
if ($null -eq $Objdump) {
    throw "objdump or llvm-objdump is required to bundle non-system Windows runtime DLLs"
}
if ([string]::IsNullOrWhiteSpace($ToolchainRoot) -or -not (Test-Path (Join-Path $ToolchainRoot "bin"))) {
    throw "Valid -ToolchainRoot (with bin\ directory) is required to bundle Windows runtime DLLs"
}

Write-Host "== Bundling runtime DLLs from $ToolchainRoot\bin using $($Objdump.Name)"
$DllSearchDir = Join-Path $ToolchainRoot "bin"
$SystemDir = [Environment]::GetFolderPath("System")
$Visited = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)
$Queue = New-Object 'System.Collections.Generic.Queue[string]'
$Queue.Enqueue($StagedExe)
$BundledDllCount = 0

while ($Queue.Count -gt 0) {
    $Cur = $Queue.Dequeue()
    $Lines = & $Objdump.Source -p $Cur 2>$null
    if ($LASTEXITCODE -ne 0) {
        throw "objdump -p failed on $Cur (exit $LASTEXITCODE)"
    }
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
                $BundledDllCount++
                # MSYS2 sdl2-compat loads SDL3.dll dynamically via LoadLibrary in DllMain,
                # so SDL3.dll is absent from SDL2.dll's static PE import table.
                if ($DllName -ieq "SDL2.dll") {
                    $Sdl3Cand = Join-Path $DllSearchDir "SDL3.dll"
                    if ((Test-Path $Sdl3Cand -PathType Leaf) -and $Visited.Add("SDL3.dll")) {
                        $Sdl3Dst = Join-Path $StageDir "SDL3.dll"
                        Copy-Item $Sdl3Cand $Sdl3Dst
                        $Queue.Enqueue($Sdl3Dst)
                        $BundledDllCount++
                    }
                }
            } elseif (-not (Test-Path (Join-Path $SystemDir $DllName) -PathType Leaf)) {
                throw "Unresolved non-system DLL referenced by ${Cur}: $DllName"
            }
        }
    }
}
if ($BundledDllCount -eq 0) {
    throw "Zero runtime DLLs were bundled into $StageDir; refusing to ship broken archive"
}
Write-Host "== Bundled $BundledDllCount runtime DLL(s) into $StageDir"

function Invoke-IsolatedSmoke {
    param([string]$ExeFile, [string]$ArgText, [string]$IsolatedPath, [int]$TimeoutMs = 30000)
    $Psi = New-Object System.Diagnostics.ProcessStartInfo
    $Psi.FileName = $ExeFile
    $Psi.Arguments = $ArgText
    $Psi.WorkingDirectory = Split-Path $ExeFile -Parent
    $Psi.UseShellExecute = $false
    $Psi.CreateNoWindow = $true
    $Psi.RedirectStandardOutput = $true
    $Psi.RedirectStandardError = $true
    $Psi.Environment["PATH"] = $IsolatedPath
    $Proc = [System.Diagnostics.Process]::Start($Psi)
    try {
        $StdOutTask = $Proc.StandardOutput.ReadToEndAsync()
        $StdErrTask = $Proc.StandardError.ReadToEndAsync()
        if (-not $Proc.WaitForExit($TimeoutMs)) {
            try { $Proc.Kill($true) } catch {}
            throw "Smoke test '$ArgText' timed out after ${TimeoutMs}ms (possible missing dynamic DLL or modal dialog)"
        }
        $StdOut = $StdOutTask.GetAwaiter().GetResult().Trim()
        $StdErr = $StdErrTask.GetAwaiter().GetResult().Trim()
        return @{ ExitCode = $Proc.ExitCode; StdOut = $StdOut; StdErr = $StdErr }
    } finally {
        $Proc.Dispose()
    }
}

# Smoke test staged executable with PATH restricted strictly to System32 (proving zero MSYS2 PATH dependency).
Write-Host "== Smoke-testing staged openxcloud-desktop.exe with isolated System32 PATH"
$VerRes = Invoke-IsolatedSmoke -ExeFile $StagedExe -ArgText "--version" -IsolatedPath $SystemDir
if ($VerRes.ExitCode -ne 0 -or $VerRes.StdOut -notlike "*OpenXCloud $Version*") {
    throw "Staged --version smoke test failed (exit=$($VerRes.ExitCode), stdout='$($VerRes.StdOut)', stderr='$($VerRes.StdErr)')"
}
Write-Host "  $($VerRes.StdOut)"
$HelpRes = Invoke-IsolatedSmoke -ExeFile $StagedExe -ArgText "--help" -IsolatedPath $SystemDir
if ($HelpRes.ExitCode -ne 0) {
    throw "Staged --help smoke test failed (exit=$($HelpRes.ExitCode), stderr='$($HelpRes.StdErr)')"
}

$DistDir = Join-Path $RepoRoot "dist"
New-Item -ItemType Directory -Force -Path $DistDir | Out-Null
$ZipPath = Join-Path $DistDir "${StageName}.zip"
if (Test-Path $ZipPath) { Remove-Item -Force $ZipPath }
Compress-Archive -Path $StageDir -DestinationPath $ZipPath -CompressionLevel Optimal -Force

$Hash = (Get-FileHash -Path $ZipPath -Algorithm SHA256).Hash.ToLowerInvariant()
Write-Host "== Built Windows portable archive: $ZipPath"
Write-Host "$Hash  $ZipPath"
