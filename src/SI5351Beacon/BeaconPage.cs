using System.Globalization;

namespace SI5351Beacon;

/// <summary>
/// The tab of one beacon (one output): frequency, shift, keying, speed, text, carrier and pause,
/// what the firmware made of it and what it is sending right now.
/// </summary>
public sealed class BeaconPage : TabPage
{
    public int Index { get; }

    /// <summary>Something on the page was changed by the user.</summary>
    public event Action? Changed;
    /// <summary>"Send to beacon" for this output only.</summary>
    public event Func<Task>? ApplyRequested;
    /// <summary>KEY i n: 0 = run, 1 = hold mark, 2 = hold space.</summary>
    public event Func<int, Task>? KeyRequested;

    private readonly CheckBox chkEnabled;
    private readonly ComboBox cbMode;
    private readonly TextBox txtFreq;
    private readonly Label lblFreq;
    private readonly NumericUpDown numShift;
    private readonly Label lblSpace;
    private readonly ComboBox cbDrive;
    private readonly NumericUpDown numWpm;
    private readonly NumericUpDown numCarrier;
    private readonly NumericUpDown numPause;
    private readonly TextBox txtText;
    private readonly Label lblCount;
    private readonly TextBox txtMorse;
    private readonly Label lblCycle;
    private readonly Label lblPlan;
    private readonly Label lblLive;
    private readonly Button btnApply, btnMark, btnSpace, btnRun;

    private bool loading;
    private int textMax = BeaconProfile.TextMax;
    private string liveText = "";

    private static readonly CultureInfo Inv = CultureInfo.InvariantCulture;

