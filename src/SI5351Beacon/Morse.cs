namespace SI5351Beacon;

/// <summary>
/// The Morse table and timing of the firmware, so the program can check a text, show it as dots and dashes
/// and work out how long one round of the beacon takes. Must stay the same as main.cpp.
/// </summary>
public static class Morse
{
    private static readonly Dictionary<char, string> Table = new()
    {
        ['A'] = ".-", ['B'] = "-...", ['C'] = "-.-.", ['D'] = "-..", ['E'] = ".", ['F'] = "..-.",
        ['G'] = "--.", ['H'] = "....", ['I'] = "..", ['J'] = ".---", ['K'] = "-.-", ['L'] = ".-..",
        ['M'] = "--", ['N'] = "-.", ['O'] = "---", ['P'] = ".--.", ['Q'] = "--.-", ['R'] = ".-.",
        ['S'] = "...", ['T'] = "-", ['U'] = "..-", ['V'] = "...-", ['W'] = ".--", ['X'] = "-..-",
        ['Y'] = "-.--", ['Z'] = "--..",
        ['0'] = "-----", ['1'] = ".----", ['2'] = "..---", ['3'] = "...--", ['4'] = "....-",
        ['5'] = ".....", ['6'] = "-....", ['7'] = "--...", ['8'] = "---..", ['9'] = "----.",
        ['.'] = ".-.-.-", [','] = "--..--", ['?'] = "..--..", ['/'] = "-..-.", ['='] = "-...-",
        ['+'] = ".-.-.", ['-'] = "-....-", ['('] = "-.--.", [')'] = "-.--.-", ['\''] = ".----.",
        [':'] = "---...", [';'] = "-.-.-.", ['"'] = ".-..-.", ['@'] = ".--.-.", ['!'] = "-.-.--",
        ['&'] = ".-...", ['$'] = "...-..-", ['_'] = "..--.-",
    };

    /// <summary>Characters the beacon can send, for the help text.</summary>
    public static string Allowed => "A-Z 0-9 " + string.Concat(Table.Keys.Where(c => !char.IsLetterOrDigit(c))) + " space, <AR> = prosign";

    public static bool IsValid(char c) => c == ' ' || c == '<' || c == '>' || Table.ContainsKey(char.ToUpperInvariant(c));

    /// <summary>Upper case, without the characters the beacon cannot send.</summary>
    public static string Clean(string text) =>
        new string(text.ToUpperInvariant().Where(IsValid).ToArray());

    /// <summary>The text as dots and dashes: letters separated by a space, words by " / ".</summary>
    public static string ToMorse(string text)
    {
        var parts = new List<string>();
        bool prosign = false;
        string cur = "";
        foreach (var ch in Clean(text))
        {
            if (ch == '<') { prosign = true; continue; }
            if (ch == '>') { prosign = false; if (cur.Length > 0) { parts.Add(cur); cur = ""; } continue; }
            if (ch == ' ')
            {
                if (cur.Length > 0) { parts.Add(cur); cur = ""; }
                if (parts.Count > 0 && parts[^1] != "/") parts.Add("/");
                continue;
            }
            cur += Table[ch];
            if (!prosign) { parts.Add(cur); cur = ""; }
        }
        if (cur.Length > 0) parts.Add(cur);
        return string.Join(" ", parts);
    }

    /// <summary>Length of the text in dot units, the same way the firmware sends it (word space after the text included).</summary>
    public static int Units(string text)
    {
        int units = 0;
        bool prosign = false;
        foreach (var ch in Clean(text))
        {
            if (ch == ' ') { units += 4; continue; }
            if (ch == '<') { prosign = true; continue; }
            if (ch == '>') { prosign = false; units += 2; continue; }
            var code = Table[ch];
            for (int i = 0; i < code.Length; i++)
            {
                units += code[i] == '-' ? 3 : 1;
                bool last = i == code.Length - 1;
                units += last && !prosign ? 3 : 1;
            }
        }
        return units + 4;
    }

    /// <summary>One round of the beacon in seconds: text, carrier and pause.</summary>
    public static (double text, double carrier, double pause) Cycle(string text, int wpm, int carrierS, int pauseS)
    {
        wpm = Math.Clamp(wpm, 5, 60);
        double unit = (1200 / wpm) / 1000.0;
        double t = Units(text) * unit;
        double pause = pauseS;
        if (carrierS > 0 && pause < 7 * unit) pause = 7 * unit;
        return (t, carrierS, pause);
    }
}
