param(
    [Parameter(Mandatory = $true)][string]$RepositoryRoot,
    [Parameter(Mandatory = $true)][string]$StubPath
)

$ErrorActionPreference = 'Stop'
$crlf = [string]([char]13) + [char]([char]10)

function Assert-True([bool]$Condition, [string]$Message) {
    if (-not $Condition) {
        throw "ASSERTION FAILED: $Message"
    }
}

function Read-Text([string]$Path) {
    return [System.IO.File]::ReadAllText($Path)
}

$testRoot = Join-Path ([System.IO.Path]::GetTempPath()) ("SRE Launcher Smoke " + [guid]::NewGuid().ToString('N'))
$projectRoot = Join-Path $testRoot "project folder with spaces"
$gameRoot = Join-Path $testRoot "game files with spaces"
$dataRoot = Join-Path $testRoot "LARP data with spaces"
$launcherDir = Join-Path $projectRoot "launcher"
$profileDir = Join-Path $projectRoot "profiles"
$binDir = Join-Path $projectRoot "bin"
$gameExe = Join-Path $gameRoot "game_scarlett_master.exe"
$settingsDir = Join-Path $dataRoot "1234ABCD"
$settingsPath = Join-Path $settingsDir "settings.ini"
$backupPath = $settingsPath + ".sre-backup"
$logPath = Join-Path $testRoot "runtime-call.log"
$inputPath = Join-Path $testRoot "launcher-input.txt"
$outputPath = Join-Path $testRoot "launcher-output.txt"
$launcherPath = Join-Path $launcherDir "SRE-INTEL.cmd"

