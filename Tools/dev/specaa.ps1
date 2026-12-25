# ==========================================================================
#  Specular-AA measurement (T17.2): per-pixel temporal luminance variance of a
#  captured PNG sequence (--capture-dir), over rectangular regions.
#    powershell -NoProfile -ExecutionPolicy Bypass -File Tools\dev\specaa.ps1 `
#        -DirA Tools\logs\cap\aa -DirB Tools\logs\cap\noaa `
#        -Regions crates=610,155,85,145 gold=390,285,55,80
#  For each region (and each directory) prints the mean per-pixel variance of
#  luminance over time, its 99th percentile and the mean temporal high-pass
#  |L(t) - (L(t-1)+L(t+1))/2| (insensitive to smooth motion, sensitive to flicker).
#  -Heatmap writes the standard deviation of DirA as a grey image.
# ==========================================================================
param([Parameter(Mandatory)][string]$DirA, [string]$DirB = '', [string[]]$Regions = @(), [float]$HighlightMin = 0.75, [string]$Heatmap = '', [switch]$Normalize)
Add-Type -AssemblyName System.Drawing
$Regions = @($Regions | ForEach-Object { $_ -split ';' } | Where-Object { $_ })
$code = @'
using System;
using System.Collections.Generic;
using System.Drawing;
using System.Drawing.Imaging;
using System.IO;

public sealed class SpecAaStats
{
    public int Frames;
    public int Width, Height;
    public double[] Mean;      // per pixel
    public double[] Variance;  // per pixel
    public double[] MaxLum;    // per pixel
    public double[] Flicker;   // per pixel: mean |L(t) - (L(t-1)+L(t+1))/2|
    public bool Load(string dir, out string error) { return Load(dir, false, out error); }
    public bool Load(string dir, bool normalizeExposure, out string error)
    {
        error = "";
        var files = new List<string>(Directory.GetFiles(dir, "*.png"));
        files.Sort(StringComparer.Ordinal);
        if (files.Count < 3) { error = "fewer than 3 frames in " + dir; return false; }
        using (var first = new Bitmap(files[0])) { Width = first.Width; Height = first.Height; }
        int n = Width * Height;
        var frames = new List<float[]>();
        foreach (var f in files)
        {
            using (var bmp = new Bitmap(f))
            {
                if (bmp.Width != Width || bmp.Height != Height) { error = "frame size differs: " + f; return false; }
                var data = bmp.LockBits(new Rectangle(0, 0, Width, Height), ImageLockMode.ReadOnly, PixelFormat.Format32bppArgb);
                byte[] buf = new byte[data.Stride * Height];
                System.Runtime.InteropServices.Marshal.Copy(data.Scan0, buf, 0, buf.Length);
                bmp.UnlockBits(data);
                var cur = new float[n];
                for (int y = 0; y < Height; ++y)
                {
                    int row = y * data.Stride;
                    for (int x = 0; x < Width; ++x)
                    {
                        int o = row + x * 4, i = y * Width + x;
                        // 32bppArgb is BGRA in memory; luminance in display encoding.
                        cur[i] = (float)((0.0722 * buf[o] + 0.7152 * buf[o + 1] + 0.2126 * buf[o + 2]) / 255.0);
                    }
                }
                frames.Add(cur);
            }
        }
        Frames = frames.Count;
        if (normalizeExposure)
        {
            // Auto exposure drifts over a sequence; divide its smooth global change out per frame.
            double all = 0;
            foreach (var f in frames) { double s = 0; for (int i = 0; i < n; ++i) s += f[i]; all += s / n; }
            all /= frames.Count;
            foreach (var f in frames) { double s = 0; for (int i = 0; i < n; ++i) s += f[i]; float shift = (float)(s / n - all); for (int i = 0; i < n; ++i) f[i] -= shift; }
        }
        Mean = new double[n]; Variance = new double[n]; MaxLum = new double[n]; Flicker = new double[n];
        double[] sum = new double[n], sumSq = new double[n], sumAbs = new double[n];
        for (int t = 0; t < Frames; ++t)
        {
            var cur = frames[t];
            for (int i = 0; i < n; ++i)
            {
                double L = cur[i];
                sum[i] += L; sumSq[i] += L * L;
                if (L > MaxLum[i]) MaxLum[i] = L;
                if (t >= 1 && t + 1 < Frames) sumAbs[i] += Math.Abs(L - (frames[t - 1][i] + frames[t + 1][i]) * 0.5);
            }
        }
        for (int i = 0; i < n; ++i)
        {
            Mean[i] = sum[i] / Frames;
            Variance[i] = Math.Max(sumSq[i] / Frames - Mean[i] * Mean[i], 0.0);
            Flicker[i] = Frames > 2 ? sumAbs[i] / (Frames - 2) : 0.0;
        }
        return true;
    }
    static double P(List<double> a, double p) { return a.Count == 0 ? 0 : a[Math.Min(a.Count - 1, (int)Math.Ceiling(p * a.Count) - 1)]; }
    public string Region(string name, int x0, int y0, int w, int h, double highlightMin)
    {
        int x1 = Math.Min(x0 + w, Width), y1 = Math.Min(y0 + h, Height); x0 = Math.Max(x0, 0); y0 = Math.Max(y0, 0);
        if (x1 <= x0 || y1 <= y0) return name + ": empty region";
        var vars = new List<double>(); var flickers = new List<double>(); var maxl = new List<double>();
        double sumVar = 0, sumFlick = 0; int count = 0, hl = 0; double hlVar = 0, hlFlick = 0;
        for (int y = y0; y < y1; ++y)
            for (int x = x0; x < x1; ++x)
            {
                int i = y * Width + x;
                vars.Add(Variance[i]); flickers.Add(Flicker[i]); maxl.Add(MaxLum[i]);
                sumVar += Variance[i]; sumFlick += Flicker[i]; ++count;
                if (MaxLum[i] >= highlightMin) { ++hl; hlVar += Variance[i]; hlFlick += Flicker[i]; }
            }
        vars.Sort(); flickers.Sort(); maxl.Sort();
        return string.Format(
            "{0,-10} {1,4}x{2,-4} var {3:0.00000} p99 {4:0.00000} max {5:0.00000} | flicker {6:0.00000} p99 {7:0.00000} | maxLum p99 {8:0.000} | highlight px {9:0.0}% var {10:0.00000} flicker {11:0.00000}",
            name, x1 - x0, y1 - y0, sumVar / count, P(vars, 0.99), vars[vars.Count - 1],
            sumFlick / count, P(flickers, 0.99), P(maxl, 0.99),
            100.0 * hl / count, hl > 0 ? hlVar / hl : 0.0, hl > 0 ? hlFlick / hl : 0.0);
    }
    public void SaveHeatmap(string path, double scale)
    {
        using (var bmp = new Bitmap(Width, Height, PixelFormat.Format32bppArgb))
        {
            var data = bmp.LockBits(new Rectangle(0, 0, Width, Height), ImageLockMode.WriteOnly, PixelFormat.Format32bppArgb);
            byte[] buf = new byte[data.Stride * Height];
            for (int y = 0; y < Height; ++y)
                for (int x = 0; x < Width; ++x)
                {
                    int i = y * Width + x, o = y * data.Stride + x * 4;
                    int v = (int)Math.Min(255.0, Math.Sqrt(Variance[i]) * scale * 255.0 + 0.5);
                    buf[o] = (byte)v; buf[o + 1] = (byte)v; buf[o + 2] = (byte)v; buf[o + 3] = 255;
                }
            System.Runtime.InteropServices.Marshal.Copy(buf, 0, data.Scan0, buf.Length);
            bmp.UnlockBits(data);
            bmp.Save(path, ImageFormat.Png);
        }
    }
}
'@
Add-Type -TypeDefinition $code -ReferencedAssemblies System.Drawing

