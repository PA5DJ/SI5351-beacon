using System.Diagnostics;

namespace SI5351Beacon;

/// <summary>About: the version, the author (Björn Pasteuning - PA5DJ), the two websites and the libraries used.</summary>
public sealed class AboutForm : Form
{
    public const string Author = "Björn Pasteuning - PA5DJ";
    private static readonly string[] Sites = { "https://www.pa5dj.nl", "https://www.ham4life.com" };

    public AboutForm()
    {
        Text = "About " + MainForm.AppName;
        Icon = Program.AppIcon();
        Font = new Font("Segoe UI", 9f);
        AutoScaleMode = AutoScaleMode.Dpi;
        FormBorderStyle = FormBorderStyle.FixedDialog;
        MaximizeBox = false;
        MinimizeBox = false;
        ShowInTaskbar = false;
        StartPosition = FormStartPosition.CenterParent;
        AutoSize = true;
        AutoSizeMode = AutoSizeMode.GrowAndShrink;
        Padding = new Padding(16);

        var flow = new FlowLayoutPanel
        {
            FlowDirection = FlowDirection.TopDown,
            WrapContents = false,
            AutoSize = true,
            AutoSizeMode = AutoSizeMode.GrowAndShrink,
            Dock = DockStyle.Fill,
        };

        var head = new FlowLayoutPanel { AutoSize = true, WrapContents = false, Margin = new Padding(0, 0, 0, 10) };
        var icon = Program.AppIcon();
        if (icon != null)
            head.Controls.Add(new PictureBox
            {
                Image = new Icon(icon, 48, 48).ToBitmap(),
                SizeMode = PictureBoxSizeMode.Zoom,
                Size = new Size(48, 48),
                Margin = new Padding(0, 0, 12, 0),
            });
        var titles = new FlowLayoutPanel { FlowDirection = FlowDirection.TopDown, AutoSize = true, WrapContents = false };
        titles.Controls.Add(new Label { Text = MainForm.AppName, AutoSize = true, Font = new Font("Segoe UI", 16f, FontStyle.Bold) });
        titles.Controls.Add(new Label { Text = "Version " + MainForm.Version, AutoSize = true, ForeColor = Color.DimGray });
        head.Controls.Add(titles);
        flow.Controls.Add(head);

        flow.Controls.Add(new Label
        {
            Text = "Up to three CW beacons (FSK mark / space or on / off keying) on the outputs\r\n" +
                   "of a Si5351A, driven by an Arduino Nano running the SI5351 Beacon firmware.\r\n" +
                   "Set it up once from this program; the Nano then runs on its own.",
            AutoSize = true,
            Margin = new Padding(3, 0, 3, 12),
        });

        flow.Controls.Add(new Label { Text = "Developed by " + Author, AutoSize = true, Font = new Font("Segoe UI", 10f, FontStyle.Bold) });
        foreach (var url in Sites)
        {
            var link = new LinkLabel { Text = url.Replace("https://", ""), AutoSize = true, Font = new Font("Segoe UI", 10f) };
            link.LinkClicked += (_, _) => Open(url);
            flow.Controls.Add(link);
        }

        flow.Controls.Add(new Label
        {
            Text = "The firmware is built on the Arduino AVR core (LGPL-2.1).",
            AutoSize = true,
            ForeColor = Color.DimGray,
            Margin = new Padding(3, 14, 3, 12),
        });

        var ok = new Button { Text = "OK", DialogResult = DialogResult.OK, Width = 90, Anchor = AnchorStyles.Right };
        AcceptButton = ok;
        CancelButton = ok;
        flow.Controls.Add(ok);

        Controls.Add(flow);
    }

    private static void Open(string url)
    {
        try
        {
            Process.Start(new ProcessStartInfo(url) { UseShellExecute = true });
        }
        catch
        {
            // no browser: nothing to do
        }
    }
}