try {
    New-Item -ItemType Directory -Force -Path $launcherDir, $profileDir, $binDir, $gameRoot, $settingsDir, $dataRoot | Out-Null
    Copy-Item (Join-Path $RepositoryRoot "launcher\SRE-INTEL.cmd") $launcherPath
    Copy-Item (Join-Path $RepositoryRoot "profiles\max-performance.ini") (Join-Path $profileDir "max-performance.ini")
    Copy-Item $StubPath (Join-Path $binDir "larp.exe")
    [System.IO.File]::WriteAllText($gameExe, "test executable placeholder")
    [System.IO.File]::WriteAllText(
        (Join-Path $gameRoot "MicrosoftGame.config"),
        ('<Game>' + $crlf + '  <TitleId>1234ABCD</TitleId>' + $crlf + '</Game>')
    )

    $env:LARP_DATA_DIR = $dataRoot
    $env:LOCALAPPDATA = Join-Path $testRoot "Local App Data"
    New-Item -ItemType Directory -Force -Path $env:LOCALAPPDATA | Out-Null
    $env:SRE_TEST_LOG = $logPath
    $env:SRE_TEST_SETTINGS_PATH = $settingsPath
    $env:SRE_TEST_MUTATE_SETTINGS = "0"
    $env:SRE_TEST_EXIT_CODE = "0"

    function Invoke-Launcher(
        [string]$GameInput,
        [string]$Language,
        [string]$Choice,
        [string]$TitleId = "1234ABCD",
        [int]$ExpectedExitCode = 0,
        [bool]$MutateSettings = $false
    ) {
        $env:SRE_TEST_LOG = $logPath
        if ($MutateSettings) {
            $env:SRE_TEST_MUTATE_SETTINGS = "1"
        } else {
            $env:SRE_TEST_MUTATE_SETTINGS = "0"
        }
        $env:SRE_TEST_EXIT_CODE = [string]$ExpectedExitCode

        $inputText = ($GameInput + $crlf + $Language + $crlf + $Choice + $crlf)
        [System.IO.File]::WriteAllText($inputPath, $inputText, [System.Text.Encoding]::ASCII)
        if (Test-Path $logPath) {
            Remove-Item -Force $logPath
        }

        $startInfo = New-Object System.Diagnostics.ProcessStartInfo
        $startInfo.FileName = $env:ComSpec
        $startInfo.Arguments = '/d /c call "' + $launcherPath + '"'
        $startInfo.EnvironmentVariables["SRE_GAME_INPUT"] = $GameInput
        $startInfo.EnvironmentVariables["SRE_LANG_TAG"] = $Language
        $startInfo.EnvironmentVariables["SRE_MAX_OPT"] = $Choice
        $startInfo.EnvironmentVariables["SRE_TITLE_ID"] = $TitleId
        $startInfo.WorkingDirectory = $projectRoot
        $startInfo.UseShellExecute = $false
        $startInfo.RedirectStandardOutput = $true
        $startInfo.RedirectStandardError = $true
        $process = New-Object System.Diagnostics.Process
        $process.StartInfo = $startInfo
        [void]$process.Start()
        $stdoutTask = $process.StandardOutput.ReadToEndAsync()
        $stderrTask = $process.StandardError.ReadToEndAsync()
        $process.WaitForExit()
        $output = $stdoutTask.Result + $stderrTask.Result
        $exitCode = $process.ExitCode
        [System.IO.File]::WriteAllText($outputPath, $output)
        Assert-True ($exitCode -eq $ExpectedExitCode) "launcher exit code expected $ExpectedExitCode but was $exitCode. Output: $output"
        Assert-True (Test-Path $logPath) "the runtime stub was not invoked. Output: $output"
        return (Read-Text $logPath)
    }

    # Case 1: the maximum profile overrides inherited LARP settings and restores
    # the user's complete original file after a simulated F10 edit.
    $original = "[picture]" + $crlf + "resolution = 1920x1080" + $crlf + "language = en" + $crlf + "; preserve this comment" + $crlf
    [System.IO.File]::WriteAllText($settingsPath, $original, [System.Text.Encoding]::ASCII)

    $env:LARP_RESOLUTION = "3840x2160"
    $env:LARP_NATIVE_OUTPUT = "3840x2160"
    $env:LARP_NATIVE_SIZE = "3840x2160"
    $env:LARP_UPSCALER = "dlss"
    $env:LARP_UPSCALER_SCALE = "1.0"
    $env:LARP_FRAME_RATE = "60"
    $env:LARP_TEXTURE_DETAIL = "0"
    $env:LARP_FRAME_GENERATION = "4"
    $log = Invoke-Launcher -GameInput $gameExe -Language "en" -Choice "S" -MutateSettings $true

    Assert-True ($log.Contains("ENV LARP_RESOLUTION=1280x720")) "maximum mode must force 720p over inherited resolution. Runtime stub report: $log"
    Assert-True ($log.Contains("ENV LARP_NATIVE_OUTPUT=<unset>")) "maximum mode must clear native output override"
    Assert-True ($log.Contains("ENV LARP_NATIVE_SIZE=<unset>")) "maximum mode must clear native size override"
    Assert-True ($log.Contains("ENV LARP_UPSCALER=fsr")) "maximum mode must force FSR selection"
    Assert-True ($log.Contains("ENV LARP_UPSCALER_SCALE=0.333")) "maximum mode must force ultra-performance scale"
    Assert-True ($log.Contains("ENV LARP_FRAME_RATE=30")) "maximum mode must force 30 FPS"
    Assert-True ($log.Contains("ENV LARP_TEXTURE_DETAIL=2")) "maximum mode must force two texture levels down"
    Assert-True ($log.Contains("ENV LARP_FRAME_GENERATION=0")) "maximum mode must disable frame generation"
    Assert-True ($log.Contains("ENV LARP_DSTORAGE_WORKERS=2")) "maximum mode must limit DirectStorage workers"
    Assert-True ($log.Contains("ENV LARP_DSTORAGE_FILE_READS=2")) "maximum mode must limit concurrent DirectStorage reads"
    Assert-True ($log.Contains("ENV LARP_SKIP_INTRO=1")) "maximum mode must skip the intro movie"
    Assert-True ($log.Contains("ENV LARP_SKIP_BINK=1")) "maximum mode must skip one-shot Bink movies"
    Assert-True ($log.Contains("upscaler_mode = ultra performance")) "settings file must contain the maximum profile. Runtime stub report: $log"
    Assert-True ($log.Contains("directional_shadow_quality = low")) "settings file must lower shadow quality. Runtime stub report: $log"
    Assert-True ((Read-Text $settingsPath) -ceq $original) "original settings.ini must be restored byte-for-byte"
    Assert-True (-not (Test-Path $backupPath)) "backup must be removed after successful restore"

    # Case 2: when no user settings file existed, maximum mode must remove its
    # temporary settings file after the runtime exits.
    $secondId = "ABCD1234"
    $secondGame = Join-Path $testRoot "second game folder"
    New-Item -ItemType Directory -Force -Path $secondGame, (Join-Path $dataRoot $secondId) | Out-Null
    [System.IO.File]::WriteAllText(
        (Join-Path $secondGame "MicrosoftGame.config"),
        ("<Game>" + $crlf + "  <TitleId>$secondId</TitleId>" + $crlf + "</Game>")
    )
    $secondExe = Join-Path $secondGame "game_scarlett_master.exe"
    [System.IO.File]::WriteAllText($secondExe, "test executable placeholder")
    $env:SRE_TEST_SETTINGS_PATH = Join-Path (Join-Path $dataRoot $secondId) "settings.ini"
    $log = Invoke-Launcher -GameInput $secondGame -Language "de" -Choice "S" -TitleId $secondId
    Assert-True ($log.Contains("upscaler_mode = ultra performance")) "folder-path launch must apply the maximum profile"
    Assert-True (-not (Test-Path $env:SRE_TEST_SETTINGS_PATH)) "temporary settings.ini must be removed when none existed before"
    Assert-True ($log.Contains("ARG1=--lang")) "launcher must pass the selected language to LARP"
    Assert-True ($log.Contains("ARG2=de")) "selected German language must reach LARP"

    # Case 3: a simulated forced-close backup must be recovered before a normal
    # launch is offered, without leaving the temporary profile in place.
    $env:SRE_TEST_SETTINGS_PATH = $settingsPath
    $recoveryOriginal = "[picture]" + $crlf + "resolution = 1664x936" + $crlf + "; recovered original" + $crlf
    [System.IO.File]::WriteAllText($settingsPath, "TEMP PROFILE MUST BE REPLACED" + $crlf, [System.Text.Encoding]::ASCII)
    [System.IO.File]::WriteAllText($backupPath, $recoveryOriginal, [System.Text.Encoding]::ASCII)
    $log = Invoke-Launcher -GameInput $gameExe -Language "auto" -Choice "N"
    Assert-True ($log.Contains("resolution = 1664x936")) "normal mode must see the recovered original settings"
    Assert-True ((Read-Text $settingsPath) -ceq $recoveryOriginal) "recovery must restore original settings exactly"
    Assert-True (-not (Test-Path $backupPath)) "recovered backup must be removed"

    # Case 4: a runtime error must be returned to the caller while still
    # restoring the original settings file.
    $errorOriginal = "[picture]" + $crlf + "resolution = 1920x1080" + $crlf
    [System.IO.File]::WriteAllText($settingsPath, $errorOriginal, [System.Text.Encoding]::ASCII)
    $log = Invoke-Launcher -GameInput $gameExe -Language "auto" -Choice "S" -ExpectedExitCode 17
    Assert-True ((Read-Text $settingsPath) -ceq $errorOriginal) "settings must be restored when LARP returns a non-zero exit code"
    Assert-True (-not (Test-Path $backupPath)) "backup must be removed after restoring from a failed launch"

    Write-Output "SRE-INTEL launcher smoke tests passed (4 scenarios)."
}
finally {
    Remove-Item Env:LARP_RESOLUTION -ErrorAction SilentlyContinue
    Remove-Item Env:LARP_NATIVE_OUTPUT -ErrorAction SilentlyContinue
    Remove-Item Env:LARP_NATIVE_SIZE -ErrorAction SilentlyContinue
    Remove-Item Env:LARP_UPSCALER -ErrorAction SilentlyContinue
    Remove-Item Env:LARP_UPSCALER_SCALE -ErrorAction SilentlyContinue
    Remove-Item Env:LARP_FRAME_RATE -ErrorAction SilentlyContinue
    Remove-Item Env:LARP_TEXTURE_DETAIL -ErrorAction SilentlyContinue
    Remove-Item Env:LARP_FRAME_GENERATION -ErrorAction SilentlyContinue
    Remove-Item Env:LARP_DATA_DIR -ErrorAction SilentlyContinue
    Remove-Item Env:LARP_CACHE_DIR -ErrorAction SilentlyContinue
    Remove-Item Env:SRE_TEST_LOG -ErrorAction SilentlyContinue
    Remove-Item Env:SRE_TEST_SETTINGS_PATH -ErrorAction SilentlyContinue
    Remove-Item Env:SRE_TEST_MUTATE_SETTINGS -ErrorAction SilentlyContinue
    Remove-Item Env:SRE_TEST_EXIT_CODE -ErrorAction SilentlyContinue
    Remove-Item Env:LOCALAPPDATA -ErrorAction SilentlyContinue
    if (Test-Path $testRoot) {
        Remove-Item -LiteralPath $testRoot -Recurse -Force
    }
}