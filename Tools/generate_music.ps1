# Synthesizes the example music and vehicle loops (16-bit mono WAV), deterministic (fixed seeds):
#   Examples/Assets/Music/explore_{pad,bass,drums,arp}.wav  96 bpm, 4 bars (10 s), A minor: Am F C G
#   Examples/Assets/Music/danger_{drums,bass,stabs}.wav     96 bpm, 4 bars (10 s), D minor: Dm Bb Gm A
#   Examples/Assets/Music/stinger.wav                       a short rising chord hit
#   Examples/Assets/Sounds/engine_loop.wav, tyre_skid.wav   1 s seamless loops for vehicles
# Stems loop seamlessly: every tail that runs past the end is wrapped round to the start.
#   powershell -ExecutionPolicy Bypass -File Tools/generate_music.ps1
$ErrorActionPreference = 'Stop'
$root = Join-Path $PSScriptRoot '..\Examples\Assets'
Add-Type -TypeDefinition @'
using System;
using System.IO;
public static class MusicGen {
    const double TwoPi = 2.0 * Math.PI;
    public static double Midi(int n) { return 440.0 * Math.Pow(2.0, (n - 69) / 12.0); }

    public static void Save(double[] s, int rate, string path, double peak) {
        double max = 1e-9;
        foreach (double v in s) max = Math.Max(max, Math.Abs(v));
        double k = peak / max;
        using (var w = new BinaryWriter(File.Create(path))) {
            int bytes = s.Length * 2;
            w.Write(new char[] { 'R', 'I', 'F', 'F' }); w.Write(36 + bytes);
            w.Write(new char[] { 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ' }); w.Write(16);
            w.Write((short)1); w.Write((short)1); w.Write(rate); w.Write(rate * 2); w.Write((short)2); w.Write((short)16);
            w.Write(new char[] { 'd', 'a', 't', 'a' }); w.Write(bytes);
            foreach (double v in s) w.Write((short)Math.Round(Math.Max(-1.0, Math.Min(1.0, v * k)) * 32767));
        }
    }

    // A note added with wrap-round: harmonics h (amplitude 1/h^tilt), attack / decay / release envelope
    public static void Note(double[] s, int rate, double start, double len, double f, double gain,
                            int harmonics, double tilt, double attack, double decay, double release, double detune) {
        int n = s.Length, i0 = (int)(start * rate), total = (int)((len + release) * rate);
        for (int v = 0; v < (detune > 0 ? 2 : 1); v++) {
            double fv = f * (v == 0 ? 1.0 : 1.0 + detune);
            for (int i = 0; i < total; i++) {
                double t = (double)i / rate;
                double env = Math.Min(1.0, t / Math.Max(attack, 1e-4)) * Math.Exp(-t * decay);
                if (t > len) env *= Math.Max(0.0, 1.0 - (t - len) / Math.Max(release, 1e-4));
                double x = 0.0;
                for (int h = 1; h <= harmonics; h++) {
                    if (fv * h > rate * 0.45) break;
                    x += Math.Sin(TwoPi * fv * h * t + h * 0.7 + v) / Math.Pow(h, tilt);
                }
                s[(i0 + i) % n] += gain * env * x;
            }
        }
    }

    public static void Noise(double[] s, int rate, double start, double len, double gain, double decay, double cutoff, Random r) {
        int n = s.Length, i0 = (int)(start * rate), total = (int)(len * rate);
        double a = Math.Exp(-TwoPi * cutoff / rate), lp = 0.0, prev = 0.0;
        for (int i = 0; i < total; i++) {
            double t = (double)i / rate, x = r.NextDouble() * 2.0 - 1.0;
            lp = (1 - a) * x + a * lp;               // low-passed
            double y = cutoff > 5000 ? x - prev : lp; // > 5 kHz asks for a bright (high-passed) hiss
            prev = x;
            s[(i0 + i) % n] += gain * Math.Exp(-t * decay) * y;
        }
    }

    public static void Kick(double[] s, int rate, double start, double gain) {
        int n = s.Length, i0 = (int)(start * rate), total = (int)(0.35 * rate);
        double ph = 0;
        for (int i = 0; i < total; i++) {
            double t = (double)i / rate, f = 45 + 110 * Math.Exp(-t * 30);
            ph += TwoPi * f / rate;
            s[(i0 + i) % n] += gain * Math.Exp(-t * 9) * Math.Sin(ph);
        }
    }

    static double[] Buffer(int rate, double seconds) { return new double[(int)Math.Round(seconds * rate)]; }

    // ---- explore: 96 bpm, 4 bars, Am F C G
    public static void Explore(string dir, int rate) {
        double beat = 60.0 / 96.0, bar = beat * 4, L = bar * 4;
        int[][] chords = { new[] { 57, 60, 64 }, new[] { 53, 57, 60 }, new[] { 48, 52, 55 }, new[] { 55, 59, 62 } };
        int[] roots = { 45, 41, 48, 43 };
        var r = new Random(11);
        var pad = Buffer(rate, L);
        for (int b = 0; b < 4; b++) foreach (int m in chords[b]) Note(pad, rate, b * bar, bar, Midi(m), 0.3, 8, 1.3, 0.35, 0.15, 0.6, 0.004);
        Save(pad, rate, Path.Combine(dir, "explore_pad.wav"), 0.55);
        var bass = Buffer(rate, L);
        for (int b = 0; b < 4; b++) for (int e = 0; e < 8; e++) {
            if (e == 3 || e == 7) continue;           // a little rhythm
            Note(bass, rate, b * bar + e * beat / 2, beat / 2 * 0.8, Midi(roots[b] - (e == 6 ? -7 : 0)), 0.8, 6, 1.6, 0.005, 5, 0.05, 0);
        }
        Save(bass, rate, Path.Combine(dir, "explore_bass.wav"), 0.6);
        var drums = Buffer(rate, L);
        for (int k = 0; k < 16; k++) {
            double t = k * beat;
            if (k % 2 == 0) Kick(drums, rate, t, 1.0);
            else { Noise(drums, rate, t, 0.25, 0.5, 18, 2500, r); Note(drums, rate, t, 0.08, 190, 0.35, 2, 1, 0.002, 25, 0.02, 0); }
            for (int h = 0; h < 2; h++) Noise(drums, rate, t + h * beat / 2, 0.06, 0.18, 60, 9000, r);
        }
        Save(drums, rate, Path.Combine(dir, "explore_drums.wav"), 0.6);
        var arp = Buffer(rate, L);
        for (int b = 0; b < 4; b++) for (int q = 0; q < 16; q++) {
            int m = chords[b][q % 3] + 12 + (q % 6 == 5 ? 12 : 0);
            Note(arp, rate, b * bar + q * beat / 4, beat / 4 * 0.7, Midi(m), 0.25, 3, 2.0, 0.003, 7, 0.04, 0);
        }
        Save(arp, rate, Path.Combine(dir, "explore_arp.wav"), 0.45);
    }

    // ---- danger: 96 bpm, 4 bars, Dm Bb Gm A
    public static void Danger(string dir, int rate) {
        double beat = 60.0 / 96.0, bar = beat * 4, L = bar * 4;
        int[] roots = { 38, 34, 43, 45 };
        int[][] chords = { new[] { 62, 65, 69 }, new[] { 58, 62, 65 }, new[] { 55, 58, 62 }, new[] { 57, 61, 64 } };
        var r = new Random(23);
        var drums = Buffer(rate, L);
        for (int k = 0; k < 64; k++) {
            double t = k * beat / 4;
            if (k % 8 == 0 || k % 8 == 3 || k % 8 == 6) Kick(drums, rate, t, 1.0);
            if (k % 8 == 4) { Noise(drums, rate, t, 0.3, 0.7, 14, 3000, r); Note(drums, rate, t, 0.1, 170, 0.4, 2, 1, 0.002, 20, 0.02, 0); }
            Noise(drums, rate, t, 0.04, k % 2 == 0 ? 0.22 : 0.12, 80, 9000, r);
            if (k % 16 == 14) Note(drums, rate, t, 0.25, 110, 0.5, 2, 1.5, 0.002, 12, 0.05, 0);
        }
        Save(drums, rate, Path.Combine(dir, "danger_drums.wav"), 0.6);
        var bass = Buffer(rate, L);
        for (int b = 0; b < 4; b++) for (int s16 = 0; s16 < 16; s16++)
            Note(bass, rate, b * bar + s16 * beat / 4, beat / 4 * 0.75, Midi(roots[b] + (s16 % 4 == 2 ? 12 : 0)), 0.7, 8, 1.2, 0.003, 9, 0.03, 0);
        Save(bass, rate, Path.Combine(dir, "danger_bass.wav"), 0.6);
        var stabs = Buffer(rate, L);
        for (int b = 0; b < 4; b++) foreach (double at in new[] { 0.0, 1.5, 3.0 })
            foreach (int m in chords[b]) Note(stabs, rate, b * bar + at * beat, beat * 0.4, Midi(m), 0.3, 10, 1.0, 0.004, 3, 0.15, 0.006);
        Save(stabs, rate, Path.Combine(dir, "danger_stabs.wav"), 0.5);
    }

    public static void Stinger(string dir, int rate) {
        var s = Buffer(rate, 1.6);
        int[] notes = { 57, 64, 69, 72, 76 };
        for (int i = 0; i < notes.Length; i++) Note(s, rate, i * 0.04, 0.8, Midi(notes[i]), 0.3, 8, 1.1, 0.01, 2.5, 0.6, 0.005);
        for (int i = s.Length - (int)(0.05 * rate); i < s.Length; i++) s[i] *= (double)(s.Length - i) / (0.05 * rate);
        Save(s, rate, Path.Combine(dir, "stinger.wav"), 0.7);
    }

    // ---- vehicle loops, 1 s: everything a whole number of cycles a second, so the loop is seamless
    public static void Engine(string dir, int rate) {
        var s = Buffer(rate, 1.0);
        int n = s.Length;
        var r = new Random(7);
        for (int k = 1; k <= 40; k++) {              // a 4-stroke four at 1800 rpm: crank 30 Hz, firing 60 Hz
            double amp = (k % 2 == 0 ? 1.0 : 0.3) / Math.Pow(k, 0.85) * (k == 2 ? 1.5 : 1.0), ph = r.NextDouble() * TwoPi;
            for (int i = 0; i < n; i++) s[i] += amp * Math.Sin(TwoPi * 30 * k * i / rate + ph);
        }
        var noise = new double[n];
        for (int p = 0; p < 60; p++) {               // a puff of exhaust per firing
            double g = 0.6 + 0.4 * r.NextDouble();
            int at = p * n / 60;
            for (int j = 0; j < n / 40; j++) noise[(at + j) % n] += g * Math.Exp(-j / (rate * 0.004)) * (r.NextDouble() * 2 - 1);
        }
        double a = Math.Exp(-TwoPi * 900.0 / rate), lp = 0;
        for (int pass = 0; pass < 2; pass++) for (int i = 0; i < n; i++) { lp = (1 - a) * noise[i] + a * lp; if (pass == 1) s[i] += lp * 2.5; }
        Save(s, rate, Path.Combine(dir, "engine_loop.wav"), 0.7);
    }

    public static void Skid(string dir, int rate) {
        var s = Buffer(rate, 1.0);
        int n = s.Length;
        var r = new Random(9);
        for (int i = 0; i < n; i++) {
            double t = (double)i / rate;
            double ph = TwoPi * (1150 * t + 35.0 / (TwoPi * 6) * Math.Sin(TwoPi * 6 * t));   // 6 Hz wobble
            double am = 0.75 + 0.25 * Math.Sin(TwoPi * 3 * t);
            s[i] = am * (Math.Sin(ph) + 0.4 * Math.Sin(2 * ph) + 0.2 * Math.Sin(3 * ph));
        }
        var noise = new double[n];
        for (int i = 0; i < n; i++) noise[i] = r.NextDouble() * 2 - 1;
        double a = Math.Exp(-TwoPi * 2500.0 / rate), lp = 0;
        for (int pass = 0; pass < 2; pass++) for (int i = 0; i < n; i++) { lp = (1 - a) * noise[i] + a * lp; if (pass == 1) s[i] += lp * 1.2; }
        Save(s, rate, Path.Combine(dir, "tyre_skid.wav"), 0.6);
    }
}
'@
$music = (Resolve-Path (Join-Path $root 'Music')).Path
$sounds = (Resolve-Path (Join-Path $root 'Sounds')).Path
[MusicGen]::Explore($music, 32000)
[MusicGen]::Danger($music, 32000)
[MusicGen]::Stinger($music, 32000)
[MusicGen]::Engine($sounds, 44100)
[MusicGen]::Skid($sounds, 44100)
Get-ChildItem $music, (Join-Path $sounds 'engine_loop.wav'), (Join-Path $sounds 'tyre_skid.wav') | ForEach-Object { '{0,-20} {1,8:N0} bytes' -f $_.Name, $_.Length }