function Get-Regions($stats) {
    if ($Regions.Count -eq 0) { return @("all=0,0,$($stats.Width),$($stats.Height)") }
    return $Regions
}

$a = New-Object SpecAaStats
$err = ''
if (-not $a.Load($DirA, [bool]$Normalize, [ref]$err)) { "specaa: $err"; exit 1 }
"A: $DirA  ($($a.Frames) frames, $($a.Width)x$($a.Height))"
foreach ($r in Get-Regions $a) {
    $p = $r -split '='
    $c = $p[1] -split ','
    $a.Region($p[0], [int]$c[0], [int]$c[1], [int]$c[2], [int]$c[3], $HighlightMin)
}
if ($Heatmap)
{
    $hdir = Split-Path $Heatmap -Parent
    if (-not $hdir) { $hdir = '.' }
    $a.SaveHeatmap((Resolve-Path -LiteralPath $hdir).Path + '\' + (Split-Path $Heatmap -Leaf), 6.0)
    "heatmap: $Heatmap"
}
if ($DirB) {
    $b = New-Object SpecAaStats
    if (-not $b.Load($DirB, [bool]$Normalize, [ref]$err)) { "specaa: $err"; exit 1 }
    "B: $DirB  ($($b.Frames) frames, $($b.Width)x$($b.Height))"
    foreach ($r in Get-Regions $b) {
        $p = $r -split '='
        $c = $p[1] -split ','
        $b.Region($p[0], [int]$c[0], [int]$c[1], [int]$c[2], [int]$c[3], $HighlightMin)
    }
}
