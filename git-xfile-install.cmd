@echo off
setlocal EnableExtensions DisableDelayedExpansion
set "XFILE_INSTALL_DIR=%~dp0."
if not exist "%~dp0git-xfile-install.sh" (
    echo Keep git-xfile-install.cmd and git-xfile-install.sh in the same folder. 1>&2
    exit /b 2
)
set "winsys=%SystemRoot%\System32"
if exist "%SystemRoot%\Sysnative\cmd.exe" set "winsys=%SystemRoot%\Sysnative"
if not exist "%winsys%\wsl.exe" goto setup
set "XFILE_WSL=%SystemRoot%\System32\wsl.exe"
rem List installed distros without booting Docker or relying on localized headers.
rem Redirected wsl.exe output can be UTF-16LE on older systems and UTF-8 on newer ones.
"%winsys%\WindowsPowerShell\v1.0\powershell.exe" -NoLogo -NoProfile -Command ^
    "$ErrorActionPreference = 'Stop'; $wsl = $env:XFILE_WSL;" ^
    "$info = New-Object Diagnostics.ProcessStartInfo; $info.FileName = $wsl; $info.Arguments = '--list --verbose';" ^
    "$info.UseShellExecute = $false; $info.RedirectStandardOutput = $true; $info.RedirectStandardInput = $true;" ^
    "$p = [Diagnostics.Process]::Start($info); $p.StandardInput.Close(); $buf = New-Object IO.MemoryStream;" ^
    "$p.StandardOutput.BaseStream.CopyTo($buf); $p.WaitForExit(); $raw = $buf.ToArray();" ^
    "$enc = if ($raw -contains 0) { [Text.Encoding]::Unicode } else { [Text.Encoding]::UTF8 };" ^
    "$rows = $enc.GetString($raw).TrimStart([char]0xFEFF) -split '\r?\n';" ^
    "$ubuntu1 = $false; $distros = foreach ($row in $rows) {" ^
    "  if ($row -match '^\s*\*?\s*Ubuntu\s{2,}\S.*?\s+1\s*$') { $ubuntu1 = $true };" ^
    "  if ($row -match '^\s*(\*)?\s*(\S(?:.*?\S)?)\s{2,}\S.*?\s+2\s*$') {" ^
    "    $default = [bool]$Matches[1]; $name = $Matches[2];" ^
    "    if ($name -match '^(docker-desktop|rancher-desktop|podman-machine)(-|$)') { continue };" ^
    "    $rank = if ($default) { 0 } elseif ($name -eq 'Ubuntu') { 1 } elseif ($name -like 'Ubuntu-*') { 2 } else { 3 };" ^
    "    [pscustomobject]@{Name=$name; Rank=$rank}" ^
    "  }" ^
    "};" ^
    "if (-not $distros) {" ^
    "  if ($ubuntu1) { [Console]::Error.WriteLine('Ubuntu already uses WSL 1. Choose an additional WSL 2 distribution or explicitly convert Ubuntu with wsl --set-version Ubuntu 2, then rerun.'); exit 2 };" ^
    "  $setup = 'wsl --install -d Ubuntu';" ^
    "  if (-not [Environment]::UserInteractive -or [Console]::IsInputRedirected -or [Console]::IsOutputRedirected -or $env:CI) {" ^
    "    [Console]::Error.WriteLine('In Administrator PowerShell run: ' + $setup + '. Open Ubuntu, finish setup, then rerun this installer.'); exit 2" ^
    "  };" ^
    "  $answer = Read-Host 'Set up Ubuntu with WSL 2 now? Windows may request administrator approval [y/N]';" ^
    "  if ($answer -notin 'y','yes') { Write-Host ('To set up later: ' + $setup); exit 2 };" ^
    "  try {" ^
    "    $principal = [Security.Principal.WindowsPrincipal]::new([Security.Principal.WindowsIdentity]::GetCurrent());" ^
    "    if ($principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { & $wsl --install -d Ubuntu --no-launch; $rc = $LASTEXITCODE }" ^
    "    else { $child = Start-Process -FilePath $wsl -ArgumentList '--install','-d','Ubuntu','--no-launch' -Verb RunAs -Wait -PassThru; $rc = $child.ExitCode }" ^
    "  } catch { [Console]::Error.WriteLine($_.Exception.Message); exit 2 };" ^
    "  if ($rc -ne 0 -and $rc -ne 3010) { [Console]::Error.WriteLine('WSL setup failed. Run in Administrator PowerShell: ' + $setup); exit $rc };" ^
    "  Write-Host 'If Windows requests a restart, restart it. Open Ubuntu as your regular Windows user, finish its first-run setup, then run this installer again.';" ^
    "  if ($rc -eq 3010) { exit 3010 }; exit 2" ^
    "};" ^
    "foreach ($d in ($distros | Sort-Object Rank,Name)) {" ^
    "  & $wsl -d $d.Name --exec /bin/sh -c 'exit 0'; if ($LASTEXITCODE -ne 0) { continue };" ^
    "  Write-Host ('Installing Git XFile in WSL 2: ' + $d.Name);" ^
    "  & $wsl -d $d.Name --cd $env:XFILE_INSTALL_DIR --exec /bin/sh ./git-xfile-install.sh; exit $LASTEXITCODE" ^
    "};" ^
    "[Console]::Error.WriteLine('Could not start /bin/sh in a user WSL 2 distribution. Open the distribution and finish its first-run setup, then try again.'); exit 2"
exit /b %ERRORLEVEL%

:setup
echo Windows Subsystem for Linux is required. In Administrator PowerShell run: wsl --install -d Ubuntu 1>&2
echo If asked, restart Windows, open Ubuntu, create your Linux user, then run this installer again. 1>&2
exit /b 2
