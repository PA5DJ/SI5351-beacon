using System.Globalization;

namespace SI5351Beacon;

/// <summary>
/// The main window: connection bar, one tab per beacon output, the reference / calibration tab and a terminal.
/// The layout is built here in code (no designer file).
/// </summary>
public sealed class MainForm : Form
{
    public const string Version = "1.0.2";
    public const string AppName = "SI5351 Beacon";
    private const string FirmwareName = "SI5351-BEACON";

    private readonly SerialLink link = new();
    private readonly AppSettings settings = AppSettings.Load();
    private readonly ToolTip tip = new() { AutoPopDelay = 15000 };
    private readonly System.Windows.Forms.Timer pollTimer = new() { Interval = 400 };
    private readonly BeaconPage[] pages = new BeaconPage[BeaconProfile.Count];
    private readonly PlanInfo?[] plans = new PlanInfo?[BeaconProfile.Count];

    private ComboBox cbPort;
    private Button btnConnect;
    private Label lblFirmware;
    private TabControl tabs;
    private ToolStripStatusLabel stConn;
    private ToolStripStatusLabel stMsg;
    private ToolStripStatusLabel stChip;

    // reference / calibration
    private NumericUpDown numXtal;
    private ComboBox cbLoad;
    private NumericUpDown numCorr;
    private Button btnRef;
    private ComboBox cbCalOut;
    private TextBox txtMeasured;
    private Label lblCalResult;
    private Button btnCalMark, btnCalRun, btnCalc;

    // terminal
    private TextBox txtLog;
    private TextBox txtCmd;

    // bottom bar
    private CheckBox chkSave;
    private CheckBox chkLive;
    private Button btnRead, btnWrite, btnStore;

    private bool busy;
    private bool polling;
    private bool loadingUi;

    private static readonly CultureInfo Inv = CultureInfo.InvariantCulture;

    public MainForm()
    {
        Text = $"{AppName} v{Version}";
        Icon = Program.AppIcon();
        Font = new Font("Segoe UI", 9f);
        AutoScaleMode = AutoScaleMode.Dpi;
        StartPosition = FormStartPosition.CenterScreen;
        MinimumSize = new Size(900, 640);
        Size = new Size(settings.Width > 0 ? settings.Width : 1000, settings.Height > 0 ? settings.Height : 760);

        // Docking goes from the last control added to the first: the tabs (Fill) first in the list
        BuildTabs();
        BuildBottomBar();
        BuildConnectionBar();
        BuildMenu();
        BuildStatusBar();

        link.Traffic += (dir, text) => BeginUi(() => LogLine(dir, text));
        link.Unsolicited += line => BeginUi(() => OnUnsolicited(line));
        link.Lost += () => BeginUi(() => { if (link.IsOpen) return; SetConnected(false, "Connection lost"); });
        pollTimer.Tick += async (_, _) => await PollStatus();

        RefreshPorts();
        var profile = settings.Profile ?? BeaconProfile.Default();
        profile.Normalize();
        LoadProfileToUi(profile);
        SetConnected(false, "Not connected");
    }

    // ------------------------------------------------------------------------------------
    //  Window frame
    // ------------------------------------------------------------------------------------

