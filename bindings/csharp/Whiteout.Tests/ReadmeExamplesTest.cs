// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

// The examples in bindings/csharp/README.md (WHITEOUTLIB_BINDINGS_REDESIGN_PLAN.md
// P7.2): each sits here between `// readme:begin` and `// readme:end`, so the
// build compiles it, and the README must hold the same lines.

// readme:begin
using System.IO.Compression;
using System.Numerics;
using Whiteout;
using Whiteout.Host;
using Whiteout.Textures;
using CascStorage = Whiteout.Casc.Storage;
using M2Parser = Whiteout.M2.Parser;
using M3Parser = Whiteout.M3.Parser;
using MdxModel = Whiteout.Mdx.Model;
using MdxParser = Whiteout.Mdx.Parser;
using MdxWriter = Whiteout.Mdx.Writer;
using MpqStorage = Whiteout.Mpq.Storage;
// readme:end
using System.Text.RegularExpressions;
using Xunit;

namespace Whiteout.Tests;

public class ReadmeExamplesTest
{
    // readme:begin
    static void ConvertTexture()
    {
        using var parser = new BlpParser();
        using var texture = parser.Parse(File.ReadAllBytes("texture.blp"));   // ParseException on bad data
        Console.WriteLine($"{texture.Width}x{texture.Height} {texture.Format}");
        foreach (var issue in parser.Issues)
            Console.Error.WriteLine($"warning: {issue}");

        using var writer = new PngWriter();
        File.WriteAllBytes("texture.png", writer.Write(texture));
    }
    // readme:end

    // readme:begin
    static void CreateTexture()
    {
        using var texture = Texture.Create2D(PixelFormat.RGBA8, 1024, 1024, mipCount: 1);
        texture.IsSrgb = true;
        texture.Format = PixelFormat.BC7;   // re-encode in place (CPU compression)
    }
    // readme:end

    // readme:begin
    static void ConvertMdx()
    {
        using var parser = new MdxParser();
        MdxModel model = parser.Parse("Footman.mdx");   // a path, or the bytes and a format
        Console.WriteLine($"{model.ModelName} v{model.Version}: {model.Bones.Count} bones");

        // The model is a value: lists are List<T>, points System.Numerics vectors.
        foreach (var bone in model.Bones)
            Console.WriteLine($"  bone: {bone.Node.Name}");
        model.PivotPoints = [.. model.PivotPoints, new Vector3(0, 0, 1)];

        // MDL text, HiveWorkshop dialect:
        using var writer = new MdxWriter();
        writer.Write("Footman.mdl", model, Whiteout.Mdx.MdlFormat.Hiveworkshop);
    }
    // readme:end

    // readme:begin
    static void ParseM2()
    {
        // OsFileSystem is a VirtualPathFileSystem: the .skin, .skel and .anim
        // files next to the model come through it.
        using var fs = new OsFileSystem(@"C:\path\to\models");
        using var parser = new M2Parser();
        var model = parser.Parse(fs, "character/HumanMale.m2");
        Console.WriteLine($"{model.Bones.Count} bones, {model.Textures.Count} textures");
    }
    // readme:end

    // readme:begin
    static void ParseM3()
    {
        using var parser = new M3Parser();
        var model = parser.Parse(File.ReadAllBytes("model.m3"));
        Console.WriteLine($"{model.Bones.Count} bones");
    }
    // readme:end

    // readme:begin
    static void ReadMpq()
    {
        using var pool = new SimpleThreadPool(8);
        using var mpq = MpqStorage.Open("war3.mpq", pool);   // OpenException when it cannot
        if (mpq.TryReadFile("textures/character/footman.blp", out var blp))
            Console.WriteLine($"{blp.Length} bytes");
        foreach (var path in mpq.ListFiles.Take(5))
            Console.WriteLine(path);
    }
    // readme:end

    // readme:begin
    static void ReadCasc()
    {
        using var pool = new SimpleThreadPool(8);
        using var casc = CascStorage.Open(@"C:\Games\WoW\_retail_\Data", pool);
        if (casc.IsLocal)
            Console.WriteLine($"root format: {casc.RootFormat}");
        byte[]? adt = casc.ReadFile("World/Maps/Azeroth/Azeroth_31_46.adt");   // null when absent
        Console.WriteLine(adt is null ? "no such file" : $"{adt.Length} bytes");
    }
    // readme:end

    // readme:begin
    static void ReadCascOnline()
    {
        using var http = new SimpleHttpHandler();
        using var casc = Whiteout.Casc.StorageProgress.OpenOnline("w3", "eu", http)
            ?? throw new IOException("could not open w3 online");
        Console.WriteLine($"{casc.EntryCount} entries");
    }
    // readme:end

    // readme:begin
    static void Mipmaps()
    {
        using var pool = new SimpleThreadPool(8);
        using var parser = new PngParser();
        using var texture = parser.Parse(File.ReadAllBytes("source.png"));

        texture.GenerateMipmaps(pool);      // parallel across the pool
        texture.Format = PixelFormat.BC7;   // BC7 encode
        using var writer = new DdsWriter();
        File.WriteAllBytes("out.dds", writer.Write(texture));
    }
    // readme:end

    // readme:begin
    static void Errors(byte[] data)
    {
        try
        {
            using var parser = new MdxParser();
            Console.WriteLine(parser.Parse(data).ModelName);
        }
        catch (ParseException e)
        {
            Console.Error.WriteLine($"{e.Message}: {string.Join("; ", e.Issues)}");
        }
    }
    // readme:end

