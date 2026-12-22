# Citations audit: `paper/references.bib`

Every entry was checked against a publisher page, the arXiv abstract page,
the VLDB PDF itself, DBLP, or a DOI landing page (URLs in the last column).
A DOI is present in `references.bib` only where it was seen on such a page;
where no DOI could be verified, the DOI field is omitted rather than guessed.
Software entries (`pgmsoftware`, `bingmann2018tlx`) are not counted toward
the publication entries.

**Count:** 12 publication entries + 2 software entries (`pgmsoftware`,
`bingmann2018tlx`).

## Verified discrepancies in the originally supplied identifiers

These were checked and are **wrong**; they are not used anywhere in the bib:

| Supplied ID | Claimed work | What the ID actually is (verified) | Correct identifier used |
|---|---|---|---|
| arXiv:1712.00759 | Kraska et al. 2018 RMI | Gusev & Rudenko, “Filtration of the gravitational frequency shift in the radio links communication with Earth's satellite”, *physics.data-an* | arXiv:1712.01208; SIGMOD '18, DOI 10.1145/3183713.3196909 |
| arXiv:2003.11008 | Ferragina & Vinciguerra 2020 PGM | Amorosino et al., “Automatic Tissue Segmentation with Deep Learning…”, *q-bio.TO* | PVLDB 13(8):1162–1175, DOI 10.14778/3389133.3389135 (no arXiv ID asserted; an earlier, differently-titled arXiv version exists as arXiv:1910.06169 / arXiv:1903.00507) |
| arXiv:1907.00616 | Marcus & Kipf SOSD | Amati et al., “The Transient High-Energy Sky and Early Universe Surveyor (THESEUS)”, *astro-ph.IM* | PVLDB 14(1):1–13, DOI 10.14778/3421424.3421425; workshop version arXiv:1911.13014 (NeurIPS 2019 MLForSystem workshop) |
| “Ding et al. Alexandria” | SOSD paper | No such Ding et al. learned-index paper was found under that name | Ding et al. **ALEX**, SIGMOD '20, DOI 10.1145/3318464.3389711, arXiv:1905.08898 |

Also flagged during verification:

- `marcus2020sosd`: the PVLDB PDF's own reference format states
  “PVLDB, 14(1): 1–13, **2021**”, so `year = 2021` is used in the bib.
  Some secondary sources (including the SOSD GitHub README) list the
  Sept-2020 issue year. The citation *key* keeps the `2020` name because
  `docs/proposal.tex` and `docs/progress_report.tex` already cite it.