    private void BuildMenu()
    {
        var menu = new MenuStrip();
        var file = new ToolStripMenuItem("&File");
        file.DropDownItems.Add("&Open profile...", null, (_, _) => OpenProfile());
        file.DropDownItems.Add("&Save profile...", null, (_, _) => SaveProfile());
        file.DropDownItems.Add(new ToolStripSeparator());
        file.DropDownItems.Add("&Defaults on screen", null, (_, _) =>
        {
            if (MessageBox.Show(this, "Put the default settings on the screen? (The beacon itself is not changed.)", AppName,
                    MessageBoxButtons.OKCancel, MessageBoxIcon.Question) == DialogResult.OK)
                LoadProfileToUi(BeaconProfile.Default());
        });
        file.DropDownItems.Add(new ToolStripSeparator());
        file.DropDownItems.Add("E&xit", null, (_, _) => Close());

        var dev = new ToolStripMenuItem("&Beacon");
        dev.DropDownItems.Add("&Read settings from the beacon", null, async (_, _) => await ReadBack());
        dev.DropDownItems.Add("&Write all settings to the beacon", null, async (_, _) => await WriteAll());
        dev.DropDownItems.Add(new ToolStripSeparator());
        dev.DropDownItems.Add("&Store in the Nano (EEPROM, power-up settings)", null, async (_, _) => await Store());
        dev.DropDownItems.Add("&Back to the stored settings", null, async (_, _) =>
        {
            var r = await Run("LOAD", 5000);
            if (r != null) await ReadBack();
        });
        dev.DropDownItems.Add(new ToolStripSeparator());
        dev.DropDownItems.Add("F&lash firmware to a Nano...", null, async (_, _) => await FlashFirmware());
        dev.DropDownItems.Add("&Firmware command list", null, async (_, _) =>
        {
            var r = await Run("HELP");
            if (r != null)
                MessageBox.Show(this, string.Join("\r\n", r.Data.Select(l => l.TrimStart('#', ' '))), "Firmware commands",
                    MessageBoxButtons.OK, MessageBoxIcon.Information);
        });

        var help = new ToolStripMenuItem("&Help");
        help.DropDownItems.Add("&About", null, (_, _) => { using var f = new AboutForm(); f.ShowDialog(this); });

        menu.Items.AddRange(new ToolStripItem[] { file, dev, help });
        MainMenuStrip = menu;
        Controls.Add(menu);
    }

