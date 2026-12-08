using System.IO.Ports;

namespace SI5351Beacon;

/// <summary>An Intel HEX file as one flash image (gaps filled with 0xFF).</summary>
public sealed class HexImage
{
    public byte[] Data { get; }
    public int Length { get; }

    private HexImage(byte[] data, int length)
    {
        Data = data;
        Length = length;
    }

    public static HexImage Load(string path, int maxSize)
    {
        var data = Enumerable.Repeat((byte)0xFF, maxSize).ToArray();
        int top = 0, upper = 0, lineNo = 0;
        foreach (var raw in File.ReadLines(path))
        {
            lineNo++;
            var line = raw.Trim();
            if (line.Length == 0) continue;
            if (line[0] != ':' || line.Length < 11 || (line.Length - 1) % 2 != 0)
                throw new InvalidDataException($"Line {lineNo}: not an Intel HEX record.");
            var bytes = Convert.FromHexString(line.AsSpan(1));
            int count = bytes[0];
            if (bytes.Length != count + 5) throw new InvalidDataException($"Line {lineNo}: wrong length.");
            byte sum = 0;
            foreach (var b in bytes) sum += b;
            if (sum != 0) throw new InvalidDataException($"Line {lineNo}: checksum error.");
            int addr = (bytes[1] << 8) | bytes[2];
            switch (bytes[3])
            {
                case 0x00:
                    int start = upper + addr;
                    if (start + count > maxSize)
                        throw new InvalidDataException($"The firmware does not fit: it goes up to 0x{start + count:X}, the flash ends at 0x{maxSize:X}.");
                    Array.Copy(bytes, 4, data, start, count);
                    top = Math.Max(top, start + count);
                    break;
                case 0x01:
                    return new HexImage(data, top);
                case 0x02:
                    upper = ((bytes[4] << 8) | bytes[5]) << 4;
                    break;
                case 0x04:
                    upper = ((bytes[4] << 8) | bytes[5]) << 16;
                    break;
            }
        }
        return new HexImage(data, top);
    }
}

/// <summary>
/// Flashes an ATmega328P through the Arduino bootloader (STK500 version 1, what avrdude calls "-c arduino"):
/// reset with DTR, sync, write the pages, read them back to verify. The EEPROM (the beacon settings) is not touched.
/// Old Nano bootloader (ATmegaBOOT) at 57600 baud, new one (Optiboot) at 115200.
/// </summary>
public sealed class Stk500Flasher
{
    public const int FlashSize = 32768;
    public const int BootloaderSize = 2048;          // the largest (old) bootloader: the program must stay below it
    private const int PageSize = 128;
    private static readonly byte[] Signature328P = { 0x1E, 0x95, 0x0F };

    private const byte InSync = 0x14, Ok = 0x10, Eop = 0x20;

    /// <summary>A line for the log.</summary>
    public event Action<string>? Log;
    /// <summary>Progress 0..100.</summary>
    public event Action<int>? Progress;

    /// <summary>Flashes and verifies; baud 0 = try the old bootloader, then the new one.</summary>
    public void Flash(string portName, HexImage image, int baud, CancellationToken ct)
    {
        if (image.Length == 0) throw new InvalidDataException("The HEX file holds no data.");
        if (image.Length > FlashSize - BootloaderSize)
            throw new InvalidDataException($"The firmware ({image.Length} bytes) does not fit next to the bootloader.");

        var bauds = baud == 0 ? new[] { 57600, 115200 } : new[] { baud };
        Exception? last = null;
        foreach (var b in bauds)
        {
            ct.ThrowIfCancellationRequested();
            Log?.Invoke($"Bootloader at {b} baud ({(b == 57600 ? "old Nano bootloader" : "new bootloader, Optiboot")})...");
            using var port = new SerialPort(portName, b, Parity.None, 8, StopBits.One)
            {
                ReadTimeout = 400,
                WriteTimeout = 1000,
                DtrEnable = false,
                RtsEnable = false,
            };
            port.Open();
            try
            {
                if (!Sync(port, ct))
                {
                    last = new IOException("no answer from the bootloader");
                    Log?.Invoke("  no answer.");
                    continue;
                }
                Log?.Invoke("  bootloader answers.");
                Program(port, image, ct);
                return;
            }
            finally
            {
                try { port.Close(); } catch { }
            }
        }
        throw new IOException("The bootloader does not answer (" + last?.Message + "). Check the port and the USB cable, " +
                              "and close any program that has the port open.");
    }

