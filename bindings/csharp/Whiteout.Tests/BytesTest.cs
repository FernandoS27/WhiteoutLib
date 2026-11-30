// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

using Whiteout.Mpq;
using Xunit;

using MpqStorage = Whiteout.Mpq.Storage;

namespace Whiteout.Tests;

/// <summary>
/// A byte buffer that is present but empty is not a missing one: the C ABI
/// tells them apart by the owner, not the data pointer.
/// </summary>
public class BytesTest
{
    [Fact]
    public void Mpq_ReadFile_EmptyFile_IsEmptyNotNull()
    {
        using var pool = new ImmediatePool();
        var opts = new CreateOptions();
        using var storage = MpqStorage.Create(opts, pool);
        var wopts = new WriteOptions();
        storage.WriteFile("empty.txt", ReadOnlySpan<byte>.Empty, wopts);   // throws on failure
        storage.WriteFile("one.txt", new byte[] { 42 }, wopts);

        var empty = storage.ReadFile("empty.txt");
        Assert.NotNull(empty);
        Assert.Empty(empty!);
        Assert.Equal(new byte[] { 42 }, storage.ReadFile("one.txt"));
        Assert.Null(storage.ReadFile("missing.txt"));
    }

    private sealed class ImmediatePool : Whiteout.Host.WorkerPool
    {
        public override void Submit(Whiteout.Host.WorkerTask task) => task.Run();
        public override void WaitIdle() { }
        public override ulong ThreadCount => 1;
    }
}
