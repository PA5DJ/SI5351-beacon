using System.Text;
using System.Text.RegularExpressions;

namespace SI5351Beacon;

/// <summary>
/// Puts the beacon firmware on a Nano: COM port, HEX file (the one that came with the program by default),
/// bootloader. The stored beacon settings (EEPROM) stay.
/// </summary>
public sealed class FlashForm : Form
{
    public const string HexName = "SI5351-BEACON.hex";

    private readonly ComboBox cbPort;
    private readonly TextBox txtHex;
    private readonly Label lblHexInfo;
    private readonly ComboBox cbBoot;
    private readonly Button btnFlash, btnClose, btnBrowse;
    private readonly ProgressBar progress;
    private readonly TextBox txtLog;
    private CancellationTokenSource? cts;

    /// <summary>The port that was flashed (for reconnecting).</summary>
    public string FlashedPort { get; private set; } = "";

    public FlashForm(string port)
    {
        Text = "Flash firmware";
        Icon = Program.AppIcon();
        Font = new Font("Segoe UI", 9f);
        AutoScaleMode = AutoScaleMode.Dpi;
        StartPosition = FormStartPosition.CenterParent;
        MinimizeBox = false;
        ShowInTaskbar = false;
        Size = new Size(640, 480);
        MinimumSize = new Size(520, 400);
        Padding = new Padding(10);

        var grid = new TableLayoutPanel { Dock = DockStyle.Top, ColumnCount = 3, AutoSize = true };
        grid.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
        grid.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
        grid.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));

        cbPort = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList, Width = 120 };
        cbPort.Items.AddRange(SerialLink.Ports());
        if (cbPort.Items.Contains(port)) cbPort.SelectedItem = port;
        else if (cbPort.Items.Count > 0) cbPort.SelectedIndex = cbPort.Items.Count - 1;
        var refresh = new Button { Text = "Refresh", AutoSize = true };
        refresh.Click += (_, _) =>
        {
            var cur = cbPort.SelectedItem as string;
            cbPort.Items.Clear();
            cbPort.Items.AddRange(SerialLink.Ports());
            if (cur != null && cbPort.Items.Contains(cur)) cbPort.SelectedItem = cur;
            else if (cbPort.Items.Count > 0) cbPort.SelectedIndex = cbPort.Items.Count - 1;
        };
        AddRow(grid, "COM port:", cbPort, refresh);

        txtHex = new TextBox { Dock = DockStyle.Fill, Text = DefaultHex() ?? "" };
        btnBrowse = new Button { Text = "Browse...", AutoSize = true };
        btnBrowse.Click += (_, _) => Browse();
        AddRow(grid, "Firmware file:", txtHex, btnBrowse);
        lblHexInfo = new Label { AutoSize = true, ForeColor = Color.DimGray, Margin = new Padding(3, 0, 3, 6) };
        grid.Controls.Add(lblHexInfo, 1, grid.RowCount++);
        txtHex.TextChanged += (_, _) => ShowHexInfo();

        cbBoot = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList, Width = 260 };
        cbBoot.Items.AddRange(new object[] { "Automatic (old, then new)", "Old bootloader (57600 baud)", "New bootloader / Optiboot (115200 baud)" });
        cbBoot.SelectedIndex = 0;
        AddRow(grid, "Bootloader:", cbBoot, null);

        var note = new Label
        {
            AutoSize = true,
            ForeColor = Color.DimGray,
            Margin = new Padding(3, 6, 3, 6),
            Text = "The beacon settings stored in the Nano (EEPROM) are kept. Most Nano clones have the old bootloader.",
        };
        grid.Controls.Add(note, 0, grid.RowCount++);
        grid.SetColumnSpan(note, 3);

        progress = new ProgressBar { Dock = DockStyle.Top, Height = 18, Margin = new Padding(0, 6, 0, 6) };
        txtLog = new TextBox
        {
            Dock = DockStyle.Fill,
            Multiline = true,
            ReadOnly = true,
            ScrollBars = ScrollBars.Vertical,
            Font = new Font("Consolas", 9f),
            BackColor = Color.White,
        };

        var buttons = new FlowLayoutPanel { Dock = DockStyle.Bottom, AutoSize = true, FlowDirection = FlowDirection.RightToLeft, Padding = new Padding(0, 6, 0, 0) };
        btnClose = new Button { Text = "Close", Width = 90 };
        btnClose.Click += (_, _) => { if (cts != null) cts.Cancel(); else Close(); };
        btnFlash = new Button { Text = "Flash", Width = 110, Font = new Font(Font, FontStyle.Bold) };
        btnFlash.Click += async (_, _) => await DoFlash();
        buttons.Controls.Add(btnClose);
        buttons.Controls.Add(btnFlash);
        AcceptButton = btnFlash;

        Controls.Add(txtLog);
        Controls.Add(progress);
        Controls.Add(grid);
        Controls.Add(buttons);
        ShowHexInfo();
    }

    private static void AddRow(TableLayoutPanel grid, string label, Control control, Control? extra)
    {
        int row = grid.RowCount++;
        grid.Controls.Add(new Label { Text = label, AutoSize = true, Anchor = AnchorStyles.Left, Margin = new Padding(3, 6, 10, 3) }, 0, row);
        grid.Controls.Add(control, 1, row);
        if (extra != null) grid.Controls.Add(extra, 2, row);
    }

    /// <summary>The HEX that came with the program ({app}\Firmware), or the one built in the project (when run from the source tree).</summary>
    private static string? DefaultHex()
    {
        var app = Path.Combine(AppContext.BaseDirectory, "Firmware", HexName);
        if (File.Exists(app)) return app;
        var dir = new DirectoryInfo(AppContext.BaseDirectory);
        for (int i = 0; i < 8 && dir != null; i++, dir = dir.Parent)
        {
            var f = Path.Combine(dir.FullName, "firmware", "hex", HexName);
            if (File.Exists(f)) return f;
        }
        return null;
    }

    private void Browse()
    {
        using var dlg = new OpenFileDialog { Filter = "Intel HEX (*.hex)|*.hex|All files (*.*)|*.*" };
        if (File.Exists(txtHex.Text)) dlg.InitialDirectory = Path.GetDirectoryName(txtHex.Text);
        if (dlg.ShowDialog(this) == DialogResult.OK) txtHex.Text = dlg.FileName;
    }

    private void ShowHexInfo()
    {
        if (!File.Exists(txtHex.Text))
        {
            lblHexInfo.Text = "Choose the firmware file (" + HexName + ").";
            lblHexInfo.ForeColor = Color.Firebrick;
            return;
        }
        try
        {
            var img = HexImage.Load(txtHex.Text, Stk500Flasher.FlashSize);
            var ver = FirmwareVersion(img);
            lblHexInfo.Text = $"{img.Length} bytes" + (ver != null ? $", {ver}" : ", not the SI5351 Beacon firmware?");
            lblHexInfo.ForeColor = ver != null ? Color.DimGray : Color.DarkOrange;
        }
        catch (Exception ex)
        {
            lblHexInfo.Text = ex.Message;
            lblHexInfo.ForeColor = Color.Firebrick;
        }
    }

    /// <summary>"SI5351-BEACON 1.0.1" when the image holds the firmware's ID string.</summary>
    private static string? FirmwareVersion(HexImage img)
    {
        var text = Encoding.ASCII.GetString(img.Data, 0, img.Length);
        var m = Regex.Match(text, @"SI5351-BEACON \d+\.\d+\.\d+");
        return m.Success ? m.Value : null;
    }

    private async Task DoFlash()
    {
        if (cbPort.SelectedItem is not string port)
        {
            AppendLog("Choose a COM port.");
            return;
        }
        HexImage img;
        try
        {
            img = HexImage.Load(txtHex.Text, Stk500Flasher.FlashSize);
        }
        catch (Exception ex)
        {
            AppendLog("Cannot read the firmware file: " + ex.Message);
            return;
        }

        int baud = cbBoot.SelectedIndex switch { 1 => 57600, 2 => 115200, _ => 0 };
        SetBusy(true);
        progress.Value = 0;
        AppendLog($"Flashing {Path.GetFileName(txtHex.Text)} ({FirmwareVersion(img) ?? "unknown version"}) on {port}");
        cts = new CancellationTokenSource();
        var flasher = new Stk500Flasher();
        flasher.Log += l => BeginInvoke(() => AppendLog(l));
        flasher.Progress += v => BeginInvoke(() => progress.Value = Math.Clamp(v, 0, 100));
        var token = cts.Token;
        try
        {
            await Task.Run(() => flasher.Flash(port, img, baud, token), token);
            progress.Value = 100;
            AppendLog("Done: the new firmware runs.");
            FlashedPort = port;
            DialogResult = DialogResult.OK;   // closes the dialog; the main window reconnects
        }
        catch (OperationCanceledException)
        {
            AppendLog("Cancelled. Flash again before using the beacon: the firmware may be incomplete.");
        }
        catch (UnauthorizedAccessException)
        {
            AppendLog($"{port} is in use by another program (a terminal, the Arduino IDE, SI5351 Toolkit?). Close it and try again.");
        }
        catch (Exception ex)
        {
            AppendLog("FAILED: " + ex.Message);
        }
        finally
        {
            cts.Dispose();
            cts = null;
            SetBusy(false);
        }
    }

    private void SetBusy(bool busy)
    {
        btnFlash.Enabled = cbPort.Enabled = txtHex.Enabled = btnBrowse.Enabled = cbBoot.Enabled = !busy;
        btnClose.Text = busy ? "Cancel" : "Close";
        UseWaitCursor = busy;
    }

    protected override void OnFormClosing(FormClosingEventArgs e)
    {
        if (cts != null && DialogResult != DialogResult.OK)
        {
            e.Cancel = true;   // not while writing: cancel first
            cts.Cancel();
        }
        base.OnFormClosing(e);
    }

    private void AppendLog(string line) => txtLog.AppendText(line + "\r\n");
}
