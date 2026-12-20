param([switch]$Synthetic, [switch]$Loopback)

# Interactive proof harness using the Windows desktop speech recognizer.
# The native demo accepts only the two fixed, harmless editor payloads below.
$ErrorActionPreference = 'Stop'
if ($Synthetic -and $Loopback) { throw 'Choose either Synthetic or Loopback.' }
Add-Type -AssemblyName System.Speech
$recognizer = $null
$speaker = $null
$wave = $null
try {
    $recognizer = New-Object System.Speech.Recognition.SpeechRecognitionEngine([System.Globalization.CultureInfo]::GetCultureInfo('en-US'))
    $choices = New-Object System.Speech.Recognition.Choices
    $choices.Add([string[]]@('type hello Icarus', 'type good morning Icarus'))
    $builder = New-Object System.Speech.Recognition.GrammarBuilder
    $builder.Culture = [System.Globalization.CultureInfo]::GetCultureInfo('en-US')
    $builder.Append($choices)
    $recognizer.LoadGrammar((New-Object System.Speech.Recognition.Grammar($builder)))
    if ($Synthetic) {
        $wave = New-Object System.IO.MemoryStream
        $speaker = New-Object System.Speech.Synthesis.SpeechSynthesizer
        $speaker.SetOutputToWaveStream($wave)
        $speaker.Speak('type hello Icarus')
        $speaker.SetOutputToNull()
        $wave.Position = 0
        $recognizer.SetInputToWaveStream($wave)
    } elseif ($Loopback) {
        $recognizer.SetInputToDefaultAudioDevice()
        $speaker = New-Object System.Speech.Synthesis.SpeechSynthesizer
        $speaker.SetOutputToDefaultAudioDevice()
        Write-Host 'Playing a local test phrase and listening on the default microphone.'
        $null = $speaker.SpeakAsync('type hello Icarus')
    } else {
        $recognizer.SetInputToDefaultAudioDevice()
        Write-Host 'Say "type hello Icarus" or "type good morning Icarus" within 20 seconds.'
    }
    $result = $recognizer.Recognize([TimeSpan]::FromSeconds(20))
    if ($null -eq $result -or $result.Confidence -lt 0.55) {
        throw 'No sufficiently confident command was recognized. No input was sent.'
    }
    $command = switch ($result.Text.ToLowerInvariant()) {
        'type hello icarus' { 'hello' }
        'type good morning icarus' { 'morning' }
        default { throw 'Unrecognized command. No input was sent.' }
    }
    Write-Host ('Recognized "{0}" (confidence {1:F2}). Opening controlled editor.' -f $result.Text, $result.Confidence)
    & (Join-Path $PSScriptRoot '..\icarus.exe') --demo-voice $command
    if ($LASTEXITCODE -ne 0) { throw "Native demo failed with exit code $LASTEXITCODE." }
} finally {
    if ($recognizer) { $recognizer.Dispose() }
    if ($speaker) { $speaker.Dispose() }
    if ($wave) { $wave.Dispose() }
}
