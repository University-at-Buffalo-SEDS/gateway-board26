# Gateway Board 26 firmware design

This Software Design Document describes the firmware at `9d99cfaee5a5`. Timing values come from the source and build defaults. They have not been measured on hardware.

[Read the PDF](../gateway-board-SDD.pdf) · [Download the Overleaf project](../gateway-board-SDD-Overleaf.zip)

Edit `sections/` for the write-up and `figures/` for TikZ diagrams. Update the firmware revision in `sections/guide.tex` and this file when refreshing the design. To use Overleaf, upload the ZIP as a new project and select XeLaTeX and `main.tex`.

## Rebuild both deliverables

From this directory with TeX Live and zip installed, run

```sh
latexmk -xelatex -interaction=nonstopmode -halt-on-error -outdir=build main.tex
cp build/main.pdf ../gateway-board-SDD.pdf
zip -FS ../gateway-board-SDD-Overleaf.zip main.tex metadata.tex layout.tex ubseds-brand.sty README.md assets/README.md assets/ubseds-logo.png sections/*.tex figures/*.tex
```

## Host checks

From the firmware repository root, run

```sh
cd tests
python3 -B -m unittest test_ltc2990_publish_owner test_uart_dma_circular test_power_recovery
```

5 selected host checks passed. Recheck the configuration and timing on the target before treating these values as measured performance.
