// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

using Whiteout.Casc;
using Xunit;

namespace Whiteout.Tests;

/// <summary>
/// MndxCatalog / MndxRecord / MndxInfo against the committed synthetic MNDX root,
/// tests/data/mndx/synthetic_mndx.mndx (no Blizzard data; generator:
/// sc2-arcade-watcher/sc2-file-format-docs@90728945aeb89f76413a93c4001bef4acf8d2c1b
/// scripts/mndx_fixture_gen.py). It has no ENCODING table, so every eKey is zero.
/// </summary>
public sealed class MndxCatalogTest
{
    private static byte[] Root()
    {
        const string rel = "tests/data/mndx/synthetic_mndx.mndx";
        var dir = new DirectoryInfo(AppContext.BaseDirectory);
        while (dir is not null && !File.Exists(Path.Combine(dir.FullName, rel)))
            dir = dir.Parent;
        var repo = dir?.FullName ?? throw new FileNotFoundException(
            rel + " not found above " + AppContext.BaseDirectory);
        var data = File.ReadAllBytes(Path.Combine(repo, rel));
        Assert.Equal(11832, data.Length);
        return data;
    }

    private static byte[] KeyFor(int k)
    {
        var key = new byte[16];
        for (int i = 0; i < key.Length; i++)
            key[i] = (byte)((k * 17 + i) & 0xFF);
        return key;
    }

    [Fact]
    public void Info_ReportsHeaderAndCounts()
    {
        using var cat = MndxCatalog.Open(Root(), ReadOnlySpan<byte>.Empty);
        Assert.NotNull(cat);
        var info = cat!.Info();
        Assert.Equal(2u, info.HeaderVersion);
        Assert.Equal(1u, info.BuildId);
        Assert.Equal(1u, info.BuildId2);
        Assert.Equal(2u, info.PackageCount);
        Assert.Equal(2u, info.RecordCount);
    }

    [Fact]
    public void Packages_AndNoEncoding()
    {
        using var cat = MndxCatalog.Open(Root(), ReadOnlySpan<byte>.Empty)!;
        Assert.Equal(new[] { "pkg/core.mod", "pkg/core.mod/base.data" }, cat.Packages);
        Assert.False(cat.HasEncoding);
    }

    [Fact]
    public void Records_CarryTheFixtureValues()
    {
        using var cat = MndxCatalog.Open(Root(), ReadOnlySpan<byte>.Empty)!;
        var records = cat.Records();
        Assert.Equal(2, records.Count);
        var a = records[0];
        var readme = records[1];

        Assert.Equal("pkg/core.mod/base.data/gamedata/a.xml", a.Path);
        Assert.Equal("gamedata/a.xml", a.Path[(int)a.NameOffset..]);
        Assert.Equal(1u, a.PackageIndex);
        Assert.Equal(3u, a.Tier);
        Assert.Equal(100u, a.Size);
        Assert.Equal(0u, a.Group);
        Assert.Equal(KeyFor(1), a.CKey);
        Assert.Equal(new byte[16], a.EKey);

        Assert.Equal("pkg/core.mod/readme.txt", readme.Path);
        Assert.Equal("readme.txt", readme.Path[(int)readme.NameOffset..]);
        Assert.Equal(0u, readme.PackageIndex);
        Assert.Equal(0u, readme.Tier);
        Assert.Equal(7u, readme.Size);
        Assert.Equal(1u, readme.Group);
        Assert.Equal(KeyFor(2), readme.CKey);
        Assert.Equal(new byte[16], readme.EKey);
    }

    [Fact]
    public void OriginalNames_KeepTheirCase()
    {
        using var cat = MndxCatalog.Open(Root(), ReadOnlySpan<byte>.Empty)!;
        Assert.Equal(
            new[] { "pkg/core.mod/base.data/GameData/A.xml", "pkg/core.mod/ReadMe.TXT" },
            cat.OriginalNames);
    }

    [Fact]
    public void FindPackage_IgnoresCaseAndSeparator()
    {
        using var cat = MndxCatalog.Open(Root(), ReadOnlySpan<byte>.Empty)!;
        Assert.Equal(0u, cat.FindPackage("pkg/core.mod"));
        Assert.Equal(1u, cat.FindPackage("PKG\\Core.Mod\\Base.Data"));
        Assert.Null(cat.FindPackage("pkg/missing.mod"));
    }

    [Fact]
    public void FindInPackage_IsPackageScoped()
    {
        using var cat = MndxCatalog.Open(Root(), ReadOnlySpan<byte>.Empty)!;
        Assert.Equal(0u, cat.FindInPackage(1, "gamedata/a.xml"));
        Assert.Equal(1u, cat.FindInPackage(0, "readme.txt"));
        // No fallback to other or enclosing packages.
        Assert.Null(cat.FindInPackage(0, "gamedata/a.xml"));
        Assert.Null(cat.FindInPackage(1, "readme.txt"));
        Assert.Null(cat.FindInPackage(0, "missing.txt"));
    }

    [Fact]
    public void FindByPackageList_ReturnsFirstHoldingPackage()
    {
        using var cat = MndxCatalog.Open(Root(), ReadOnlySpan<byte>.Empty)!;
        var records = cat.Records();
        foreach (var list in new[] { new uint[] { 0, 1 }, new uint[] { 1, 0 } })
        {
            var a = cat.FindByPackageList(list, "gamedata/a.xml");
            Assert.Equal(0u, a);
            Assert.Equal(1u, records[(int)a!.Value].PackageIndex);
            var r = cat.FindByPackageList(list, "readme.txt");
            Assert.Equal(1u, r);
            Assert.Equal(0u, records[(int)r!.Value].PackageIndex);
        }
        Assert.Null(cat.FindByPackageList(new uint[] { 1 }, "readme.txt"));
        Assert.Null(cat.FindByPackageList(ReadOnlySpan<uint>.Empty, "readme.txt"));
        Assert.Null(cat.FindByPackageList(new uint[] { 0, 1 }, "missing.txt"));
    }

    [Fact]
    public void MalformedInput_IsRejected()
    {
        var root = Root();
        Assert.Null(MndxCatalog.Open(new byte[64].Select(_ => (byte)0xAB).ToArray(), ReadOnlySpan<byte>.Empty));
        Assert.Null(MndxCatalog.Open(ReadOnlySpan<byte>.Empty, ReadOnlySpan<byte>.Empty));
        Assert.Null(MndxCatalog.Open(root.AsSpan(0, 200), ReadOnlySpan<byte>.Empty));
        Assert.Null(MndxCatalog.Open(root, new byte[64].Select(_ => (byte)0xAB).ToArray()));
    }
}
