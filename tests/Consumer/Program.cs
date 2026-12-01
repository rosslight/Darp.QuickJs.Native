// Proves the package from an app's point of view: where the build put the host, and what the host does with a bundle.
// Usage: Consumer <rid|portable>, for an app with a runtime identifier or without one. Exits with 0 when all checks pass.
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;

if (args is not ["rid" or "portable"])
{
    Console.Error.WriteLine("Usage: Consumer <rid|portable>");
    return 2;
}
bool portable = args[0] == "portable";
var errors = new List<string>();
string executable = OperatingSystem.IsWindows() ? "darp-quickjs.exe" : "darp-quickjs";
string rid =
    (OperatingSystem.IsWindows() ? "win" : OperatingSystem.IsMacOS() ? "osx" : "linux")
    + (RuntimeInformation.ProcessArchitecture == Architecture.Arm64 ? "-arm64" : "-x64");
string folder = Path.Combine(AppContext.BaseDirectory, "helpers", "quickjs");
string host = Path.Combine(folder, rid, executable);
string[] allRids = ["linux-x64", "linux-arm64", "osx-x64", "osx-arm64", "win-x64", "win-arm64"];
string work = Directory.CreateTempSubdirectory("quickjs-consumer-").FullName;

try
{
    CheckLayout();
    if (errors.Count == 0)
        await CheckHostAsync();
}
finally
{
    Directory.Delete(work, recursive: true);
}

foreach (string error in errors)
    Console.Error.WriteLine(error);
Console.WriteLine(errors.Count == 0 ? "Passed." : "Failed.");
return errors.Count == 0 ? 0 : 1;

void CheckLayout()
{
    Check(File.Exists(host), $"The host is not at {host}.");
    if (portable)
    {
        foreach (string other in allRids)
        {
            string name = other.StartsWith("win", StringComparison.Ordinal) ? "darp-quickjs.exe" : "darp-quickjs";
            Check(File.Exists(Path.Combine(folder, other, name)), $"The portable app lacks the host of {other}.");
        }
    }
    else
    {
        Check(
            Directory.EnumerateDirectories(folder).Select(Path.GetFileName).SequenceEqual([rid]),
            "An app with a runtime identifier got hosts for others."
        );
    }
    Check(File.Exists(Path.Combine(folder, "THIRD-PARTY-NOTICES.txt")), "The notices are not next to the host.");
    Check(File.Exists(Path.Combine(folder, "LICENSE.md")), "The host's license is not next to it.");
    Check(!File.Exists(Path.Combine(AppContext.BaseDirectory, executable)), "A host is next to the app.");
    string runtimes = Path.Combine(AppContext.BaseDirectory, "runtimes");
    Check(
        !Directory.Exists(runtimes)
            || !Directory.EnumerateFiles(runtimes, "darp-quickjs*", SearchOption.AllDirectories).Any(),
        "A host is in runtimes/, where NuGet puts native libraries."
    );
    foreach (string deps in Directory.EnumerateFiles(AppContext.BaseDirectory, "*.deps.json"))
        Check(!File.ReadAllText(deps).Contains("darp-quickjs"), $"{Path.GetFileName(deps)} lists the host.");
    // NuGet extracts it executable by its owner only; an app that another user runs needs the others' bits too.
    const UnixFileMode Execute = UnixFileMode.UserExecute | UnixFileMode.GroupExecute | UnixFileMode.OtherExecute;
    if (!OperatingSystem.IsWindows() && File.Exists(host))
        Check((File.GetUnixFileMode(host) & Execute) == Execute, "The host is not executable by everyone.");
}

