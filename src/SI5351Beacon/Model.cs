using System.Globalization;
using System.Text.Json;

namespace SI5351Beacon;

public enum KeyMode { Fsk = 0, Ook = 1 }

/// <summary>One beacon = one output (CLK0..CLK2).</summary>
public sealed class BeaconSettings
{
    public bool Enabled { get; set; }
    public KeyMode Mode { get; set; } = KeyMode.Fsk;
    /// <summary>Mark frequency in Hz (0.01 Hz resolution).</summary>
    public double FrequencyHz { get; set; } = 10_000_000;
    /// <summary>Space - mark in Hz (FSK only).</summary>
    public double ShiftHz { get; set; } = -250;
    /// <summary>0..3 = 2 / 4 / 6 / 8 mA.</summary>
    public int Drive { get; set; } = 3;
    public int Wpm { get; set; } = 12;
    public int CarrierSeconds { get; set; } = 5;
    public int PauseSeconds { get; set; } = 3;
    public string Text { get; set; } = "VVV DE NOCALL";

    public BeaconSettings Clone() => (BeaconSettings)MemberwiseClone();
}

public sealed class ReferenceSettings
{
    public long CrystalHz { get; set; } = 25_000_000;
    /// <summary>1 = 6 pF, 2 = 8 pF, 3 = 10 pF.</summary>
    public int Load { get; set; } = 2;
    /// <summary>ppb: the crystal runs this much fast (+) or slow (-).</summary>
    public int CorrectionPpb { get; set; }
}

/// <summary>What the firmware made of a beacon (PLAN line).</summary>
public sealed class PlanInfo
{
    public const int Running = 0, Off = 1, BadFrequency = 2, PllBTaken = 3, NoDevice = 4;

    public int State { get; init; } = Off;
    public bool PllB { get; init; }
    public double MarkHz { get; init; }
    public double SpaceHz { get; init; }

    public string StateText => State switch
    {
        Running => "on the air",
        Off => "off",
        BadFrequency => "frequency not possible (8 kHz .. 200 MHz)",
        PllBTaken => "not started: only one output can be above 112.5 MHz",
        NoDevice => "no Si5351 found",
        _ => "state " + State,
    };
}

/// <summary>Everything that is set in the beacon: the reference and the three beacons.</summary>
public sealed class BeaconProfile
{
    public const int Count = 3;
    public const int TextMax = 200;

    public ReferenceSettings Reference { get; set; } = new();
    public List<BeaconSettings> Beacons { get; set; } = new();

    private static readonly CultureInfo Inv = CultureInfo.InvariantCulture;

    public static BeaconProfile Default()
    {
        var p = new BeaconProfile();
        p.Normalize();
        return p;
    }

    /// <summary>Always exactly <see cref="Count"/> beacons.</summary>
    public void Normalize()
    {
        Reference ??= new ReferenceSettings();
        Beacons ??= new List<BeaconSettings>();
        while (Beacons.Count < Count) Beacons.Add(new BeaconSettings());
        if (Beacons.Count > Count) Beacons.RemoveRange(Count, Beacons.Count - Count);
    }

    public static long Centi(double hz) => (long)Math.Round(hz * 100.0);

    public string RefCommand() =>
        $"REF {Reference.CrystalHz} {Reference.Load} {Reference.CorrectionPpb}";

    public static string BcnCommand(int i, BeaconSettings b) =>
        string.Join(" ", "BCN", i, b.Enabled ? 1 : 0, (int)b.Mode, Centi(b.FrequencyHz), Centi(b.ShiftHz),
            b.Drive, b.Wpm, b.CarrierSeconds, b.PauseSeconds);

    public static string TextCommand(int i, BeaconSettings b) => $"TEXT {i} {Morse.Clean(b.Text)}";

    public string ToJson() => JsonSerializer.Serialize(this, new JsonSerializerOptions { WriteIndented = true });

    public static BeaconProfile FromJson(string json)
    {
        var p = JsonSerializer.Deserialize<BeaconProfile>(json) ?? new BeaconProfile();
        p.Normalize();
        return p;
    }

