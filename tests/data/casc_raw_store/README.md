`reference.bin`: a complete store of synthetic blobs, made by `write_store()` of an independent
Python writer of the client's local store (`raw_store_writer.py`, segment size 4096), not by this
library. The blobs, configs and archive indices are random bytes in the right containers; none of
it is game data.

Per file, sorted by path: u16 path length, u32 file size, u32 prefix length (little-endian), the
path, then the file up to its last non-zero byte (the rest is zero). 96 blobs fill all 16 buckets
and six segments: every third one has a chunk table (up to four chunks), and one is not
BLTE. The input order of the blobs is their order in the segments.
