#!/usr/bin/env bash
# Keeps Windows awake while a long command runs in WSL, then lets it sleep normally again.
#   research/keep_awake.sh Rscript research/flow/download.R --november
# A small Windows PowerShell process asks Windows not to sleep (SetThreadExecutionState, the call video players use)
# for as long as the command runs. It keeps the computer awake, not the screen, changes no setting, and needs no admin
# rights. Closing the lid or choosing Sleep still sleeps. The request ends when the command does, however it ends:
# PowerShell waits on a pipe from this script and exits when the pipe closes. Outside WSL it just runs the command.
if [ $# -eq 0 ]; then echo "usage: research/keep_awake.sh command [arguments]" >&2; exit 2; fi

ps=$(command -v powershell.exe)
[ -z "$ps" ] && [ -x /mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe ] && ps=/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe
if [ -z "$ps" ]; then
  echo "keep_awake: not on Windows (no powershell.exe), so running without it" >&2
  exec "$@"
fi

# ES_CONTINUOUS | ES_SYSTEM_REQUIRED = 0x80000001: keep the system awake until this thread says otherwise or ends.
script=$(cat <<'PS'
$ErrorActionPreference = 'Stop'; $ProgressPreference = 'SilentlyContinue'
$t = Add-Type -Name Awake -Namespace KeepAwake -PassThru -MemberDefinition '[DllImport("kernel32.dll")] public static extern uint SetThreadExecutionState(uint f);'
if ($t::SetThreadExecutionState([uint32]2147483649) -eq 0) { [Console]::Error.WriteLine("keep_awake: Windows refused the request"); exit 1 }
[Console]::Error.WriteLine("keep_awake: Windows will stay awake until the command ends")
$null = [Console]::In.ReadToEnd()
PS
)
encoded=$(printf '%s' "$script" | iconv -f UTF-8 -t UTF-16LE | base64 -w0)

# The pipe to PowerShell's input is held only by this script, so it closes when the script ends, even if killed.
coproc AWAKE { "$ps" -NoProfile -NonInteractive -OutputFormat Text -EncodedCommand "$encoded" >/dev/null; }
"$@"
status=$?
fd=${AWAKE[1]}; exec {fd}>&-
wait "$AWAKE_PID" 2>/dev/null
exit $status
