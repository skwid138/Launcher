# Manifest corpus

Package manifests with the verdict the device loader (`Library::loadManifest`, which reads at most
1023 bytes and calls `parseManifest`) and the host checker must both give. Synthetic data only.

`cases.tsv` lists every file, one per line, tab-separated: the file, the package directory it is
read from (`/lc/pkg/<dir>/manifest.json`), the verdict, the `name` both must read (UTF-8 bytes in
hex; `-` for a refused file) and what the case pins. Verdicts:

- `admit`: it loads, all four admission claims admit the guest, and its data shape is the Cardputer
  ADV managed data slot's (label `spiffs`, subtype 0x82, 0x70000 bytes);
- `load`: it loads, but the claims exclude the guest or the data shape differs;
- `refuse`: it does not load.

Identical copies of this directory are kept wherever a reader is tested against it. `SHA256SUMS`
lists the digest of every other file here, in byte order; each test checks the files against it
and pins the digest of `SHA256SUMS` itself. A test checks only its own copy: two copies are the same
when their pins are equal, which no test compares, so compare them whenever a copy changes.
`.gitattributes` keeps Git from converting line ends in these files (some cases are CRLF on purpose).

To change the corpus, change one copy, then in it run
`LC_ALL=C ls -A | grep -vx SHA256SUMS | xargs shasum -a 256 > SHA256SUMS` (`LC_ALL=C` keeps byte
order in any locale), copy the whole directory over the other copy, and set the pin in both tests
to the output of `shasum -a 256 SHA256SUMS`. Every test then checks the same bytes.
