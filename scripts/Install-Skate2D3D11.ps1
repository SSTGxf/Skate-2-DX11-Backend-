# Installs the Direct3D 11 test runtime to an existing Skate 2 PC folder, or restores the
# original. Saves, settings, game files and skate2.exe aren't touched.
[CmdletBinding()]
param(
    [string]$GameFolder,
    [switch]$Restore
)
$ErrorActionPreference = 'Stop'
try {
    $package = Split-Path -Parent $PSScriptRoot
    if (-not $GameFolder) {
        Add-Type -AssemblyName System.Windows.Forms
        $dialog = New-Object System.Windows.Forms.FolderBrowserDialog
        $dialog.Description = 'Select your Skate 2 PC folder (the one with Launch Skate 2.cmd)'
        if ($dialog.ShowDialog() -ne [System.Windows.Forms.DialogResult]::OK) { throw 'No folder was selected. Nothing was changed.' }
        $GameFolder = $dialog.SelectedPath
    }
    $GameFolder = (Resolve-Path -LiteralPath $GameFolder).Path
    $executable = @('skate2.exe', 'bin\skate2.exe', 'skate2\out\build\win-amd64-release\skate2.exe') |
        ForEach-Object { Join-Path $GameFolder $_ } | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
    if (-not $executable) { throw 'skate2.exe was not found in this folder. Nothing was changed.' }
    if (Get-Process -Name skate2 -ErrorAction SilentlyContinue) { throw 'Close Skate 2 first. Nothing was changed.' }
    $binaryFolder = Split-Path -Parent $executable
    $backup = Join-Path $GameFolder 'dx11-test-backup'
    $backupManifest = Join-Path $backup 'backup.json'

    if ($Restore) {
        if (-not (Test-Path -LiteralPath $backupManifest -PathType Leaf)) { throw 'There is no backup in this folder.' }
        $entries = @((Get-Content -LiteralPath $backupManifest -Raw | ConvertFrom-Json).Files)
        foreach ($entry in $entries) {
            if ($entry.Existed -and (Get-FileHash -LiteralPath (Join-Path $backup $entry.Backup) -Algorithm SHA256).Hash -ne $entry.SHA256) { throw "The backup of $($entry.Path) is damaged. Nothing was changed." }
        }
        foreach ($entry in $entries) {
            $target = Join-Path $GameFolder $entry.Path
            if ($entry.Existed) { [IO.File]::Copy((Join-Path $backup $entry.Backup), $target, $true) }
            elseif (Test-Path -LiteralPath $target -PathType Leaf) { [IO.File]::Delete($target) }
        }
        [IO.Directory]::Delete($backup, $true)
        Write-Host 'The original runtime and launchers are restored.'
        exit 0
    }

    # Relative paths in the game folder, and where the new files are.
    $plan = [ordered]@{}
    $binaryPrefix = $binaryFolder.Substring($GameFolder.Length).TrimStart('\')
    foreach ($name in @('rexruntime.dll', 'rexgpu-xenos.dll')) {
        $relative = if ($binaryPrefix) { Join-Path $binaryPrefix $name } else { $name }
        if (-not (Test-Path -LiteralPath (Join-Path $GameFolder $relative) -PathType Leaf)) { throw "$name is missing beside skate2.exe. Nothing was changed." }
        $plan[$relative] = Join-Path $package "runtime\$name"
    }
    $overlay = Join-Path $package 'game-folder'
    foreach ($file in Get-ChildItem -LiteralPath $overlay -Recurse -File) { $plan[$file.FullName.Substring($overlay.Length + 1)] = $file.FullName }

    # The backup is made once: installing again must not replace it with test files.
    if (-not (Test-Path -LiteralPath $backupManifest -PathType Leaf)) {
        [IO.Directory]::CreateDirectory($backup) | Out-Null
        $entries = @(); $index = 0
        foreach ($relative in $plan.Keys) {
            $target = Join-Path $GameFolder $relative
            $existed = Test-Path -LiteralPath $target -PathType Leaf
            $entry = [ordered]@{ Path = $relative; Existed = $existed; Backup = "$index.bak"; SHA256 = $null }
            if ($existed) {
                [IO.File]::Copy($target, (Join-Path $backup $entry.Backup), $true)
                $entry.SHA256 = (Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash
            }
            $entries += $entry; $index++
        }
        [ordered]@{ CreatedUtc = [DateTime]::UtcNow.ToString('o'); Files = $entries } | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $backupManifest -Encoding UTF8
    }
    foreach ($relative in $plan.Keys) {
        $target = Join-Path $GameFolder $relative
        [IO.Directory]::CreateDirectory((Split-Path -Parent $target)) | Out-Null
        [IO.File]::Copy($plan[$relative], $target, $true)
        if ((Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash -ne (Get-FileHash -LiteralPath $plan[$relative] -Algorithm SHA256).Hash) { throw "$relative was not copied correctly. Run Restore Original Runtime.cmd." }
    }
    Write-Host 'Installed. Use the "Launch Skate 2 - DX11" and "- DX12" launchers in the game folder.'
    Write-Host 'The previous files are in dx11-test-backup. Restore Original Runtime.cmd puts them back.'
} catch {
    Write-Host $_.Exception.Message -ForegroundColor Red
    exit 1
}
