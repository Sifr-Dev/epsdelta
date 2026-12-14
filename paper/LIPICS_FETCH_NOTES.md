# LIPIcs template fetch notes

Official source (Dagstuhl Publishing, author kit v2021.1.3):

- URL attempted: `https://submission.dagstuhl.de/styles/download-tag/lipics/v2021.1.3/authors/zip`
- Command: `/home/sifr/.config/opencode/bin/retry curl -sL -o lipics-v2021.1.3-authors.zip <URL>`
- Result: HTTP 200 on the first attempt (retry helper used regardless).
- Downloaded zip size: 1,647,399 bytes
- Zip SHA-256: `b9a4a6d6b44444cc4b9463c8d402e8f41b87e411a344b4af2508cd5bed6c19ef`

The zip contains (9 files):
`lipics-v2021.cls`, `lipics-v2021-authors-guidelines.pdf`,
`lipics-v2021-sample-article.{tex,bib,pdf}`, `cc-by.pdf`,
`lipics-logo-bw.pdf`, `orcid.pdf`, `CHANGELOG.md`, `LICENSE.md`.

## Files copied into `paper/` (byte-for-byte unmodified)

| File | SHA-256 | Why |
|---|---|---|
| `lipics-v2021.cls` | `ecae53dfd29c7b22d02a9065327c104760fb726a028b146d556732021a5977f0` | The class file itself (`\ProvidesClass{lipics-v2021} [2023/05/12 v3.1.3]`). **Do not edit.** |
| `cc-by.pdf` | `91ab98989270efcbd884dff88f0cb67e48e4a7b8368895d761a070b2c43cf58a` | Referenced by `lipics-v2021.cls` (license logo, `\IfFileExists{cc-by.pdf}`) |
| `lipics-logo-bw.pdf` | `23cf408069b707ff63ca2a92565197c7aa9c93a029f210fc7197e01bb37de5e0` | Referenced by `lipics-v2021.cls` (series logo) |
| `orcid.pdf` | `503580772e93ea803050d3a9db56736517ba78592010f486ba007e03e5a439cf` | Referenced by `lipics-v2021.cls` (ORCID icon) |
| `LICENSE.md` | `27597ab18210ecf1285ec984cb153df71cf17119347a3fb5ca52b15eccba53f6` | LPPL licence text for the class |
| `CHANGELOG.md` | `5c0eed134db65d357e2bf7afde7fdd599cf50cfb426e6ccf5f45721f991e0f43` | Upstream changelog / provenance |

The sample article, sample bibliography, and authors'-guidelines PDF were
**not** copied (sample material, not needed to build the paper; they remain
in the upstream zip identified by the SHA-256 above; zip SHA-256 re-verified
by the main agent on re-download: identical `b9a4a6d6…c19ef`).

**Bibliography style deviation (main agent):** there is no `.bst` in the zip,
and `plainurl.bst` is absent from this host's TeX Live (`kpsewhich` empty;
`texlive-bibtexextra` not installed). `paper/main.tex` therefore uses
`\bibliographystyle{plain}` instead of `plainurl`, documented in a comment
at the bibliography. All reference metadata (authors/title/venue/year/DOI
where verified) remains in `references.bib`; only URL printing differs.

Verification: after copying, `sha256sum paper/lipics-v2021.cls` matches the
hash of the file extracted from the zip (`cmp` clean).

Compile smoke test (host): the upstream sample article was compiled in
`/tmp` against the copied class + auxiliary PDFs with `pdflatex`. At that
time the host TeX Live was incomplete (`soul.sty`/`fontawesome5.sty`
missing). Both were subsequently installed via pacman
(`texlive-plaingeneric` provides `soul.sty`; `texlive-fontsextra` provides
`fontawesome5.sty`; `kpsewhich` verified), after which `paper/main.tex`
compiles to PDF. The class file itself was never modified.
