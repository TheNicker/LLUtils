$ErrorActionPreference = 'Stop'

function ConvertTo-OneLine {
    param([AllowNull()][string] $Value)
    if ($null -eq $Value) { return 'unknown' }
    return (($Value -replace '[\r\n]+', ' ' -replace '\s+', ' ').Trim())
}

function Get-VisualStudioFingerprint {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path -LiteralPath $vswhere)) { throw "vswhere was not found: $vswhere" }
    $vsPath = & $vswhere -latest -products '*' -property installationPath
    $vsVersion = & $vswhere -latest -products '*' -property installationVersion
    if ($LASTEXITCODE -ne 0 -or -not $vsPath -or -not $vsVersion) {
        throw 'Visual Studio installation was not found.'
    }
    return [pscustomobject]@{
        Path = $vsPath.Trim()
        Version = $vsVersion.Trim()
        DevCmd = Join-Path $vsPath.Trim() 'Common7\Tools\VsDevCmd.bat'
    }
}

function Get-CompilerFingerprint {
    param([Parameter(Mandatory)][string] $Compiler, [Parameter(Mandatory)] $VisualStudio)

    if ($Compiler -eq 'cl') {
        $compilerPath = (& cmd.exe /d /c "call `"$($VisualStudio.DevCmd)`" -arch=x64 -host_arch=x64 >nul && where.exe cl.exe 2>&1" | Select-Object -First 1).Trim()
        if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath $compilerPath)) {
            throw "Could not locate MSVC compiler: $compilerPath"
        }
        $info = (Get-Item -LiteralPath $compilerPath).VersionInfo
        $toolset = Split-Path (Split-Path (Split-Path (Split-Path $compilerPath -Parent) -Parent) -Parent) -Leaf
        return [pscustomobject]@{
            Path = $compilerPath
            Version = "$($info.FileVersion)|$($info.ProductVersion)|toolset=$toolset"
        }
    }

    if ($Compiler -eq 'clang-cl') {
        $compilerPath = Join-Path $VisualStudio.Path 'VC\Tools\Llvm\bin\clang-cl.exe'
        if (-not (Test-Path -LiteralPath $compilerPath)) {
            $compilerPath = (Get-Command clang-cl.exe -ErrorAction Stop | Select-Object -First 1).Source
        }
    } else {
        $command = Get-Command $Compiler -ErrorAction Stop | Select-Object -First 1
        $compilerPath = $command.Source
        if (-not $compilerPath) { $compilerPath = $command.Path }
    }
    if (-not $compilerPath) { throw "Could not resolve compiler path for '$Compiler'." }

    $version = & $compilerPath --version 2>&1
    if ($LASTEXITCODE -ne 0) { throw "Could not query compiler version: $compilerPath`n$version" }
    return [pscustomobject]@{ Path = $compilerPath; Version = (ConvertTo-OneLine ($version -join ' ')) }
}

function New-ToolchainManifest {
    $visualStudio = Get-VisualStudioFingerprint
    $compiler = Get-CompilerFingerprint -Compiler $env:CATCH2_COMPILER -VisualStudio $visualStudio
    $os = Get-CimInstance Win32_OperatingSystem
    $cmakeVersion = (& cmake --version | Select-Object -First 1)
    if ($LASTEXITCODE -ne 0) { throw 'Could not query CMake version.' }

    return [ordered]@{
        workflow = $env:CATCH2_WORKFLOW
        job = $env:CATCH2_JOB
        runner = "$env:RUNNER_OS/$env:RUNNER_ARCH"
        image = "$(ConvertTo-OneLine $env:ImageOS)/$(ConvertTo-OneLine $env:ImageVersion)"
        os = "$(ConvertTo-OneLine $os.Caption)|$($os.Version)|$($os.BuildNumber)"
        architecture = $env:PROCESSOR_ARCHITECTURE
        'visual-studio' = $visualStudio.Version
        cmake = (ConvertTo-OneLine $cmakeVersion)
        'compiler-command' = $env:CATCH2_COMPILER
        'compiler-path' = $compiler.Path
        'compiler-version' = $compiler.Version
        'build-directory' = $env:CATCH2_BUILD_DIRECTORY
        'build-type' = $env:CATCH2_BUILD_TYPE
        'compiler-config' = (ConvertTo-OneLine $env:CATCH2_CONFIG)
        flags = (ConvertTo-OneLine "$env:CFLAGS|$env:CXXFLAGS|$env:LDFLAGS")
        'build-input-hash' = $env:CATCH2_BUILD_INPUT_HASH
    }
}

function Write-ToolchainManifest {
    $manifest = New-ToolchainManifest
    $directory = Split-Path -Parent $env:CATCH2_CURRENT_MANIFEST
    New-Item -ItemType Directory -Path $directory -Force | Out-Null
    $lines = foreach ($field in $manifest.Keys) { "$field=$($manifest[$field])" }
    [IO.File]::WriteAllLines($env:CATCH2_CURRENT_MANIFEST, $lines, [Text.UTF8Encoding]::new($false))

    $stream = [IO.File]::OpenRead($env:CATCH2_CURRENT_MANIFEST)
    try { $hash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($stream)).ToLowerInvariant() }
    finally { $stream.Dispose() }
    "hash=$hash" >> $env:GITHUB_OUTPUT
}

function Get-ManifestFields {
    param([Parameter(Mandatory)][string] $Path)
    $fields = [ordered]@{}
    foreach ($line in [IO.File]::ReadAllLines($Path)) {
        $separator = $line.IndexOf('=')
        if ($separator -gt 0) { $fields[$line.Substring(0, $separator)] = $line.Substring($separator + 1) }
    }
    return $fields
}

function Get-CacheMissReason {
    if (-not (Test-Path -LiteralPath $env:CATCH2_PREVIOUS_MANIFEST)) {
        return 'No earlier per-job manifest was restored (first run or expired cache).'
    }

    $current = Get-ManifestFields -Path $env:CATCH2_CURRENT_MANIFEST
    $previous = Get-ManifestFields -Path $env:CATCH2_PREVIOUS_MANIFEST
    $changed = @(
        foreach ($field in $current.Keys) {
            if (-not $previous.Contains($field) -or $current[$field] -ne $previous[$field]) { $field }
        }
    )
    if ($changed.Count -gt 0) {
        return "Changed fingerprint fields: $($changed -join ', '). Previous manifest cache: $env:CATCH2_PREVIOUS_MANIFEST_KEY."
    }
    return "Fingerprint fields are unchanged, but the exact Catch2 entry was unavailable (evicted, expired, or cache scope differed). Previous manifest cache: $env:CATCH2_PREVIOUS_MANIFEST_KEY."
}

function Write-CacheMissWarning {
    $reason = Get-CacheMissReason
    "reason=$reason" >> $env:GITHUB_OUTPUT
    Write-Output "::warning title=Catch2 cache miss::$reason"
}

switch ($args[0]) {
    'Fingerprint' { Write-ToolchainManifest }
    'ReportMiss' { Write-CacheMissWarning }
    default { throw 'Usage: cache-catch2-windows.ps1 Fingerprint|ReportMiss' }
}
