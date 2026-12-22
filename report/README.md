# IE 421 final report

[PDF](final-report.pdf) · [Markdown with repository links](final-report.md) · [Study evidence](../research/study/report.md)

The report describes historical measurements. From the repository root, run `python3 report/verify.py` to check the published cohorts and the notebook's stored figures against the supplied extracts. This uses the Python standard library. It does not rerun the exchange.

To regenerate the PDF, use Python 3 with ReportLab 4.4.10, Pillow and the DejaVu fonts under /usr/share/fonts/truetype/dejavu. Run `python3 report/render.py`. The renderer handles this report's Markdown subset, page markers and order-flow diagram. External links work in the PDF. Repository source links work in the Markdown edition.
