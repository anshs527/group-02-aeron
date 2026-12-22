"""Render final-report.md with ReportLab 4 and DejaVu fonts on Linux."""
from html import escape
from pathlib import Path
import re

from reportlab.lib import colors
from reportlab.lib.styles import ParagraphStyle
from reportlab.pdfbase import pdfmetrics
from reportlab.pdfbase.ttfonts import TTFont
from reportlab.pdfgen.canvas import Canvas
from reportlab.platypus import Image, Paragraph, Table, TableStyle

ROOT = Path(__file__).resolve().parent
FONT = Path("/usr/share/fonts/truetype/dejavu")
for font in ("DejaVuSans", "DejaVuSans-Bold", "DejaVuSerif", "DejaVuSansMono"):
    pdfmetrics.registerFont(TTFont(font, str(FONT / (font + ".ttf"))))
pdfmetrics.registerFontFamily("DejaVuSerif", normal="DejaVuSerif", bold="DejaVuSans-Bold")
NAVY, TEAL, INK = "#112e49", "#00726c", "#263e51"
W = 500


def paragraph(text, size=11, leading=16, font="DejaVuSerif", color=INK):
    text = escape(text)
    text = re.sub(r'\[([^\]]+)\]\((https?://[^)]+)\)',
                  r'<link href="\2" color="#00726c"><u>\1</u></link>', text)
    text = re.sub(r"\[([^\]]+)\]\(([^)]+)\)", r"\1", text)
    text = re.sub(r"\*\*(.*?)\*\*", r"<b>\1</b>", text)
    style = ParagraphStyle("body", fontName=font, fontSize=size, leading=leading,
                           textColor=colors.HexColor(color))
    return Paragraph(text, style)


def elements(page):
    for block in page.strip().split("\n\n"):
        if block.startswith("#"):
            level, text = block.split(" ", 1)
            size = {1: 26, 2: 19, 3: 14}[len(level)]
            yield paragraph(text, size, size * 1.23, "DejaVuSans-Bold",
                            TEAL if len(level) == 3 else NAVY), 12
        elif block.startswith("|"):
            rows = [line.strip("|").split("|") for line in block.splitlines()]
            del rows[1]
            cells = [[paragraph(cell.strip(), 9, 12, "DejaVuSans" if i else "DejaVuSans-Bold",
                                INK if i else "#ffffff") for cell in row] for i, row in enumerate(rows)]
            widths = {2: [143, 357], 3: [128, 165, 207], 4: [137, 110, 114, 139]}
            table = Table(cells, colWidths=widths[len(rows[0])])
            table.setStyle(TableStyle([
                ("BACKGROUND", (0, 0), (-1, 0), colors.HexColor(NAVY)),
                ("ROWBACKGROUNDS", (0, 1), (-1, -1), [colors.HexColor("#e8f2f2"), colors.HexColor("#f4f7fa")]),
                ("VALIGN", (0, 0), (-1, -1), "MIDDLE"),
                ("TOPPADDING", (0, 0), (-1, -1), 6),
                ("BOTTOMPADDING", (0, 0), (-1, -1), 6),
            ]))
            yield table, 14
        elif block.startswith("!["):
            caption, path = block[2:-1].split("](")
            plot = Image(str(ROOT / path))
            ratio = plot.imageHeight / plot.imageWidth
            plot.drawWidth, plot.drawHeight = W, W * ratio
            yield plot, 5
            yield paragraph(caption, 9, 12, "DejaVuSans", TEAL), 12
        elif block.startswith("```mermaid"):
            from reportlab.graphics.shapes import Drawing, Rect, String, Line, Polygon
            flow = Drawing(W, 74)
            for i, line in enumerate(block.splitlines()[2:5]):
                x = i * 176
                label = line.split("[")[1].split("]")[0]
                flow.add(Rect(x, 32, 148, 35, rx=4, ry=4, strokeColor=None,
                              fillColor=colors.HexColor(NAVY if i != 1 else TEAL)))
                flow.add(String(x + 74, 46, label, textAnchor="middle",
                                fontName="DejaVuSans-Bold", fontSize=10, fillColor=colors.white))
                if i:
                    flow.add(Line(x-28, 49, x-4, 49, strokeColor=colors.HexColor(TEAL)))
                    flow.add(Polygon([x-6, 53, x, 49, x-6, 45], fillColor=colors.HexColor(TEAL), strokeColor=None))
            for x in (74, 426):
                flow.add(Line(x, 32, x, 8, strokeColor=colors.HexColor(TEAL)))
            flow.add(Line(74, 8, 426, 8, strokeColor=colors.HexColor(TEAL)))
            flow.add(Polygon([70, 26, 74, 32, 78, 26], fillColor=colors.HexColor(TEAL), strokeColor=None))
            flow.add(String(250, 14, "Private replies via Aeron", textAnchor="middle",
                            fontName="DejaVuSans", fontSize=10, fillColor=colors.HexColor(TEAL)))
            yield flow, 10
        elif block.startswith("```"):
            for line in block.splitlines()[1:-1]:
                yield paragraph(line, 10, 13, "DejaVuSansMono", TEAL), 2
            yield paragraph(" ", 9, 10), 9
        elif block.startswith("- "):
            for line in block.splitlines():
                yield paragraph("•  " + line[2:], 10, 13, "DejaVuSans", TEAL), 3
        else:
            yield paragraph(block), 12


def render():
    source = (ROOT / "final-report.md").read_text()
    pages = source.split("<!-- page -->")
    pdf = Canvas(str(ROOT / "final-report.pdf"), pagesize=(612, 792))
    pdf.setTitle(source.splitlines()[0][2:])
    pdf.setAuthor("IE 421 Group 02")
    pdf.setSubject("Exchange performance, tail latency and configuration evaluation")
    pdf.setCreator("IE 421 Group 02")
    for number, page in enumerate(pages, 1):
        pdf.setFillColor(colors.HexColor(TEAL))
        pdf.rect(56, 738, W, 2, fill=1, stroke=0)
        pdf.setFont("DejaVuSans-Bold", 9)
        pdf.drawString(56, 751, "IE 421     /     HIGH FREQUENCY TRADING")
        pdf.drawRightString(556, 751, "GROUP 02     /     DEC 2026")
        pdf.setFont("DejaVuSans", 9)
        pdf.drawString(56, 32, "University of Illinois Urbana-Champaign     /     Technical report")
        pdf.drawRightString(556, 32, f"{number:02}    /    {len(pages):02}")
        key = f"page-{number}"
        pdf.bookmarkPage(key)
        pdf.addOutlineEntry(page.strip().splitlines()[0].strip("# "), key)
        items = list(elements(page))
        heights = [item.wrap(W, 700)[1] for item, _ in items]
        scale = min(1, 667 / sum(h + gap for h, (_, gap) in zip(heights, items)))
        if scale < 0.89:
            raise ValueError(f"Page {number} too dense ({scale:.2f})")
        pdf.translate(306 - W * scale / 2, 717)
        pdf.scale(scale, scale)
        y = 0
        for (item, gap), height in zip(items, heights):
            y -= height
            item.drawOn(pdf, 0, y)
            y -= gap
        pdf.showPage()
    pdf.save()


if __name__ == "__main__":
    render()
