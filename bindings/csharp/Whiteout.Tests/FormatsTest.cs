// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
//
// Bytes parsed to a value and written again must be the bytes C++ writes with
// no value in between (WHITEOUTLIB_BINDINGS_REDESIGN_PLAN.md P5.3, per format):
// a field the value drops, or a conversion that rounds, shows here.
//
// The corpus files run when they are on disk (WHITEOUT_CORPUS, default the
// checkout's `Corpus`) and are skipped otherwise.

using Xunit;
using MdxModel = Whiteout.Mdx.Model;
using M3Model = Whiteout.M3.Model;

namespace Whiteout.Tests;

public class FormatsTest
{
    private static byte[] MdxThroughValue(byte[] bytes)
    {
        using var parser = new Whiteout.Mdx.Parser();
        using var writer = new Whiteout.Mdx.Writer();
        var model = parser.Parse(bytes, Whiteout.Mdx.MDLXFormat.MDX);
        return writer.Write(model, Whiteout.Mdx.MDLXFormat.MDX, Whiteout.Mdx.MdlFormat.WarcraftIII);
    }

    private static byte[] M3ThroughValue(byte[] bytes)
    {
        using var parser = new Whiteout.M3.Parser();
        using var writer = new Whiteout.M3.Writer();
        return writer.Write(parser.Parse(bytes));
    }

    private static string Corpus(string rel)
    {
        var root = Environment.GetEnvironmentVariable("WHITEOUT_CORPUS")
                   ?? Path.Combine(AppContext.BaseDirectory, "..", "..", "..", "..", "..", "..", "Corpus");
        return Path.Combine(root, rel);
    }

    [Fact]
    public void BuiltMdxModel_WritesTheSameThroughAValue()
    {
        var model = new MdxModel { ModelName = "Built" };
        model.Sequences.Add(new Whiteout.Mdx.Sequence { Name = "Stand", IntervalEnd = 1000 });
        var bone = new Whiteout.Mdx.Bone();
        bone.Node.Name = "Root";
        bone.Node.Flags = Whiteout.Mdx.NodeFlag.Bone;
        model.Bones.Add(bone);
        model.PivotPoints = new[] { new System.Numerics.Vector3(0, 0, 0) };

        using var writer = new Whiteout.Mdx.Writer();
        var bytes = writer.Write(model, Whiteout.Mdx.MDLXFormat.MDX, Whiteout.Mdx.MdlFormat.WarcraftIII);
        Assert.Equal(Testing.MdxNativeRoundTrip(bytes), MdxThroughValue(bytes));
    }

    [Fact]
    public void BuiltM3Model_WritesTheSameThroughAValue()
    {
        var model = new M3Model { Name = "Built" };
        model.Bones.Add(new Whiteout.M3.Bone());
        using var writer = new Whiteout.M3.Writer();
        var bytes = writer.Write(model);
        Assert.Equal(Testing.M3NativeRoundTrip(bytes), M3ThroughValue(bytes));
    }

    [Theory]
    [InlineData("mdx", "MDL/WoWTest/lorthemar.mdx")]
    [InlineData("m3", "Conversions/Arthas/arthas/Assets/arthas.m3")]
    [InlineData("m3", "Conversions/footman_other/footman/Assets/footman.m3")]
    public void CorpusFile_WritesTheSameThroughAValue(string format, string rel)
    {
        var path = Corpus(rel);
        if (!File.Exists(path)) return;   // corpus not on disk
        var bytes = File.ReadAllBytes(path);
        var native = format == "mdx" ? Testing.MdxNativeRoundTrip(bytes) : Testing.M3NativeRoundTrip(bytes);
        Assert.NotEmpty(native);
        var viaValue = format == "mdx" ? MdxThroughValue(bytes) : M3ThroughValue(bytes);
        Assert.True(native.AsSpan().SequenceEqual(viaValue), $"{rel}: the value path wrote different bytes");
    }
}
