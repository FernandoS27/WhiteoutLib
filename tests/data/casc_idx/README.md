`reference.bin`: the 16 bucket files for a set of synthetic keys, made by `idx_file()` of an
independent Python writer of the client's `.idx` layout (`raw_store_writer.py`), not by this library.

Per bucket 00..0f: u32 file size, u32 prefix length, then the file up to the end of its records
(the rest is zero). Keys are the first 9 bytes of `md5("idx<n>")`; bucket 05 holds 250 records so
that its records cross a 4 KiB boundary.
