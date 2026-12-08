param(
    [Parameter(ValueFromRemainingArguments = $true)]
    [string[]]$ArgsList
)
$ErrorActionPreference = "Stop"
$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
if (Get-Command python3 -ErrorAction SilentlyContinue) {
    & python3 "$ScriptDir\apply_patch.py" @ArgsList
} else {
    & python "$ScriptDir\apply_patch.py" @ArgsList
}
exit $LASTEXITCODE