async Task CheckHostAsync()
{
    // Messages, in one write or split across several, with any spelling of the header.
    await using (var echo = Start(Bundle("echo.js", Echo)))
    {
        string text = "ünïcödé ☃ 😀 " + new string('x', 1024 * 1024);
        await echo.SendAsync(Request(1, "echo", JsonString(text)));
        Check(Result(await echo.ReceiveAsync()).GetString() == text, "A large message did not come back whole.");

        byte[] two = [.. Frame(Request(2, "echo", "2")), .. Frame(Request(3, "echo", "3"))];
        await echo.WriteAsync(two);
        Check(Result(await echo.ReceiveAsync()).GetInt32() == 2, "The first of two merged messages was lost.");
        Check(Result(await echo.ReceiveAsync()).GetInt32() == 3, "The second of two merged messages was lost.");

        byte[] split = Frame(Request(4, "echo", "4"));
        await echo.WriteAsync(split[..10]);
        await Task.Delay(50);
        await echo.WriteAsync(split[10..]);
        Check(Result(await echo.ReceiveAsync()).GetInt32() == 4, "A message split across writes was lost.");

        byte[] body = Encoding.UTF8.GetBytes(Request(5, "echo", "5"));
        await echo.WriteAsync([
            .. Encoding.ASCII.GetBytes(
                $"content-length: {body.Length}\r\nContent-Type: application/vscode-jsonrpc; charset=utf-8\r\n\r\n"
            ),
            .. body,
        ]);
        Check(Result(await echo.ReceiveAsync()).GetInt32() == 5, "A lower-case header with a content type failed.");

        // A failing handler is logged, and the server goes on.
        await echo.SendAsync(Request(6, "throw", "null"));
        await echo.SendAsync(Request(7, "echo", "7"));
        Check(Result(await echo.ReceiveAsync()).GetInt32() == 7, "The server stopped after an exception.");

        await echo.SendAsync(Request(8, "exit", "3"));
        Check(await echo.ExitAsync() == 3, "host.exit(3) did not end the process with 3.");
        string log = echo.StandardError;
        Check(log.Contains("started"), "host.log wrote nothing to stderr.");
        Check(log.Contains("""warned {"level":2} Error: logged on purpose"""), $"console.warn wrote: {log}");
        Check(log.Contains("Uncaught exception in host.onmessage: Error: thrown on purpose"), $"stderr: {log}");
        Check(log.Contains("Unhandled promise rejection: Error: nobody handles this"), $"stderr: {log}");
    }

    // Timers run by due time, then by creation, with their arguments, also while no message arrives.
    await using (var timers = Start(Bundle("timers.js", Timers)))
    {
        JsonElement order = Result(await timers.ReceiveAsync());
        Check(
            order.ToString() == """["zero","first","second","third:3","nested"]""",
            $"The timers ran in this order: {order}"
        );
    }

    // Files: UTF-8 with a byte order mark, in a folder whose name is not ASCII.
    string folderWithAccents = Directory.CreateDirectory(Path.Combine(work, "dätä ☃")).FullName;
    string file = Path.Combine(folderWithAccents, "schema.json");
    File.WriteAllText(file, "{ \"title\": \"Größe\" }", new UTF8Encoding(encoderShouldEmitUTF8Identifier: true));
    await using (var files = Start(Bundle("files.js", Files)))
    {
        await files.SendAsync(Request(1, "read", JsonString(file)));
        Check(Result(await files.ReceiveAsync()).GetString() == "{ \"title\": \"Größe\" }", "readFile failed.");
        await files.SendAsync(Request(2, "read", JsonString(Path.Combine(work, "missing.json"))));
        string? missing = Result(await files.ReceiveAsync()).GetString();
        Check(missing?.StartsWith("TypeError: Cannot read", StringComparison.Ordinal) == true, $"Missing: {missing}");

        // Only regular files: a folder, and a FIFO that no one writes to, fail at once instead of blocking the server.
        await files.SendAsync(Request(3, "read", JsonString(folderWithAccents)));
        string? folder = Result(await files.ReceiveAsync()).GetString();
        Check(folder?.StartsWith("TypeError: Cannot read", StringComparison.Ordinal) == true, $"Folder: {folder}");
        if (!OperatingSystem.IsWindows())
        {
            string fifo = Path.Combine(work, "schema.fifo");
            using (Process mkfifo = Process.Start("mkfifo", [fifo]))
                await mkfifo.WaitForExitAsync();
            await files.SendAsync(Request(4, "read", JsonString(fifo)));
            string? pipe = Result(await files.ReceiveAsync()).GetString();
            Check(pipe?.Contains("Not a regular file") == true, $"FIFO: {pipe}");
        }
        else
        {
            // Only files on local drives: not a share, by either spelling, and no device path, which can name a share or
            // a drive mapped to one. A drive mapped to a share fails the same way.
            int id = 4;
            string[] paths =
            [
                @"\\localhost\share\schema.json",
                "//localhost/share/schema.json",
                @"\\?\UNC\localhost\share\schema.json",
                @"\\.\UNC\localhost\share\schema.json",
                @"\\?\" + file,
                @"\\.\" + file,
                "//?/" + file.Replace('\\', '/'),
            ];
            foreach (string path in paths)
            {
                await files.SendAsync(Request(id++, "read", JsonString(path)));
                string? refused = Result(await files.ReceiveAsync()).GetString();
                Check(refused?.Contains("Not on a local drive") == true, $"{path}: {refused}");
            }
        }
    }

    // The JavaScript stack ends in a RangeError, not a crash, also on Windows' main thread.
    await using (var deep = Start(Bundle("deep.js", Deep)))
        Check(Result(await deep.ReceiveAsync()).GetString() == "RangeError", "Deep recursion did not throw.");

    // How the process ends.
    await using (var closed = Start(Bundle("closed.js", "host.onmessage = () => {};")))
    {
        closed.CloseInput();
        Check(await closed.ExitAsync() == 1, "A server whose client is gone did not end with 1.");
    }
    // Messages that arrived whole before stdin closed still run, also one that ends the process.
    await using (var last = Start(Bundle("last.js", Echo)))
    {
        await last.WriteAsync([.. Frame(Request(1, "echo", "1")), .. Frame(Request(2, "exit", "0"))]);
        last.CloseInput();
        Check(Result(await last.ReceiveAsync()).GetInt32() == 1, "The first message before the end was lost.");
        Check(await last.ExitAsync() == 0, "The message before the end that exits with 0 did not run.");
    }
    await using (var invalid = Start(Bundle("invalid.js", "host.onmessage = () => {};")))
    {
        await invalid.WriteAsync(Encoding.ASCII.GetBytes("Content-Type: text/plain\r\n\r\n{}"));
        Check(await invalid.ExitAsync() == 1, "A message without a length did not end the server.");
        Check(invalid.StandardError.Contains("invalid header"), $"stderr: {invalid.StandardError}");
    }
    await using (var broken = Start(Bundle("broken.js", "this is not JavaScript")))
    {
        Check(await broken.ExitAsync() == 1, "A bundle with a syntax error did not end with 1.");
        Check(broken.StandardError.Contains("The bundle failed to start: SyntaxError"), broken.StandardError);
    }
    await using (var missingBundle = Start(Path.Combine(work, "missing.js")))
    {
        Check(await missingBundle.ExitAsync() == 1, "A missing bundle did not end with 1.");
        Check(missingBundle.StandardError.Contains("Cannot read the bundle"), missingBundle.StandardError);
    }
    await using (var hungry = Start(Bundle("hungry.js", Hungry)))
    {
        Check(await hungry.ExitAsync() == 1, "A server over the memory limit did not end with 1.");
        Check(hungry.StandardError.Contains("memory limit"), $"stderr: {hungry.StandardError}");
    }
}

