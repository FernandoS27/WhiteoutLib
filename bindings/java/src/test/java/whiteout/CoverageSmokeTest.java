// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

package whiteout;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.List;

import whiteout.common.Matrix44f;
import whiteout.m2.DetailedLightData;
import whiteout.m2.Model;
import whiteout.m3.Event;
import whiteout.m3.ParticleEmitter;
import whiteout.m3.PhysicsShape;
import whiteout.m3.StandardMaterial;
import whiteout.m3.TextureLayer;
import whiteout.m3.VertexBuffer;
import whiteout.m3.VertexFormatFlag;

/**
 * Members no binding could reach before WHITEOUTLIB_BINDINGS_REDESIGN_PLAN.md
 * P4: Matrix44f fields, M3 vertices, optional fields, string lists, vectors of
 * arrays and f16.
 */
public final class CoverageSmokeTest {
    private CoverageSmokeTest() {}

    private static void check(boolean cond, String msg) {
        if (!cond) throw new AssertionError("FAIL: " + msg);
    }

    public static void main(String[] args) {
        try (Matrix44f m = Matrix44f.identity()) {
            m.setAt(2, 1, 9.0f);
            Event e = Event.defaults().withTransform(m.copy());
            check(e.roundTrip().transform().getAt(2, 1) == 9.0f, "a Matrix44f field round-trips");
        }

        {
            VertexBuffer vb = new VertexBuffer();
            vb.setFlags(VertexFormatFlag.UV1);
            // One 32-byte UV1 vertex whose position is (1, 2, 3).
            ByteBuffer b = ByteBuffer.allocate(32).order(ByteOrder.LITTLE_ENDIAN);
            b.putFloat(1f).putFloat(2f).putFloat(3f);
            vb.setData(b.array());
            vb.initialize();
            check(vb.vertexCount() == 1, "one vertex");
            float[] p = vb.getPositions();
            check(p.length == 3 && p[0] == 1f && p[1] == 2f && p[2] == 3f, "M3 positions decode");
        }

        {
            StandardMaterial mat = new StandardMaterial();
            TextureLayer layer = new TextureLayer();
            check(mat.getDiffuseLayer().isEmpty(), "an optional field starts empty");
            layer.setTexturePath("a.dds");
            mat.setDiffuseLayer(layer);
            check(mat.roundTrip().getDiffuseLayer().get().getTexturePath().equals("a.dds"), "set copies in");
            mat.setDiffuseLayer(null);
            check(mat.roundTrip().getDiffuseLayer().isEmpty(), "null empties it");
        }

        {
            Model model = new Model();
            check(model.getPhysicsFileId().isEmpty(), "an optional scalar starts empty");
            model.setPhysicsFileId(42);
            check(model.roundTrip().getPhysicsFileId().get() == 42, "an optional scalar reads back");
        }

        {
            ParticleEmitter pe = new ParticleEmitter();
            pe.setModelPaths(List.of("a.m3", "b.m3"));
            check(pe.roundTrip().getModelPaths().equals(List.of("a.m3", "b.m3")), "a string list round-trips");
        }

        {
            PhysicsShape shape = new PhysicsShape();
            short[] rows = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14};
            shape.setMeshFaceIndices16(rows);
            short[] back = shape.roundTrip().getMeshFaceIndices16();
            check(back.length == 14, "two rows of seven");
            check(back[13] == 14, "a vector of arrays reads back flat");
        }

        {
            DetailedLightData light = DetailedLightData.defaults().withScale(0.5f);
            check(light.roundTrip().scale() == 0.5f, "an f16 field reads as a float");
        }

        System.out.println("coverage ok");
    }
}
