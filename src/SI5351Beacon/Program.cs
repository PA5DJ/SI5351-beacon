namespace SI5351Beacon;

internal static class Program
{
    [STAThread]
    private static void Main()
    {
        ApplicationConfiguration.Initialize();
        Application.SetUnhandledExceptionMode(UnhandledExceptionMode.CatchException);
        Application.ThreadException += (_, e) =>
            MessageBox.Show(e.Exception.Message, MainForm.AppName, MessageBoxButtons.OK, MessageBoxIcon.Error);
        Application.Run(new MainForm());
    }

    /// <summary>The program icon, embedded in the EXE.</summary>
    public static Icon? AppIcon()
    {
        try
        {
            using var s = typeof(Program).Assembly.GetManifestResourceStream("SI5351Beacon.ico");
            return s == null ? null : new Icon(s);
        }
        catch
        {
            return null;
        }
    }
}