    private void BuildConnectionBar()
    {
        var bar = new FlowLayoutPanel
        {
            Dock = DockStyle.Top,
            AutoSize = true,
            Padding = new Padding(6, 4, 6, 2),
            WrapContents = false,
        };
        bar.Controls.Add(Lbl("Port:"));
        cbPort = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList, Width = 110 };
        bar.Controls.Add(cbPort);
        var refresh = new Button { Text = "Refresh", AutoSize = true };
        refresh.Click += (_, _) => RefreshPorts();
        bar.Controls.Add(refresh);
        btnConnect = new Button { Text = "Connect", Width = 100 };
        btnConnect.Click += async (_, _) => await ToggleConnection();
        bar.Controls.Add(btnConnect);
        bar.Controls.Add(Lbl($"{SerialLink.Baud} baud"));
        lblFirmware = new Label { AutoSize = true, Anchor = AnchorStyles.Left, Padding = new Padding(16, 6, 0, 0), ForeColor = Color.DimGray };
        bar.Controls.Add(lblFirmware);
        Controls.Add(bar);
    }

    private void BuildBottomBar()
    {
        var bar = new FlowLayoutPanel
        {
            Dock = DockStyle.Bottom,
            AutoSize = true,
            Padding = new Padding(6, 6, 6, 6),
            WrapContents = true,
        };
        btnRead = new Button { Text = "Read from beacon", AutoSize = true };
        btnRead.Click += async (_, _) => await ReadBack();
        btnWrite = new Button { Text = "Write all to beacon", AutoSize = true, Font = new Font(Font, FontStyle.Bold) };
        btnWrite.Click += async (_, _) => await WriteAll();
        chkSave = new CheckBox
        {
            Text = "Store in the Nano after writing (it starts with these settings on its own)",
            AutoSize = true,
            Checked = settings.SaveAfterWrite,
            Padding = new Padding(10, 5, 0, 0),
        };
        chkSave.CheckedChanged += (_, _) => settings.SaveAfterWrite = chkSave.Checked;
        btnStore = new Button { Text = "Store now", AutoSize = true };
        btnStore.Click += async (_, _) => await Store();
        chkLive = new CheckBox { Text = "Live keying display", AutoSize = true, Checked = settings.LiveStatus, Padding = new Padding(10, 5, 0, 0) };
        chkLive.CheckedChanged += (_, _) =>
        {
            settings.LiveStatus = chkLive.Checked;
            if (chkLive.Checked && link.IsOpen) pollTimer.Start(); else { pollTimer.Stop(); foreach (var p in pages) p.SetLive(null); }
        };
        tip.SetToolTip(btnWrite, "Sends the reference and all three beacons to the Nano. The beacons restart.");
        tip.SetToolTip(btnStore, "Stores what the beacon runs now in its EEPROM: it starts with it at power-up.");
        bar.Controls.AddRange(new Control[] { btnRead, btnWrite, chkSave, btnStore, chkLive });
        Controls.Add(bar);
    }

    private void BuildStatusBar()
    {
        var status = new StatusStrip();
        stConn = new ToolStripStatusLabel { Width = 200, AutoSize = false, TextAlign = ContentAlignment.MiddleLeft };
        stChip = new ToolStripStatusLabel { Width = 220, AutoSize = false, TextAlign = ContentAlignment.MiddleLeft };
        stMsg = new ToolStripStatusLabel { Spring = true, TextAlign = ContentAlignment.MiddleLeft };
        status.Items.AddRange(new ToolStripItem[] { stConn, stChip, stMsg });
        Controls.Add(status);
    }

    private void BuildTabs()
    {
        tabs = new TabControl { Dock = DockStyle.Fill, Padding = new Point(12, 4) };
        for (int i = 0; i < pages.Length; i++)
        {
            var page = new BeaconPage(i, tip);
            int idx = i;
            page.Changed += () => { if (!loadingUi) RememberProfile(); };
            page.ApplyRequested += () => ApplyBeacon(idx);
            page.KeyRequested += mode => KeyBeacon(idx, mode);
            pages[i] = page;
            tabs.TabPages.Add(page);
        }
        tabs.TabPages.Add(BuildReferencePage());
        tabs.TabPages.Add(BuildTerminalPage());
        Controls.Add(tabs);
    }

    private TabPage BuildReferencePage()
    {
        var page = new TabPage("Reference / calibration") { Padding = new Padding(10), UseVisualStyleBackColor = true, AutoScroll = true };
        var flow = new FlowLayoutPanel { Dock = DockStyle.Fill, FlowDirection = FlowDirection.TopDown, WrapContents = false, AutoScroll = true };

        // --- the crystal -----------------------------------------------------------------
        var gRef = new GroupBox { Text = "Si5351 reference", AutoSize = true, Padding = new Padding(10), MinimumSize = new Size(640, 0) };
        var grid = new TableLayoutPanel { ColumnCount = 3, AutoSize = true, Dock = DockStyle.Fill };
        numXtal = new NumericUpDown { Minimum = 10_000_000, Maximum = 40_000_000, Increment = 1000, Width = 140, ThousandsSeparator = true, TextAlign = HorizontalAlignment.Right };
        cbLoad = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList, Width = 140 };
        cbLoad.Items.AddRange(new object[] { "6 pF", "8 pF", "10 pF" });
        numCorr = new NumericUpDown { Minimum = -1_000_000, Maximum = 1_000_000, Increment = 100, Width = 140, ThousandsSeparator = true, TextAlign = HorizontalAlignment.Right };
        AddRow(grid, "Crystal frequency, Hz:", numXtal, "25 MHz on most modules, 27 MHz on some");
        AddRow(grid, "Crystal load capacitance:", cbLoad, "8 pF for the usual 25 MHz module crystal");
        AddRow(grid, "Correction, ppb:", numCorr, "+ = the crystal runs fast. 1000 ppb = 1 ppm = 10 Hz at 10 MHz");
        btnRef = new Button { Text = "Send reference to beacon", AutoSize = true, Margin = new Padding(3, 10, 3, 3) };
        btnRef.Click += async (_, _) => await ApplyReference();
        grid.Controls.Add(btnRef, 1, grid.RowCount++);
        gRef.Controls.Add(grid);
        flow.Controls.Add(gRef);
        numXtal.ValueChanged += (_, _) => { if (!loadingUi) RememberProfile(); };
        cbLoad.SelectedIndexChanged += (_, _) => { if (!loadingUi) RememberProfile(); };
        numCorr.ValueChanged += (_, _) => { if (!loadingUi) RememberProfile(); };

        // --- calibration -------------------------------------------------------------------
        var gCal = new GroupBox { Text = "Frequency calibration", AutoSize = true, Padding = new Padding(10), MinimumSize = new Size(640, 0), Margin = new Padding(3, 14, 3, 3) };
        var cal = new TableLayoutPanel { ColumnCount = 3, AutoSize = true, Dock = DockStyle.Fill };
        var how = new Label
        {
            AutoSize = true,
            MaximumSize = new Size(620, 0),
            Margin = new Padding(3, 3, 3, 10),
            Text = "1. Choose an output that is on the air and press Hold mark: it sends a steady mark carrier.\r\n" +
                   "2. Measure that carrier with a frequency counter, or zero-beat it against a reference on the receiver.\r\n" +
                   "3. Type the measured frequency and press Calculate: the correction is worked out and put above.\r\n" +
                   "4. Send the reference to the beacon, check again, then Run and store.",
        };
        cal.Controls.Add(how, 0, cal.RowCount++);
        cal.SetColumnSpan(how, 3);
        cbCalOut = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList, Width = 140 };
        for (int i = 0; i < BeaconProfile.Count; i++) cbCalOut.Items.Add($"CLK{i}");
        cbCalOut.SelectedIndex = 0;
        var keyButtons = new FlowLayoutPanel { AutoSize = true, WrapContents = false, Margin = new Padding(0) };
        btnCalMark = new Button { Text = "Hold mark", AutoSize = true };
        btnCalRun = new Button { Text = "Run", AutoSize = true };
        btnCalMark.Click += async (_, _) => await KeyBeacon(cbCalOut.SelectedIndex, 1);
        btnCalRun.Click += async (_, _) => await KeyBeacon(cbCalOut.SelectedIndex, 0);
        keyButtons.Controls.AddRange(new Control[] { btnCalMark, btnCalRun });
        AddRow(cal, "Output:", cbCalOut, null);
        cal.Controls.Add(keyButtons, 2, cal.RowCount - 1);
        txtMeasured = new TextBox { Width = 140 };
        btnCalc = new Button { Text = "Calculate", AutoSize = true };
        btnCalc.Click += (_, _) => Calculate();
        AddRow(cal, "Measured mark frequency:", txtMeasured, null);
        cal.Controls.Add(btnCalc, 2, cal.RowCount - 1);
        tip.SetToolTip(txtMeasured, "In MHz (10.000012) or with a unit: 10000012.3 Hz, 10000.0123k");
        lblCalResult = new Label { AutoSize = true, MaximumSize = new Size(620, 0), Margin = new Padding(3, 10, 3, 3) };
        cal.Controls.Add(lblCalResult, 0, cal.RowCount++);
        cal.SetColumnSpan(lblCalResult, 3);
        gCal.Controls.Add(cal);
        flow.Controls.Add(gCal);

        // --- wiring --------------------------------------------------------------------------
        var wiring = new Label
        {
            AutoSize = true,
            ForeColor = Color.DimGray,
            Margin = new Padding(3, 14, 3, 3),
            Text = "Wiring: Nano A4 = SDA, A5 = SCL, 5V / GND to the Si5351 module.  Key outputs: D2 = CLK0, D3 = CLK1, D4 = CLK2\r\n" +
                   "(high during mark - for a PA, sequencer or LED).  The Nano LED follows the first beacon that is on the air.",
        };
        flow.Controls.Add(wiring);

        page.Controls.Add(flow);
        return page;
    }

    private TabPage BuildTerminalPage()
    {
        var page = new TabPage("Terminal") { Padding = new Padding(6), UseVisualStyleBackColor = true };
        txtLog = new TextBox
        {
            Multiline = true,
            ReadOnly = true,
            ScrollBars = ScrollBars.Vertical,
            Dock = DockStyle.Fill,
            Font = new Font("Consolas", 9.5f),
            BackColor = Color.White,
        };
        var bottom = new TableLayoutPanel { Dock = DockStyle.Bottom, ColumnCount = 3, Height = 34 };
        bottom.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
        bottom.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
        bottom.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
        txtCmd = new TextBox { Dock = DockStyle.Fill, Font = new Font("Consolas", 10f) };
        var send = new Button { Text = "Send", AutoSize = true };
        var clear = new Button { Text = "Clear", AutoSize = true };
        send.Click += async (_, _) => await SendTerminal();
        clear.Click += (_, _) => txtLog.Clear();
        txtCmd.KeyDown += async (_, e) =>
        {
            if (e.KeyCode != Keys.Enter) return;
            e.SuppressKeyPress = true;
            await SendTerminal();
        };
        bottom.Controls.Add(txtCmd, 0, 0);
        bottom.Controls.Add(send, 1, 0);
        bottom.Controls.Add(clear, 2, 0);
        page.Controls.Add(txtLog);
        page.Controls.Add(bottom);
        return page;
    }

    private static void AddRow(TableLayoutPanel grid, string label, Control control, string? hint)
    {
        int row = grid.RowCount++;
        grid.Controls.Add(new Label { Text = label, AutoSize = true, Anchor = AnchorStyles.Left, Margin = new Padding(3, 6, 10, 3) }, 0, row);
        grid.Controls.Add(control, 1, row);
        if (hint != null)
            grid.Controls.Add(new Label { Text = hint, AutoSize = true, ForeColor = Color.DimGray, Anchor = AnchorStyles.Left, Margin = new Padding(8, 6, 3, 3) }, 2, row);
    }

    private static Label Lbl(string text) => new() { Text = text, AutoSize = true, Anchor = AnchorStyles.Left, Padding = new Padding(4, 6, 0, 0) };

    protected override void OnFormClosing(FormClosingEventArgs e)
    {
        pollTimer.Stop();
        RememberProfile();
        settings.Port = cbPort.SelectedItem as string ?? settings.Port;
        if (WindowState == FormWindowState.Normal)
        {
            settings.Width = Width;
            settings.Height = Height;
        }
        settings.Save();
        link.Dispose();
        base.OnFormClosing(e);
    }

    // ------------------------------------------------------------------------------------
    //  Connection
    // ------------------------------------------------------------------------------------

    private void RefreshPorts()
    {
        var current = cbPort.SelectedItem as string ?? settings.Port;
        cbPort.Items.Clear();
        cbPort.Items.AddRange(SerialLink.Ports());
        if (cbPort.Items.Contains(current)) cbPort.SelectedItem = current;
        else if (cbPort.Items.Count > 0) cbPort.SelectedIndex = cbPort.Items.Count - 1;
    }

    private async Task FlashFirmware()
    {
        // the port can be open in one program only: let go of it first
        var port = link.IsOpen ? link.PortName : cbPort.SelectedItem as string ?? settings.Port;
        if (link.IsOpen)
        {
            pollTimer.Stop();
            link.Close();
            SetConnected(false, "Disconnected (flashing)");
        }
        using var f = new FlashForm(port);
        if (f.ShowDialog(this) != DialogResult.OK) return;
        Msg($"Firmware flashed on {f.FlashedPort} - connecting...");
        RefreshPorts();
        if (cbPort.Items.Contains(f.FlashedPort)) cbPort.SelectedItem = f.FlashedPort;
        await Task.Delay(500);
        await ToggleConnection();
    }

    private async Task ToggleConnection()
    {
        if (link.IsOpen)
        {
            pollTimer.Stop();
            link.Close();
            SetConnected(false, "Disconnected");
            return;
        }
        if (cbPort.SelectedItem is not string port)
        {
            Msg("Choose a COM port first", true);
            return;
        }
        btnConnect.Enabled = false;
        Msg($"Opening {port} - the Nano restarts, one moment...");
        try
        {
            await link.OpenAsync(port);
        }
        catch (Exception ex)
        {
            btnConnect.Enabled = true;
            Msg($"Cannot open {port}: {ex.Message}", true);
            return;
        }
        btnConnect.Enabled = true;

        var id = await link.SendAsync("ID?");
        var idLine = id.Data.FirstOrDefault(l => l.StartsWith("ID ", StringComparison.Ordinal));
        if (!id.Ok || idLine == null)
        {
            link.Close();
            SetConnected(false, "No answer");
            Msg($"No answer from {port}. Is the SI5351 Beacon firmware on the Nano? (Beacon > Flash firmware to a Nano)", true);
            return;
        }
        // ID SI5351-BEACON <version> <found> <beacons> <textMax>
        var t = idLine.Split(' ');
        if (t.Length < 3 || t[1] != FirmwareName)
        {
            link.Close();
            SetConnected(false, "Wrong firmware");
            Msg($"{port} answers, but not with the SI5351 Beacon firmware ({idLine}). Beacon > Flash firmware to a Nano.", true);
            return;
        }
        bool found = t.Length > 3 && t[3] == "1";
        if (t.Length > 5 && int.TryParse(t[5], out var max))
            foreach (var p in pages) p.SetTextMax(max);
        lblFirmware.Text = $"Firmware {t[1]} {t[2]}";
        settings.Port = port;
        SetConnected(true, $"Connected: {port}");
        stChip.Text = found ? "Si5351 found" : "No Si5351 on I2C 0x60!";
        stChip.ForeColor = found ? Color.DarkGreen : Color.Firebrick;
        await ReadBack();
        if (chkLive.Checked) pollTimer.Start();
    }

    private void SetConnected(bool connected, string text)
    {
        stConn.Text = text;
        btnConnect.Text = connected ? "Disconnect" : "Connect";
        cbPort.Enabled = !connected;
        btnRead.Enabled = btnWrite.Enabled = btnStore.Enabled = connected;
        btnRef.Enabled = btnCalMark.Enabled = btnCalRun.Enabled = connected;
        foreach (var p in pages) p.SetConnected(connected);
        if (!connected)
        {
            pollTimer.Stop();
            lblFirmware.Text = "";
            stChip.Text = "";
        }
    }

    private void OnUnsolicited(string line)
    {
        if (line.StartsWith("READY", StringComparison.Ordinal))
            Msg("The Nano restarted (" + line + ")");
    }

    // ------------------------------------------------------------------------------------
    //  Commands
    // ------------------------------------------------------------------------------------

    /// <summary>Sends one command; null (and the reason in the status bar) when it failed.</summary>
    private async Task<Response?> Run(string command, int timeoutMs = 3000)
    {
        if (!link.IsOpen)
        {
            Msg("Not connected", true);
            return null;
        }
        var r = await link.SendAsync(command, timeoutMs);
        if (!r.Ok)
        {
            Msg($"{command.Split(' ')[0]}: {Explain(r.Error)}", true);
            return null;
        }
        return r;
    }

    private static string Explain(string error) => error switch
    {
        "NODEV" => "no Si5351 found on I2C address 0x60 - check the wiring",
        "VALUE" => "a value is out of range",
        "ARGS" => "a value is missing",
        "LONG" => "the text is too long",
        "CHAR" => "the text holds a character that cannot be sent",
        "OFF" => "that beacon is not on the air",
        "NOCFG" => "no settings stored in the Nano yet",
        "I2C" => "I2C error - check the wiring",
        "TIMEOUT" => "no answer (timeout)",
        _ => error,
    };

    private async Task ReadBack()
    {
        if (busy) return;
        busy = true;
        try
        {
            var r = await Run("CFG?");
            if (r == null) return;
            for (int i = 0; i < plans.Length; i++) plans[i] = null;
            var p = BeaconProfile.FromFirmware(r.Data, plans);
            LoadProfileToUi(p);
            for (int i = 0; i < pages.Length; i++) pages[i].ShowPlan(plans[i]);
            Msg("Settings read from the beacon");
        }
        finally
        {
            busy = false;
        }
    }

    /// <summary>The screen as a profile; null (with a message) when something cannot be read.</summary>
    private BeaconProfile? ReadUi(bool quiet = false)
    {
        var p = new BeaconProfile
        {
            Reference = new ReferenceSettings
            {
                CrystalHz = (long)numXtal.Value,
                Load = cbLoad.SelectedIndex + 1,
                CorrectionPpb = (int)numCorr.Value,
            },
        };
        foreach (var page in pages)
        {
            var b = page.Read(out var error);
            if (b == null)
            {
                if (!quiet)
                {
                    tabs.SelectedTab = page;
                    Msg(error, true);
                }
                return null;
            }
            p.Beacons.Add(b);
        }
        return p;
    }

    private void LoadProfileToUi(BeaconProfile p)
    {
        loadingUi = true;
        try
        {
            numXtal.Value = Math.Clamp(p.Reference.CrystalHz, (long)numXtal.Minimum, (long)numXtal.Maximum);
            cbLoad.SelectedIndex = Math.Clamp(p.Reference.Load, 1, 3) - 1;
            numCorr.Value = Math.Clamp(p.Reference.CorrectionPpb, (int)numCorr.Minimum, (int)numCorr.Maximum);
            for (int i = 0; i < pages.Length; i++) pages[i].LoadSettings(p.Beacons[i]);
        }
        finally
        {
            loadingUi = false;
        }
        RememberProfile();
    }

    private void RememberProfile()
    {
        var p = ReadUi(quiet: true);
        if (p != null) settings.Profile = p;
    }

    private async Task WriteAll()
    {
        if (busy) return;
        var p = ReadUi();
        if (p == null) return;
        busy = true;
        try
        {
            Msg("Writing to the beacon...");
            if (await Run(p.RefCommand(), 5000) == null) return;
            for (int i = 0; i < BeaconProfile.Count; i++)
                if (!await SendBeacon(i, p.Beacons[i])) return;
            if (chkSave.Checked && await Run("SAVE", 10000) == null) return;
            Msg(chkSave.Checked ? "Written and stored in the Nano" : "Written (not stored: gone after a power cycle)");
        }
        finally
        {
            busy = false;
        }
    }

    private async Task<bool> SendBeacon(int i, BeaconSettings b)
    {
        var r = await Run(BeaconProfile.BcnCommand(i, b));
        if (r == null) return false;
        var dummy = BeaconProfile.Default();
        foreach (var l in r.Data) BeaconProfile.ApplyLine(dummy, l, plans);
        if (await Run(BeaconProfile.TextCommand(i, b)) == null) return false;
        pages[i].ShowPlan(plans[i]);
        return true;
    }

    private async Task ApplyBeacon(int i)
    {
        if (busy) return;
        var b = pages[i].Read(out var error);
        if (b == null)
        {
            Msg(error, true);
            return;
        }
        busy = true;
        try
        {
            if (!await SendBeacon(i, b)) return;
            if (chkSave.Checked && await Run("SAVE", 10000) == null) return;
            var state = plans[i]?.StateText ?? "";
            Msg($"CLK{i} sent{(chkSave.Checked ? " and stored" : "")}: {state}");
        }
        finally
        {
            busy = false;
        }
    }

    private async Task ApplyReference()
    {
        if (busy) return;
        var p = ReadUi();
        if (p == null) return;
        busy = true;
        try
        {
            if (await Run(p.RefCommand(), 5000) == null) return;
            // the reference re-plans every output: show what came out
            var r = await Run("CFG?");
            if (r != null)
            {
                var dummy = BeaconProfile.Default();
                foreach (var l in r.Data) BeaconProfile.ApplyLine(dummy, l, plans);
                for (int i = 0; i < pages.Length; i++) pages[i].ShowPlan(plans[i]);
            }
            if (chkSave.Checked && await Run("SAVE", 10000) == null) return;
            Msg("Reference sent" + (chkSave.Checked ? " and stored" : ""));
        }
        finally
        {
            busy = false;
        }
    }

    private async Task KeyBeacon(int i, int mode)
    {
        if (await Run($"KEY {i} {mode}") != null)
            Msg(mode switch { 1 => $"CLK{i}: steady mark", 2 => $"CLK{i}: steady space", _ => $"CLK{i}: beaconing" });
    }

    private async Task Store()
    {
        if (await Run("SAVE", 10000) != null) Msg("Stored in the Nano: it starts with these settings at power-up");
    }

    private void Calculate()
    {
        int i = cbCalOut.SelectedIndex;
        var plan = plans[i];
        if (plan == null || plan.State != PlanInfo.Running || plan.MarkHz <= 0)
        {
            lblCalResult.ForeColor = Color.Firebrick;
            lblCalResult.Text = $"CLK{i} is not on the air in the beacon (read or write the settings first).";
            return;
        }
        if (!Freq.TryParse(txtMeasured.Text, out var measured) || measured <= 0)
        {
            lblCalResult.ForeColor = Color.Firebrick;
            lblCalResult.Text = "Type the measured frequency, e.g. 10.000012 (MHz) or 10000012.3 Hz.";
            return;
        }
        double ratio = measured / plan.MarkHz;
        if (Math.Abs(ratio - 1) > 0.001)
        {
            lblCalResult.ForeColor = Color.Firebrick;
            lblCalResult.Text = $"The measurement is more than 1000 ppm away from {Freq.Hz(plan.MarkHz)}: wrong output or wrong number?";
            return;
        }
        // the beacon assumed crystal x (1 + old); really it is crystal x (1 + old) x measured / expected
        int old = (int)numCorr.Value;
        double corr = ((1 + old * 1e-9) * ratio - 1) * 1e9;
        int ppb = (int)Math.Round(Math.Clamp(corr, (double)numCorr.Minimum, (double)numCorr.Maximum));
        numCorr.Value = ppb;
        lblCalResult.ForeColor = Color.DarkGreen;
        lblCalResult.Text = string.Format(Inv,
            "Expected {0}, measured {1}: {2:+0.000;-0.000} ppm off.  Correction {3} -> {4} ppb.  Press \"Send reference to beacon\".",
            Freq.Hz(plan.MarkHz), Freq.Hz(measured), (ratio - 1) * 1e6, old, ppb);
    }

    private async Task PollStatus()
    {
        if (polling || busy || !link.IsOpen) return;
        polling = true;
        try
        {
            var r = await link.SendAsync("STATUS?", 1500, log: false);
            if (!r.Ok) return;
            foreach (var line in r.Data)
            {
                var t = line.Split(' ');
                if (t[0] == "RUN" && t.Length >= 7 && int.TryParse(t[1], out var i) && i >= 0 && i < pages.Length)
                    pages[i].SetLive(t);
                else if (t[0] == "STATUS" && t.Length >= 5)
                {
                    // STATUS found sysinit lolA lolB losXtal keyErrors
                    if (t[1] != "1") { stChip.Text = "No Si5351 on I2C 0x60!"; stChip.ForeColor = Color.Firebrick; }
                    else if (t[5] == "1") { stChip.Text = "Si5351: no crystal signal!"; stChip.ForeColor = Color.Firebrick; }
                    else if (t[3] == "1" || t[4] == "1") { stChip.Text = "Si5351: PLL not locked"; stChip.ForeColor = Color.DarkOrange; }
                    else if (t.Length > 6 && t[6] != "0") { stChip.Text = $"Si5351: {t[6]} I2C errors while keying"; stChip.ForeColor = Color.DarkOrange; }
                    else { stChip.Text = "Si5351 OK, PLL locked"; stChip.ForeColor = Color.DarkGreen; }
                }
            }
        }
        finally
        {
            polling = false;
        }
    }

    private async Task SendTerminal()
    {
        var cmd = txtCmd.Text.Trim();
        if (cmd.Length == 0) return;
        txtCmd.Clear();
        if (!link.IsOpen)
        {
            LogLine("!", "not connected");
            return;
        }
        await link.SendAsync(cmd, 10000);
    }

    // ------------------------------------------------------------------------------------
    //  Profiles
    // ------------------------------------------------------------------------------------

    private void OpenProfile()
    {
        using var dlg = new OpenFileDialog
        {
            Filter = "Beacon profile (*.beacon.json)|*.beacon.json|All files (*.*)|*.*",
            InitialDirectory = Directory.Exists(settings.LastProfileFolder) ? settings.LastProfileFolder : "",
        };
        if (dlg.ShowDialog(this) != DialogResult.OK) return;
        try
        {
            LoadProfileToUi(BeaconProfile.FromJson(File.ReadAllText(dlg.FileName)));
            settings.LastProfileFolder = Path.GetDirectoryName(dlg.FileName) ?? "";
            for (int i = 0; i < pages.Length; i++) pages[i].ShowPlan(null);
            Msg($"Profile opened: {Path.GetFileName(dlg.FileName)} - press \"Write all to beacon\" to use it");
        }
        catch (Exception ex)
        {
            Msg("Cannot open the profile: " + ex.Message, true);
        }
    }

    private void SaveProfile()
    {
        var p = ReadUi();
        if (p == null) return;
        using var dlg = new SaveFileDialog
        {
            Filter = "Beacon profile (*.beacon.json)|*.beacon.json",
            FileName = "beacon.beacon.json",
            InitialDirectory = Directory.Exists(settings.LastProfileFolder) ? settings.LastProfileFolder : "",
        };
        if (dlg.ShowDialog(this) != DialogResult.OK) return;
        try
        {
            File.WriteAllText(dlg.FileName, p.ToJson());
            settings.LastProfileFolder = Path.GetDirectoryName(dlg.FileName) ?? "";
            Msg($"Profile saved: {Path.GetFileName(dlg.FileName)}");
        }
        catch (Exception ex)
        {
            Msg("Cannot save the profile: " + ex.Message, true);
        }
    }

    // ------------------------------------------------------------------------------------
    //  Small helpers
    // ------------------------------------------------------------------------------------

    private void LogLine(string dir, string text)
    {
        if (txtLog.TextLength > 200_000) txtLog.Text = txtLog.Text[^100_000..];
        txtLog.AppendText($"{DateTime.Now:HH:mm:ss.fff} {dir} {text}\r\n");
    }

    private void Msg(string text, bool error = false)
    {
        stMsg.Text = text;
        stMsg.ForeColor = error ? Color.Firebrick : SystemColors.ControlText;
    }

    private void BeginUi(Action a)
    {
        if (IsDisposed || !IsHandleCreated) return;
        try { BeginInvoke(a); } catch (InvalidOperationException) { }
    }
}
