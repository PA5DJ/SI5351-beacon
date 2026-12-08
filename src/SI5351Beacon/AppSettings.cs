using System.Text.Json;

namespace SI5351Beacon;

/// <summary>What the program remembers between runs (%APPDATA%\SI5351Beacon\settings.json).</summary>
public sealed class AppSettings
{
    public string Port { get; set; } = "";
    public bool SaveAfterWrite { get; set; } = true;
    public bool LiveStatus { get; set; } = true;
    public int Width { get; set; }
    public int Height { get; set; }
    public string LastProfileFolder { get; set; } = "";

    /// <summary>What was on the screen when the program closed.</summary>
    public BeaconProfile? Profile { get; set; }

    public static string Folder => Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), "SI5351Beacon");

    private static string FilePath => Path.Combine(Folder, "settings.json");

    public static AppSettings Load()
    {
        try
        {
            if (File.Exists(FilePath))
                return JsonSerializer.Deserialize<AppSettings>(File.ReadAllText(FilePath)) ?? new AppSettings();
        }
        catch { }
        return new AppSettings();
    }

    public void Save()
    {
        try
        {
            Directory.CreateDirectory(Folder);
            File.WriteAllText(FilePath, JsonSerializer.Serialize(this, new JsonSerializerOptions { WriteIndented = true }));
        }
        catch { }
    }
}