void Check(bool condition, string error)
{
    if (!condition)
        errors.Add(error);
}

string Bundle(string name, string source)
{
    string path = Path.Combine(work, name);
    File.WriteAllText(path, source);
    return path;
}

HostProcess Start(string bundle) => new(host, bundle);

static string Request(int id, string method, string paramsJson) =>
    $$"""{"jsonrpc":"2.0","id":{{id}},"method":"{{method}}","params":{{paramsJson}}}""";

static string JsonString(string text) => JsonSerializer.Serialize(text, ConsumerJson.Default.String);

static JsonElement Result(JsonDocument message) => message.RootElement.GetProperty("result");

static byte[] Frame(string message)
{
    byte[] body = Encoding.UTF8.GetBytes(message);
    return [.. Encoding.ASCII.GetBytes($"Content-Length: {body.Length}\r\n\r\n"), .. body];
}

partial class Program
{
    private const string Echo = """
        Promise.reject(new Error("nobody handles this"));
        host.onmessage = message => {
          const { id, method, params } = JSON.parse(message);
          if (method === "throw") throw new Error("thrown on purpose");
          if (method === "exit") { host.exit(params); return; }
          host.send(JSON.stringify({ jsonrpc: "2.0", id, result: params }));
        };
        host.log("started");
        console.warn("warned", { level: 2 }, new Error("logged on purpose"));
        """;

