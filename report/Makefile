.PHONY: all check diagrams clean

all:
	latexmk -pdf -interaction=nonstopmode -halt-on-error -file-line-error -outdir=build main.tex

diagrams:
	latexmk -pdf -interaction=nonstopmode -halt-on-error -file-line-error -outdir=build -jobname=flowcharts flowcharts/export.tex

check: all
	swift -e 'import PDFKit; let pdf = PDFDocument(url: URL(fileURLWithPath: "build/main.pdf"))!; print(pdf.pageCount, "страниц"); precondition((12...32).contains(pdf.pageCount))'
	@if grep -En 'Overfull|undefined references|Citation .* undefined|Reference .* undefined' build/main.log; then exit 1; fi

clean:
	latexmk -C -outdir=build main.tex
