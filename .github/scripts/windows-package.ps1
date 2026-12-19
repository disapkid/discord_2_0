# Run in the same developer shell as windows-deps.cmd after the Release tests.
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
Set-StrictMode -Version Latest

function Add-ClientDependencies([string]$stage) {
    # Check every PE, including Qt plugins and DLLs pulled in by other DLLs.
    # Use the names from the import tables. Qt Multimedia and vcpkg ship
    # different FFmpeg versions that must coexist beside Krug.exe.
    $pending = [Collections.Generic.Queue[string]]::new()
    foreach ($file in Get-ChildItem $stage -File -Recurse -Include *.dll,*.exe) {
        $pending.Enqueue($file.FullName)
    }
    while ($pending.Count) {
        $file = $pending.Dequeue()
        $pe = llvm-readobj --file-headers --coff-imports $file
        if (!($pe -match 'Machine: IMAGE_FILE_MACHINE_AMD64 ')) {
            throw "Требуется сборка Windows x64 для $file"
        }
        $imports = $pe -match '^\s*Name: [\w.+-]+\.dll$' -replace '^\s*Name: ', ''
        if ($file -eq "$stage\Krug.exe") {
            foreach ($lib in 'avcodec', 'avutil', 'swresample', 'livekit') {
                if (!($imports -match "^$lib(-[0-9]+)?\.dll$")) {
                    throw "Krug.exe не импортирует $lib"
                }
            }
        }
        foreach ($dll in $imports) {
            if ($dll -match '^(api|ext)-ms-win-' -or (Test-Path -LiteralPath "$stage\$dll")) { continue }
            $source = "$env:DEPS\bin\$dll"
            if (Test-Path -LiteralPath $source) {
                Copy-Item -LiteralPath $source -Destination $stage
                $pending.Enqueue("$stage\$dll")
            } elseif (!(Test-Path -LiteralPath "$env:SystemRoot\System32\$dll")) {
                throw "Не найдена зависимость $dll для $file"
            }
        }
    }
}

function Test-PortableClient([string]$folder) {
    # Start the extracted client outside the build tree, with no SDK in PATH.
    $start = [Diagnostics.ProcessStartInfo]::new("$folder\Krug.exe")
    $start.UseShellExecute = $false
    $start.WorkingDirectory = $folder
    $start.Environment['PATH'] = "$env:SystemRoot\System32;$env:SystemRoot"
    foreach ($name in 'QT_ROOT', 'QTDIR', 'QT_PLUGIN_PATH', 'QT_QPA_PLATFORM_PLUGIN_PATH', 'QT_QPA_PLATFORM') {
        [void]$start.Environment.Remove($name)
    }
    $client = [Diagnostics.Process]::Start($start)
    try {
        if (!$client.WaitForInputIdle(30000) -or $client.WaitForExit(2000)) {
            throw 'Не удалось запустить переносимый клиент.'
        }
        $client.Refresh()
        $loaded = $client.Modules.FileName
        foreach ($lib in 'Qt6Core.dll', 'platforms\qwindows.dll', 'livekit.dll', 'livekit_ffi.dll') {
            if ("$folder\$lib" -notin $loaded) { throw "Клиент не загрузил $lib из ZIP." }
        }
    } finally {
        if (!$client.HasExited) { $client.Kill(); $client.WaitForExit() }
        $client.Dispose()
    }
}

$work = Join-Path $env:RUNNER_TEMP "windows-$([guid]::NewGuid())"
$stage = (New-Item -ItemType Directory -Path "$work\Krug").FullName
$dist = (New-Item -ItemType Directory -Force -Path dist).FullName
$setup = "$dist\Krug-Windows-Setup.exe"
$zip = "$dist\Krug-Windows-x64.zip"

# Never ship the build directory. It also contains tests and CMake metadata.
Copy-Item build\client\Krug.exe, build\client\livekit.dll, build\client\livekit_ffi.dll, README.md $stage
New-Item -ItemType Directory -Path "$stage\licenses" | Out-Null
Copy-Item licenses\*.txt "$stage\licenses"
foreach ($port in 'ffmpeg', 'libvpx') {
    Copy-Item "$env:DEPS\share\$port\copyright" "$stage\licenses\vcpkg-$port.txt"
}

& "$env:QT_ROOT\bin\windeployqt.exe" --release --no-translations --no-compiler-runtime `
    --no-opengl-sw --no-system-d3d-compiler --no-system-dxc-compiler "$stage\Krug.exe"
# The portable build needs the x64 CRT DLLs, not an installer for the runtime.
Copy-Item "$env:VCToolsRedistDir\x64\Microsoft.VC*.CRT\*.dll" $stage
foreach ($name in 'msvcp140.dll', 'vcruntime140.dll', 'vcruntime140_1.dll', 'platforms\qwindows.dll',
         'tls\qschannelbackend.dll', 'imageformats\qjpeg.dll', 'imageformats\qsvg.dll',
         'multimedia\ffmpegmediaplugin.dll', 'multimedia\windowsmediaplugin.dll') {
    if (!(Test-Path -LiteralPath "$stage\$name" -PathType Leaf)) { throw "В поставке нет $name" }
}
Add-ClientDependencies $stage

$env:PATH = "${env:ProgramFiles(x86)}\NSIS;$env:ProgramFiles\NSIS;$env:PATH"
python packaging\windows\build.py $stage $setup
$info = [Diagnostics.FileVersionInfo]::GetVersionInfo($setup)
$version = "$($info.ProductMajorPart).$($info.ProductMinorPart).$($info.ProductBuildPart)"
if ("CMAKE_PROJECT_VERSION:STATIC=$version" -notin (Get-Content build\CMakeCache.txt)) {
    throw "Версия установщика $version отличается от версии CMake."
}
[IO.Compression.ZipFile]::CreateFromDirectory($stage, $zip, [IO.Compression.CompressionLevel]::Optimal, $true)

# Both distributions must contain the same verified files.
7z x -y "-o$work\installer" $setup | Out-Null
7z x -y "-o$work\portable" $zip | Out-Null
$portable = "$work\portable\Krug"
foreach ($file in Get-ChildItem $stage -File -Recurse) {
    $name = [IO.Path]::GetRelativePath($stage, $file.FullName)
    $expected = (Get-FileHash -LiteralPath $file.FullName).Hash
    foreach ($dir in "$work\installer", $portable) {
        if ((Get-FileHash -LiteralPath "$dir\$name").Hash -ne $expected) { throw "Не совпадает $dir\$name" }
    }
}
Test-PortableClient $portable
Get-FileHash -LiteralPath $setup, $zip
