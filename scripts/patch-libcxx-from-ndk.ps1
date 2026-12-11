<#
.SYNOPSIS
    Swap the libc++_shared.so of the NDK r26 install for the one from a newer NDK.

.DESCRIPTION
    android-project/app/libs contains a prebuilt libmpv (jarnedemeulemeester/libmpv-android
    v1.0.0) that was built with a much newer libc++ (clang 21). NDK r26 ships libc++ from
    clang 17, which does not export

        std::__ndk1::__from_chars_floating_point<float/double>

    libmpv.so references both of them, so at runtime dlopen() aborts with

        dlopen failed: cannot locate symbol
        "_ZNSt6__ndk127__from_chars_floating_pointIfEENS_19__from_chars_resultIT_EEPKcS5_NS_12chars_formatE"
        referenced by ".../lib/arm64/libmpv.so"

    (.ci/prepare_mpv.sh deliberately drops the AAR's own libc++_shared.so, expecting the NDK
    to provide it -- which it does, just too old.)

    This script copies libc++_shared.so out of a newer NDK zip into the r26 sysroot, so the
    packaged APK carries a libc++ that satisfies libmpv, while the rest of the project keeps
    compiling with NDK r26 (required: SDL 2.28 uses ALooper_pollAll, removed in r27+).

.PARAMETER NdkDir
    NDK r26 installation to patch. Defaults to $env:ANDROID_NDK_ROOT.

.PARAMETER NewerNdkZip
    Path to a newer NDK for Windows, e.g. android-ndk-r30-windows.zip
    (https://dl.google.com/android/repository/android-ndk-r30-windows.zip).
    Any NDK whose libc++ exports the symbols above works; r30 was verified.

.EXAMPLE
    .\scripts\patch-libcxx-from-ndk.ps1 `
        -NdkDir  C:\android-sdk\ndk\26.1.10909125 `
        -NewerNdkZip G:\dl\android-ndk-r30-windows.zip
#>
param(
    [string]$NdkDir = $env:ANDROID_NDK_ROOT,
    [Parameter(Mandatory = $true)][string]$NewerNdkZip
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression.FileSystem

if (-not $NdkDir) { throw "NdkDir not given and ANDROID_NDK_ROOT is empty" }
if (-not (Test-Path (Join-Path $NdkDir 'toolchains\llvm\prebuilt\windows-x86_64'))) {
    throw "'$NdkDir' does not look like a Windows NDK r26 install"
}
if (-not (Test-Path $NewerNdkZip)) { throw "not found: $NewerNdkZip" }

$hostTag = 'toolchains/llvm/prebuilt/windows-x86_64'
$strip   = Join-Path $NdkDir "$($hostTag -replace '/', '\')\bin\llvm-strip.exe"
$abis    = @('aarch64-linux-android', 'arm-linux-androideabi', 'x86_64-linux-android', 'i686-linux-android')

$zip = [System.IO.Compression.ZipFile]::OpenRead((Resolve-Path $NewerNdkZip))
try {
    foreach ($abi in $abis) {
        $entryName = "$hostTag/sysroot/usr/lib/$abi/libc++_shared.so"
        $entry = $zip.Entries | Where-Object { $_.FullName.EndsWith("/$entryName") -or $_.FullName -eq $entryName } | Select-Object -First 1
        if (-not $entry) { Write-Warning "not in archive: $abi"; continue }

        $dst = Join-Path $NdkDir "$($hostTag -replace '/', '\')\sysroot\usr\lib\$abi\libc++_shared.so"
        if (-not (Test-Path $dst)) { Write-Warning "missing in NDK, skipping: $dst"; continue }

        $bak = "$dst.r26-original"
        if (-not (Test-Path $bak)) { Copy-Item $dst $bak }

        $tmp = [System.IO.Path]::GetTempFileName()
        [System.IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $tmp, $true)
        Copy-Item $tmp $dst -Force
        Remove-Item $tmp -Force

        if (Test-Path $strip) { & $strip --strip-unneeded $dst | Out-Null }

        $size = [math]::Round((Get-Item $dst).Length / 1MB, 2)
        Write-Host ("patched {0,-22} -> {1} MB" -f $abi, $size)
    }
}
finally {
    $zip.Dispose()
}

Write-Host ""
Write-Host "Done. Rebuild with: gradle assembleRelease"
Write-Host "To revert: rename *.r26-original back to libc++_shared.so"
