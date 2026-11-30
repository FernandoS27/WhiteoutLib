// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

namespace Whiteout;

/// <summary>
/// A library call failed: a parse that produced nothing usable, a write or
/// save that did not happen, an archive that did not open, or any other
/// call the library reports as failed. <see cref="Issues"/> holds what it
/// reported, if anything.
/// </summary>
/// <remarks>
/// The C++ library is built without exceptions and reports failure by its
/// return values; the generated methods throw from those. A lookup whose
/// miss is normal (a file not in an archive) returns <c>null</c> instead, and
/// has a <c>Try</c> form.
/// </remarks>
public class WhiteoutException : Exception
{
    public WhiteoutException(string message) : base(message) { }
    public WhiteoutException(string message, Exception innerException) : base(message, innerException) { }
    public WhiteoutException(string message, IReadOnlyList<string> issues) : base(message)
    {
        Issues = issues;
    }

    /// <summary>What the library reported, if anything.</summary>
    public IReadOnlyList<string> Issues { get; } = Array.Empty<string>();

    // The exception a generated method throws: its family
    // (`tools/codegen/surface.py`), and the reason or last issue in the message.
    internal static WhiteoutException Failure(string family, string what, string? reason,
                                              IReadOnlyList<string>? issues)
    {
        var list = issues is null ? Array.Empty<string>() : issues.ToArray();
        var detail = !string.IsNullOrEmpty(reason) ? reason
                   : list.Length > 0 ? list[^1] : null;
        var message = detail is null ? $"{what} failed" : $"{what} failed: {detail}";
        return family switch
        {
            "parse" => new ParseException(message, list),
            "write" => new WriteException(message, list),
            "open" => new OpenException(message, list),
            _ => new WhiteoutException(message, list),
        };
    }
}

/// <summary>Data could not be read as its format.</summary>
public sealed class ParseException : WhiteoutException
{
    public ParseException(string message, IReadOnlyList<string> issues) : base(message, issues) { }
}

/// <summary>A model, texture, file or archive could not be written.</summary>
public sealed class WriteException : WhiteoutException
{
    public WriteException(string message, IReadOnlyList<string> issues) : base(message, issues) { }
}

/// <summary>An archive or storage could not be opened.</summary>
public sealed class OpenException : WhiteoutException
{
    public OpenException(string message, IReadOnlyList<string> issues) : base(message, issues) { }
}
