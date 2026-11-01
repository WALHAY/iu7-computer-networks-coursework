.PHONY: all check clean

all:
	latexmk -pdf -interaction=nonstopmode -halt-on-error -file-line-error -outdir=build main.tex

check: all
	pdfinfo build/main.pdf
	@if rg -n 'Overfull|undefined references|Citation .* undefined|Reference .* undefined' build/main.log; then exit 1; fi

clean:
	latexmk -C -outdir=build main.tex
