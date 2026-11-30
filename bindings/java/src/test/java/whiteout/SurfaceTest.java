// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

package whiteout;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.nio.file.Files;
import java.nio.file.Path;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.Executor;
import java.util.concurrent.TimeUnit;
import org.junit.jupiter.api.Test;
import whiteout.common.WhiteoutException;
import whiteout.mpq.CreateOptions;
import whiteout.mpq.Storage;
import whiteout.mpq.WriteOptions;
import whiteout.utils.SimpleThreadPool;

/**
 * The P6 surface: a failure throws one unchecked {@link WhiteoutException}
 * with the library's reason, a missing file is an empty {@code Optional}, a
 * closed object refuses use, a path may be a {@link Path}, and a pool is an
 * {@link Executor}.
 */
class SurfaceTest {
    @Test
    void aFailedOpenThrowsWithTheReason() throws Exception {
        Path missing = Files.createTempDirectory("whiteout-java").resolve("missing.mpq");
        WhiteoutException e = assertThrows(WhiteoutException.class, () -> Storage.open(missing, null));
        assertEquals(WhiteoutException.Kind.OPEN, e.kind());
        assertTrue(e.getMessage().contains("memory-map"), e.getMessage());
    }

    @Test
    void aMissingFileIsAnEmptyOptional() {
        try (Storage storage = Storage.create(CreateOptions.defaults(), null)) {
            storage.writeFile("a.txt", new byte[] {1, 2}, WriteOptions.defaults());
            assertArrayEquals(new byte[] {1, 2}, storage.readFile("a.txt").orElseThrow());
            assertTrue(storage.readFile("absent.txt").isEmpty());
        }
    }

    @Test
    void aClosedObjectRefusesUse() {
        Storage storage = Storage.create(CreateOptions.defaults(), null);
        storage.close();
        storage.close();   // twice is harmless
        assertThrows(IllegalStateException.class, () -> storage.fileExists("a.txt"));
    }

    @Test
    void aPoolIsAnExecutor() throws Exception {
        try (SimpleThreadPool pool = new SimpleThreadPool(2)) {
            assertTrue(pool instanceof Executor);
            CountDownLatch ran = new CountDownLatch(1);
            pool.execute(ran::countDown);
            assertTrue(ran.await(10, TimeUnit.SECONDS), "the task ran on the pool");
        }
    }
}
