// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

package whiteout;

import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.util.stream.Stream;

import org.junit.jupiter.api.DynamicTest;
import org.junit.jupiter.api.TestFactory;

/**
 * Runs each smoke program's {@code main} as a JUnit test, so {@code mvn test}
 * and {@code gradle test} run them. A program fails by throwing; a new one is
 * added to the list below.
 */
class SmokeProgramsTest {
    private static final String[] PROGRAMS = {
        "whiteout.casc.CascProgressSmokeTest",
        "whiteout.casc.CascStorageSmokeTest",
        "whiteout.host.HostSmokeTest",
        "whiteout.host.NativeDispatchSmokeTest",
        "whiteout.interfaces.BridgeSmokeTests",
        "whiteout.interfaces.HttpHandlerBridgeSmokeTest",
        "whiteout.mdx.MdxParserSmokeTest",
        "whiteout.mpq.MpqDispatchSmokeTest",
        "whiteout.textures.GifWriterSmokeTest",
        "whiteout.textures.SmokeTest",
        "whiteout.textures.TextureWorkerPoolSmokeTest",
        "whiteout.utils.BlizzardGameFinderSmokeTest",
        "whiteout.utils.SimpleHttpHandlerAsyncSmokeTest",
        "whiteout.utils.SimpleThreadPoolSubmitSmokeTest",
        "whiteout.BindingFixesSmokeTest",
        "whiteout.CoverageSmokeTest",
    };

    @TestFactory
    Stream<DynamicTest> smokePrograms() {
        return Stream.of(PROGRAMS).map(name -> DynamicTest.dynamicTest(name, () -> {
            Method main = Class.forName(name).getMethod("main", String[].class);
            try {
                main.invoke(null, (Object) new String[0]);
            } catch (InvocationTargetException e) {
                throw e.getCause();
            }
        }));
    }
}