    private const string Timers = """
        const order = [];
        setTimeout(() => order.push("second"), 20);
        setTimeout(() => order.push("first"), 10);
        setTimeout(() => order.push("never"), 5);
        clearTimeout(3);
        setTimeout((name, n) => order.push(`${name}:${n}`), 20, "third", 3);
        setTimeout(() => order.push("zero"));
        setTimeout(() => setTimeout(() => {
          order.push("nested");
          host.send(JSON.stringify({ jsonrpc: "2.0", id: 1, result: order }));
        }, 10), 30);
        host.onmessage = () => {};
        """;

    private const string Files = """
        host.onmessage = message => {
          const { id, params } = JSON.parse(message);
          let result;
          try { result = host.readFile(params); } catch (error) { result = String(error); }
          host.send(JSON.stringify({ jsonrpc: "2.0", id, result }));
        };
        """;

    private const string Deep = """
        const depth = n => n === 0 ? 0 : 1 + depth(n - 1);
        let result;
        try { result = String(depth(1e7)); } catch (error) { result = error.name; }
        host.send(JSON.stringify({ jsonrpc: "2.0", id: 1, result }));
        host.onmessage = () => {};
        """;

    private const string Hungry = """
        const kept = [];
        const grow = () => { for (let i = 0; i < 64; i++) kept.push(new Array(1e6).fill(i + 0.5)); setTimeout(grow); };
        grow();
        host.onmessage = () => {};
        """;
}

[System.Text.Json.Serialization.JsonSerializable(typeof(string))]
internal sealed partial class ConsumerJson : System.Text.Json.Serialization.JsonSerializerContext;

/// <summary>A host process with a bundle, and the framed messages it sends.</summary>
internal sealed class HostProcess : IAsyncDisposable
{
    private static readonly TimeSpan s_timeout = TimeSpan.FromSeconds(30);
    private readonly Process _process;
    private readonly Stream _output;
    private readonly Task<string> _standardError;

    public HostProcess(string host, string bundle)
    {
        var startInfo = new ProcessStartInfo(host)
        {
            RedirectStandardInput = true,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
        };
        startInfo.ArgumentList.Add(bundle);
        _process = Process.Start(startInfo) ?? throw new InvalidOperationException("The host did not start.");
        _output = _process.StandardOutput.BaseStream;
        _standardError = _process.StandardError.ReadToEndAsync();
    }

    /// <summary>All of stderr, once the process has ended.</summary>
    public string StandardError => _standardError.Result;

    public Task SendAsync(string message)
    {
        byte[] body = Encoding.UTF8.GetBytes(message);
        return WriteAsync([.. Encoding.ASCII.GetBytes($"Content-Length: {body.Length}\r\n\r\n"), .. body]);
    }

    public async Task WriteAsync(byte[] bytes)
    {
        Stream input = _process.StandardInput.BaseStream;
        await input.WriteAsync(bytes);
        await input.FlushAsync();
    }

    public void CloseInput() => _process.StandardInput.Close();

    public async Task<JsonDocument> ReceiveAsync()
    {
        using var timeout = new CancellationTokenSource(s_timeout);
        var header = new List<byte>();
        while (!(header.Count >= 4 && header[^4..] is [(byte)'\r', (byte)'\n', (byte)'\r', (byte)'\n']))
            header.Add(await ReadByteAsync(timeout.Token));
        string text = Encoding.ASCII.GetString([.. header]);
        int length = int.Parse(text["Content-Length:".Length..text.IndexOf('\r')].Trim());
        byte[] body = new byte[length];
        await _output.ReadExactlyAsync(body, timeout.Token);
        return JsonDocument.Parse(body);
    }

    public async Task<int> ExitAsync()
    {
        using var timeout = new CancellationTokenSource(s_timeout);
        await _process.WaitForExitAsync(timeout.Token);
        await _standardError;
        return _process.ExitCode;
    }

    public async ValueTask DisposeAsync()
    {
        if (!_process.HasExited)
            _process.Kill();
        await _process.WaitForExitAsync();
        _process.Dispose();
    }

    private async Task<byte> ReadByteAsync(CancellationToken cancellationToken)
    {
        byte[] one = new byte[1];
        await _output.ReadExactlyAsync(one, cancellationToken);
        return one[0];
    }
}
