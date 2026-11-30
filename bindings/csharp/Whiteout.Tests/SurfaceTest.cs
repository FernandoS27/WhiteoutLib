// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

using Whiteout.Host;
using Whiteout.Mpq;
using Whiteout.Textures;
using Xunit;

using MpqStorage = Whiteout.Mpq.Storage;

namespace Whiteout.Tests;

/// <summary>
/// The P6 surface: a failure throws a <see cref="WhiteoutException"/> with the
/// library's reason, a miss that is normal has a <c>Try</c> form, the C++
/// defaults are optional parameters, and a handler's fetch is awaitable.
/// </summary>
public class SurfaceTest
{
    [Fact]
    public void A_failed_open_throws_with_the_reason()
    {
        var missing = Path.Combine(Path.GetTempPath(), $"whiteout-missing-{Guid.NewGuid():N}.mpq");
        var e = Assert.Throws<OpenException>(() => MpqStorage.Open(missing));
        Assert.Contains("memory-map", e.Message);
        Assert.IsAssignableFrom<WhiteoutException>(e);
    }

    [Fact]
    public void A_failure_message_from_cpp_is_thrown()
    {
        using var texture = Texture.Create2D(PixelFormat.RGBA8, 4, 4);   // mipCount left out
        texture.GenerateMipmaps(3);
        Assert.Equal(3u, texture.MipCount);
        var e = Assert.Throws<WhiteoutException>(() => texture.GenerateMipmaps(99));
        Assert.True(e.Message.Length > 30, e.Message);
    }

    [Fact]
    public void A_missing_file_is_false_from_TryReadFile()
    {
        using var storage = MpqStorage.Create();   // options and pool left out
        storage.WriteFile("a.txt", new byte[] { 1, 2 });
        Assert.True(storage.TryReadFile("a.txt", out var data));
        Assert.Equal(new byte[] { 1, 2 }, data);
        Assert.False(storage.TryReadFile("absent.txt", out var none));
        Assert.Null(none);
    }

    [Fact]
    public async Task GetAsync_awaits_the_handlers_reply()
    {
        using var handler = new AnsweringHandler();
        var reply = await handler.GetAsync("https://example.invalid/a");
        Assert.Equal(200, reply.StatusCode);
        Assert.Equal(new byte[] { 7 }, reply.Body);
        Assert.Equal("https://example.invalid/a", handler.LastUrl);
    }

    [Fact]
    public async Task GetAsync_can_be_cancelled()
    {
        using var handler = new SilentHandler();
        using var cancel = new CancellationTokenSource();
        var pending = handler.GetAsync("https://example.invalid/never", cancel.Token);
        cancel.Cancel();
        await Assert.ThrowsAnyAsync<OperationCanceledException>(() => pending);
        handler.Answer();   // the late reply is dropped, its state freed
    }

    private sealed class AnsweringHandler : HttpHandler
    {
        public string? LastUrl;

        public override uint Capabilities => 0;

        public override void GetAsync(string url, Action<HttpResponse> callback)
        {
            LastUrl = url;
            callback(HttpResponse.Ok(new byte[] { 7 }));
        }

        public override void GetRangeAsync(string url, ulong start, ulong end,
                                           Action<HttpResponse> callback)
            => GetAsync(url, callback);
    }

    private sealed class SilentHandler : HttpHandler
    {
        private Action<HttpResponse>? _pending;

        public override uint Capabilities => 0;

        public override void GetAsync(string url, Action<HttpResponse> callback) => _pending = callback;

        public override void GetRangeAsync(string url, ulong start, ulong end,
                                           Action<HttpResponse> callback) => _pending = callback;

        public void Answer() => _pending?.Invoke(HttpResponse.Failure("late"));
    }
}
