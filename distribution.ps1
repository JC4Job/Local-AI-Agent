# Builds dist\Local-AI-Agent-Setup.exe. Add -Zip for the portable ZIP as well.
[CmdletBinding()]
param(
    [switch]$IncludeData,
    [switch]$Zip,
    [string]$MakeNsisPath
)

$ErrorActionPreference = 'Stop'

if ($MakeNsisPath) {
    $MakeNsisPath = (Resolve-Path -LiteralPath $MakeNsisPath).Path
} else {
    $compiler = Get-Command makensis.exe -CommandType Application -ErrorAction SilentlyContinue
    if ($compiler) {
        $MakeNsisPath = $compiler.Source
    } else {
        foreach ($programFiles in @(${env:ProgramFiles(x86)}, $env:ProgramFiles)) {
            if ($programFiles) {
                $candidate = Join-Path $programFiles 'NSIS\makensis.exe'
                if (Test-Path -LiteralPath $candidate -PathType Leaf) {
                    $MakeNsisPath = $candidate
                    break
                }
            }
        }
    }
}

if (-not $MakeNsisPath -or -not (Test-Path -LiteralPath $MakeNsisPath -PathType Leaf)) {
    throw 'Install the NSIS compiler, add makensis.exe to PATH, or point -MakeNsisPath to it.'
}

$installer = @'
Unicode true
Name "Local AI Agent"
OutFile "Local-AI-Agent-Setup.exe"
InstallDir "$LOCALAPPDATA\Programs\Local AI Agent"
!define UninstallKey "Software\Microsoft\Windows\CurrentVersion\Uninstall\LocalAIAgent"
InstallDirRegKey HKCU "${UninstallKey}" "InstallLocation"
RequestExecutionLevel user
SetCompressor /SOLID lzma

Page directory
Page instfiles
UninstPage uninstConfirm
UninstPage instfiles

Section "Local AI Agent"
    SetShellVarContext current
    SetOutPath "$INSTDIR"
    File /r /x config /x data "agent\*"

    SetOverwrite off
    SetOutPath "$INSTDIR\config"
    File /r "agent\config\*"
    SetOutPath "$INSTDIR\data"
    File /r "agent\data\*"
    CreateDirectory "$INSTDIR\data\knowledge"

    SetOverwrite on
    SetOutPath "$INSTDIR"
    CreateShortcut "$SMPROGRAMS\Local AI Agent.lnk" "$INSTDIR\bin\agent_gui.exe"
    WriteUninstaller "$INSTDIR\Uninstall.exe"
    WriteRegStr HKCU "${UninstallKey}" "DisplayName" "Local AI Agent"
    WriteRegStr HKCU "${UninstallKey}" "DisplayIcon" "$INSTDIR\bin\agent_gui.exe"
    WriteRegStr HKCU "${UninstallKey}" "InstallLocation" "$INSTDIR"
    WriteRegStr HKCU "${UninstallKey}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
    WriteRegDWORD HKCU "${UninstallKey}" "NoModify" 1
    WriteRegDWORD HKCU "${UninstallKey}" "NoRepair" 1
SectionEnd

Section "Uninstall"
    SetShellVarContext current
    Delete "$SMPROGRAMS\Local AI Agent.lnk"
    Delete "$INSTDIR\bin\agent_gui.exe"
    Delete "$INSTDIR\bin\agent.exe"
    Delete "$INSTDIR\bin\restore_config.exe"
    Delete "$INSTDIR\scripts\ingest.py"
    Delete "$INSTDIR\scripts\listdata.py"
    Delete "$INSTDIR\scripts\reader.py"
    Delete "$INSTDIR\scripts\websearch.py"
    Delete "$INSTDIR\data\whisper\ggml-small-q5_1.bin"
    Delete "$INSTDIR\data\whisper\ggml-silero-v6.2.0.bin"
    RMDir "$INSTDIR\data\whisper"
    Delete "$INSTDIR\README.txt"
    Delete "$INSTDIR\run.ps1"
    Delete "$INSTDIR\Uninstall.exe"
    RMDir "$INSTDIR\bin"
    RMDir "$INSTDIR\scripts"
    DeleteRegKey HKCU "${UninstallKey}"
SectionEnd
'@

$dist = Join-Path $PSScriptRoot 'dist'
$installerPath = Join-Path $dist 'Local-AI-Agent-Setup.exe'
$scriptPath = Join-Path $dist ("installer-{0}.nsi" -f [guid]::NewGuid())

Push-Location -LiteralPath $PSScriptRoot
try {
    $global:LASTEXITCODE = 0
    & .\package.ps1 -NoData:(-not $IncludeData) -Zip:$Zip
    if ($global:LASTEXITCODE -ne 0) {
        throw "Packaging failed with exit code $global:LASTEXITCODE."
    }

    Set-Content -LiteralPath $scriptPath -Value $installer -Encoding ASCII
    & $MakeNsisPath $scriptPath
    if ($global:LASTEXITCODE -ne 0) {
        throw "MakeNSIS failed with exit code $global:LASTEXITCODE."
    }
    if (-not (Test-Path -LiteralPath $installerPath -PathType Leaf)) {
        throw "MakeNSIS did not create $installerPath."
    }

    Write-Host "Installer created at $installerPath"
} finally {
    if (Test-Path -LiteralPath $scriptPath) {
        Remove-Item -LiteralPath $scriptPath
    }
    Pop-Location
}