    /// <summary>Resets the Nano with DTR / RTS and gets the bootloader's attention.</summary>
    private static bool Sync(SerialPort port, CancellationToken ct)
    {
        // DTR / RTS low then high: the falling edge on the Nano's DTR line resets it (as avrdude does)
        port.DtrEnable = false;
        port.RtsEnable = false;
        Thread.Sleep(250);
        port.DtrEnable = true;
        port.RtsEnable = true;
        Thread.Sleep(50);
        port.DiscardInBuffer();

        for (int attempt = 0; attempt < 10; attempt++)
        {
            ct.ThrowIfCancellationRequested();
            port.DiscardInBuffer();
            port.Write(new byte[] { 0x30, Eop }, 0, 2);       // STK_GET_SYNC
            if (TryRead(port, 2, 200, out var r) && r[0] == InSync && r[1] == Ok)
            {
                // a second sync to throw away late answers of the first attempts
                Thread.Sleep(20);
                port.DiscardInBuffer();
                port.Write(new byte[] { 0x30, Eop }, 0, 2);
                if (TryRead(port, 2, 300, out r) && r[0] == InSync && r[1] == Ok) return true;
            }
        }
        return false;
    }

    private void Program(SerialPort port, HexImage image, CancellationToken ct)
    {
        var sig = Command(port, new byte[] { 0x75, Eop }, 3);  // STK_READ_SIGN
        if (!sig.SequenceEqual(Signature328P))
            throw new IOException($"This is not an ATmega328P (signature {Convert.ToHexString(sig)}).");
        Log?.Invoke("  ATmega328P found.");
        Command(port, new byte[] { 0x50, Eop }, 0);            // STK_ENTER_PROGMODE

        int pages = (image.Length + PageSize - 1) / PageSize;
        Log?.Invoke($"  writing {image.Length} bytes ({pages} pages)...");
        for (int p = 0; p < pages; p++)
        {
            ct.ThrowIfCancellationRequested();
            int addr = p * PageSize;
            LoadAddress(port, addr);
            var cmd = new byte[5 + PageSize];
            cmd[0] = 0x64;                                     // STK_PROG_PAGE
            cmd[1] = PageSize >> 8;
            cmd[2] = PageSize & 0xFF;
            cmd[3] = (byte)'F';
            Array.Copy(image.Data, addr, cmd, 4, PageSize);
            cmd[^1] = Eop;
            Command(port, cmd, 0, 1000);
            Progress?.Invoke((p + 1) * 50 / pages);
        }

        Log?.Invoke("  verifying...");
        for (int p = 0; p < pages; p++)
        {
            ct.ThrowIfCancellationRequested();
            int addr = p * PageSize;
            LoadAddress(port, addr);
            var back = Command(port, new byte[] { 0x74, PageSize >> 8, PageSize & 0xFF, (byte)'F', Eop }, PageSize, 1000);
            for (int i = 0; i < PageSize; i++)
                if (back[i] != image.Data[addr + i])
                    throw new IOException($"Verify error at 0x{addr + i:X4}: written 0x{image.Data[addr + i]:X2}, read 0x{back[i]:X2}.");
            Progress?.Invoke(50 + (p + 1) * 50 / pages);
        }

        Command(port, new byte[] { 0x51, Eop }, 0);            // STK_LEAVE_PROGMODE: the new firmware starts
        Log?.Invoke($"  {image.Length} bytes written and verified.");
    }

    private static void LoadAddress(SerialPort port, int byteAddress)
    {
        int word = byteAddress / 2;
        Command(port, new byte[] { 0x55, (byte)(word & 0xFF), (byte)(word >> 8), Eop }, 0);
    }

    /// <summary>Sends a command; expects INSYNC, <paramref name="dataLength"/> bytes, OK. Returns the data.</summary>
    private static byte[] Command(SerialPort port, byte[] cmd, int dataLength, int timeoutMs = 500)
    {
        port.Write(cmd, 0, cmd.Length);
        if (!TryRead(port, dataLength + 2, timeoutMs, out var r))
            throw new IOException($"No answer from the bootloader (command 0x{cmd[0]:X2}).");
        if (r[0] != InSync || r[^1] != Ok)
            throw new IOException($"The bootloader did not accept command 0x{cmd[0]:X2} (answer {Convert.ToHexString(r)}).");
        return r[1..^1];
    }

    private static bool TryRead(SerialPort port, int count, int timeoutMs, out byte[] data)
    {
        data = new byte[count];
        int got = 0;
        var until = Environment.TickCount64 + timeoutMs;
        while (got < count)
        {
            int left = (int)(until - Environment.TickCount64);
            if (left <= 0) return false;
            port.ReadTimeout = Math.Max(1, left);
            try
            {
                got += port.Read(data, got, count - got);
            }
            catch (TimeoutException)
            {
                return false;
            }
        }
        return true;
    }
}
