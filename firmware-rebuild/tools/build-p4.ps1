param(
    [Parameter(Mandatory)]
    [string]$OutputDirectory,
    [string]$ScratchDirectory = (Join-Path $env:TEMP 'p4-idf-rebuild-041'),
    [string]$PlatformIoDirectory = (Join-Path $env:USERPROFILE '.platformio'),
    [string]$HostedComponentDirectory,
    [ValidateRange(1, 64)]
    [int]$Jobs = 8
)

$ErrorActionPreference = 'Stop'
$project = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
$platformIo = (Resolve-Path -LiteralPath $PlatformIoDirectory).Path
$output = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory)
if (Test-Path -LiteralPath $output) {
    throw "Use a new output directory so an existing verified archive is preserved: $output"
}
$offline = $PSBoundParameters.ContainsKey('HostedComponentDirectory')
if ($offline -and !$PSBoundParameters.ContainsKey('ScratchDirectory')) {
    $ScratchDirectory = Join-Path $env:TEMP ('p4-offline-' + [guid]::NewGuid().ToString('N'))
}
$scratch = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($ScratchDirectory)
$build = Join-Path $scratch '.pio\build\p4'

$env:IDF_PATH = Join-Path $platformIo 'packages\framework-espidf'
$idfPython = Join-Path $platformIo 'penv\.espidf-6.1.1\Scripts'
$cmake = Join-Path $platformIo 'packages\tool-cmake\bin\cmake.exe'
$ninja = Join-Path $platformIo 'packages\tool-ninja\ninja.exe'
$esptoolPython = Join-Path $platformIo 'penv\Scripts\python.exe'
$cache = Join-Path $build 'CMakeCache.txt'
$requiredFiles = @($ninja, $esptoolPython, (Join-Path $idfPython 'python.exe'))
if ($offline) {
    $requiredFiles += $cmake
} else {
    $requiredFiles += @($cache, (Join-Path $build 'build.ninja'))
}
foreach ($file in $requiredFiles) {
    if (!(Test-Path -LiteralPath $file -PathType Leaf)) { throw "Missing build prerequisite: $file" }
}
if ($offline) {
    if ((Test-Path -LiteralPath $scratch) -and
        (!(Test-Path -LiteralPath $scratch -PathType Container) -or
         (Get-ChildItem -LiteralPath $scratch -Force | Select-Object -First 1))) {
        throw "Offline build requires a new or empty scratch directory: $scratch"
    }
    $component = (Resolve-Path -LiteralPath $HostedComponentDirectory).Path
    $lockHash = (Select-String -LiteralPath (Join-Path $project 'dependencies.lock') `
        -Pattern '^    component_hash: ([0-9a-f]{64})$').Matches[0].Groups[1].Value
    $componentHash = (Get-Content -LiteralPath (Join-Path $component '.component_hash') -Raw).Trim()
    if ($componentHash -cne $lockHash) { throw 'ESP-Hosted package does not match dependencies.lock' }
    $localComponent = Join-Path $scratch 'local_components\espressif__esp_hosted'
    New-Item -ItemType Directory -Path (Join-Path $scratch 'main'), (Split-Path -Parent $localComponent) -Force | Out-Null
    Copy-Item -LiteralPath $component -Destination $localComponent -Recurse
    "Configuring offline from $scratch"
} else {
    $cachedSource = (Select-String -LiteralPath $cache -Pattern '^CMAKE_HOME_DIRECTORY:INTERNAL=').Line
    $expectedSource = 'CMAKE_HOME_DIRECTORY:INTERNAL=' + $scratch.Replace('\', '/')
    if ($cachedSource -ine $expectedSource) { throw "The Ninja cache must be configured from $scratch" }
    if (!(Select-String -LiteralPath $cache -Pattern '^IDF_TARGET:STRING=esp32p4$' -Quiet)) {
        throw 'The cached build target is not ESP32-P4'
    }
}
$env:Path = "$idfPython;$platformIo\packages\toolchain-riscv32-esp\bin;$platformIo\packages\tool-cmake\bin;$platformIo\packages\tool-ninja;$env:Path"

foreach ($file in 'CMakeLists.txt', 'sdkconfig.defaults', 'partitions.csv', 'dependencies.lock') {
    $source = Join-Path $project $file
    $target = Join-Path $scratch $file
    if (!(Test-Path -LiteralPath $target -PathType Leaf) -or
        (Get-FileHash -LiteralPath $source).Hash -cne (Get-FileHash -LiteralPath $target).Hash) {
        Copy-Item -LiteralPath $source -Destination $target -Force
        (Get-Item -LiteralPath $target).LastWriteTimeUtc = [DateTime]::UtcNow
    }
}
foreach ($file in Get-ChildItem -LiteralPath (Join-Path $project 'main') -File) {
    $target = Join-Path (Join-Path $scratch 'main') $file.Name
    if (!(Test-Path -LiteralPath $target -PathType Leaf) -or
        (Get-FileHash -LiteralPath $file.FullName).Hash -cne (Get-FileHash -LiteralPath $target).Hash) {
        Copy-Item -LiteralPath $file.FullName -Destination $target -Force
        # A copied source can be older than the cached output it must regenerate.
        (Get-Item -LiteralPath $target).LastWriteTimeUtc = [DateTime]::UtcNow
    }
}

$savedEnvironment = @{}
try {
    if ($offline) {
        $offlineEnvironment = @{
            IDF_COMPONENT_MANAGER = '0'; PIP_NO_INDEX = '1'; NO_PROXY = ''
            HTTP_PROXY = 'http://127.0.0.1:1'; HTTPS_PROXY = 'http://127.0.0.1:1'; ALL_PROXY = 'http://127.0.0.1:1'
        }
        foreach ($key in $offlineEnvironment.Keys) {
            $savedEnvironment[$key] = [Environment]::GetEnvironmentVariable($key)
            [Environment]::SetEnvironmentVariable($key, $offlineEnvironment[$key])
        }
        & $cmake -S $scratch -B $build -G Ninja '-DIDF_TARGET=esp32p4' `
            "-DCMAKE_MAKE_PROGRAM=$ninja" "-DPYTHON=$(Join-Path $idfPython 'python.exe')" `
            '-DPYTHON_DEPS_CHECKED=1' "-DEXTRA_COMPONENT_DIRS=$localComponent"
        if ($LASTEXITCODE -ne 0) { throw "Offline CMake configuration failed with exit code $LASTEXITCODE" }
    }
    & $ninja -C $build -j $Jobs
    if ($LASTEXITCODE -ne 0) { throw "Ninja failed with exit code $LASTEXITCODE" }
} finally {
    foreach ($key in $savedEnvironment.Keys) {
        [Environment]::SetEnvironmentVariable($key, $savedEnvironment[$key])
    }
}

$expectedConfig = Get-Content -LiteralPath (Join-Path $project 'sdkconfig.defaults') |
    Where-Object { $_ -match '^CONFIG_(BOOTLOADER_APP_ROLLBACK_ENABLE|ESP_COREDUMP_(ENABLE_TO_FLASH|STACK_SIZE)|ESP_WIFI_REMOTE_ENABLED|SLAVE_IDF_TARGET_ESP32C5|ESP_HOSTED_SDIO_SLOT_\d+|ESP_HOSTED_HOST_(TRANSPORT_BUS_SDIO|RESET_GPIO|SDIO_.*))=' }
$actualConfig = Get-Content -LiteralPath (Join-Path $build 'config\sdkconfig.h')
foreach ($line in $expectedConfig) {
    $name, $value = $line.Split('=', 2)
    if ($value -ceq 'y') { $value = '1' }
    if ("#define $name $value" -cnotin $actualConfig) {
        throw "Cached configuration differs from sdkconfig.defaults: $line"
    }
}
$bootConfig = Join-Path $build 'bootloader\config\sdkconfig.h'
if (!(Select-String -LiteralPath $bootConfig -SimpleMatch -Pattern '#define CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE 1' -Quiet)) {
    throw 'The bootloader configuration does not enable application rollback'
}

$versionMatch = Select-String -LiteralPath (Join-Path $project 'CMakeLists.txt') -Pattern '^set\(PROJECT_VER "([^"]+)"\)'
if (!$versionMatch) { throw 'Missing PROJECT_VER in CMakeLists.txt' }
$version = $versionMatch.Matches[0].Groups[1].Value
$settings = Get-Content -Raw -LiteralPath (Join-Path $build 'flasher_args.json') | ConvertFrom-Json
$offsets = @('0x2000', '0x8000', '0xe000', '0x10000')
if ($settings.extra_esptool_args.chip -ne 'esp32p4' -or
    $settings.flash_settings.flash_mode -ne 'dio' -or $settings.flash_settings.flash_size -ne '16MB' -or
    $settings.flash_settings.flash_freq -ne '80m' -or
    @(Compare-Object -ReferenceObject $offsets -DifferenceObject @($settings.flash_files.PSObject.Properties.Name)).Count -ne 0) {
    throw 'Unexpected target or flash layout in flasher_args.json'
}
$inputs = foreach ($offset in $offsets) {
    (Resolve-Path -LiteralPath (Join-Path $build $settings.flash_files.$offset)).Path
}
$app = $inputs[3]
$partitions = $inputs[1]
$referencePartitionSha256 = '6731888B421C3946DAC16356659877021E0F46DBD1C55ABAFA17989EB7265387'
if ((Get-FileHash -LiteralPath $partitions).Hash -cne $referencePartitionSha256) {
    throw 'Partition table does not match the verified reference'
}
$info = & $esptoolPython -m esptool --chip esp32p4 image-info $app
if ($LASTEXITCODE -ne 0) { throw 'esptool could not read the application image' }
$report = $info -join "`n"
if ($report -notmatch '(?m)^Chip ID: 18 \(ESP32-P4\)$' -or
    $report -notmatch "(?m)^App version: $([regex]::Escape($version))$" -or
    $report -notmatch '(?m)^Checksum: .*\(valid\)$' -or
    $report -notmatch '(?m)^Validation hash: .*\(valid\)$') {
    throw 'Application target, version or integrity verification failed'
}

$mergeArgs = for ($i = 0; $i -lt $offsets.Count; $i++) {
    $offsets[$i]
    $inputs[$i]
}
$factory = Join-Path $build 'verified.factory.bin'
& $esptoolPython -m esptool --chip esp32p4 merge-bin --output $factory @mergeArgs
if ($LASTEXITCODE -ne 0) { throw 'esptool could not merge the factory image' }

$verifyMerged = @'
from pathlib import Path
import sys

factory = Path(sys.argv[1]).read_bytes()
html = Path(sys.argv[2]).read_bytes()
end = 0
for offset_text, filename in zip(sys.argv[3::2], sys.argv[4::2]):
    offset = int(offset_text, 16)
    image = Path(filename).read_bytes()
    if offset < end or factory[end:offset] != bytes([0xff]) * (offset - end):
        sys.exit(f"Unexpected gap before {offset_text}")
    end = offset + len(image)
    if factory[offset:end] != image:
        sys.exit(f"Factory image differs at {offset_text}")
    if offset == 0x10000 and html not in image:
        sys.exit("Application does not contain the current dashboard")
if len(factory) != end:
    sys.exit("Unexpected trailing bytes in factory image")
'@
$verifyMerged | & $esptoolPython - $factory (Join-Path $project 'main\dashboard.html') @mergeArgs
if ($LASTEXITCODE -ne 0) { throw 'Factory image verification failed' }

New-Item -ItemType Directory -Path $output | Out-Null
Copy-Item -LiteralPath $app -Destination (Join-Path $output 'firmware.bin')
Copy-Item -LiteralPath $factory -Destination (Join-Path $output 'firmware.factory.bin')
Copy-Item -LiteralPath $partitions -Destination (Join-Path $output 'partitions.bin')
$info | Set-Content -LiteralPath (Join-Path $output 'image-info.txt') -Encoding utf8
$hashes = Get-FileHash -LiteralPath @(
    (Join-Path $output 'firmware.bin'), (Join-Path $output 'firmware.factory.bin'),
    (Join-Path $output 'partitions.bin')
)
$hashes | ForEach-Object { "$($_.Hash)  $(Split-Path -Leaf $_.Path)" } |
    Set-Content -LiteralPath (Join-Path $output 'SHA256SUMS.txt') -Encoding ascii
"Verified ESP32-P4 build $version at $output"
