[CmdletBinding()]
param(
    [switch]$BuildOnly,
    [string]$QtDir = $env:QTDIR,
    [string]$MinGWDir,
    [string]$FFmpegDir,
    [ValidateRange(1, 128)][int]$Jobs = [Math]::Min([Environment]::ProcessorCount, 4)
)

$ErrorActionPreference = 'Stop'
$originalPath = $env:Path
$build = Join-Path $PSScriptRoot 'build'
$dist = Join-Path $PSScriptRoot 'dist'
$name = '轻转QSV'
$stage = $null

function Invoke-BuildTool([string]$Tool, [string[]]$Arguments) {
    & $Tool @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Tool 执行失败，退出码 $LASTEXITCODE" }
}

function Copy-PackageFile([string]$Source, [string]$RelativePath) {
    $target = Join-Path $package $RelativePath
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($target))
    Copy-Item -LiteralPath $Source -Destination $target -Force
}

function Write-PortableZip([string]$Folder, [string]$File) {
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $archive = [IO.Compression.ZipFile]::Open($File, 'Create', [Text.Encoding]::UTF8)
    try {
        foreach ($item in Get-ChildItem -LiteralPath $Folder -Recurse -File) {
            $entry = "$name/" + $item.FullName.Substring($Folder.Length + 1).Replace('\', '/')
            [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
                $archive, $item.FullName, $entry, [IO.Compression.CompressionLevel]::Fastest)
        }
    } finally { $archive.Dispose() }
}

try {
    if (!$QtDir) {
        $QtDir = 'C:\Qt\Qt6.7.3\6.7.3\mingw_64'
        if (!(Test-Path -LiteralPath "$QtDir\bin\qmake.exe")) {
            $QtDir = Split-Path -Parent (Split-Path -Parent (Get-Command qmake6.exe).Source)
        }
    }
    $QtDir = (Get-Item -LiteralPath $QtDir).FullName
    $tools = Join-Path (Split-Path -Parent (Split-Path -Parent $QtDir)) 'Tools'
    if (!$MinGWDir) {
        $MinGWDir = Join-Path $tools 'mingw1120_64'
        if (!(Test-Path -LiteralPath "$MinGWDir\bin\g++.exe")) {
            $MinGWDir = Split-Path -Parent (Split-Path -Parent (Get-Command g++.exe).Source)
        }
    }
    $MinGWDir = (Get-Item -LiteralPath $MinGWDir).FullName
    $env:Path = "$tools\CMake_64\bin;$tools\Ninja;$MinGWDir\bin;$QtDir\bin;$originalPath"
    $cmake = (Get-Command cmake.exe).Source
    $ninja = (Get-Command ninja.exe).Source
    $qtVersion = & "$QtDir\bin\qmake.exe" -query QT_VERSION
    $gccVersion = & "$MinGWDir\bin\g++.exe" -dumpfullversion
    if ($qtVersion -notlike '6.*' -or (& "$MinGWDir\bin\g++.exe" -dumpmachine) -ne 'x86_64-w64-mingw32') {
        throw '需要 Qt 6 MinGW 64 位组件和对应的 MinGW-w64 编译器。'
    }

    Write-Host "正在构建 $name（Qt $qtVersion，GCC $gccVersion）"
    Invoke-BuildTool $cmake @('-S', $PSScriptRoot, '-B', $build, '-G', 'Ninja',
        '-DCMAKE_BUILD_TYPE=Release', "-DCMAKE_PREFIX_PATH=$QtDir", "-DCMAKE_MAKE_PROGRAM=$ninja")
    $targets = @('LightQSV')
    if (!$BuildOnly) { $targets += @('AudioLayoutCheck', 'FlvReleaseCheck', 'TimestampCheck') }
    Invoke-BuildTool $cmake (@('--build', $build, '--parallel', $Jobs, '--target') + $targets)
    $exe = (Get-Item -LiteralPath "$build\LightQSV.exe").FullName
    Write-Host "构建完成  $exe"
    if ($BuildOnly) { return }

    if (!$FFmpegDir) { $FFmpegDir = Split-Path -Parent (Get-Command ffmpeg.exe).Source }
    $FFmpegDir = (Get-Item -LiteralPath $FFmpegDir).FullName
    $ffmpegRoot = Split-Path -Parent $FFmpegDir
    $ffmpegVersion = (& "$FFmpegDir\ffmpeg.exe" -version)[0]
    $ffprobeVersion = (& "$FFmpegDir\ffprobe.exe" -version)[0]
    if (!$ffmpegVersion -or !$ffprobeVersion -or ($ffmpegVersion.Split(' ')[2] -ne $ffprobeVersion.Split(' ')[2])) {
        throw '请用 -FFmpegDir 指定同一静态发行版中含 ffmpeg.exe 和 ffprobe.exe 的 bin 目录。'
    }

    # 从空目录生成压缩包，避免把上次运行留下的文件或用户数据带进发行包。
    $stage = Join-Path $build ('package-' + [Guid]::NewGuid().ToString('N'))
    $package = Join-Path $stage $name
    Copy-PackageFile $exe "$name.exe"
    Write-Host '正在部署 Qt、运行库和插件'
    Invoke-BuildTool "$QtDir\bin\windeployqt.exe" @('--release', '--verbose', '0',
        '--compiler-runtime', '--no-patchqt', '--no-translations', '--no-opengl-sw',
        '--no-system-d3d-compiler', '--no-system-dxc-compiler', '--no-plugins',
        '--no-network', '--no-pdf', '--sql', '--svg', '--concurrent', "$package\$name.exe")
    foreach ($dll in 'Qt6Core', 'Qt6Gui', 'Qt6Widgets', 'Qt6Sql', 'Qt6Svg', 'Qt6Concurrent',
                     'libgcc_s_seh-1', 'libstdc++-6', 'libwinpthread-1') {
        if (!(Test-Path -LiteralPath "$package\$dll.dll" -PathType Leaf)) {
            throw "打包缺少运行库 $dll.dll"
        }
    }
    foreach ($plugin in 'platforms\qwindows.dll', 'sqldrivers\qsqlite.dll', 'imageformats\qjpeg.dll',
                         'imageformats\qsvg.dll', 'imageformats\qico.dll', 'iconengines\qsvgicon.dll') {
        Copy-PackageFile "$QtDir\plugins\$plugin" $plugin
    }
    foreach ($style in 'qmodernwindowsstyle', 'qwindowsvistastyle') {
        if (Test-Path -LiteralPath "$QtDir\plugins\styles\$style.dll") {
            Copy-PackageFile "$QtDir\plugins\styles\$style.dll" "styles\$style.dll"
        }
    }
    if (Test-Path -LiteralPath "$QtDir\translations\qtbase_zh_CN.qm") {
        Copy-PackageFile "$QtDir\translations\qtbase_zh_CN.qm" 'translations\qtbase_zh_CN.qm'
    }
    @('[Paths]', 'Prefix=.', 'Plugins=.', 'Translations=translations') |
        Set-Content -LiteralPath "$package\qt.conf" -Encoding ASCII
    Copy-Item -LiteralPath "$PSScriptRoot\licenses" -Destination "$package\licenses" -Recurse
    if (Test-Path -LiteralPath "$PSScriptRoot\使用说明.md") {
        Copy-PackageFile "$PSScriptRoot\使用说明.md" '使用说明.md'
    }
    Copy-PackageFile "$FFmpegDir\ffmpeg.exe" 'tools\ffmpeg.exe'
    Copy-PackageFile "$FFmpegDir\ffprobe.exe" 'tools\ffprobe.exe'
    Copy-PackageFile "$ffmpegRoot\LICENSE" 'licenses\FFmpeg\LICENSE.txt'
    Copy-PackageFile "$ffmpegRoot\README.txt" 'licenses\FFmpeg\README.txt'
    @("Qt $qtVersion", "MinGW-w64 GCC $gccVersion", $ffmpegVersion, $ffprobeVersion) |
        Set-Content -LiteralPath "$package\licenses\versions.txt" -Encoding UTF8

    # Run the staged executable and its own media tools before touching dist.
    Write-Host '正在检查内嵌音轨识别和异常索引拒绝逻辑'
    Invoke-BuildTool "$build\AudioLayoutCheck.exe" @()
    Write-Host '正在用绿色版检查 FLV 分段、时间戳及损坏输入处理'
    Invoke-BuildTool "$build\TimestampCheck.exe" @()
    Invoke-BuildTool "$build\FlvReleaseCheck.exe" @("$package\$name.exe")

    Write-Host '正在压缩绿色版'
    $zipName = "$name-Windows-x64.zip"
    Write-PortableZip $package "$stage\$zipName"
    [void][IO.Directory]::CreateDirectory($dist)
    Copy-Item -LiteralPath $package -Destination $dist -Recurse -Force
    Copy-Item -LiteralPath "$stage\$zipName" -Destination "$dist\$zipName" -Force
    Write-Host "绿色版  $dist\$name\$name.exe"
    Write-Host "压缩包  $dist\$zipName"
} finally {
    $env:Path = $originalPath
    if ($stage -and (Test-Path -LiteralPath $stage)) {
        $resolved = (Resolve-Path -LiteralPath $stage).Path
        if ((Split-Path -Parent $resolved) -eq $build -and (Split-Path -Leaf $resolved) -match '^package-[a-f0-9]{32}$') {
            Remove-Item -LiteralPath $resolved -Force -Recurse
        }
    }
}
