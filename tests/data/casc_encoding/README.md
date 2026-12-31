`base.encoding` and `added.encoding` are decoded ENCODING files made by an independent Python
writer (`enc_faithful.py`, not this library). All keys and sizes are made up; none of it is game
data.

`base.encoding`: 1 KiB pages, ESpec block `n`, `z`, `b:{64K*=z}`. 100 files, i = 0..99: CKey
MD5("base-c-<i>"), size 2000+i, EKey MD5("base-e-<i>"), and every ninth a second EKey
MD5("base-e2-<i>"). The EKey entries of file i have ESpec i%3 and encoded size 1500+i. Both tables are paged greedily, the last EKey page ends in a marker
slot, and the trailing ESpec is `b:{22=n,<size>=z,<size>=n,<size>=n,<size>=n,<size>=n,*=z}`.

`added.encoding`: the same after `insert_entries(..., 'repack')` of 30 files, i = 0..29: CKey
MD5("add-c-<i>"), EKey MD5("add-e-<i>"), size 1000+i, encoded size 900+i, ESpec i%3; then the
trailing ESpec set anew for the new section sizes.
