# Writes the lip sync test sounds in Examples/Assets/Sounds/Voice (deterministic):
#   murmur.wav  a made-up voice: silence, a bright open vowel, a short gap, a dark rounded vowel, a hiss, a mid vowel,
#               silence (lip sync analyses it: X, D/C, A, E, B, C, X)
#   hello.wav   the same kind of sound, with hello.lipsync.json beside it (cues in Rhubarb Lip Sync's JSON, written by hand)
param([string]$Out = "$PSScriptRoot/../Examples/Assets/Sounds/Voice")
$ErrorActionPreference = "Stop"
New-Item -ItemType Directory -Force $Out | Out-Null
$rate = 22050

Add-Type -Language CSharp @"
using System;
using System.Collections.Generic;
public static class VoiceSynth {
    // A vowel: harmonics of f0 shaped by two formants (Hz), with a soft attack and release
    public static void Vowel(List<float> s, int rate, double seconds, double f0, double f1, double f2, double level) {
        int n = (int)(seconds * rate);
        for (int i = 0; i < n; i++) {
            double t = (double)i / rate, v = 0.0;
            for (int k = 1; k * f0 < 4000.0; k++) {
                double f = k * f0;
                double a = Math.Exp(-Math.Pow((f - f1) / 120.0, 2)) + 0.6 * Math.Exp(-Math.Pow((f - f2) / 160.0, 2)) + 0.02 / k;
                v += a * Math.Sin(2 * Math.PI * f * t + k * 0.7);
            }
            double env = Math.Min(1.0, Math.Min(t / 0.03, (seconds - t) / 0.03));
            s.Add((float)(v * 0.25 * level * env));
        }
    }
    // A hiss (S, SH): noise, mostly high
    public static void Hiss(List<float> s, int rate, double seconds, double level, int seed) {
        var rng = new Random(seed);
        int n = (int)(seconds * rate);
        double prev = 0.0;
        for (int i = 0; i < n; i++) {
            double t = (double)i / rate;
            double w = rng.NextDouble() * 2 - 1, hp = w - prev; prev = w;
            double env = Math.Min(1.0, Math.Min(t / 0.02, (seconds - t) / 0.02));
            s.Add((float)(hp * 0.25 * level * env));
        }
    }
    public static void Silence(List<float> s, int rate, double seconds) { int n = (int)(seconds * rate); for (int i = 0; i < n; i++) s.Add(0f); }
    public static byte[] Wav(List<float> s, int rate) {
        var ms = new System.IO.MemoryStream();
        var w = new System.IO.BinaryWriter(ms);
        w.Write(new char[] { 'R', 'I', 'F', 'F' }); w.Write(36 + s.Count * 2); w.Write(new char[] { 'W', 'A', 'V', 'E' });
        w.Write(new char[] { 'f', 'm', 't', ' ' }); w.Write(16); w.Write((short)1); w.Write((short)1); w.Write(rate); w.Write(rate * 2); w.Write((short)2); w.Write((short)16);
        w.Write(new char[] { 'd', 'a', 't', 'a' }); w.Write(s.Count * 2);
        foreach (float x in s) w.Write((short)Math.Max(-32767, Math.Min(32767, (int)Math.Round(x * 32767))));
        w.Flush();
        return ms.ToArray();
    }
}
"@

$s = New-Object 'System.Collections.Generic.List[float]'
[VoiceSynth]::Silence($s, $rate, 0.3)
[VoiceSynth]::Vowel($s, $rate, 0.3, 140, 850, 1250, 1.0)      # "aa": bright and loud
[VoiceSynth]::Silence($s, $rate, 0.07)                         # the lips meet
[VoiceSynth]::Vowel($s, $rate, 0.3, 110, 220, 330, 0.9)        # "oo": dark
[VoiceSynth]::Silence($s, $rate, 0.04)
[VoiceSynth]::Hiss($s, $rate, 0.15, 0.5, 7)                     # "ss"
[VoiceSynth]::Vowel($s, $rate, 0.25, 130, 600, 1700, 0.55)     # "eh": in between
[VoiceSynth]::Silence($s, $rate, 0.35)
[System.IO.File]::WriteAllBytes((Join-Path $Out "murmur.wav"), [VoiceSynth]::Wav($s, $rate))
$murmur = $s.Count / $rate

$h = New-Object 'System.Collections.Generic.List[float]'
[VoiceSynth]::Silence($h, $rate, 0.15)
[VoiceSynth]::Hiss($h, $rate, 0.08, 0.3, 3)                     # "h"
[VoiceSynth]::Vowel($h, $rate, 0.2, 150, 600, 1800, 0.8)       # "e"
[VoiceSynth]::Vowel($h, $rate, 0.12, 150, 400, 2400, 0.5)      # "l"
[VoiceSynth]::Vowel($h, $rate, 0.3, 140, 450, 800, 0.9)        # "o"
[VoiceSynth]::Silence($h, $rate, 0.2)
[System.IO.File]::WriteAllBytes((Join-Path $Out "hello.wav"), [VoiceSynth]::Wav($h, $rate))
$cues = @'
{
  "metadata": { "soundFile": "hello.wav", "duration": 1.05 },
  "mouthCues": [
    { "start": 0.00, "end": 0.15, "value": "X" },
    { "start": 0.15, "end": 0.23, "value": "B" },
    { "start": 0.23, "end": 0.43, "value": "C" },
    { "start": 0.43, "end": 0.55, "value": "H" },
    { "start": 0.55, "end": 0.70, "value": "E" },
    { "start": 0.70, "end": 0.85, "value": "F" },
    { "start": 0.85, "end": 1.05, "value": "X" }
  ]
}
'@
[System.IO.File]::WriteAllText((Join-Path $Out "hello.lipsync.json"), $cues, (New-Object System.Text.UTF8Encoding($false)))
Write-Host ("Wrote murmur.wav ({0:N2} s), hello.wav + hello.lipsync.json" -f $murmur)
