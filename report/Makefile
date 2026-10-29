.PHONY: all check clean

all: build/load-throughput.pdf
	latexmk -pdf -interaction=nonstopmode -halt-on-error -file-line-error -outdir=build main.tex

build/load-throughput.pdf: figures/load-throughput.tex generated/load-plot-data.tex
	@mkdir -p build
	pdflatex -interaction=nonstopmode -halt-on-error -file-line-error -output-directory=build figures/load-throughput.tex

check: all
	pdfinfo build/main.pdf
	@if rg -n 'Overfull|undefined references|Citation .* undefined|Reference .* undefined' build/main.log build/load-throughput.log; then exit 1; fi

clean:
	latexmk -C -outdir=build main.tex
	rm -f build/load-throughput.pdf build/load-throughput.aux build/load-throughput.log