    public BeaconPage(int index, ToolTip tip)
    {
        Index = index;
        Text = $"CLK{index}";
        Padding = new Padding(10);
        UseVisualStyleBackColor = true;
        AutoScroll = true;

        var grid = new TableLayoutPanel
        {
            Dock = DockStyle.Fill,
            ColumnCount = 3,
            AutoSize = true,
        };
        grid.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
        grid.ColumnStyles.Add(new ColumnStyle(SizeType.Absolute, 260));
        grid.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));

        chkEnabled = new CheckBox
        {
            Text = $"Beacon on output CLK{index}",
            AutoSize = true,
            Font = new Font(Font.FontFamily, 10f, FontStyle.Bold),
            Margin = new Padding(3, 3, 3, 10),
        };
        grid.Controls.Add(chkEnabled, 0, grid.RowCount++);
        grid.SetColumnSpan(chkEnabled, 3);

        cbMode = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList, Dock = DockStyle.Fill };
        cbMode.Items.AddRange(new object[] { "FSK (F1A) - mark / space", "On / off keying (A1A)" });
        Row(grid, "Keying:", cbMode, Hint("FSK: the carrier is always on, mark and space are two frequencies."));
        tip.SetToolTip(cbMode, "FSK: a signal is always in the air - mark on the set frequency, space on frequency + shift.\r\n" +
                               "On / off: the output is switched on for mark and off for space.");

        txtFreq = new TextBox { Dock = DockStyle.Fill };
        lblFreq = Hint("");
        Row(grid, "Mark frequency:", txtFreq, lblFreq);
        tip.SetToolTip(txtFreq, "10.368 = MHz, also 10368k, 136.5k, 10368000 Hz. 8 kHz .. 200 MHz.\r\n" +
                                "Above 112.5 MHz the output needs PLL B: only one output can be that high.");

        numShift = new NumericUpDown { Minimum = -100000, Maximum = 100000, DecimalPlaces = 2, Increment = 10, Dock = DockStyle.Fill, TextAlign = HorizontalAlignment.Right };
        lblSpace = Hint("");
        Row(grid, "Shift (space - mark), Hz:", numShift, lblSpace);
        tip.SetToolTip(numShift, "Space frequency = mark + shift. Negative: space below mark.");

        cbDrive = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList, Dock = DockStyle.Fill };
        cbDrive.Items.AddRange(new object[] { "2 mA", "4 mA", "6 mA", "8 mA" });
        Row(grid, "Output drive:", cbDrive, Hint("8 mA is about +10 dBm into 50 ohm"));

        numWpm = new NumericUpDown { Minimum = 5, Maximum = 60, Dock = DockStyle.Fill, TextAlign = HorizontalAlignment.Right };
        Row(grid, "Speed, WPM:", numWpm, Hint("dot length = 1200 / WPM ms (PARIS)"));

        numCarrier = new NumericUpDown { Minimum = 0, Maximum = 255, Dock = DockStyle.Fill, TextAlign = HorizontalAlignment.Right };
        Row(grid, "Long carrier after the text, s:", numCarrier, Hint("steady mark, e.g. for signal reports; 0 = none"));

        numPause = new NumericUpDown { Minimum = 0, Maximum = 255, Dock = DockStyle.Fill, TextAlign = HorizontalAlignment.Right };
        Row(grid, "Pause before the next round, s:", numPause, Hint("space (FSK) or silence (on / off)"));

        txtText = new TextBox
        {
            Multiline = true,
            Height = 70,
            Dock = DockStyle.Fill,
            CharacterCasing = CharacterCasing.Upper,
            ScrollBars = ScrollBars.Vertical,
            Font = new Font("Consolas", 11f),
            MaxLength = textMax,
        };
        var textLabel = new Label { Text = "Text:", AutoSize = true, Anchor = AnchorStyles.Left | AnchorStyles.Top, Margin = new Padding(3, 8, 3, 3) };
        int row = grid.RowCount++;
        grid.Controls.Add(textLabel, 0, row);
        grid.Controls.Add(txtText, 1, row);
        grid.SetColumnSpan(txtText, 2);
        tip.SetToolTip(txtText, "Characters: " + Morse.Allowed + "\r\nWrite a prosign between < and >, e.g. <AR> <SK> <BT>.");

        lblCount = Hint("");
        row = grid.RowCount++;
        grid.Controls.Add(lblCount, 1, row);
        grid.SetColumnSpan(lblCount, 2);

        txtMorse = new TextBox
        {
            Multiline = true,
            ReadOnly = true,
            Height = 46,
            Dock = DockStyle.Fill,
            Font = new Font("Consolas", 10f),
            ScrollBars = ScrollBars.Vertical,
            BorderStyle = BorderStyle.FixedSingle,
            TabStop = false,
        };
        row = grid.RowCount++;
        grid.Controls.Add(new Label { Text = "Morse:", AutoSize = true, Anchor = AnchorStyles.Left | AnchorStyles.Top, Margin = new Padding(3, 6, 3, 3) }, 0, row);
        grid.Controls.Add(txtMorse, 1, row);
        grid.SetColumnSpan(txtMorse, 2);

        lblCycle = Hint("");
        row = grid.RowCount++;
        grid.Controls.Add(lblCycle, 1, row);
        grid.SetColumnSpan(lblCycle, 2);

        var buttons = new FlowLayoutPanel { AutoSize = true, WrapContents = true, Dock = DockStyle.Fill, Margin = new Padding(0, 10, 0, 6) };
        btnApply = new Button { Text = $"Send CLK{index} to beacon", AutoSize = true };
        btnMark = new Button { Text = "Hold mark", AutoSize = true };
        btnSpace = new Button { Text = "Hold space", AutoSize = true };
        btnRun = new Button { Text = "Run (start text)", AutoSize = true };
        tip.SetToolTip(btnApply, "Sends the settings of this output to the beacon (and stores them when\r\n" +
                                 "'Store in the Nano' is ticked at the bottom).");
        tip.SetToolTip(btnMark, "Steady mark carrier: to measure the frequency or tune a PA. Not stored.");
        tip.SetToolTip(btnSpace, "Steady space frequency. Not stored.");
        tip.SetToolTip(btnRun, "Back to beaconing, from the start of the text.");
        btnApply.Click += async (_, _) => { if (ApplyRequested != null) await ApplyRequested(); };
        btnMark.Click += async (_, _) => { if (KeyRequested != null) await KeyRequested(1); };
        btnSpace.Click += async (_, _) => { if (KeyRequested != null) await KeyRequested(2); };
        btnRun.Click += async (_, _) => { if (KeyRequested != null) await KeyRequested(0); };
        buttons.Controls.AddRange(new Control[] { btnApply, btnMark, btnSpace, btnRun });
        row = grid.RowCount++;
        grid.Controls.Add(buttons, 0, row);
        grid.SetColumnSpan(buttons, 3);

        lblPlan = new Label { AutoSize = true, Margin = new Padding(3, 4, 3, 3) };
        row = grid.RowCount++;
        grid.Controls.Add(lblPlan, 0, row);
        grid.SetColumnSpan(lblPlan, 3);

        lblLive = new Label { AutoSize = true, Font = new Font("Consolas", 10f), Margin = new Padding(3, 6, 3, 3) };
        row = grid.RowCount++;
        grid.Controls.Add(lblLive, 0, row);
        grid.SetColumnSpan(lblLive, 3);

        Controls.Add(grid);

        chkEnabled.CheckedChanged += (_, _) => OnEdited();
        cbMode.SelectedIndexChanged += (_, _) => OnEdited();
        txtFreq.TextChanged += (_, _) => OnEdited();
        numShift.ValueChanged += (_, _) => OnEdited();
        cbDrive.SelectedIndexChanged += (_, _) => OnEdited();
        numWpm.ValueChanged += (_, _) => OnEdited();
        numCarrier.ValueChanged += (_, _) => OnEdited();
        numPause.ValueChanged += (_, _) => OnEdited();
        txtText.KeyPress += (_, e) =>
        {
            if (!char.IsControl(e.KeyChar) && !Morse.IsValid(e.KeyChar)) { e.Handled = true; System.Media.SystemSounds.Beep.Play(); }
        };
        txtText.TextChanged += (_, _) =>
        {
            // pasted text: drop what cannot be sent, no line breaks
            var clean = Morse.Clean(txtText.Text.Replace("\r\n", " ").Replace('\n', ' '));
            if (clean.Length > textMax) clean = clean[..textMax];
            if (clean != txtText.Text)
            {
                int pos = Math.Min(txtText.SelectionStart, clean.Length);
                txtText.Text = clean;
                txtText.SelectionStart = pos;
                return;
            }
            OnEdited();
        };

        SetLive(null);
        ShowPlan(null);
    }

    private static Label Hint(string text) => new()
    {
        Text = text,
        AutoSize = true,
        ForeColor = Color.DimGray,
        Anchor = AnchorStyles.Left,
        Margin = new Padding(8, 6, 3, 3),
    };

    private static void Row(TableLayoutPanel grid, string label, Control control, Control? hint)
    {
        int row = grid.RowCount++;
        grid.Controls.Add(new Label { Text = label, AutoSize = true, Anchor = AnchorStyles.Left, Margin = new Padding(3, 6, 10, 3) }, 0, row);
        control.Margin = new Padding(3, 3, 3, 3);
        grid.Controls.Add(control, 1, row);
        if (hint != null) grid.Controls.Add(hint, 2, row);
    }

    /// <summary>The longest text the firmware takes (from its ID line).</summary>
    public void SetTextMax(int max)
    {
        textMax = Math.Max(1, max);
        txtText.MaxLength = textMax;
    }

    public void SetConnected(bool connected)
    {
        btnApply.Enabled = btnMark.Enabled = btnSpace.Enabled = btnRun.Enabled = connected;
        if (!connected) SetLive(null);
    }

    public void LoadSettings(BeaconSettings b)
    {
        loading = true;
        try
        {
            chkEnabled.Checked = b.Enabled;
            cbMode.SelectedIndex = b.Mode == KeyMode.Ook ? 1 : 0;
            txtFreq.Text = Freq.Mhz(b.FrequencyHz);
            numShift.Value = (decimal)Math.Clamp(b.ShiftHz, -100000, 100000);
            cbDrive.SelectedIndex = Math.Clamp(b.Drive, 0, 3);
            numWpm.Value = Math.Clamp(b.Wpm, 5, 60);
            numCarrier.Value = Math.Clamp(b.CarrierSeconds, 0, 255);
            numPause.Value = Math.Clamp(b.PauseSeconds, 0, 255);
            txtText.Text = Morse.Clean(b.Text ?? "");
        }
        finally
        {
            loading = false;
        }
        UpdateInfo();
    }

    /// <summary>The settings on the page; null (and a message) when the frequency cannot be read.</summary>
    public BeaconSettings? Read(out string error)
    {
        error = "";
        if (!Freq.TryParse(txtFreq.Text, out var hz) || hz < 8000 || hz > 200e6)
        {
            error = $"CLK{Index}: frequency \"{txtFreq.Text}\" is not valid (8 kHz .. 200 MHz).";
            return null;
        }
        var shift = (double)numShift.Value;
        if (cbMode.SelectedIndex == 0 && (hz + shift < 8000 || hz + shift > 200e6))
        {
            error = $"CLK{Index}: the space frequency is outside 8 kHz .. 200 MHz.";
            return null;
        }
        return new BeaconSettings
        {
            Enabled = chkEnabled.Checked,
            Mode = cbMode.SelectedIndex == 1 ? KeyMode.Ook : KeyMode.Fsk,
            FrequencyHz = hz,
            ShiftHz = shift,
            Drive = Math.Max(0, cbDrive.SelectedIndex),
            Wpm = (int)numWpm.Value,
            CarrierSeconds = (int)numCarrier.Value,
            PauseSeconds = (int)numPause.Value,
            Text = txtText.Text,
        };
    }

    private void OnEdited()
    {
        UpdateInfo();
        if (!loading) Changed?.Invoke();
    }

    private void UpdateInfo()
    {
        bool fsk = cbMode.SelectedIndex != 1;
        numShift.Enabled = fsk;
        bool okFreq = Freq.TryParse(txtFreq.Text, out var hz) && hz >= 8000 && hz <= 200e6;
        txtFreq.BackColor = okFreq ? SystemColors.Window : Color.MistyRose;
        lblFreq.Text = okFreq ? Freq.Hz(hz) + (hz > 112.5e6 ? "  (PLL B)" : "") : "8 kHz .. 200 MHz";
        lblSpace.Text = !fsk ? "not used with on / off keying"
                      : okFreq ? "space = " + Freq.Hz(hz + (double)numShift.Value) : "";

        lblCount.Text = $"{txtText.Text.Length} / {textMax} characters - " + Morse.Allowed;
        txtMorse.Text = Morse.ToMorse(txtText.Text);
        var (t, c, p) = Morse.Cycle(txtText.Text, (int)numWpm.Value, (int)numCarrier.Value, (int)numPause.Value);
        lblCycle.Text = string.Format(Inv, "One round: {0:0.0} s  (text {1:0.0} s + carrier {2:0} s + pause {3:0.0} s)", t + c + p, t, c, p);
    }

    /// <summary>What the firmware made of this beacon (PLAN line), or null when not known.</summary>
    public void ShowPlan(PlanInfo? plan)
    {
        if (plan == null)
        {
            lblPlan.Text = "In the beacon: not read yet";
            lblPlan.ForeColor = Color.DimGray;
            return;
        }
        if (plan.State == PlanInfo.Running)
        {
            bool fsk = cbMode.SelectedIndex != 1;
            lblPlan.Text = "In the beacon: on the air" + (plan.PllB ? " (PLL B)" : "") +
                           "  -  mark " + Freq.Hz(plan.MarkHz) + (fsk ? "   space " + Freq.Hz(plan.SpaceHz) : "") +
                           "   (as made by the Si5351, with the correction)";
            lblPlan.ForeColor = Color.DarkGreen;
        }
        else
        {
            lblPlan.Text = "In the beacon: " + plan.StateText;
            lblPlan.ForeColor = plan.State == PlanInfo.Off ? Color.DimGray : Color.Firebrick;
        }
    }

    /// <summary>Live state from STATUS? (RUN line): null = unknown.</summary>
    public void SetLive(string[]? run)
    {
        // RUN i state hold key stage pos
        if (run == null || run.Length < 7)
        {
            lblLive.Text = "";
            liveText = "";
            return;
        }
        int state = int.Parse(run[2], Inv);
        int hold = int.Parse(run[3], Inv);
        bool key = run[4] == "1";
        int stage = int.Parse(run[5], Inv);
        int pos = int.Parse(run[6], Inv);
        if (state != PlanInfo.Running)
        {
            lblLive.Text = "";
            lblLive.BackColor = Color.Transparent;
            return;
        }
        string what = hold == 1 ? "HOLD MARK " : hold == 2 ? "HOLD SPACE" :
                      stage == 0 ? "text      " : stage == 1 ? "carrier   " : "pause     ";
        string k = key ? "MARK " : (cbMode.SelectedIndex == 1 ? "off  " : "SPACE");
        string text = txtText.Text;
        liveText = hold == 0 && stage == 0 && pos > 0 && pos <= text.Length
            ? text[..(pos - 1)] + "[" + text[pos - 1] + "]" + text[pos..]
            : "";
        lblLive.Text = $" {k}  {what} {liveText} ";
        lblLive.BackColor = key ? Color.FromArgb(255, 236, 150) : Color.FromArgb(220, 230, 245);
    }

}
