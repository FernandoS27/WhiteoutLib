// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

package whiteout.common;

import java.util.List;

/**
 * A library call failed: a parse that produced nothing usable, a write or
 * save that did not happen, an archive that did not open, or any other call
 * the library reports as failed. Unchecked: {@link #kind()} says which, and
 * {@link #issues()} holds what the library reported, if anything.
 *
 * <p>The C++ library is built without exceptions and reports failure by its
 * return values; the generated methods throw from those. A lookup whose miss
 * is normal (a file not in an archive) returns an empty {@code Optional}.
 */
public final class WhiteoutException extends RuntimeException {
    /** What failed. */
    public enum Kind {
        /** Data could not be read as its format. */
        PARSE,
        /** A model, texture, file or archive could not be written. */
        WRITE,
        /** An archive or storage could not be opened. */
        OPEN,
        /** Any other call. */
        OTHER,
    }

    private final Kind kind;
    private final List<String> issues;

    public WhiteoutException(Kind kind, String message, List<String> issues) {
        super(message);
        this.kind = kind;
        this.issues = issues == null ? List.of() : List.copyOf(issues);
    }

    /** What failed. */
    public Kind kind() { return kind; }

    /** What the library reported, if anything. */
    public List<String> issues() { return issues; }

    /**
     * The exception a generated method throws: the reason, else the last issue,
     * in its message.
     */
    public static WhiteoutException failure(Kind kind, String what, String reason,
                                            List<String> issues) {
        List<String> list = issues == null ? List.of() : issues;
        String detail = reason != null && !reason.isEmpty() ? reason
                      : list.isEmpty() ? null : list.get(list.size() - 1);
        return new WhiteoutException(kind,
            detail == null ? what + " failed" : what + " failed: " + detail, list);
    }
}