    // readme:begin
    sealed class ZipVfs : VirtualPathFileSystem
    {
        private readonly ZipArchive _zip;
        public ZipVfs(string zipPath) { _zip = ZipFile.OpenRead(zipPath); }

        public override byte[] ReadFile(string path)
        {
            var entry = _zip.GetEntry(path);
            if (entry is null) return Array.Empty<byte>();
            using var stream = entry.Open();
            using var ms = new MemoryStream();
            stream.CopyTo(ms);
            return ms.ToArray();
        }

        public override bool FileExists(string path) => _zip.GetEntry(path) is not null;
        public override bool WriteFile(string path, ReadOnlySpan<byte> data) => false;   // read-only

        protected override bool ReleaseHandle() { _zip.Dispose(); return base.ReleaseHandle(); }
    }

    static void ParseFromZip()
    {
        using var vfs = new ZipVfs("character.zip");
        using var parser = new M2Parser();
        var model = parser.Parse(vfs, "models/Human.m2");
        Console.WriteLine($"{model.Bones.Count} bones");
    }
    // readme:end

    // readme:begin
    sealed class HttpClientBackend : HttpHandler
    {
        private readonly HttpClient _client = new();

        public override void GetAsync(string url, Action<HttpResponse> callback) =>
            Send(new HttpRequestMessage(HttpMethod.Get, url), callback);

        public override void GetRangeAsync(string url, ulong start, ulong end,
                                           Action<HttpResponse> callback)
        {
            var request = new HttpRequestMessage(HttpMethod.Get, url);
            request.Headers.Range = new System.Net.Http.Headers.RangeHeaderValue((long)start, (long)end);
            Send(request, callback);
        }

        private void Send(HttpRequestMessage request, Action<HttpResponse> callback)
        {
            _ = Task.Run(async () =>
            {
                try
                {
                    using var reply = await _client.SendAsync(request);
                    var body = await reply.Content.ReadAsByteArrayAsync();
                    callback(new HttpResponse((int)reply.StatusCode, body, ""));
                }
                catch (Exception ex)
                {
                    callback(HttpResponse.Failure(ex.Message));
                }
            });
        }

        public override uint Capabilities => (uint)HttpCapabilities.None;
    }
    // readme:end

    // readme:begin
    sealed class TaskSchedulerPool : WorkerPool
    {
        private readonly int _threads;
        private int _inFlight;
        private readonly ManualResetEventSlim _idle = new(initialState: true);

        public TaskSchedulerPool(int threads) { _threads = threads; }

        public override ulong ThreadCount => (ulong)_threads;

        public override void Submit(WorkerTask task)
        {
            Interlocked.Increment(ref _inFlight);
            _idle.Reset();
            _ = Task.Run(() =>
            {
                try { task.Run(); }
                finally { if (Interlocked.Decrement(ref _inFlight) == 0) _idle.Set(); }
            });
        }

        public override void WaitIdle() => _idle.Wait();
    }
    // readme:end

    // readme:begin
    static void Polymorphism()
    {
        using WorkerPool pool = new SimpleThreadPool(8);
        using VirtualPathFileSystem vfs = new OsFileSystem(@"C:\models");
        using HttpHandler http = new SimpleHttpHandler();

        using var mpq = MpqStorage.Open("war3.mpq", pool);
        using var parser = new M2Parser();
        var model = parser.Parse(vfs, "character/Human.m2");
        using var casc = Whiteout.Casc.StorageProgress.OpenOnline("w3", "eu", http, pool: pool);
    }
    // readme:end

    // readme:begin
    static async Task FetchThroughTheHandler()
    {
        using var vfs = new ZipVfs("models.zip");
        byte[] bytes = vfs.InvokeReadFileViaTrampoline("path/in/zip");
        //   ↑ goes C# → C++ shim → fn pointer → managed ReadFile override

        using var http = new HttpClientBackend();
        HttpResponse reply = await http.GetAsync("https://example.com/");   // the same dispatch, awaited
        Console.WriteLine($"{bytes.Length} bytes; HTTP {reply.StatusCode}");
    }
    // readme:end

    private static readonly Regex ReadmeBlock = new(
        @"(<!-- readme: not compiled[^>]*-->\s*)?^```csharp\n(.*?)^```",
        RegexOptions.Singleline | RegexOptions.Multiline);
    private static readonly Regex SourceBlock = new(
        @"^( *)// readme:begin\n(.*?)^\1// readme:end\n",
        RegexOptions.Singleline | RegexOptions.Multiline);

    [Fact]
    public void TheReadmeHoldsTheseExamples()
    {
        string root = Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, "../../../.."));
        string readme = File.ReadAllText(Path.Combine(root, "README.md")).Replace("\r\n", "\n");
        string source = File.ReadAllText(Path.Combine(root, "Whiteout.Tests", "ReadmeExamplesTest.cs"))
            .Replace("\r\n", "\n");
        var inReadme = ReadmeBlock.Matches(readme)
            .Where(m => !m.Groups[1].Success)
            .Select(m => m.Groups[2].Value)
            .ToList();
        var here = SourceBlock.Matches(source)
            .Select(m => Regex.Replace(m.Groups[2].Value, $"(?m)^{m.Groups[1].Value}", ""))
            .ToList();
        Assert.Equal(here, inReadme);
    }
}