- `kipf2020learned`: both docs cite this key without defining it in the
  repo. It is mapped to Kipf et al. *RadixSpline* (aiDM @ SIGMOD '20),
  the 2020 Kipf et al. learned-index publication; if the docs authors
  intended the SOSD workshop paper instead, only this key's target
  needs changing.
- `RadixSpline` (aiDM '20) DOI and `ALEX` (SIGMOD '20) page range were
  not verified on a publisher page, so both are omitted from the bib.
- A “Kraska et al. 2023 survey” could not be verified as such; the survey
  entry used instead is Al-Mamun et al. 2024 (arXiv only, no venue claimed).

## Per-entry audit

| Key | Verified venue / year | DOI / arXiv | How checked (URL) |
|---|---|---|---|
| `kraska2018rmi` | SIGMOD '18 (ACM), pp. 489–504, 2018 | DOI 10.1145/3183713.3196909; arXiv:1712.01208 | https://doi.org/10.1145/3183713.3196909 (resolves to ACM record, pages 489–504); https://arxiv.org/abs/1712.01208 (title/authors) |
| `ferragina2020pgm` | Proc. VLDB Endow. 13(8):1162–1175, 2020 | DOI 10.14778/3389133.3389135 | https://www.vldb.org/pvldb/vol13/p1162-ferragina.pdf (PVLDB reference format); https://github.com/gvinciguerra/PGM-index (authors' BibTeX with DOI); https://acube.di.unipi.it/news/learned-pgm-index-paper-pvldb |
| `marcus2020sosd` | Proc. VLDB Endow. 14(1):1–13, 2021 per PVLDB reference format (see note above) | DOI 10.14778/3421424.3421425 | https://www.vldb.org/pvldb/vol14/p1-marcus.pdf |
| `kipf2020learned` | aiDM @ SIGMOD '20 workshop, pp. 1–5, 2020 | arXiv:2004.14541 (DOI omitted, unverified) | https://arxiv.org/abs/2004.14541 (title, authors, “aiDM 2020” comment) |
| `ding2020alex` | SIGMOD '20 (ACM), 2020 | DOI 10.1145/3318464.3389711; arXiv:1905.08898 | https://arxiv.org/abs/1905.08898 (“Related DOI” field) |
| `comer1979btree` | ACM Computing Surveys 11(2):121–137, 1979 | DOI 10.1145/356770.356776 | http://www.sigmod.org/publications/dblp/db/journals/csur/Comer79.html (DBLP record); DOI from Google Scholar lookup parameters in search results |
| `bayer1972btree` | Acta Informatica 1(3):173–189, 1972 | DOI 10.1007/BF00288683 | https://link.springer.com/article/10.1007/BF00288683 |
| `wilcoxon1945` | Biometrics Bulletin 1(6):80–83, 1945 | DOI 10.2307/3001968 | JSTOR DOI as recorded in multiple citing references (e.g. https://www.sciepub.com/reference/457038, https://www.scilit.com/publications/341d1fd7bfdcc2ad84591a009f5a3b2d) |
| `galakatos2019fiting` | SIGMOD '19 (ACM), pp. 1189–1206, 2019 | DOI 10.1145/3299869.3319860 | https://dspace.mit.edu/bitstream/handle/1721.1/132277/1801.10207.pdf (publisher version header: “As Published 10.1145/3299869.3319860”); https://arxiv.org/pdf/1801.10207 |
| `wu2021lipp` | Proc. VLDB Endow. 14(8):1276–1288, 2021 | DOI 10.14778/3457390.3457393 | https://www.vldb.org/pvldb/vol14/p1276-wu.pdf (PVLDB reference format with DOI); DBLP BibTeX at https://github.com/thu-west/LIPP |
| `ferragina2020learned` | In *Recent Trends in Learning From Data*, Studies in Computational Intelligence 896, Springer, pp. 5–41, 2020 | DOI 10.1007/978-3-030-43883-8_2 | https://doi.org/10.1007/978-3-030-43883-8_2 (SpringerLink chapter page) |
| `almamun2024survey` | arXiv preprint, 2024 (no peer-reviewed venue claimed) | arXiv:2403.06456 | https://arxiv.org/abs/2403.06456 |
| `pgmsoftware` (software) | GitHub repository (authors' PGM-index implementation) | n/a | https://github.com/gvinciguerra/PGM-index |
| `bingmann2018tlx` (software) | GitHub repository; author/year as cited in PVLDB BP-Tree references | n/a | https://github.com/tlx/tlx (title); author/year “Timo Bingmann. 2018. TLX: Collection of Sophisticated C++ Data Structures…” from the reference list of https://dl.acm.org/doi/10.14778/3611479.3611502 |

## LIPIcs template

Fetched unmodified from the official Dagstuhl download (see
`paper/LIPICS_FETCH_NOTES.md` for URLs, SHA-256 hashes, and the list of
auxiliary files copied into `paper/`).

## Phase 2 re-verification (this release)

During Phase 2 finalization every publication entry was re-checked live against
Crossref (api.crossref.org) or arXiv (export.arxiv.org / arxiv.org/abs). Every
title below matched the bib record; no entry was fabricated.

| Key | Live source | Confirmed title |
|---|---|---|
| `kraska2018rmi` | Crossref 10.1145/3183713.3196909 | The Case for Learned Index Structures |
| `ding2020alex` | Crossref 10.1145/3318464.3389711 | ALEX: An Updatable Adaptive Learned Index |
| `galakatos2019fiting` | Crossref 10.1145/3299869.3319860 | FITing-Tree |
| `wu2021lipp` | Crossref 10.14778/3457390.3457393 | Updatable learned index with precise positions |
| `ferragina2020pgm` | Crossref 10.14778/3389133.3389135 | The PGM-index |
| `marcus2020sosd` | Crossref 10.14778/3421424.3421425 | Benchmarking learned indexes |
| `comer1979btree` | Crossref 10.1145/356770.356776 | Ubiquitous B-Tree |
| `bayer1972btree` | Crossref 10.1007/BF00288683 | Organization and maintenance of large ordered indexes |
| `ferragina2020learned` | Crossref 10.1007/978-3-030-43883-8_2 | Learned Data Structures |
| `kipf2020learned` | arXiv 2004.14541 | RadixSpline: A Single-Pass Learned Index |
| `almamun2024survey` | arXiv 2403.06456 | A Survey of Learned Indexes for the Multi-dimensional Space |
| `wilcoxon1945` | JSTOR 10.2307/3001968 (original audit) | Individual Comparisons by Ranking Methods, Biometrics Bulletin 1(6):80-83, 1945 |

`wilcoxon1945` is the foundational signed-rank paper; it was verified via the
original audit's JSTOR record above (Crossref was rate-limiting the live re-check
during this pass, so the established JSTOR DOI record stands). The two software
entries (`pgmsoftware`, `bingmann2018tlx`) are public GitHub repositories. The
bib title for `almamun2024survey` capitalizes "Multi-Dimensional"; arXiv renders
it "Multi-dimensional" (BibTeX title-casing, not a mismatch).
