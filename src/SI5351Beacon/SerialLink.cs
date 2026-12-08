using System.IO.Ports;
using System.Text;

namespace SI5351Beacon;

/// <summary>Answer of the firmware to one command: data lines, then one final OK / ERR line.</summary>
public sealed class Response
{
    public bool Ok { get; init; }
    public string Final { get; init; } = "";
    public List<string> Data { get; } = new();

    /// <summary>The reason after "ERR " (empty when OK).</summary>
    public string Error => Ok ? "" : (Final.Length > 4 ? Final[4..] : Final);

    public static Response Fail(string why) => new() { Ok = false, Final = "ERR " + why };
}

/// <summary>
/// The serial link to the Nano. One command at a time: SendAsync waits for the final
/// OK / ERR line of the firmware. Lines that come without a command (READY at boot)
/// are passed on through <see cref="Unsolicited"/>. Commands sent with log = false
/// (status polling) and their answers do not appear in <see cref="Traffic"/>.
/// </summary>
public sealed class SerialLink : IDisposable
{
    public const int Baud = 38400;   // 115200 is 2.1 % off on a 16 MHz Nano: CH340 adapters drop characters

    private SerialPort? port;
    private readonly SemaphoreSlim gate = new(1, 1);
    private readonly object sync = new();
    private readonly StringBuilder rx = new();
    private TaskCompletionSource<Response>? pending;
    private Response? collecting;
    private volatile bool quiet;   // the command that is out is not logged (status polling)

    /// <summary>Every line that goes out ("&gt;") or comes in ("&lt;").</summary>
    public event Action<string, string>? Traffic;
    public event Action<string>? Unsolicited;
    public event Action? Lost;

    public bool IsOpen => port?.IsOpen == true;
    public string PortName => port?.PortName ?? "";

    public static string[] Ports()
    {
        var names = SerialPort.GetPortNames().Distinct().ToList();
        names.Sort((a, b) => PortNumber(a).CompareTo(PortNumber(b)));
        return names.ToArray();
    }

    private static int PortNumber(string name) =>
        int.TryParse(new string(name.Where(char.IsDigit).ToArray()), out var n) ? n : 0;

    /// <summary>
    /// Opens the port. The Nano resets when DTR goes high; the firmware then sends
    /// "READY ..." - wait for it (at most a few seconds) so the first command is not lost.
    /// </summary>
    public async Task OpenAsync(string name)
    {
        Close();
        var ready = new TaskCompletionSource<string>(TaskCreationOptions.RunContinuationsAsynchronously);
        void OnReady(string l) { if (l.StartsWith("READY", StringComparison.Ordinal)) ready.TrySetResult(l); }
        Unsolicited += OnReady;
        try
        {
            port = new SerialPort(name, Baud, Parity.None, 8, StopBits.One)
            {
                NewLine = "\n",
                Encoding = Encoding.ASCII,
                DtrEnable = true,
                RtsEnable = false,
                ReadTimeout = 500,
                WriteTimeout = 1000,
            };
            port.DataReceived += OnData;
            port.ErrorReceived += (_, _) => { };
            port.Open();
            await Task.WhenAny(ready.Task, Task.Delay(3500));
        }
        finally
        {
            Unsolicited -= OnReady;
        }
    }

    public void Close()
    {
        var p = port;
        port = null;
        if (p == null) return;
        try { p.DataReceived -= OnData; if (p.IsOpen) p.Close(); } catch { }
        p.Dispose();
        lock (sync)
        {
            pending?.TrySetResult(Response.Fail("CLOSED"));
            pending = null;
            collecting = null;
            rx.Clear();
        }
    }

    public async Task<Response> SendAsync(string command, int timeoutMs = 3000, bool log = true)
    {
        await gate.WaitAsync();
        try
        {
            var p = port;
            if (p == null || !p.IsOpen) return Response.Fail("NOT CONNECTED");

            var tcs = new TaskCompletionSource<Response>(TaskCreationOptions.RunContinuationsAsynchronously);
            lock (sync)
            {
                pending = tcs;
                collecting = new Response();
            }
            quiet = !log;
            if (log) Traffic?.Invoke(">", command);
            try
            {
                p.Write(command + "\n");
            }
            catch (Exception ex)
            {
                lock (sync) { pending = null; collecting = null; }
                Lost?.Invoke();
                return Response.Fail("WRITE " + ex.Message);
            }

            var done = await Task.WhenAny(tcs.Task, Task.Delay(timeoutMs));
            if (done != tcs.Task)
            {
                lock (sync) { pending = null; collecting = null; }
                Traffic?.Invoke("!", "timeout: " + command);
                return Response.Fail("TIMEOUT");
            }
            return tcs.Task.Result;
        }
        finally
        {
            gate.Release();
        }
    }

    private void OnData(object sender, SerialDataReceivedEventArgs e)
    {
        string chunk;
        try
        {
            var p = port;
            if (p == null || !p.IsOpen) return;
            chunk = p.ReadExisting();
        }
        catch
        {
            Lost?.Invoke();
            return;
        }

        var lines = new List<string>();
        lock (sync)
        {
            rx.Append(chunk);
            while (true)
            {
                var s = rx.ToString();
                int nl = s.IndexOf('\n');
                if (nl < 0) break;
                lines.Add(s[..nl].TrimEnd('\r'));
                rx.Remove(0, nl + 1);
            }
        }

        foreach (var line in lines)
        {
            if (line.Length == 0) continue;
            if (!quiet || pending == null) Traffic?.Invoke("<", line);
            TaskCompletionSource<Response>? finish = null;
            Response? result = null;
            bool unsolicited = false;
            lock (sync)
            {
                if (pending == null || collecting == null)
                {
                    unsolicited = true;
                }
                else if (line == "OK" || line.StartsWith("OK ", StringComparison.Ordinal) ||
                         line.StartsWith("ERR", StringComparison.Ordinal))
                {
                    result = new Response { Ok = line.StartsWith("OK", StringComparison.Ordinal), Final = line };
                    result.Data.AddRange(collecting.Data);
                    finish = pending;
                    pending = null;
                    collecting = null;
                }
                else if (line.StartsWith("READY", StringComparison.Ordinal))
                {
                    unsolicited = true;   // the Nano was reset while a command was out
                }
                else
                {
                    collecting.Data.Add(line);
                }
            }
            if (unsolicited) Unsolicited?.Invoke(line);
            finish?.TrySetResult(result!);
        }
    }

    public void Dispose()
    {
        Close();
        gate.Dispose();
    }
}