    /// <summary>
    /// Reads the answer of CFG? (REF, BCN, TEXT and PLAN lines) into a profile and the plans.
    /// </summary>
    public static BeaconProfile FromFirmware(IEnumerable<string> lines, PlanInfo?[] plans)
    {
        var p = Default();
        foreach (var line in lines) ApplyLine(p, line, plans);
        return p;
    }

    /// <summary>One REF / BCN / TEXT / PLAN line into the profile (also the echo of a BCN command).</summary>
    public static void ApplyLine(BeaconProfile p, string line, PlanInfo?[] plans)
    {
        if (line.StartsWith("TEXT ", StringComparison.Ordinal))
        {
            // "TEXT i <text>" - the text may hold spaces
            var rest = line[5..];
            if (rest.Length >= 1 && int.TryParse(rest[..1], out var ti) && ti >= 0 && ti < Count)
                p.Beacons[ti].Text = rest.Length > 2 ? rest[2..] : "";
            return;
        }
        var t = line.Split(' ', StringSplitOptions.RemoveEmptyEntries);
        if (t.Length == 0) return;
        try
        {
            switch (t[0])
            {
                case "REF" when t.Length >= 4:
                    p.Reference.CrystalHz = long.Parse(t[1], Inv);
                    p.Reference.Load = int.Parse(t[2], Inv);
                    p.Reference.CorrectionPpb = int.Parse(t[3], Inv);
                    break;
                case "BCN" when t.Length >= 10:
                {
                    int i = int.Parse(t[1], Inv);
                    if (i < 0 || i >= Count) break;
                    var b = p.Beacons[i];
                    b.Enabled = t[2] == "1";
                    b.Mode = (KeyMode)int.Parse(t[3], Inv);
                    b.FrequencyHz = long.Parse(t[4], Inv) / 100.0;
                    b.ShiftHz = long.Parse(t[5], Inv) / 100.0;
                    b.Drive = int.Parse(t[6], Inv);
                    b.Wpm = int.Parse(t[7], Inv);
                    b.CarrierSeconds = int.Parse(t[8], Inv);
                    b.PauseSeconds = int.Parse(t[9], Inv);
                    break;
                }
                case "PLAN" when t.Length >= 6:
                {
                    int i = int.Parse(t[1], Inv);
                    if (i < 0 || i >= plans.Length) break;
                    plans[i] = new PlanInfo
                    {
                        State = int.Parse(t[2], Inv),
                        PllB = t[3] == "1",
                        MarkHz = ulong.Parse(t[4], Inv) / 100.0,
                        SpaceHz = ulong.Parse(t[5], Inv) / 100.0,
                    };
                    break;
                }
            }
        }
        catch (FormatException) { }
        catch (OverflowException) { }
    }
}

/// <summary>Frequencies as people type them: 10.368 (MHz), 10368k, 10368000, 136.5k, 10.368M, 10368000 Hz.</summary>
public static class Freq
{
    private static readonly CultureInfo Inv = CultureInfo.InvariantCulture;

    public static bool TryParse(string text, out double hz)
    {
        hz = 0;
        var s = text.Trim().Replace(" ", "").Replace("_", "").ToLowerInvariant().Replace(',', '.');
        if (s.EndsWith("hz")) s = s[..^2];
        double mult = 0;
        if (s.EndsWith('g')) { mult = 1e9; s = s[..^1]; }
        else if (s.EndsWith('m')) { mult = 1e6; s = s[..^1]; }
        else if (s.EndsWith('k')) { mult = 1e3; s = s[..^1]; }
        if (!double.TryParse(s, NumberStyles.Float, Inv, out var v) || v < 0) return false;
        // no unit: a small number is MHz, a large one Hz
        if (mult == 0) mult = v < 1000 ? 1e6 : 1;
        hz = Math.Round(v * mult * 100) / 100;
        return true;
    }

    /// <summary>MHz with as many decimals as needed (0.01 Hz = 8 decimals).</summary>
    public static string Mhz(double hz) => (hz / 1e6).ToString("0.000000##", Inv);

    /// <summary>"10 368 000.00 Hz" style, for showing exact values.</summary>
    public static string Hz(double hz)
    {
        var s = hz.ToString("#,##0.00", Inv).Replace(',', ' ');
        return s + " Hz";
    }
}
