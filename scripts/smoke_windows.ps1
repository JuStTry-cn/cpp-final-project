param([Parameter(Mandatory)][string]$VersionText)
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
$env:PATH = "$env:SystemRoot\System32;$env:SystemRoot"
$root = [IO.Path]::GetFullPath($PSScriptRoot)
if ((Split-Path $root -Parent) -ne [IO.Path]::GetTempPath().TrimEnd('\') -or
    (Split-Path $root -Leaf) -notmatch '^AgentTrace-Smoke-[a-zA-Z0-9]{8}$') { throw 'Not a test sandbox' }
$target = Join-Path $root '安装 测试 AgentTrace'
$reg = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\AgentTrace'
$links = @((Join-Path ([Environment]::GetFolderPath('DesktopDirectory')) 'AgentTrace.lnk'),
           (Join-Path ([Environment]::GetFolderPath('Programs')) 'AgentTrace.lnk'))
$setup = Join-Path $root "AgentTrace-$VersionText-win64-Setup.exe"
$files = @('AgentTrace.exe', 'agenttrace_cli.exe', 'Uninstall.exe', 'THIRD_PARTY_NOTICES.txt')
function Run-Checked([string]$Exe, [string]$Arguments, [int]$Expected = 0) {
    $p = Start-Process -FilePath $Exe -ArgumentList $Arguments -WindowStyle Hidden -PassThru
    if (!$p.WaitForExit(45000)) { throw "Timeout: $Exe $Arguments" }
    if ($p.ExitCode -ne $Expected) { throw "Exit $($p.ExitCode): $Exe $Arguments" }
    Write-Output "PASS $(Split-Path $Exe -Leaf) $Arguments (exit $Expected)"
}
function Check-Cli([string]$Dir, [string]$Argument, [string]$Needle) {
    $text = & (Join-Path $Dir 'agenttrace_cli.exe') $Argument
    if ($LASTEXITCODE -ne 0 -or !($text -like "*$Needle*")) { throw "CLI failed: $Argument $text" }
    Write-Output "PASS CLI $Argument (exit 0): $text"
}
function Check-Absent([string]$Path) {
    if (Test-Path -LiteralPath $Path) { throw "Refusing to touch existing item: $Path" }
}
Write-Output "PATH=$env:PATH"
Check-Cli $root '--version' "AgentTrace $VersionText"
Check-Cli $root '--help' 'Usage:'
Check-Cli $root 'self-check' 'PASS SHA-256'
& (Join-Path $root 'agenttrace_tests.exe')
if ($LASTEXITCODE -ne 0) { throw "Test exit $LASTEXITCODE" }
Run-Checked (Join-Path $root 'AgentTrace.exe') '--smoke'
Run-Checked (Join-Path $root 'AgentTrace.exe') '--smoke --warp'
foreach ($path in $links + @($reg, $target)) { Check-Absent $path }
$uninstall = Join-Path $target 'Uninstall.exe'
try {
    Run-Checked $setup "/S /D=$target"
    if ((Get-ItemProperty -LiteralPath $reg).InstallLocation -ne $target) { throw 'Wrong install location' }
    foreach ($name in $files) {
        if (!(Test-Path -LiteralPath (Join-Path $target $name) -PathType Leaf)) { throw "Missing $name" }
    }
    $shell = New-Object -ComObject WScript.Shell
    foreach ($link in $links) {
        if ($shell.CreateShortcut($link).TargetPath -ne (Join-Path $target 'AgentTrace.exe')) { throw "Incorrect shortcut: $link" }
    }
    Write-Output 'PASS HKCU, all installed files, Start menu and Desktop shortcut targets'
    foreach ($name in @('AgentTrace.exe', 'agenttrace_cli.exe')) {
        if ((Get-FileHash -LiteralPath (Join-Path $target $name)).Hash -ne (Get-FileHash -LiteralPath (Join-Path $root $name)).Hash) { throw "$name mismatch" }
    }
    Run-Checked (Join-Path $target 'AgentTrace.exe') '--smoke'
    Check-Cli $target '--version' "AgentTrace $VersionText"
    Check-Cli $target 'self-check' 'PASS SHA-256'
    $sentinel = Join-Path $target '用户文件.txt'
    [IO.File]::WriteAllText($sentinel, 'keep me')
} finally {
    if ((Test-Path -LiteralPath $uninstall) -and (Test-Path -LiteralPath $reg) -and
        (Get-ItemProperty -LiteralPath $reg).InstallLocation -eq $target) {
        Run-Checked $uninstall '/S'
        # NSIS may relaunch the uninstaller from TEMP.
        for ($i=0; $i -lt 100 -and ((Test-Path -LiteralPath $reg) -or (Test-Path -LiteralPath $uninstall)); $i++) { Start-Sleep -Milliseconds 100 }
    }
}
foreach ($path in $links + @($reg)) { Check-Absent $path }
foreach ($name in $files) { Check-Absent (Join-Path $target $name) }
if ([IO.File]::ReadAllText($sentinel) -ne 'keep me') { throw 'User data not preserved' }
Remove-Item -LiteralPath $sentinel
if ((Get-ChildItem -LiteralPath $target -Force | Measure-Object).Count -ne 0) { throw 'Unexpected files in install dir' }
[IO.Directory]::Delete($target, $false)
Write-Output 'PASS uninstall: files, registry and shortcuts removed; user sentinel preserved'
