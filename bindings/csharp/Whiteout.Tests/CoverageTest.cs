// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

using System.Numerics;
using Xunit;

namespace Whiteout.Tests;

/// <summary>
/// Members C# could not reach before WHITEOUTLIB_BINDINGS_REDESIGN_PLAN.md P4:
/// Matrix44f fields and the M3 vertex getters.
/// </summary>
public class CoverageTest
{
    [Fact]
    public void M3_Event_Transform_RoundTrips()
    {
        var e = new Whiteout.M3.Event();
        var m = Matrix4x4.Identity;
        m.M32 = 9f;                       // row 2, column 1 (data[2][1])
        e.Transform = m;
        Assert.Equal(9f, e.Transform.M32);
        Assert.Equal(1f, e.Transform.M44);
    }

    [Fact]
    public void M3_VertexBuffer_EmptyHasNoPositions()
    {
        var vb = new Whiteout.M3.VertexBuffer();
        vb.Initialize();
        Assert.Equal(0ul, vb.VertexCount());
        Assert.Empty(vb.GetPositions());
        Assert.Empty(vb.GetBoneIndices());
    }
}
