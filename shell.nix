{ pkgs ? import <nixpkgs> {} }:

let
  reportTex = pkgs.texliveSmall.withPackages (ps: with ps; [
    collection-langcyrillic cm-super tempora greek-fontenc
    extsizes titlesec setspace enumitem caption tocloft listings pgf latexmk
  ]);
in
pkgs.mkShell {
  packages = with pkgs; [
    gcc
    gnumake
    python3
    curl
    git
    strace
    wrk
    reportTex
    poppler-utils
    ripgrep
  ];

  shellHook = ''
    echo "Server: make; make test. Report: make -C report"
  '';
}
