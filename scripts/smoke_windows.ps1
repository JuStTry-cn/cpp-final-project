param([Parameter(Mandatory)][string]$VersionText)
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
$env:PATH = "$env:SystemRoot\System32;$env:SystemRoot"
$root = [IO.Path]::GetFullPath($PSScriptRoot)
if ((Split-Path $root -Parent) -ne [IO.Path]::GetTempPath().TrimEnd('\') -or
    (Split-Path $root -Leaf) -notmatch '^AgentTrace-Smoke-[a-zA-Z0-9]{8}$') { throw 'Not a test sandbox' }
$env:AGENTTRACE_FIXTURES = Join-Path $root 'fixtures'
if (!(Test-Path -LiteralPath $env:AGENTTRACE_FIXTURES -PathType Container)) { throw 'Missing synthetic fixtures' }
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
function Check-RealGui([string]$Dir, [string]$Name, [string]$Extra = '', [string]$Theme = 'dark') {
    $guiState = Join-Path $root ('gui-state-' + $Name)
    Check-Absent $guiState
    $bmp = Join-Path $root ('gui-' + $Name + '.bmp')
    Check-Absent $bmp
    Run-Checked (Join-Path $Dir 'AgentTrace.exe') ('--smoke --state-dir "' + $guiState + '" --theme ' + $Theme + ' --dump-bmp "' + $bmp + '" ' + $Extra)
    $receipt = Get-Content -Raw -LiteralPath (Join-Path $guiState 'smoke.json') | ConvertFrom-Json
    if ($receipt.backend -ne 'real' -or $receipt.vertices -le 0 -or !$receipt.all_ui_glyphs -or !$receipt.back_buffer_pixels) {
        throw "Real GUI rendering receipt failed: $Name"
    }
    if ($receipt.gb2312_hanzi -ne 6763 -or $receipt.font_ms -le 0 -or $receipt.font_ms -gt 5000 -or
        $receipt.atlas_width -le 0 -or $receipt.atlas_height -le 0 -or $receipt.atlas_width -gt 8192 -or $receipt.atlas_height -gt 8192) {
        throw "Font coverage, atlas dimensions or startup time failed: $Name"
    }
    Write-Output "PASS $Name GB2312 + navigation glyphs: $($receipt.atlas_width)x$($receipt.atlas_height), font build $($receipt.font_ms) ms"
    if ($Extra -eq '--warp' -and !$receipt.warp) { throw 'Forced WARP was not used' }
    if ($receipt.theme -ne $Theme -or $receipt.font_stack -ne 4 -or $receipt.theme_colors -lt 55) { throw 'Theme/font stack receipt failed' }
    $bitmap = [IO.File]::ReadAllBytes($bmp)
    if ($bitmap.Length -lt 54 -or $bitmap[0] -ne 66 -or $bitmap[1] -ne 77 -or
        [BitConverter]::ToInt32($bitmap,18) -ne $receipt.width -or [BitConverter]::ToInt32($bitmap,22) -ne $receipt.height -or
        [BitConverter]::ToUInt16($bitmap,28) -ne 32 -or [BitConverter]::ToUInt32($bitmap,2) -ne $bitmap.Length) { throw 'Invalid DX11 BMP' }
    if ($Theme -eq 'light') {
        Run-Checked (Join-Path $Dir 'AgentTrace.exe') ('--smoke --state-dir "' + $guiState + '" ' + $Extra)
        $restored = Get-Content -Raw -LiteralPath (Join-Path $guiState 'smoke.json') | ConvertFrom-Json
        if ($restored.theme -ne 'light') { throw 'Initial theme was not restored from settings' }
    }
    Write-Output ('PASS real GUI ' + $Name + ': theme=' + $Theme + ', vertices=' + $receipt.vertices + ', four fonts/glyphs/pixels/BMP=True, WARP=' + $receipt.warp)
}
function Check-RulesCli([string]$Dir) {
    $area = Join-Path $root 'rules-cli'
    $project = Join-Path $area 'project'
    [IO.Directory]::CreateDirectory($project) | Out-Null
    $rulesState = Join-Path $area 'private-state'
    $agentFile = Join-Path $project 'AGENTS.md'
    $untouched = Join-Path $project 'CLAUDE.md'
    [IO.File]::WriteAllText($agentFile, 'manual A')
    [IO.File]::WriteAllText($untouched, 'manual B')
    $cli = Join-Path $Dir 'agenttrace_cli.exe'
    $discovered = & $cli rules discover --root $project --state-dir $rulesState
    if ($LASTEXITCODE -ne 0 -or !($discovered -match 'AGENTS.md')) { throw 'rules discover failed' }
    $preview = & $cli rules plan --root $project --target $agentFile --text 'Use C++17. Synthetic smoke rule.' --state-dir $rulesState
    if ($LASTEXITCODE -ne 0) { throw 'rules plan failed' }
    $token = (($preview | Where-Object { $_ -match '^plan_token=' }) -replace '^plan_token=', '')
    if ($token -notmatch '^[0-9a-f]{64}$') { throw 'Invalid cached plan token' }
    $applied = & $cli rules apply --plan-token $token --confirm --state-dir $rulesState
    if ($LASTEXITCODE -ne 0) { throw 'rules apply failed' }
    $batch = (($applied | Where-Object { $_ -match '^batch_id=' }) -replace '^batch_id=', '')
    if ([IO.File]::ReadAllText($untouched) -ne 'manual B') { throw 'Unselected rule changed' }
    $reverse = & $cli rules restore --batch $batch --state-dir $rulesState
    if ($LASTEXITCODE -ne 0) { throw 'rules restore preview failed' }
    $reverseToken = (($reverse | Where-Object { $_ -match '^plan_token=' }) -replace '^plan_token=', '')
    & $cli rules restore --batch $batch --plan-token $reverseToken --confirm --state-dir $rulesState
    if ($LASTEXITCODE -ne 0 -or [IO.File]::ReadAllText($agentFile) -ne 'manual A') { throw 'rules restore confirmation failed' }
    & $cli rules recover --state-dir $rulesState
    if ($LASTEXITCODE -ne 0) { throw 'rules recover failed' }
    Write-Output 'PASS rules CLI discover/plan/cached-token apply/reverse-preview restore/recover'
}
Write-Output "PATH=$env:PATH"
Check-Cli $root '--version' "AgentTrace $VersionText"
Check-Cli $root '--help' 'Usage:'
Check-Cli $root 'self-check' 'PASS SHA-256'
$suites = @('sha256','unicode','paths','sqlite','core_adapters','core_search','core_evidence','core_stream','core_export','core_persistence','rules','editor')
foreach ($suite in $suites) {
    & (Join-Path $root 'agenttrace_tests.exe') $suite
    if ($LASTEXITCODE -ne 0) { throw "Test suite $suite exited $LASTEXITCODE" }
}
Write-Output "PASS all $($suites.Count) Windows test suites"
Check-RulesCli $root
Run-Checked (Join-Path $root 'AgentTrace.exe') '--smoke'
Check-RealGui $root 'hardware'
Check-RealGui $root 'warp' '--warp'
Check-RealGui $root 'studio-hardware' '' 'light'
Check-RealGui $root 'studio-warp' '--warp' 'light'
# Export only our hidden DX11 buffer, never a screenshot of the Windows desktop.
Add-Type -AssemblyName System.Drawing
foreach ($name in @('Obsidian-Dark','Studio-Light','Compact-1280','Diagnostic-Details','Workspace-Dark','Workspace-Light')) {
    $theme = if ($name -like '*-Light') { 'light' } else { 'dark' }
    $extra = if ($name -like 'Workspace-*') { '--smoke-compact --smoke-diagnostics' } elseif ($name -eq 'Compact-1280') { '--smoke-compact' } elseif ($name -eq 'Diagnostic-Details') { '--smoke-diagnostics' } else { '' }
    $bmp = Join-Path $root ($name + '.bmp')
    $png = Join-Path $root ($name + '.png')
    Check-Absent $bmp
    Check-Absent $png
    Run-Checked (Join-Path $root 'AgentTrace.exe') ('--smoke --demo --theme ' + $theme + ' --dump-bmp "' + $bmp + '" ' + $extra)
    $image = [Drawing.Image]::FromFile($bmp)
    try {
        if (($name -eq 'Compact-1280' -or $name -like 'Workspace-*') -and ($image.Width -ne 1280 -or $image.Height -ne 800)) { throw 'Compact client width mismatch' }
        $image.Save($png, [Drawing.Imaging.ImageFormat]::Png)
        Write-Output "PASS synthetic UI: $($image.Width) x $($image.Height) $png"
    } finally { $image.Dispose() }
}
Write-Output 'PASS diagnostic modal: aligned header/footer, long-path wrapping, X / Close / Escape'
Run-Checked (Join-Path $root 'AgentTrace.exe') '--smoke --smoke-diagnostics' 2
Run-Checked (Join-Path $root 'AgentTrace.exe') '--smoke --theme invalid' 2
Run-Checked (Join-Path $root 'AgentTrace.exe') '--dump-bmp invalid.bmp' 2
foreach ($path in $links + @($reg, $target)) { Check-Absent $path }
$uninstall = Join-Path $target 'Uninstall.exe'
$sentinel = Join-Path $target '用户文件.txt'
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
    Check-RealGui $target 'installed'
    Run-Checked (Join-Path $target 'AgentTrace.exe') '--smoke --demo'
    Check-Cli $target '--version' "AgentTrace $VersionText"
    Check-Cli $target 'self-check' 'PASS SHA-256'
    [IO.File]::WriteAllText($sentinel, 'keep me')
} finally {
    if ((Test-Path -LiteralPath $uninstall) -and (Test-Path -LiteralPath $reg) -and
        (Get-ItemProperty -LiteralPath $reg).InstallLocation -eq $target) {
        Run-Checked $uninstall '/S'
        for ($i=0; $i -lt 100 -and ((Test-Path -LiteralPath $reg) -or (Test-Path -LiteralPath $uninstall)); $i++) {
            Start-Sleep -Milliseconds 100
        }
    }
}
foreach ($path in $links + @($reg)) { Check-Absent $path }
foreach ($name in $files) { Check-Absent (Join-Path $target $name) }
if ([IO.File]::ReadAllText($sentinel) -ne 'keep me') { throw 'User data not preserved' }
Remove-Item -LiteralPath $sentinel
if ((Get-ChildItem -LiteralPath $target -Force | Measure-Object).Count -ne 0) { throw 'Unexpected files in install dir' }
[IO.Directory]::Delete($target, $false)
Write-Output 'PASS uninstall: files, registry and shortcuts removed; user sentinel preserved'
